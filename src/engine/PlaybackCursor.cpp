// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/Sf2PreparedRestore.h"
#include "instruments/sf2/Sf2Instrument.h"
#include <algorithm>
namespace cw {
PlaybackAutomationClock::Position PlaybackAutomationClock::locate(const Segment &segment,std::uint64_t elapsed) noexcept {
    const auto first=segment.firstFrame,loopStart=segment.loopStart,loopEnd=segment.loopEnd;
    if(loopEnd<=loopStart || first>=loopEnd)return {first+elapsed,UINT64_MAX,segment.quantumFloor};
    const auto toWrap=loopEnd-first;
    if(elapsed<toWrap)return {first+elapsed,toWrap-elapsed,segment.quantumFloor};
    const auto within=(elapsed-toWrap)%(loopEnd-loopStart);
    return {loopStart+within,loopEnd-loopStart-within,loopStart};
}
std::uint64_t PlaybackAutomationClock::observe(std::uint64_t rendered,std::uint64_t frame,
    std::uint64_t loopStart,std::uint64_t loopEnd) noexcept {
    Segment next{rendered,frame,loopStart,loopEnd};
    if(count_){
        auto &last=history_[(first_+count_-1)%capacity];
        const auto current=locate(last,rendered-last.renderStart);
        // A continuous loop toggle neither starts a quantum nor cancels the
        // one begun at the last wrap. A jump to a new loop start does.
        if(current.frame==frame){
            if(last.loopStart==loopStart && last.loopEnd==loopEnd)return current.quantumFloor;
            next.quantumFloor=current.quantumFloor;
        }else if(frame==loopStart)next.quantumFloor=loopStart;
        if(last.renderStart==rendered){last=next;return next.quantumFloor;}
    }
    if(count_==capacity){first_=(first_+1)%capacity;--count_;}
    history_[(first_+count_)%capacity]=next;
    ++count_;
    return next.quantumFloor;
}
PlaybackAutomationClock::Position PlaybackAutomationClock::delayed(std::uint64_t rendered,std::uint64_t delay) const noexcept {
    if(!count_)return {};
    const auto &first=history_[first_];
    if(rendered<delay || rendered-delay<first.renderStart){
        const auto before=rendered<delay?delay-rendered+first.renderStart:first.renderStart-(rendered-delay);
        return {first.firstFrame>=before?first.firstFrame-before:0,before,0};
    }
    const auto when=rendered-delay;
    const auto get=[&](std::size_t i)->const Segment &{return history_[(first_+i)%capacity];};
    std::size_t low=0,high=count_;
    while(high-low>1){
        const auto middle=low+(high-low)/2;
        if(get(middle).renderStart<=when)low=middle;else high=middle;
    }
    auto position=locate(get(low),when-get(low).renderStart);
    if(high<count_)position.untilDiscontinuity=std::min(position.untilDiscontinuity,get(high).renderStart-when);
    return position;
}
void Sf2LoopDirectEdits::retainState(){
    std::span controlEdits(controls.entries.data(),controls.count);
    std::span tailEdits(tails.entries.data(),tails.count);
    std::size_t bytes=0;
    for(const auto &edit:controlEdits)bytes+=edit.state.size();
    for(const auto &edit:tailEdits)bytes+=edit.state.size();
    state_.reserve(bytes);
    const auto retain=[&](auto &edits){
        for(auto &edit:edits)if(!edit.state.empty()){
            const auto offset=state_.size();
            state_.insert(state_.end(),edit.state.begin(),edit.state.end());
            edit.state={state_.data()+offset,edit.state.size()};
        }
    };
    retain(controlEdits);
    retain(tailEdits);
}
const PlaybackCompileContext::Sf2LoopPlan *PlaybackCompileContext::retiredSf2Plan(std::uint64_t revision) const noexcept {
    if(revision)for(const auto &saved:retiredSf2LoopPlans)
        if(saved.revision==revision)return &saved;
    return nullptr;
}
std::shared_ptr<const RenderPlan> PlaybackCompileContext::retiredSf2LoopPlan(std::uint64_t iteration,
    std::shared_ptr<const std::vector<Channel>> *sources) const noexcept {
    const auto completed=renderCursor?renderCursor->completedSf2Loop(generation,iteration):std::nullopt;
    if(completed)if(const auto *saved=retiredSf2Plan(completed->planRevision)){
        if(sources)*sources=saved->sources;
        return saved->plan;
    }
    return {};
}
void PlaybackCursorMailbox::publishCompletedSf2Loop(const Sf2LoopHistory &history,std::uint64_t end) noexcept {
    const auto &start=history.opening;
    auto &slot=completed_[nextCompleted_++%completed_.size()];
    slot.sequence.fetch_add(1);
    slot.generation.store(start.generation);
    slot.revision.store(start.planRevision);
    slot.iteration.store(start.transportIteration);
    slot.first.store(start.frame);
    slot.last.store(end);
    slot.mask.store(start.noteReplayMask);
    slot.count.store(history.count);
    for(std::size_t index=0;index<history.count;++index){
        slot.changes[index].frame.store(history.changes[index].frame);
        slot.changes[index].revision.store(history.changes[index].revision);
        const auto pack=[](const Sf2LoopHistory::EventCut &cut){
            return std::uint64_t(cut.notes)|(std::uint64_t(cut.midi)<<32);
        };
        slot.changes[index].outgoing.store(pack(history.changes[index].outgoing));
        slot.changes[index].incoming.store(pack(history.changes[index].incoming));
        slot.changes[index].donorConsumesBoundary.store(history.changes[index].donorConsumesBoundary);
    }
    for(std::size_t word=0;word<slot.cache.size();++word){
        std::uint64_t packed=0;
        for(unsigned i=0;i<8;++i)packed|=std::uint64_t(start.cachedFrames[word*8+i])<<(i*8);
        slot.cache[word].store(packed);
    }
    slot.sequence.fetch_add(1);
}
void PlaybackCursorMailbox::publishSf2Tails(std::size_t channel,std::uint64_t generation,
    std::uint64_t iteration,const Sf2Tail *tails,std::size_t count) noexcept {
    auto &slot=tails_[channel];
    slot.sequence.fetch_add(1);
    slot.generation.store(generation);
    slot.iteration.store(iteration);
    slot.count.store(count);
    for(std::size_t i=0;i<count;++i){
        slot.voices[i].id.store(tails[i].id);
        slot.voices[i].instance.store(tails[i].instance);
        slot.voices[i].scope.store(tails[i].scope);
        slot.voices[i].iteration.store(tails[i].iteration);
    }
    slot.sequence.fetch_add(1);
}
std::vector<PlaybackCursorMailbox::Sf2Tail> PlaybackCursorMailbox::sf2Tails(
    std::size_t channel,std::uint64_t generation,std::uint64_t iteration) const {
    if(channel>=tails_.size())return {};
    const auto &slot=tails_[channel];
    for(unsigned attempt=0;attempt<2;++attempt){
        const auto sequence=slot.sequence.load();
        if(!sequence || (sequence&1))continue;
        if(slot.generation.load()!=generation || slot.iteration.load()!=iteration)return {};
        const auto count=slot.count.load();
        std::vector<Sf2Tail> result;
        result.reserve(count);
        for(std::size_t i=0;i<count;++i){
            const auto &voice=slot.voices[i];
            result.push_back({voice.id.load(),voice.instance.load(),voice.scope.load(),voice.iteration.load()});
        }
        if(slot.sequence.load()==sequence)return result;
    }
    return {};
}
void PlaybackCursorMailbox::clearCompletedSf2Loops() noexcept {
    for(auto &slot:completed_){
        slot.sequence.fetch_add(1);
        slot.revision.store(0);
        slot.sequence.fetch_add(1);
    }
    nextCompleted_=0;
    for(std::size_t channel=0;channel<tails_.size();++channel)publishSf2Tails(channel,0,0,nullptr,0);
}
std::optional<Sf2LoopHistory> PlaybackCursorMailbox::completedSf2History(std::uint64_t generation,std::uint64_t iteration) const noexcept {
    for(const auto &slot:completed_){
        const auto sequence=slot.sequence.load();
        if(!sequence || (sequence&1))continue;
        const auto revision=slot.revision.load();
        if(!revision || slot.generation.load()!=generation || slot.iteration.load()!=iteration)continue;
        Sf2LoopHistory history;
        auto &start=history.opening;
        start.generation=generation;
        start.planRevision=revision;
        start.transportIteration=iteration;
        start.frame=start.loopStart=start.replayFrame=slot.first.load();
        start.loopEnd=slot.last.load();
        start.loop=true;
        start.replayOrigin=Sf2ReplayOrigin::Loop;
        start.noteReplayMask=std::uint32_t(slot.mask.load());
        history.count=slot.count.load();
        const auto unpack=[](std::uint64_t cut){
            return Sf2LoopHistory::EventCut{std::uint32_t(cut),std::uint32_t(cut>>32)};
        };
        for(std::size_t index=0;index<history.count;++index)
            history.changes[index]={slot.changes[index].frame.load(),slot.changes[index].revision.load(),
                unpack(slot.changes[index].outgoing.load()),unpack(slot.changes[index].incoming.load()),
                slot.changes[index].donorConsumesBoundary.load()};
        for(std::size_t word=0;word<slot.cache.size();++word){
            const auto packed=slot.cache[word].load();
            for(unsigned i=0;i<8;++i){
                const auto channel=word*8+i;
                start.cachedFrames[channel]=std::uint8_t(packed>>(i*8));
            }
        }
        if(slot.sequence.load()==sequence)return history;
    }
    return {};
}
std::optional<PlaybackCursorSnapshot> PlaybackCursorMailbox::completedSf2Loop(
    std::uint64_t generation,std::uint64_t iteration) const noexcept {
    const auto history=completedSf2History(generation,iteration);
    if(history && !history->count)return history->opening;
    return {};
}
void AudioEngine::publishSf2TailSnapshot(std::size_t channel,Sf2Instrument &sf2,std::uint64_t generation) noexcept {
    std::array<PlaybackCursorMailbox::Sf2Tail,128> tails;
    const auto voices=sf2.playbackVoices(*playbackVoiceScratch_);
    std::size_t count=0;
    for(std::size_t index=0;index<std::min(voices,playbackVoiceScratch_->size());++index){
        const auto &voice=(*playbackVoiceScratch_)[index];
        if(voice.releasing && voice.playback.iteration<loopOffset_)
            tails[count++]={voice.id,voice.instance,voice.playback.scope,voice.playback.iteration};
    }
    renderCursor_->publishSf2Tails(channel,generation,loopOffset_,tails.data(),count);
}
void AudioEngine::recordSf2LoopOpening() noexcept {
    PlaybackCursorSnapshot start;
    start.epoch=renderEpoch_;
    start.generation=playbackGeneration_.load(std::memory_order_relaxed);
    start.planRevision=playbackPlanRevision_;
    start.transportIteration=loopOffset_;
    start.frame=position_;
    for(std::size_t channel=0;channel<std::min(instruments_.size(),start.cachedFrames.size());++channel){
        if(!(sf2NoteReplayMask_&(std::uint32_t(1)<<channel)))continue;
        auto *sf2=static_cast<Sf2Instrument *>(audioInstruments_[channel]);
        if(const auto cache=sf2->cachedNativeFrames()){
            start.cachedFrames[channel]=std::uint8_t(*cache);
            start.noteReplayMask|=std::uint32_t(1)<<channel;
        }
        publishSf2TailSnapshot(channel,*sf2,start.generation);
    }
    sf2RecordingLoopStart_=Sf2LoopHistory{start};
}
bool AudioEngine::recordSf2LoopPlanChange(PlanUpdate &update,std::optional<PlanCursors> next) noexcept {
    if(!sf2RecordingLoopStart_)return false;
    auto &history=*sf2RecordingLoopStart_;
    auto &start=history.opening;
    if(start.transportIteration!=loopOffset_)return false; // Adoption at a loop seam.
    if(!next || position_>=plan_.loopEnd ||
       start.epoch!=renderEpoch_ || position_<start.frame || update.plan.loopStart!=plan_.loopStart ||
       update.plan.loopEnd!=plan_.loopEnd || history.count==history.changes.size()){
        sf2RecordingLoopStart_.reset();
        return false;
    }
    // Source swaps can outlive this plan boundary. Direct edits and timed
    // imports from a reproducible score can be applied at the captured frame.
    start.noteReplayMask&=sf2NoteReplayMask_&~(update.sourceMask|update.sf2LoopPitchOverflow);
    const auto restored=update.sf2Restore?update.sf2Restore->mask():0;
    const auto boundary=[&](const auto &events,std::size_t cursor)->std::optional<std::uint32_t>{
        const auto first=std::lower_bound(events.begin(),events.end(),position_,
            [](const auto &event,auto frame){return event.frame<frame;});
        const auto last=std::upper_bound(first,events.end(),position_,
            [](auto frame,const auto &event){return frame<event.frame;});
        const auto begin=std::size_t(first-events.begin()),end=std::size_t(last-events.begin());
        if(cursor<begin || cursor>end || cursor-begin>=Sf2LoopHistory::EventCut::all)return {};
        if(cursor==begin)return 0;
        return cursor==end?Sf2LoopHistory::EventCut::all:std::uint32_t(cursor-begin);
    };
    const auto oldNotes=boundary(plan_.events,event_),oldMidi=boundary(plan_.midiEvents,midiEvent_);
    const auto newNotes=boundary(update.plan.events,next->note),newMidi=boundary(update.plan.midiEvents,next->midi);
    if(!oldNotes || !oldMidi || !newNotes || !newMidi){
        sf2RecordingLoopStart_.reset();
        return false;
    }
    if(update.midiControlMask || update.hasMidiGateEdits || restored)
        for(std::size_t channel=0;channel<instruments_.size();++channel){
            const auto bit=std::uint32_t(1)<<channel;
            if(!(start.noteReplayMask&bit))continue;
            const auto slice=[&](const auto &edits,const auto &offsets,bool applies){
                return std::span(*edits).subspan(applies?offsets[channel]:0,
                    applies?offsets[channel+1]-offsets[channel]:0);
            };
            const bool hasControls=(update.midiControlMask&bit)!=0;
            const auto controls=slice(midiControlEdits_,midiControlEditOffsets_,hasControls);
            const auto voices=slice(midiVoiceEdits_,midiVoiceEditOffsets_,update.hasMidiGateEdits);
            const auto tails=slice(playbackTailEdits_,playbackTailOffsets_,hasControls);
            const bool timed=(restored&bit)!=0;
            if(controls.empty() && voices.empty() && tails.empty() && !timed)continue;
            auto *recorded=update.sf2LoopDirectEdits.get();
            if(!recorded || !recorded->controls.fits(controls.size()) || !recorded->voices.fits(voices.size()) ||
               !recorded->tails.fits(tails.size()) ||
               (timed && !update.sf2Restore->captureLoopAdoption(channel,start,*recorded))){
                start.noteReplayMask&=~bit;
                continue;
            }
            recorded->controls.append(channel,controls);
            recorded->voices.append(channel,voices);
            recorded->tails.append(channel,tails);
        }
    if(!start.noteReplayMask){
        sf2RecordingLoopStart_.reset();
        return false;
    }
    history.changes[history.count++]={position_,playbackPlanRevision_+1,
        {*oldNotes,*oldMidi},{*newNotes,*newMidi},cursorConsumed()};
    start.epoch=renderEpoch_+1;
    return true;
}
void AudioEngine::recordSf2LoopCompletion() noexcept {
    if(!sf2RecordingLoopStart_)return;
    auto history=*sf2RecordingLoopStart_;
    sf2RecordingLoopStart_.reset();
    auto &start=history.opening;
    const auto revision=history.count?history.changes[history.count-1].revision:start.planRevision;
    start.noteReplayMask&=sf2NoteReplayMask_;
    if(start.epoch!=renderEpoch_ || revision!=playbackPlanRevision_ ||
       start.transportIteration!=loopOffset_ || start.frame!=plan_.loopStart ||
       position_!=plan_.loopEnd || !start.noteReplayMask || sourceProcessingError_.load(std::memory_order_acquire))
        return;
    renderCursor_->publishCompletedSf2Loop(history,position_);
    activePlanHasCompletedSf2Loop_=true;
}
void AudioEngine::publishRenderCursor(std::uint32_t frames,bool running) noexcept {
    cursorRunning_=running;PlaybackCursorSnapshot snapshot;
    if(instruments_.empty())snapshot.mode=PlaybackCursorMode::Unprepared;
    else if(!running)snapshot.mode=PlaybackCursorMode::Stopped;
    else if(postroll_)snapshot.mode=PlaybackCursorMode::Postroll;
    else if(countIn_.remaining())snapshot.mode=PlaybackCursorMode::CountIn;
    else if(auditionOnly_.load(std::memory_order_relaxed))snapshot.mode=PlaybackCursorMode::Audition;
    else if(inputOnly_.load(std::memory_order_relaxed))snapshot.mode=PlaybackCursorMode::InputOnly;
    else if(sourceTransition_)snapshot.mode=PlaybackCursorMode::SourceTransition;
    else if(finished_.load(std::memory_order_relaxed))snapshot.mode=PlaybackCursorMode::Finished;
    else snapshot.mode=PlaybackCursorMode::Playing;
    if(snapshot.mode!=lastCursorMode_){++renderEpoch_;lastCursorMode_=snapshot.mode;}
    snapshot.epoch=renderEpoch_;snapshot.generation=playbackGeneration_.load(std::memory_order_relaxed);
    snapshot.planRevision=playbackPlanRevision_;
    snapshot.frame=position_;snapshot.transportIteration=loopOffset_;snapshot.sampleRate=sampleRate_;
    if(snapshot.mode==PlaybackCursorMode::Audition || snapshot.mode==PlaybackCursorMode::InputOnly)historyReplayMask_=sf2NoteReplayMask_=0;
    snapshot.replayFrame=sf2ReplayFrame_;snapshot.replayMask=historyReplayMask_;snapshot.noteReplayMask=sf2NoteReplayMask_;snapshot.replayOrigin=sf2ReplayOrigin_;
    snapshot.callbackFrames=frames;snapshot.channels=std::uint8_t(std::min<std::size_t>(32,instruments_.size()));
    snapshot.loop=loopEnabled();snapshot.loopStart=plan_.loopStart;snapshot.loopEnd=plan_.loopEnd;
    snapshot.consumed=!(snapshot.loop && snapshot.loopEnd>snapshot.loopStart && position_>=snapshot.loopEnd) &&
        event_==std::upper_bound(plan_.events.begin(),plan_.events.end(),position_,[](auto at,const auto &e){return at<e.frame;})-plan_.events.begin() &&
        midiEvent_==std::upper_bound(plan_.midiEvents.begin(),plan_.midiEvents.end(),position_,[](auto at,const auto &e){return at<e.frame;})-plan_.midiEvents.begin();
    snapshot.accepting=snapshot.mode==PlaybackCursorMode::Playing && !planUpdateBusy_.load(std::memory_order_acquire) &&
        !planRejected_.load(std::memory_order_acquire) && !sourceProcessingError_.load(std::memory_order_acquire);
    // A stop acknowledgement can overlap GUI reclamation of old owners. Do
    // not inspect owning elements or DSP while stopped/rebuilding/destructing.
    // Those snapshots are ineligible and retain unavailable cache sentinels.
    if(running)for(std::size_t i=0;i<snapshot.channels;++i){
        auto *source=audioInstruments_[i];
        if(auto *sf2=dynamic_cast<Sf2Instrument *>(source))if(const auto cached=sf2->cachedNativeFrames())snapshot.cachedFrames[i]=std::uint8_t(*cached);
    }
    renderCursor_->publish(snapshot);
}
}
