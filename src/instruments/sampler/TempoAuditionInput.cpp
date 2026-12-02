// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/TempoAuditionInput.h"
#include "instruments/sampler/SamplerInstrument.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace cw {
TempoAuditionInput::TempoAuditionInput(SamplerInstrument *source,double rate,std::uint64_t scope):source_(source),rate_(rate),scope_(scope){
    if(!scope || !std::isfinite(rate) || rate<8000 || rate>384000)throw std::invalid_argument("Invalid Tempo audition session");
    if(source_ && !source_->tempoPreparationCapacity())source_=nullptr;
    enabled_.store(source_!=nullptr,std::memory_order_release);
}
void TempoAuditionInput::bind(SamplerInstrument *source,std::uint64_t frame) noexcept {
    cancel(frame);source_=source && source->tempoPreparationCapacity()?source:nullptr;
    enabled_.store(source_!=nullptr,std::memory_order_release);
}
TempoAuditionInput::Rebind TempoAuditionInput::prepareRebind(SamplerInstrument &candidate,
                                                              const SamplerInstrument *outgoingWorkspaces) const noexcept {
    if(!source_ || failed() || !candidate.tempoPreparationCapacity())return Rebind::Rejected;
    if(candidate.canCarryTempoAudition(*source_,scope_))
        return candidate.inheritAuditionControls(*source_,scope_)?Rebind::CarryVoices:Rebind::Rejected;
    if(input_.held() || lateCount_ || source_->hasVoiceInScope(scope_)){
        if(!outgoingWorkspaces || !candidate.canCarryTempoAudition(*source_,scope_,outgoingWorkspaces))
            return Rebind::Rejected;
        return candidate.inheritAuditionControls(*source_,scope_)?Rebind::CarryVoices:Rebind::Rejected;
    }
    unsigned starts=0,bends=0;
    for(const auto &claim:claims_)if(claim.key.id){
        // Only a phrase already waiting for its first audible onset can
        // change preparation workers without moving an established deadline.
        if(!claim.preparing || input_.phase()!=Input::Phase::Waiting ||
           ++starts>candidate.tempoPreparationCapacity())return Rebind::Rejected;
        if(claim.pitch && (++bends>candidate.tempoAuditionPitchCapacity() ||
           !candidate.canPrepareTempoAuditionPitch(claim.key,claim.pitch->hz)))return Rebind::Rejected;
    }
    if(!candidate.inheritAuditionControls(*source_,scope_))return Rebind::Rejected;
    for(const auto &claim:claims_)if(claim.key.id &&
        (!candidate.registerTempoAuditionStart(claim.key) ||
         (claim.pitch && !candidate.requestTempoOnset(*claim.pitch))))return Rebind::Rejected;
    return Rebind::Prepared;
}
void TempoAuditionInput::commitPreparedRebind(SamplerInstrument &previous,bool carry,
                                               SamplerInstrument *outgoingWorkspaces) noexcept {
    if(carry){
        source_->carryTempoAudition(previous,scope_,outgoingWorkspaces);
        return;
    }
    // Do not cancel old preparations until the whole playback update commits.
    reboundWaiting_=input_.phase()==Input::Phase::Waiting;
    for(const auto &claim:claims_)if(claim.key.id){
        previous.cancelTempoOnset(claim.key);
        if(claim.pitch)previous.cancelTempoOnset(*claim.pitch);
        previous.forgetTempoAuditionStart(claim.key);
    }
}
TempoAuditionInput::Claim *TempoAuditionInput::find(std::uint64_t id) noexcept {
    if(!id)return nullptr;auto i=std::find_if(claims_.begin(),claims_.end(),[&](const auto &v){return v.key.id==id;});return i==claims_.end()?nullptr:&*i;
}
bool TempoAuditionInput::retainsLoopState() const noexcept {
    return source_ && (active() || std::ranges::any_of(leased_,[](bool value){return value;}) ||
        source_->hasVoiceInScope(scope_));
}
bool TempoAuditionInput::controlsReleased()const noexcept {
    return std::none_of(sustain_.begin(),sustain_.end(),[](bool v){return v;}) && std::none_of(sostenuto_.begin(),sostenuto_.end(),[](bool v){return v;});
}
void TempoAuditionInput::publish() noexcept {
    const bool lateWaiting=lateCount_ && std::any_of(claims_.begin(),claims_.end(),
        [](const auto &claim){return claim.late && claim.preparing;});
    waiting_.store(input_.phase()==Input::Phase::Waiting || lateWaiting,std::memory_order_release);
    active_.store(input_.queued() || input_.held() || lateCount_ || !controlsReleased(),std::memory_order_release);
    // Keep the last measured preparation delay visible after a short note.
    if(input_.delayFrames() || input_.phase()==Input::Phase::Idle)delay_.store(input_.delayFrames(),std::memory_order_release);
}
bool TempoAuditionInput::begin(std::uint64_t frame) noexcept {
    if(failed())return false;
    if(input_.phase()!=Input::Phase::Idle)return true;
    if(serial_==UINT64_MAX || !input_.begin({++serial_,1},{scope_,0},frame))return false;
    waitingAt_=frame;return true;
}
bool TempoAuditionInput::append(const Input::Event &event) noexcept {
    if(!begin(event.originalFrame) || !input_.append(event)){fail(event.originalFrame);return false;}
    publish();return true;
}
bool TempoAuditionInput::noteOn(std::uint64_t id,unsigned channel,double hz,double velocity,std::uint64_t frame,std::int64_t project) noexcept {
    if(!source_ || failed() || !id || find(id) || channel>15 || project<0 || !std::isfinite(hz) || !std::isfinite(velocity) || velocity<=0 || velocity>1)return false;
    if(std::ranges::count_if(claims_,[](const auto &v){return v.key.id!=0;})>=source_->tempoPreparationCapacity())return false;
    auto claim=std::ranges::find_if(claims_,[](const auto &v){return !v.key.id;});if(claim==claims_.end())return false;
    const TempoOnset key{id,scope_,project,project,0,hz,0,true};
    if(!source_->registerTempoAuditionStart(key))return false;
    Input::Event event{Input::Kind::NoteOn,frame,id,hz,velocity};event.midiChannel=channel;
    if(!append(event)){
        source_->cancelTempoOnset(key);source_->forgetTempoAuditionStart(key);
        return false;
    }
    *claim={key,frame,channel,true,false};return true;
}
bool TempoAuditionInput::noteOff(std::uint64_t id,std::uint64_t frame) noexcept {
    auto *claim=find(id);if(!claim || claim->released)return true;
    if(!append({Input::Kind::NoteOff,frame,id}))return false;claim->released=true;return true;
}
void TempoAuditionInput::requestPitch(Claim &claim,double hz,std::uint64_t frame) noexcept{
    if(claim.released || claim.firstPitchSeen || frame<claim.frame ||
       !source_->canPrepareTempoAuditionPitch(claim.key,hz))return;
    claim.firstPitchSeen=true;
    // An already sounding note still has the phrase's existing input delay.
    // Reuse that lead without changing when this event becomes audible.
    if(!claim.preparing && (input_.phase()!=Input::Phase::Playing ||
                            frame+input_.delayFrames()<=clock_))return;
    const auto age=frame-claim.frame;
    const auto slots=source_->tempoAuditionPitchCapacity();
    if(!slots || age>std::uint64_t(INT64_MAX-claim.key.at) ||
       std::count_if(claims_.begin(),claims_.end(),[](const auto &voice){return voice.pitch.has_value();})>=slots)return;
    auto key=claim.key;
    key.at+=std::int64_t(age);
    key.hz=hz;key.pitchTransition=true;
    if(source_->requestTempoOnset(key))claim.pitch=key;
}
void TempoAuditionInput::releaseClaim(Claim &claim) noexcept{
    if(claim.preparing)source_->cancelTempoOnset(claim.key);
    if(claim.pitch)source_->cancelTempoOnset(*claim.pitch);
    source_->forgetTempoAuditionStart(claim.key);
    clearLate(claim);
    claim={};
}
bool TempoAuditionInput::expression(std::uint64_t id,unsigned kind,double value,std::uint64_t frame) noexcept {
    auto *claim=find(id);
    if(!claim || claim->suppressed)return true;
    const auto type=kind==3?Input::Kind::Pitch:kind==1?Input::Kind::Pressure:Input::Kind::Brightness;
    if(kind<1 || kind>3)return false;
    Input::Event event{type,frame,id};if(kind==3)event.hz=value;else event.value=value;
    if(!append(event))return false;
    if(kind==3)requestPitch(*claim,value,frame);
    return true;
}
bool TempoAuditionInput::controller(unsigned channel,unsigned cc,unsigned value,std::uint64_t frame) noexcept {
    if(!source_ || channel>15 || cc>127 || value>127 || !source_->supportsMidiController(cc))return false;
    Input::Event event{Input::Kind::Controller,frame,0,0,0,cc,value};event.midiChannel=channel;return append(event);
}
bool TempoAuditionInput::deliver(const Input::Event &event,Claim *claim) noexcept {
    switch(event.kind){
    case Input::Kind::NoteOn:
        if(!claim || !source_->noteOnPreparedTempo(claim->key,event.value,{scope_,claim->channel}))return false;
        claim->preparing=false;leased_[claim->channel]=true;return true;
    case Input::Kind::NoteOff:
        if(claim)releaseClaim(*claim);
        source_->noteOff(event.id);
        return true;
    case Input::Kind::Pitch:
        if(claim && claim->pitch && claim->pitch->hz==event.hz &&
           event.originalFrame-claim->frame==std::uint64_t(claim->pitch->at-claim->key.at)){
            const auto key=*claim->pitch;
            claim->pitch.reset();
            if(source_->adoptPreparedTempoPitch(key))return true;
            source_->cancelTempoOnset(key);
        }
        source_->setPitch(event.id,event.hz);
        return true;
    case Input::Kind::Pressure:return source_->setPressure(event.id,event.value);
    case Input::Kind::Brightness:return source_->setBrightness(event.id,event.value);
    case Input::Kind::Controller:
        if(!source_->controlChange({scope_,event.midiChannel},event.controller,event.midiValue))return false;
        leased_[event.midiChannel]=true;
        if(event.controller==64)sustain_[event.midiChannel]=event.midiValue>=64;
        if(event.controller==66)sostenuto_[event.midiChannel]=event.midiValue>=64;
        if(event.controller==121)sustain_[event.midiChannel]=sostenuto_[event.midiChannel]=false;
        return true;
    default:return false;
    }
}
TempoAuditionInput::LateEvent TempoAuditionInput::popLateEvent(Claim &claim) noexcept {
    const auto index=claim.first;
    const auto entry=lateEvents_[index];
    claim.first=entry.next;
    if(!claim.first)claim.last=0;
    lateEvents_[index].next=freeLateSlot_;
    freeLateSlot_=index;
    return entry;
}
void TempoAuditionInput::clearLate(Claim &claim) noexcept {
    if(!claim.late)return;
    while(claim.first)popLateEvent(claim);
    claim.late=false;
    --lateCount_;
}
void TempoAuditionInput::rejectLate(Claim &claim) noexcept {
    ++rejected_;
    if(claim.preparing)source_->cancelTempoOnset(claim.key);
    else source_->noteOff(claim.key.id);
    claim.preparing=false;
    if(claim.pitch){
        source_->cancelTempoOnset(*claim.pitch);
        claim.pitch.reset();
    }
    source_->forgetTempoAuditionStart(claim.key);
    clearLate(claim);
    // The shared queue still owns the key until its original Note Off.
    // Keep its claim until then so the queue can release that ownership.
    if(claim.offDispatched)claim={};
    else claim.suppressed=true;
}
std::uint64_t TempoAuditionInput::lateDeadline(const Claim &claim) const noexcept {
    // Allow one short opportunity for a busy preparation worker to catch up.
    const auto frames=std::uint64_t(rate_/50);
    return claim.lateDue+std::min(frames,UINT64_MAX-claim.lateDue);
}
bool TempoAuditionInput::dispatch(const Input::Event &event,std::uint64_t due) noexcept {
    auto *claim=event.id?find(event.id):nullptr;
    if(!claim || (!claim->late && !claim->suppressed))return deliver(event,claim);
    if(claim->suppressed){
        if(event.kind==Input::Kind::NoteOff)releaseClaim(*claim);
        return true;
    }
    if(event.kind==Input::Kind::NoteOn){
        claim->lateDue=due;
        claim->velocity=event.value;
        return true;
    }
    if(event.kind==Input::Kind::NoteOff)claim->offDispatched=true;
    unsigned slot=freeLateSlot_;
    if(slot)freeLateSlot_=lateEvents_[slot].next;
    else if(nextLateSlot_<lateEvents_.size())slot=nextLateSlot_++;
    if(!slot){rejectLate(*claim);return true;}
    lateEvents_[slot]={event.originalFrame,due,event.kind==Input::Kind::Pitch?event.hz:event.value,0,event.kind};
    if(claim->last)lateEvents_[claim->last].next=slot;
    else claim->first=slot;
    claim->last=slot;
    return true;
}
bool TempoAuditionInput::processLate(std::uint64_t frame) noexcept {
    if(!lateCount_)return true;
    for(auto &claim:claims_)if(claim.late){
        if(claim.preparing){
            const auto deadline=lateDeadline(claim);
            if(frame>deadline || source_->tryRequestTempoOnset(claim.key)==TempoOnsetRequest::Unavailable){
                rejectLate(claim);
                continue;
            }
            if(!source_->readyTempoOnset(claim.key)){
                if(frame==deadline)rejectLate(claim);
                continue;
            }
            if(!source_->noteOnPreparedTempo(claim.key,claim.velocity,{scope_,claim.channel})){
                rejectLate(claim);
                continue;
            }
            claim.lateStart=frame;
            claim.preparing=false;
            leased_[claim.channel]=true;
        }
        const auto elapsed=frame-claim.lateStart;
        while(claim.first && lateEvents_[claim.first].due-claim.lateDue<=elapsed){
            const auto entry=popLateEvent(claim);
            const Input::Event event{entry.kind,entry.originalFrame,claim.key.id,
                entry.kind==Input::Kind::Pitch?entry.value:0,entry.value};
            if(!deliver(event,&claim))return false;
        }
    }
    return true;
}
std::optional<std::uint64_t> TempoAuditionInput::nextFrame() const noexcept {
    auto next=input_.nextFrame();
    if(lateCount_)for(const auto &claim:claims_)if(claim.late){
        auto due=lateDeadline(claim);
        if(!claim.preparing){
            if(!claim.first)continue;
            const auto offset=lateEvents_[claim.first].due-claim.lateDue;
            due=claim.lateStart+std::min(offset,UINT64_MAX-claim.lateStart);
        }
        if(!next || due<*next)next=due;
    }
    return next;
}
void TempoAuditionInput::cancel(std::uint64_t frame) noexcept {
    frame=std::max(frame,clock_);
    for(auto &claim:claims_)if(claim.key.id){
        // The shared queue may already have delivered a release into the
        // private list, while the delayed voice is still sounding.
        if(claim.late && !claim.preparing && claim.offDispatched)source_->noteOff(claim.key.id);
        releaseClaim(claim);
    }
    input_.cancel(input_.ticket());
    for(unsigned c=0;c<16;++c)if(leased_[c]){
        if(sustain_[c])source_->controlChange({scope_,c},64,0);
        if(sostenuto_[c])source_->controlChange({scope_,c},66,0);
    }
    input_.releaseStarted(frame,[&](const auto &e,std::uint64_t)noexcept{source_->noteOff(e.id);return true;});
    for(unsigned c=0;c<16;++c)if(leased_[c])source_->endMidiControls({scope_,c});
    input_.discard();clock_=0;claims_={};sustain_={};sostenuto_={};leased_={};failed_.store(false,std::memory_order_release);publish();
    nextLateSlot_=1;freeLateSlot_=0;reboundWaiting_=false;
}
void TempoAuditionInput::fail(std::uint64_t frame) noexcept {cancel(frame);failed_.store(true,std::memory_order_release);}
void TempoAuditionInput::process(std::uint64_t frame) noexcept {
    if(!source_ || failed())return;
    if(frame<clock_){fail(clock_);return;}clock_=frame;
    if(input_.phase()==Input::Phase::Waiting){
        if(frame<waitingAt_ || frame-waitingAt_>std::uint64_t(rate_*5)){fail(frame);return;}
        bool ready=true;
        for(const auto &claim:claims_)if(claim.key.id && claim.preparing){
            if(!source_->requestTempoOnset(claim.key)){fail(frame);return;}
            ready=source_->readyTempoOnset(claim.key) && ready;
            if(reboundWaiting_ && claim.pitch){
                if(!source_->requestTempoOnset(*claim.pitch)){fail(frame);return;}
                ready=source_->readyTempoOnset(*claim.pitch) && ready;
            }
        }
        if(!ready){publish();delay_.store(input_.delayFrames()+frame-waitingAt_,std::memory_order_release);return;}
        if(!input_.ready(input_.ticket(),frame)){fail(frame);return;}
        reboundWaiting_=false;
    }
    for(unsigned n=0;n<Input::capacity && input_.phase()==Input::Phase::Playing;++n){
        const auto at=input_.nextFrame();if(!at || *at>frame)break;
        const auto *event=input_.front();auto *claim=event?find(event->id):nullptr;
        if(event && event->kind==Input::Kind::NoteOn && claim && !source_->readyTempoOnset(claim->key)){
            // A pedal pressed before the first key has no sounding voice to
            // protect. Once it holds a released voice, keep that performance's
            // existing delay and do not move its pending pedal release.
            const bool canWait=controlsReleased() || !source_->hasPedalHeldVoice(scope_);
            if(!lateCount_ && input_.waitForPreparation(input_.ticket(),frame,canWait)){
                waitingAt_=frame;publish();return;
            }
            // Keep existing voices, channel controls and releases on their
            // original clock. Only this note can acquire additional delay.
            claim->late=true;
            ++lateCount_;
        }
        input_.dispatchDue(frame,[&](const auto &e,std::uint64_t at)noexcept{return dispatch(e,at);},1);
        if(input_.phase()==Input::Phase::Failed){fail(frame);return;}
    }
    if(!processLate(frame)){fail(frame);return;}
    if(input_.phase()==Input::Phase::Playing && !input_.queued() && !input_.held() && !lateCount_ && controlsReleased())input_.catchUp(input_.ticket(),frame,true);
    publish();
}
}
