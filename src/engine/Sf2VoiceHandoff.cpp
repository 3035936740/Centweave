// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2VoiceHandoff.h"
#include <algorithm>
#include <climits>
#include <limits>
#include <stdexcept>
extern "C" FLUIDSYNTH_API int cw_fluid_channel_matches_state(fluid_synth_t *,int,const void *,size_t);
namespace cw {
std::unique_ptr<Sf2VoiceHandoff> Sf2VoiceHandoff::prepare(std::unique_ptr<Sf2HistoryReplay> worker,
    std::uint64_t target,std::uint64_t id,unsigned cached,std::uint64_t generation,
    std::int64_t bias,bool inclusive,const PlaybackCancellation &cancel,std::uint64_t transportIteration){
    cancel.check();
    if(!worker || worker->position()!=0 || cached>=64 || bias<0 || target<std::uint64_t(bias) ||
       target>std::uint64_t(INT64_MAX)-64 || !worker->uniqueNoteOnset(id))throw std::invalid_argument("Invalid SF2 handoff request");
    auto result=std::unique_ptr<Sf2VoiceHandoff>(new Sf2VoiceHandoff);
    result->id_=id;result->generation_=generation;result->nextFrame_=target-std::uint64_t(bias);
    result->remaining_=cached;result->stemOffset_=cached?64-cached:0;result->bias_=bias;
    const unsigned phase=cached?64-cached:0;
    worker->prepareNativePhase((phase+64-unsigned(target%64))%64,cancel);
    auto &source=worker->instrument();Sf2NoteRecipe earlier,current;
    bool hadEarlier=false;
    if(cached && target>=phase){
        const auto start=target-phase;
        worker->advanceTo(start,cancel,start<target || inclusive);
        hadEarlier=source.captureNoteRecipe(id,0,earlier);
        if(hadEarlier && !source.previewNoteQuantum(id,result->stem_))throw std::runtime_error("SF2 current-quantum stem unavailable");
    }
    worker->advanceTo(target,cancel,inclusive);
    if(!source.captureNoteRecipe(id,0,current)){
        if(!hadEarlier)throw std::runtime_error("SF2 note absent at handoff cursor");
        current=earlier;
    }
    result->address_=current.midi;result->currentControls_=source.midiControlState(current.midi);
    const auto context=source.controller(current.midi,false);
    if(context==source.controllers_.size() || result->currentControls_.empty())throw std::runtime_error("SF2 handoff requires an active current context");
    result->pressureReset_=source.controllers_[context].pressureReset;
    result->brightnessReset_=source.controllers_[context].brightnessReset;
    auto translate=[bias](std::int64_t &v){if(v!=INT64_MIN && v!=INT64_MAX){if(v<INT64_MIN+bias)throw std::out_of_range("SF2 handoff clock underflow");v-=bias;}};
    translate(result->pressureReset_);translate(result->brightnessReset_);
    worker->advanceTo(target+cached,cancel,!cached && inclusive);
    if(!source.synchronizeNativeBoundary())throw std::runtime_error("SF2 handoff future native phase mismatch");
    Sf2NoteRecipe future;
    if(source.captureNoteRecipe(id,0,future)){
        const auto slot=std::find_if(source.slots_.begin(),source.slots_.end(),[&](const auto &s){return s.id==id && s.age==future.instance;});
        if(slot==source.slots_.end())throw std::runtime_error("SF2 handoff future instance missing");
        slot->playback.iteration=transportIteration;
        const auto layers=source.physicalNoteLayers(id,future.instance);
        result->tailOnly_=!layers || !*layers;result->instance_=future.instance;
        if(!result->tailOnly_){
            const auto futureContext=source.controller(future.midi,false);
            if(futureContext==source.controllers_.size() || future.midi!=current.midi ||
               slot==source.slots_.end() || slot->generation!=source.controllers_[futureContext].generation)
                throw std::runtime_error("SF2 handoff future context ended or changed");
        }
    }else result->tailOnly_=true;
    cancel.check();result->worker_=std::move(worker);return result;
}
bool Sf2VoiceHandoff::begin(Sf2Instrument &receiver,std::uint64_t generation,std::uint64_t frame) noexcept {
    if(state_!=State::Prepared)return false;
    if(generation!=generation_)return fail(Error::Generation);
    if(frame!=nextFrame_)return fail(Error::Frame);
    if(!receiver.sameSoundFontContent(worker_->instrument()) || receiver.sampleRate()!=worker_->instrument().sampleRate())return fail(Error::Receiver);
    const auto cached=receiver.cachedNativeFrames();if(!cached || *cached!=remaining_)return fail(Error::Cache);
    for(const auto &slot:receiver.slots_)if(slot.id==id_)return fail(Error::ExistingId);
    const auto state=receiver.controller(address_,false);
    if(state==receiver.controllers_.size() || !receiver.validControlState(currentControls_))return fail(Error::Context);
    const auto &context=receiver.controllers_[state];const auto &bytes=currentControls_;
    if(context.bank!=int(bytes[6]+(unsigned(bytes[7])<<8)) || context.program!=bytes[8] ||
       context.pressureReset!=pressureReset_ || context.brightnessReset!=brightnessReset_ ||
       cw_fluid_channel_matches_state(receiver.synth_,128+int(state),bytes.data()+12,bytes.size()-12)!=FLUID_OK)return fail(Error::Context);
    receiver_=&receiver;state_=State::Active;
    return remaining_ || finish(receiver);
}
bool Sf2VoiceHandoff::finish(Sf2Instrument &receiver) noexcept {
    if(!tailOnly_ && (!receiver.synchronizeNativeBoundary() ||
       !receiver.restoreNoteAtBoundary(worker_->instrument(),id_,instance_,bias_)))return fail(Error::Import);
    state_=State::Complete;return true;
}
bool Sf2VoiceHandoff::render(Sf2Instrument &receiver,std::span<float> output,std::uint64_t generation,std::uint64_t frame) noexcept {
    if(output.size()%2 || output.size()/2>unsigned(INT_MAX))return fail(Error::Frame);
    if(state_==State::Prepared)fail(Error::Receiver);
    if(state_==State::Active){
        if(&receiver!=receiver_)fail(Error::Receiver);
        else if(generation!=generation_)fail(Error::Generation);
        else if(frame!=nextFrame_)fail(Error::Frame);
        else {const auto cached=receiver.cachedNativeFrames();if(!cached || *cached!=remaining_)fail(Error::Cache);}
    }
    std::size_t offset=0;const auto frames=output.size()/2;
    if(frames>UINT64_MAX-nextFrame_)return fail(Error::Frame);
    while(offset<frames){
        const auto n=state_==State::Active?std::min<std::size_t>(remaining_,frames-offset):frames-offset;
        if(!n){finish(receiver);continue;}
        receiver.render(output.data()+2*offset,int(n));
        if(state_==State::Active){
            for(std::size_t i=0;i<2*n;++i)output[2*offset+i]+=stem_[2*stemOffset_+i];
            stemOffset_+=unsigned(n);remaining_-=unsigned(n);
        }
        offset+=n;nextFrame_+=n;
        if(state_==State::Active && !remaining_)finish(receiver);
    }
    return state_==State::Active || state_==State::Complete;
}
}
