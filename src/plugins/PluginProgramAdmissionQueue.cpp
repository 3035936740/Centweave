// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramAdmissionQueue.h"
#include <stdexcept>
#include <limits>
namespace cw {
void PluginProgramAdmissionQueue::requireOwner()const{
    if(std::this_thread::get_id()!=owner_)throw std::runtime_error("Program admission queue requires its control owner");
}
std::optional<PluginProgramAdmissionQueue::Token> PluginProgramAdmissionQueue::submit(std::unique_ptr<PluginProgramVoices::PreparedReceiver> &envelope,MidiControlAddress address,unsigned program){
    requireOwner();
    if(!envelope || envelope->owner_!=owner_ || envelope->adopted_ || address.channel>15 || program>127)
        throw std::invalid_argument("Invalid prepared program admission request");
    if(written_==std::numeric_limits<std::uint64_t>::max() || written_-collected_==capacity)return {};
    auto &slot=slots_[written_%capacity];
    if(slot.state.load(std::memory_order_acquire)!=State::Empty)return {};
    Token token{written_+1,generation()};
    slot.completion={token,address,program,envelope->receiverKey(),{},Outcome::Refused};
    slot.envelope=std::move(envelope);slot.cancel.store(false,std::memory_order_relaxed);
    ++written_;slot.state.store(State::Queued,std::memory_order_release);return token;
}
bool PluginProgramAdmissionQueue::cancel(Token token){
    requireOwner();if(token.id<=collected_ || token.id>written_)return false;
    auto &slot=slots_[(token.id-1)%capacity];
    if(slot.completion.token!=token || slot.state.load(std::memory_order_acquire)!=State::Queued)return false;
    slot.cancel.store(true,std::memory_order_release);return true;
}
std::uint64_t PluginProgramAdmissionQueue::invalidate(){
    requireOwner();const auto current=generation();
    if(current==std::numeric_limits<std::uint64_t>::max())throw std::runtime_error("Program admission generation exhausted");
    generation_.store(current+1,std::memory_order_release);return current+1;
}
std::optional<PluginProgramAdmissionQueue::Completion> PluginProgramAdmissionQueue::processOne(PluginProgramVoices &group)noexcept{
    if(inFlight_)return {};
    auto &slot=slots_[consumed_%capacity];
    if(slot.state.load(std::memory_order_acquire)!=State::Queued)return {};
    auto result=slot.completion;
    if(slot.cancel.load(std::memory_order_acquire))result.outcome=Outcome::Cancelled;
    else if(result.token.generation!=generation())result.outcome=Outcome::Stale;
    else if(group.adoptReceiver(*slot.envelope)){result.outcome=Outcome::Accepted;result.retiredKey=slot.envelope->retiredKey();}
    else result.outcome=Outcome::Refused;
    // The bank has swapped ownership, but the caller may still hold routing
    // pointers to the old receiver. Do not publish reclamation permission yet.
    slot.outcome=result.outcome;slot.retiredKey=result.retiredKey;
    inFlight_=result;slot.state.store(State::Dispatched,std::memory_order_release);return result;
}
bool PluginProgramAdmissionQueue::acknowledge(Token token)noexcept{
    if(!inFlight_ || inFlight_->token!=token)return false;
    auto &slot=slots_[consumed_%capacity];State state=State::Refused;
    switch(inFlight_->outcome){case Outcome::Accepted:state=State::Accepted;break;case Outcome::Refused:state=State::Refused;break;case Outcome::Cancelled:state=State::Cancelled;break;case Outcome::Stale:state=State::Stale;break;}
    ++consumed_;inFlight_.reset();slot.state.store(state,std::memory_order_release);return true;
}
std::optional<PluginProgramAdmissionQueue::Result> PluginProgramAdmissionQueue::take(){
    requireOwner();if(collected_==written_)return {};
    auto &slot=slots_[collected_%capacity];const auto state=slot.state.load(std::memory_order_acquire);
    if(state==State::Empty || state==State::Queued || state==State::Dispatched)return {};
    Result result{slot.completion,std::move(slot.envelope)};
    result.completion.outcome=slot.outcome;result.completion.retiredKey=slot.retiredKey;
    ++collected_;slot.state.store(State::Empty,std::memory_order_release);return result;
}
std::size_t PluginProgramAdmissionQueue::outstanding()const{requireOwner();return std::size_t(written_-collected_);}
}
