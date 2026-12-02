// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2HistoryReplay.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/SamplerTempoPreparation.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/BuiltinFactory.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace cw {
BuiltinHistoryReplay::BuiltinHistoryReplay(const RenderPlan &input,std::size_t channel,std::unique_ptr<IInstrument> source,double rate,const PlaybackCancellation &cancel,Sf2ReplayMode mode,std::uint64_t iteration):rate_(rate),iteration_(iteration),engineTimeline_(mode==Sf2ReplayMode::EngineTimeline){
    cancel.check();
    const auto *sf2=dynamic_cast<const Sf2Instrument *>(source.get());
    if(!source || !std::isfinite(rate) || rate<=0 || channel>=input.channels.size() || source->logicalVoices()!=0 ||
       (sf2 && (sf2->sampleRate()!=rate || sf2->nativeVoices()!=0)) ||
       (!sf2 && (!engineTimeline_ || !dynamic_cast<SamplerInstrument *>(source.get()))))
        throw std::invalid_argument("Invalid instrument for history replay");
    plan_.channels.push_back(input.channels[channel]);
    const auto *sampler=dynamic_cast<const SamplerInstrument *>(source.get());
    if(source->usesStreaming() || (sampler && sampler->tempoPreparationCapacity())){
        plan_.loopStart=input.loopStart;
        plan_.loopEnd=input.loopEnd;
        for(const auto &event:input.loopHeld)if(event.channel==channel){
            cancel.check();plan_.loopHeld.push_back(event);
        }
    }
    for(const auto &e:input.events)if(e.channel==channel){
        cancel.check();auto event=e;event.channel=0;
        if(!engineTimeline_ && e.on && !e.pitch && !e.expression){const auto h=e.historyAt(e.frame,rate);if(h.seconds!=0 || h.frequencySeconds!=0 || h.sampleOffsetSeconds!=0)throw std::runtime_error("SF2 replay needs original pre-trim note history");}
        plan_.events.push_back(event);
    }
    std::vector<std::size_t> mapping(input.midiInitial.size(),SIZE_MAX);
    for(std::size_t i=0;i<input.midiInitial.size();++i)if(input.midiInitial[i].channel==channel){cancel.check();mapping[i]=plan_.midiInitial.size();auto initial=input.midiInitial[i];initial.channel=0;initial.state.clear();plan_.midiInitial.push_back(std::move(initial));}
    for(const auto &e:input.midiEvents)if(e.channel==channel){cancel.check();auto event=e;event.channel=0;
        if(e.kind==1){if(e.value>=mapping.size() || mapping[e.value]==SIZE_MAX)throw std::runtime_error("SF2 replay initial context missing");event.value=unsigned(mapping[e.value]);}
        plan_.midiEvents.push_back(event);
    }
    auto ordered=[](const auto &events){return std::is_sorted(events.begin(),events.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});};
    if(!ordered(plan_.events) || !ordered(plan_.midiEvents))throw std::invalid_argument("SF2 replay events are not ordered");
    sources_.push_back(std::move(source));prepareMidiPlayback(plan_,sources_);cancel.check();
}
Sf2HistoryReplay::Sf2HistoryReplay(const RenderPlan &input,std::size_t channel,std::unique_ptr<Sf2Instrument> source,double rate,const PlaybackCancellation &cancel,Sf2ReplayMode mode,std::uint64_t iteration)
    :BuiltinHistoryReplay(input,channel,std::move(source),rate,cancel,mode,iteration){}
Sf2HistoryReplay::Sf2HistoryReplay(const Sf2ClipHistory &history,std::size_t channel,std::unique_ptr<Sf2Instrument> source,double rate,const PlaybackCancellation &cancel):Sf2HistoryReplay(history.plan,channel,std::move(source),rate,cancel){
    if(plan_.events.size()!=history.plan.events.size() || plan_.midiEvents.size()!=history.plan.midiEvents.size() || plan_.midiInitial.size()!=history.plan.midiInitial.size())throw std::invalid_argument("SF2 Clip boundary requires one source");
    boundaryOrder_=history.boundaryOrder;const auto cut=history.toReplay(history.audibleStart);
    std::vector<bool> notes(plan_.events.size()),controls(plan_.midiEvents.size());
    if(!std::is_sorted(boundaryOrder_.begin(),boundaryOrder_.end(),sf2HistoryActionBefore))throw std::invalid_argument("SF2 Clip boundary is not ordered");
    for(const auto &action:boundaryOrder_){cancel.check();if(!std::isfinite(action.beat) || action.frame>cut)throw std::invalid_argument("Invalid SF2 Clip boundary clock");
        if(action.midi){if(action.index>=controls.size() || controls[action.index])throw std::invalid_argument("Invalid SF2 Clip control reference");const auto &e=plan_.midiEvents[action.index];if(e.frame!=action.frame || action.rank!=(e.kind==2?0u:e.kind==1?1u:2u))throw std::invalid_argument("Stale SF2 Clip control order");controls[action.index]=true;}
        else {if(action.index>=notes.size() || notes[action.index])throw std::invalid_argument("Invalid SF2 Clip note reference");const auto &e=plan_.events[action.index];if(e.frame!=action.frame || action.rank!=(e.expression?6u:e.pitch?5u:e.on?4u:3u))throw std::invalid_argument("Stale SF2 Clip note order");notes[action.index]=true;}
    }
    for(std::size_t i=0;i<notes.size();++i)if(notes[i]!=(plan_.events[i].frame<=cut))throw std::invalid_argument("Incomplete SF2 Clip note boundary");
    for(std::size_t i=0;i<controls.size();++i)if(controls[i]!=(plan_.midiEvents[i].frame<=cut))throw std::invalid_argument("Incomplete SF2 Clip control boundary");
}
void BuiltinHistoryReplay::dispatchNote(const PlaybackEvent &e){
    auto &source=receiver();
    if(e.expression)dispatchExpression(source,e);
    else if(e.pitch)source.setPitch(e.id,e.hz);
    else if(!e.on)source.noteOff(e.id);
    else if(restorePlaybackNote(source,e,e.frame,rate_,iteration_) && (e.midiReleased || e.midiSostenuto) && !source.restoreMidiNoteState(e.id,e.midiReleased,e.midiSostenuto))throw std::runtime_error("SF2 replay gate restore failed");
}
void BuiltinHistoryReplay::dispatchBoundary(const PlaybackCancellation &cancel){
    auto &source=receiver();
    while(boundary_<boundaryOrder_.size() && boundaryOrder_[boundary_].frame<=position_){
        const auto frame=boundaryOrder_[boundary_].frame;
        do{cancel.check();const auto &action=boundaryOrder_[boundary_++];
            if(action.midi){if(!dispatchMidiPlayback(source,plan_,plan_.midiEvents[action.index]))throw std::runtime_error("SF2 replay ordered controller failed");}
            else dispatchNote(plan_.events[action.index]);
        }while(boundary_<boundaryOrder_.size() && boundaryOrder_[boundary_].frame==frame);
        while(note_<plan_.events.size() && plan_.events[note_].frame<=frame)++note_;
        while(midi_<plan_.midiEvents.size() && plan_.midiEvents[midi_].frame<=frame)++midi_;
    }
    // Same ordering as AudioEngine: controller messages, then the existing
    // sorted note/expression order. Equal-frame authored expression wins resets.
    while(midi_<plan_.midiEvents.size() && plan_.midiEvents[midi_].frame<=position_)if(!dispatchMidiPlayback(source,plan_,plan_.midiEvents[midi_++]))throw std::runtime_error("SF2 replay controller failed");
    while(note_<plan_.events.size() && plan_.events[note_].frame<=position_){cancel.check();dispatchNote(plan_.events[note_++]);}
}
bool BuiltinHistoryReplay::dispatchRecordedPrefix(Sf2LoopHistory::EventCut count,const PlaybackCancellation &cancel){
    for(std::uint32_t index=0;index<count.midi;++index){
        cancel.check();
        if(midi_>=plan_.midiEvents.size() || plan_.midiEvents[midi_].frame!=position_ ||
           !dispatchMidiPlayback(receiver(),plan_,plan_.midiEvents[midi_++]))
            return false;
    }
    for(std::uint32_t index=0;index<count.notes;++index){
        cancel.check();
        if(note_>=plan_.events.size() || plan_.events[note_].frame!=position_)return false;
        dispatchNote(plan_.events[note_++]);
    }
    return true;
}
void BuiltinHistoryReplay::advanceTo(std::uint64_t frame,const PlaybackCancellation &cancel,bool consumeBoundary){
    cancel.check();if(frame<position_ || frame>std::uint64_t(INT64_MAX))throw std::invalid_argument("SF2 replay requires a forward sample position");
    while(position_<frame){cancel.check();dispatchBoundary(cancel);auto next=std::min(frame,position_+256);
        if(note_<plan_.events.size())next=std::min(next,plan_.events[note_].frame);
        if(midi_<plan_.midiEvents.size())next=std::min(next,plan_.midiEvents[midi_].frame);
        receiver().render(scratch_.data(),int(next-position_));position_=next;
        if(receiver().takeProcessingError())throw std::runtime_error("Instrument history replay processing failed");
    }
    cancel.check();if(consumeBoundary)dispatchBoundary(cancel);
}
void BuiltinHistoryReplay::startAt(std::uint64_t frame,bool inclusive,const PlaybackCancellation &cancel){
    cancel.check();
    auto &source=receiver();
    const auto *sf2=dynamic_cast<const Sf2Instrument *>(&source);
    if(!engineTimeline_ || position_ || note_ || midi_ || boundary_ || source.logicalVoices() ||
       (sf2 && sf2->nativeVoices()) || frame>std::uint64_t(INT64_MAX))
        throw std::invalid_argument("Transport origin requires a fresh engine-timeline replay");
    const auto chase=chaseMidiPlayback(plan_,frame,inclusive);
    while(midi_<plan_.midiEvents.size() && (plan_.midiEvents[midi_].frame<frame || (inclusive && plan_.midiEvents[midi_].frame==frame))){cancel.check();if(!dispatchMidiPlayback(source,plan_,plan_.midiEvents[midi_++]))throw std::runtime_error("Instrument replay transport controller chase failed");}
    for(const auto &context:chase.contexts)if(context.sostenuto>=64)source.controlChange(context.address,66,0);
    auto start=[&](const auto &event){
        cancel.check();
        const bool started=restorePlaybackNote(source,event,frame,rate_,iteration_);
        if(sf2 && !started)throw std::runtime_error("SF2 replay transport note chase failed");
        // A one-shot sample may have ended before the transport origin.
        restoreExpressions(source,event);
    };
    for(const auto &event:chase.notes)if(event.midiSostenuto)start(event);
    for(const auto &context:chase.contexts)if(context.sostenuto>=64)source.controlChange(context.address,66,context.sostenuto);
    for(const auto &event:chase.notes)if(!event.midiSostenuto)start(event);
    for(const auto &event:chase.notes)if(event.midiReleased)source.noteOff(event.id);
    note_=inclusive?std::upper_bound(plan_.events.begin(),plan_.events.end(),frame,[](auto f,const auto &e){return f<e.frame;})-plan_.events.begin():std::lower_bound(plan_.events.begin(),plan_.events.end(),frame,[](const auto &e,auto f){return e.frame<f;})-plan_.events.begin();
    position_=frame;cancel.check();
}
void BuiltinHistoryReplay::prepareStreamingHandoff(std::uint64_t lookahead,bool looping,bool realtime,const PlaybackCancellation &cancel){
    auto *sampler=dynamic_cast<SamplerInstrument *>(&receiver());
    if(!sampler || !realtime)return;
    if(sampler->tempoPreparationCapacity()){
        prepareSamplerTempoHandoff(*sampler,plan_,rate_,iteration_,position_,lookahead,looping,cancel);
        sampler->startRealtimeStreaming();
        return;
    }
    if(!sampler->usesStreaming())return;
    auto onsets=[&](const auto &visit){
        auto visitRange=[&](auto start,std::uint64_t end){
            for(;start!=plan_.events.end() && start->frame<end;++start){
                cancel.check();
                if(start->on && !start->pitch && !start->expression)
                    visit(*start,start->historyAt(start->frame,rate_));
            }
        };
        const auto end=looping?std::min(position_+lookahead,plan_.loopEnd):position_+lookahead;
        visitRange(plan_.events.begin()+note_,end);
        if(looping && plan_.loopEnd-position_<=std::uint64_t(rate_)){
            for(const auto &event:plan_.loopHeld){
                cancel.check();visit(event,event.historyAt(plan_.loopStart,rate_));
            }
            const auto start=std::lower_bound(plan_.events.begin(),plan_.events.end(),plan_.loopStart,
                [](const auto &event,auto frame){return event.frame<frame;});
            visitRange(start,std::min(plan_.loopStart+lookahead,plan_.loopEnd));
        }
    };
    onsets([&](const auto &event,const auto &history){sampler->prefetchNoteWithHistory(event.hz,history,true);});
    sampler->warmReplayVoices();
    cancel.check();
    sampler->startRealtimeStreaming();
    if(sampler->replayVoiceReadiness()!=NoteReadiness::Ready)
        throw std::runtime_error("Streaming source voices exceed the prepared cache");
    onsets([&](const auto &event,const auto &history){
        if(sampler->noteReadinessWithHistory(event.hz,history)!=NoteReadiness::Ready)
            throw std::runtime_error("Streaming source onsets exceed the prepared cache");
    });
}
void Sf2HistoryReplay::prepareNativePhase(unsigned phase,const PlaybackCancellation &cancel){
    cancel.check();const auto cache=instrument().cachedNativeFrames();
    if(phase>=64 || phasePrepared_ || position_ || note_ || midi_ || boundary_ || !cache || *cache || instrument().nativeVoices())throw std::invalid_argument("SF2 replay phase must be prepared on a fresh source");
    phasePrepared_=true;if(phase)instrument().render(scratch_.data(),int(phase));cancel.check();
}
std::unique_ptr<IInstrument> BuiltinHistoryReplay::takeInstrument(){
    if(sources_.empty() || !sources_[0])throw std::logic_error("Replay source already transferred");
    return std::move(sources_[0]);
}
bool Sf2HistoryReplay::uniqueNoteOnset(std::uint64_t id) const noexcept {
    unsigned count=0;for(const auto &e:plan_.events)if(e.id==id && e.on && !e.pitch && !e.expression){if(++count>1)return false;}return id && count==1;
}
std::unique_ptr<Sf2HistoryReplay> Sf2HistoryReplay::prepareRetiredLoopTail(
    const PlaybackCompileContext &context,const PlaybackCursorSnapshot &current,std::uint64_t iteration,
    std::size_t channel,std::uint64_t adoptionFrame,const PlaybackCancellation &cancel,
    const RenderPlan *currentPlan,const std::vector<Channel> *currentSources){
    cancel.check();
    if(!context.renderCursor || !current.accepting || !current.loop ||
       current.generation!=context.generation || current.sampleRate!=context.rate ||
       channel>=current.channels || channel>=current.cachedFrames.size() ||
       current.cachedFrames[channel]>=64 || iteration>=current.transportIteration ||
       adoptionFrame<current.frame || adoptionFrame>=current.loopEnd ||
       (adoptionFrame-current.frame)%64!=current.cachedFrames[channel])
        return {};

    const auto history=context.renderCursor->completedSf2History(context.generation,iteration);
    if(!history)return {};
    const auto &pass=history->opening;
    if(!(pass.noteReplayMask&(std::uint32_t(1)<<channel)) || pass.cachedFrames[channel]>=64 ||
       pass.loopEnd<=pass.loopStart)
        return {};
    const auto elapsed=current.transportIteration-iteration;
    if(adoptionFrame>std::uint64_t(INT64_MAX) || elapsed>std::uint64_t(INT64_MAX)-adoptionFrame)
        return {};
    const auto target=adoptionFrame+elapsed;
    const auto phase=(64-pass.cachedFrames[channel])%64;
    if(target<pass.loopEnd || (target-pass.loopStart+phase)%64!=0)return {};

    RenderPlan joined;
    const Channel *descriptor=nullptr;
    const RenderPlan *plan=nullptr;
    std::array<const PlaybackCompileContext::Sf2LoopPlan *,Sf2LoopHistory::maxChanges> outgoing{};
    std::array<const RenderPlan *,Sf2LoopHistory::maxChanges+1> revisions{};
    std::array<Sf2LoopHistory::EventCut,Sf2LoopHistory::maxChanges> dispatched{};
    const auto cutIndex=[](const auto &events,std::uint64_t frame,std::uint32_t skip)->std::optional<std::size_t>{
        const auto first=std::lower_bound(events.begin(),events.end(),frame,
            [](const auto &event,auto at){return event.frame<at;});
        const auto last=std::upper_bound(first,events.end(),frame,
            [](auto at,const auto &event){return at<event.frame;});
        if(skip==Sf2LoopHistory::EventCut::all)return std::size_t(last-events.begin());
        if(skip>std::size_t(last-first))return {};
        return std::size_t(first-events.begin())+skip;
    };
    for(std::size_t index=0;index<=history->count;++index){
        cancel.check();
        const auto revision=index?history->changes[index-1].revision:pass.planRevision;
        const auto *saved=context.retiredSf2Plan(revision);
        plan=saved?saved->plan.get():revision==current.planRevision?currentPlan:nullptr;
        const auto *sources=saved?saved->sources.get():revision==current.planRevision?currentSources:nullptr;
        if(!plan || !sources || channel>=sources->size() || channel>=plan->channels.size() ||
           plan->loopStart!=pass.loopStart || plan->loopEnd!=pass.loopEnd)
            return {};
        const auto &source=(*sources)[channel];
        if(source.kind!="sf2" || (descriptor && (source.id!=descriptor->id || source.asset!=descriptor->asset ||
           source.preset!=descriptor->preset || source.bank!=descriptor->bank)))
            return {};
        if(!descriptor)descriptor=&source;
        revisions[index]=plan;
        if(!history->count)break;
        if(index<history->count)outgoing[index]=saved;

        // Keep the opening plan's pre-loop chase. Every interval thereafter
        // contributes only the events actually played in that interval.
        const auto first=index?history->changes[index-1].frame:0;
        const auto last=index==history->count?pass.loopEnd:history->changes[index].frame;
        if(first>last || last>pass.loopEnd || (index && first<pass.loopStart))return {};
        const auto startCut=index?history->changes[index-1].incoming:Sf2LoopHistory::EventCut{};
        const auto endCut=index<history->count?history->changes[index].outgoing:Sf2LoopHistory::EventCut{};
        Sf2LoopHistory::EventCut dispatchedHere;
        const auto append=[&](const auto &events,std::uint32_t skip,std::uint32_t take,std::uint32_t &atBoundary,const auto &add){
            const auto begin=cutIndex(events,first,skip),end=cutIndex(events,last,take);
            if(!begin || !end || *begin>*end)return false;
            for(auto event=events.begin()+*begin;event!=events.begin()+*end;++event){
                cancel.check();
                if(event->channel!=channel)continue;
                add(*event);
                if(event->frame==last)++atBoundary;
            }
            return true;
        };
        if(!append(plan->events,startCut.notes,endCut.notes,dispatchedHere.notes,
            [&](auto event){event.channel=0;joined.events.push_back(event);}))return {};
        if(!append(plan->midiEvents,startCut.midi,endCut.midi,dispatchedHere.midi,[&](auto event){
            event.channel=0;
            if(event.kind==1){
                if(event.value>=plan->midiInitial.size() || plan->midiInitial[event.value].channel!=channel)
                    throw std::runtime_error("SF2 historical loop has a missing MIDI context");
                auto initial=plan->midiInitial[event.value];
                initial.channel=0;
                event.value=unsigned(joined.midiInitial.size());
                joined.midiInitial.push_back(std::move(initial));
            }
            joined.midiEvents.push_back(event);
        }))return {};
        if(index<history->count)dispatched[index]=dispatchedHere;
    }
    auto replayChannel=channel;
    if(history->count){
        joined.channels.push_back(plan->channels[channel]);
        joined.loopStart=pass.loopStart;
        joined.loopEnd=pass.loopEnd;
        plan=&joined;
        replayChannel=0;
    }

    const auto overrideFile=descriptor->asset==context.overrideAsset && descriptor->kind==context.overrideKind?
        context.sourceOverride:std::filesystem::path{};
    const auto openReplay=[&](const RenderPlan &score,std::size_t track){
        auto source=makeBuiltinInstrument(*descriptor,context.sourceRoot,context.rate,true,overrideFile);
        auto replay=std::make_unique<Sf2HistoryReplay>(score,track,
            std::unique_ptr<Sf2Instrument>(static_cast<Sf2Instrument *>(source.release())),
            context.rate,cancel,Sf2ReplayMode::EngineTimeline,iteration);
        if(phase)replay->prepareNativePhase(phase,cancel);
        replay->startAt(pass.loopStart,false,cancel);
        return replay;
    };
    auto replay=openReplay(*plan,replayChannel);
    for(std::size_t index=0;index<history->count;++index){
        const auto &change=history->changes[index];
        if(!outgoing[index])return {};
        const auto &retargets=outgoing[index]->pitchRetargets;
        const auto &direct=outgoing[index]->directEdits;
        replay->advanceTo(change.frame,cancel);
        if(!replay->dispatchRecordedPrefix(dispatched[index],cancel))return {};
        auto &instrument=replay->instrument();
        if(retargets)for(const auto &pitch:*retargets)if(pitch.channel==channel){
            cancel.check();
            if(instrument.midiPitchRetargetReadiness(pitch.id,pitch.hz)!=PitchRetargetReadiness::Ready)
                return {};
            instrument.setPitch(pitch.id,pitch.hz);
        }
        if(direct){
            const auto controls=direct->controls.at(channel);
            const auto voices=direct->voices.at(channel);
            const auto recordedTails=direct->tails.at(channel);
            const bool restored=(direct->restoredMask&(std::uint32_t(1)<<channel))!=0;
            std::array<PlaybackTailEdit,Sf2LoopDirectEdits::capacity> remapped{};
            for(std::size_t i=0;i<recordedTails.size();++i){
                cancel.check();
                remapped[i]=recordedTails[i];
                Sf2NoteRecipe recipe;
                // The worker's voice age starts fresh. Match an unambiguous
                // note in this pass and translate to its exact donor instance.
                if((recordedTails[i].fadeOut && !restored) || !instrument.captureNoteRecipe(recordedTails[i].id,0,recipe) ||
                   !recipe.playback.valid || recipe.playback.iteration!=iteration)
                    return {};
                remapped[i].instance=recipe.instance;
            }
            const std::span tails(remapped.data(),recordedTails.size());
            if(restored){
                auto donor=openReplay(*revisions[index+1],channel);
                donor->advanceTo(change.frame,cancel,change.donorConsumesBoundary);
                if(!donor->instrument().synchronizeNativeBoundary() ||
                   !Sf2PreparedRestore::replayLoopAdoption(instrument,donor->instrument(),*direct,channel,tails) ||
                   instrument.takeProcessingError())
                    return {};
                continue;
            }
            if(!instrument.prepareMidiControlEdits(controls) || instrument.prepareMidiVoiceEdits(voices)!=NoteReadiness::Ready ||
               !instrument.preparePlaybackTailEdits(tails))
                return {};
            instrument.applyMidiControlEdits(controls);
            instrument.applyMidiVoiceEdits(voices);
            instrument.applyPlaybackTailEdits(tails);
            if(instrument.takeProcessingError())return {};
        }
    }
    replay->advanceTo(pass.loopEnd,cancel);
    replay->instrument().releaseAllNotes((std::uint64_t(1)<<62)-1);
    replay->instrument().clearMidiControls(true);
    // Keep a partially rendered native quantum at the seam. Advance only
    // the released voices after it, never events from another iteration.
    while(replay->position_<target){
        cancel.check();
        const auto count=std::min<std::uint64_t>(256,target-replay->position_);
        replay->instrument().render(replay->scratch_.data(),int(count));
        replay->position_+=count;
    }
    if(replay->instrument().takeProcessingError() || !replay->instrument().synchronizeNativeBoundary())
        throw std::runtime_error("SF2 historical tail did not reach the adoption boundary");
    return replay;
}
bool Sf2HistoryReplay::releasedNoteSilent(std::uint64_t id) noexcept {
    if(!engineTimeline_ || !uniqueNoteOnset(id))return false;
    bool started=false,released=false;
    for(std::size_t i=0;i<note_;++i){const auto &event=plan_.events[i];
        if(event.id!=id || event.pitch || event.expression)continue;
        if(event.on){started=true;released=false;}else if(started)released=true;
    }
    return started && released && instrument().silentReleasedNoteState(id);
}
}
