// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2RestorePreparation.h"
#include "engine/PlaybackNotePatch.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/MidiGateTimeline.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sf2/Sf2Velocity.h"
#include <algorithm>
#include <cmath>
namespace cw {
namespace {
bool sameClock(const PlaybackCursorSnapshot &a,const PlaybackCursorSnapshot &b,std::uint32_t mask,std::uint32_t noteOnly){
    return b.accepting && b.mode==PlaybackCursorMode::Playing && a.epoch==b.epoch && a.generation==b.generation &&
        a.sampleRate==b.sampleRate && a.transportIteration==b.transportIteration && a.loop==b.loop && a.loopStart==b.loopStart && a.loopEnd==b.loopEnd &&
        a.replayFrame==b.replayFrame && a.replayOrigin==b.replayOrigin && ((b.replayMask|(b.noteReplayMask&noteOnly))&mask)==mask && b.frame>=a.frame;
}
bool consumedAt(const RenderPlan &plan,std::uint64_t frame){
    const auto note=std::lower_bound(plan.events.begin(),plan.events.end(),frame,[](const auto &e,auto at){return e.frame<at;});
    const auto midi=std::lower_bound(plan.midiEvents.begin(),plan.midiEvents.end(),frame,[](const auto &e,auto at){return e.frame<at;});
    return (note==plan.events.end() || note->frame!=frame) && (midi==plan.midiEvents.end() || midi->frame!=frame);
}
bool replaceHistory(const PlaybackPlanUpdate::Delta &delta,std::uint64_t frame,bool consumed){
    const auto &a=delta.before.on,&b=delta.after.on;
    auto changedExpression=[&](unsigned lane){
        const auto &x=delta.before.expression(lane),&y=delta.after.expression(lane);
        auto end=[&](const auto &events){return consumed?std::upper_bound(events.begin(),events.end(),frame,[](auto at,const auto &event){return at<event.frame;}):std::lower_bound(events.begin(),events.end(),frame,[](const auto &event,auto at){return event.frame<at;});};
        return !std::equal(x.begin(),end(x),y.begin(),end(y));
    };
    return a.id && b.id && (a.frame!=b.frame || a.elapsedSeconds!=b.elapsedSeconds || a.sampleOffsetSeconds!=b.sampleOffsetSeconds ||
        a.midiProgram!=b.midiProgram || sf2OnsetVelocity(a.velocity)!=sf2OnsetVelocity(b.velocity) ||
        a.pressure!=b.pressure || a.brightness!=b.brightness || changedExpression(1) || changedExpression(2));
}
void addPreparedHistoricalTails(Sf2PreparedRestore &packet,const PlaybackPlanUpdate &update,
    const PlaybackCompileContext &context,const PlaybackCursorSnapshot &anchor,std::size_t channel,
    std::uint64_t adoptionFrame,std::size_t remaining,const PlaybackCancellation &cancel,
    const RenderPlan &currentPlan,const std::vector<Channel> &currentSources){
    if(!remaining || (context.sourcePreviewControlMask&(std::uint32_t(1)<<channel)))return;
    auto tails=context.renderCursor->sf2Tails(channel,anchor.generation,anchor.transportIteration);
    std::erase_if(tails,[&](const auto &tail){
        const auto delta=std::lower_bound(update.deltas.begin(),update.deltas.end(),tail.id,
            [](const auto &candidate,auto id){return candidate.id<id;});
        return delta==update.deltas.end() || delta->id!=tail.id || !delta->midiGateEdit ||
            !delta->after.on.id || delta->after.on.channel!=channel ||
            delta->after.on.playback.scope!=tail.scope;
    });
    std::sort(tails.begin(),tails.end(),[](const auto &a,const auto &b){return a.iteration>b.iteration;});
    for(auto first=tails.begin();first!=tails.end() && remaining;){
        cancel.check();
        const auto iteration=first->iteration;
        const auto last=std::find_if(first,tails.end(),[&](const auto &tail){return tail.iteration!=iteration;});
        const auto clock=context.renderCursor->read();
        if(!clock || !clock->accepting || clock->epoch!=anchor.epoch ||
           clock->transportIteration!=anchor.transportIteration ||
           clock->frame+std::max<std::uint64_t>(256,std::uint64_t(clock->callbackFrames)*2)>=adoptionFrame)
            break;
        try{
            auto donor=Sf2HistoryReplay::prepareRetiredLoopTail(context,anchor,iteration,channel,
                adoptionFrame,cancel,&currentPlan,&currentSources);
            if(donor){
                std::vector<Sf2PreparedRestore::Note> notes;
                const auto bias=std::int64_t(anchor.transportIteration-iteration);
                for(auto tail=first;tail!=last && notes.size()<remaining;++tail){
                    Sf2NoteRecipe recipe;
                    if(donor->instrument().captureNoteRecipe(tail->id,0,recipe) && recipe.noteOffSent &&
                       recipe.playback.scope==tail->scope &&
                       donor->instrument().physicalNoteLayers(tail->id,recipe.instance).value_or(0))
                        notes.push_back({tail->id,recipe.instance,bias,false,true,false,tail->instance});
                }
                if(!notes.empty()){
                    packet.addDonor(channel,std::move(donor),notes);
                    remaining-=notes.size();
                }
            }
        }catch(const std::runtime_error &){
            // If the archived source cannot be rebuilt, retain the live tail.
            // The current-pass donor remains independently eligible.
        }
        first=last;
    }
}
bool replaceTail(const PlaybackPlanUpdate::Delta &delta,std::uint64_t frame,bool consumed){
    const auto &a=delta.before,&b=delta.after;
    if(!b.on.id)return false;
    if(!a.on.id || replaceHistory(delta,frame,consumed) || a.end!=b.end || a.on.hz!=b.on.hz)return true;
    // A scope can release a pedal-held note at a different time even when
    // its authored Note Off and nominal end did not move.
    const auto end=[&](const auto &gates){
        return consumed?std::upper_bound(gates.begin(),gates.end(),frame,[](auto at,const auto &p){return at<p.frame;}):
            std::lower_bound(gates.begin(),gates.end(),frame,[](const auto &p,auto at){return p.frame<at;});
    };
    return !std::equal(a.gates.begin(),end(a.gates),b.gates.begin(),end(b.gates),
        [](const auto &x,const auto &y){return x.frame==y.frame && x.state==y.state;});
}
}
std::uint64_t linearProgramPreparationLead(const PlaybackCursorSnapshot &clock) noexcept {
    const auto rate=std::uint64_t(clock.sampleRate);
    return std::max(std::uint64_t(clock.callbackFrames)*4,rate*3/4+std::min(clock.frame/8,rate*10));
}
void prepareBuiltinSourceReplacement(PlaybackPlanUpdate &update,const Document &before,const PlaybackCompileContext &context,const PlaybackCancellation &cancel){
    const auto mask=update.replaySourceMask;
    if(!mask || update.linearProgramReplacement)return; // Linear plugin handoff prepares the sampler at its shared deadline.
    cancel.check();
    if(!context.renderCursor || update.loopBoundary || update.adoptionTime)
        throw std::runtime_error("Source replacement needs a running playback clock");
    // The built-in score and audition contexts are disjoint. The live
    // state is added to the prepared receiver at the actual adoption frame.
    for(const auto &source:update.sources){
        const auto bit=std::uint32_t(1)<<source.channel;
        if(!(mask&bit))continue;
        const auto &previous=before.channels[source.channel];
        const auto &incoming=source.descriptor;
        const bool sf2=previous.kind=="sf2" && incoming.kind=="sf2";
        const bool sampler=previous.kind=="sampler" && incoming.kind=="sampler" &&
            previous.sampler.tempoSync==incoming.sampler.tempoSync;
        if(sf2 || sampler)update.auditionReplayMask|=bit;
    }
    if(update.conflictsWithLiveControls(context.sourcePreviewControlMask,context.untrackedAuditionMask))
        throw std::runtime_error("Live input controls need stopped source preparation; original playback continues");
    const auto observed=context.renderCursor->read();
    if(observed && !observed->accepting && observed->generation==context.generation &&
       (observed->mode==PlaybackCursorMode::Playing || observed->mode==PlaybackCursorMode::SourceTransition))
        throw PlaybackCompileStale{};
    if(!observed || !observed->accepting || observed->mode!=PlaybackCursorMode::Playing ||
       observed->generation!=context.generation || (observed->replayMask&mask)!=mask)
        throw std::runtime_error("Source history is unavailable at this playback cursor");
    const auto anchor=*observed;
    const auto fade=std::uint64_t(update.sourceWarmFrames)+256;
    if(anchor.loop && (anchor.loopEnd<=anchor.loopStart || anchor.loopEnd-anchor.loopStart<=fade+257 ||
       (update.retimeAtPlayhead && (update.plan.loopEnd<=update.plan.loopStart ||
        update.plan.loopEnd-update.plan.loopStart<=fade+257))))
        throw std::runtime_error("Playback loop is too short for the source transition. Stop and play to apply it.");
    const auto original=compilePlayback(before,context.rate,cancel);
    // The pending switch is scheduled on the playing clock. A time-stretched
    // voice must be rendered up to the same musical beat on the incoming clock.
    const auto incomingFrame=[&](std::uint64_t frame) {
        if(!update.retimeAtPlayhead)return frame;
        const auto beat=original.tempo.beatAt(double(frame)/context.rate);
        return std::uint64_t(std::llround(update.plan.tempo.secondsAt(beat)*context.rate));
    };
    std::array<std::unique_ptr<BuiltinHistoryReplay>,32> replays;
    for(auto &source:update.sources)if(mask&(std::uint32_t(1)<<source.channel)){
        cancel.check();
        const auto &old=before.channels[source.channel];
        const auto &next=source.descriptor;
        if(old.kind=="sampler" && next.kind=="sampler" && old.sampler.tempoSync && next.sampler.tempoSync &&
           (update.futureTempoEdit || old.asset!=next.asset || old.sampler.startSeconds!=next.sampler.startSeconds ||
            old.sampler.endSeconds!=next.sampler.endSeconds || old.sampler.reverse!=next.sampler.reverse ||
            old.sampler.sourceBpm!=next.sampler.sourceBpm || old.sampler.playbackRate!=next.sampler.playbackRate ||
            old.sampler.loop!=next.sampler.loop)){
            // The old arrangement can still start voices during its fade.
            // Give any vacated audition slot a workspace for the old sample and tempo map.
            const auto overrideFile=old.asset==context.overrideAsset && old.kind==context.overrideKind?
                context.sourceOverride:std::filesystem::path{};
            source.outgoingTempoWorkspaces=makeBuiltinInstrument(old,context.sourceRoot,context.rate,true,overrideFile,&before);
        }
        std::unique_ptr<BuiltinHistoryReplay> replay;
        if(source.descriptor.kind=="sf2"){
            auto *sf2=dynamic_cast<Sf2Instrument *>(source.instrument.get());
            const bool replacingSf2=before.channels[source.channel].kind=="sf2";
            if(!sf2 || (replacingSf2 && anchor.cachedFrames[source.channel]>=64))
                throw std::runtime_error("SF2 source replacement needs its native playback phase");
            source.instrument.release();
            auto owned=std::unique_ptr<Sf2Instrument>(sf2);
            auto prepared=std::make_unique<Sf2HistoryReplay>(update.plan,source.channel,
                std::move(owned),context.rate,cancel,Sf2ReplayMode::EngineTimeline,anchor.transportIteration);
            // A sampler has no FluidSynth block phase. Start its incoming SF2
            // from the normal phase at the replay origin.
            if(replacingSf2){
                const auto originCache=(anchor.cachedFrames[source.channel]+unsigned((anchor.frame-anchor.replayFrame)%64))%64;
                if(const auto phase=(64-originCache)%64)prepared->prepareNativePhase(phase,cancel);
            }
            replay=std::move(prepared);
        }else{
            replay=std::make_unique<BuiltinHistoryReplay>(update.plan,source.channel,
                std::move(source.instrument),context.rate,cancel,Sf2ReplayMode::EngineTimeline,anchor.transportIteration);
        }
        if(anchor.replayOrigin!=Sf2ReplayOrigin::Linear)
            replay->startAt(incomingFrame(anchor.replayFrame),anchor.replayOrigin==Sf2ReplayOrigin::Seek,cancel);
        else if(anchor.replayFrame)throw std::runtime_error("Invalid linear source origin");
        replays[source.channel]=std::move(replay);
    }
    auto occupied=[](const RenderPlan &plan,std::uint64_t frame){
        const auto note=std::lower_bound(plan.events.begin(),plan.events.end(),frame,[](const auto &e,auto at){return e.frame<at;});
        const auto midi=std::lower_bound(plan.midiEvents.begin(),plan.midiEvents.end(),frame,[](const auto &e,auto at){return e.frame<at;});
        return (note!=plan.events.end() && note->frame==frame) || (midi!=plan.midiEvents.end() && midi->frame==frame);
    };
    auto current=anchor;
    for(unsigned attempt=0;attempt<4;++attempt){
        cancel.check();
        const auto preferred=std::uint64_t(std::ceil(context.rate*(update.retimeAtPlayhead?.05:.2)));
        const auto window=anchor.loop?std::min(preferred,(anchor.loopEnd-anchor.loopStart)/4):preferred;
        auto lead=std::max<std::uint64_t>(window,std::uint64_t(current.callbackFrames)*4);
        const auto margin=std::max<std::uint64_t>(256,std::uint64_t(current.callbackFrames)*2);
        if(anchor.loop){
            const auto lastFrame=anchor.loopEnd-fade-1;
            if(current.frame>=lastFrame || lastFrame-current.frame<=margin)
                throw SourceLoopWindowMiss{current};
            // Use the remaining safe window when the preferred lead would
            // leave too little room for the crossfade before the loop wraps.
            lead=std::min(lead,lastFrame-current.frame);
        }
        if(update.futureTempoEdit){
            if(current.frame>=update.safeUntil || update.safeUntil-current.frame<=margin+1)
                throw PlaybackCompileStale{};
            lead=std::min(lead,update.safeUntil-current.frame-1);
        }
        if(current.frame>std::uint64_t(INT64_MAX)-lead-fade-1)
            throw std::runtime_error("Source replacement exceeds timeline limits");
        auto frame=current.frame+lead;
        // Both plans leave this sample empty. The normal note/control cursors
        // can then advance without replaying or dropping a boundary event.
        while(occupied(original,frame) || occupied(update.plan,incomingFrame(frame))){
            cancel.check();++frame;
            if(frame>=std::uint64_t(INT64_MAX)-fade)throw std::runtime_error("Source replacement exceeds timeline limits");
            if(frame>=update.safeUntil)throw PlaybackCompileStale{};
            if(anchor.loop && frame>=anchor.loopEnd-fade)throw SourceLoopWindowMiss{current};
        }
        if(frame>=update.safeUntil || (anchor.loop && (frame>=anchor.loopEnd || fade>=anchor.loopEnd-frame)))
            throw PlaybackCompileStale{};
        const auto target=incomingFrame(frame);
        if(update.retimeAtPlayhead) {
            const auto end=anchor.loop?update.plan.loopEnd:update.plan.length;
            if(target>=end || fade>=end-target) {
                if(anchor.loop)throw SourceLoopWindowMiss{current};
                throw std::runtime_error("Not enough time left for the tempo transition");
            }
            // Rounding the two clocks must not change which MIDI events have
            // been consumed. Delay the handoff if it straddles a controller.
            const auto consumed=[](const RenderPlan &plan,std::uint64_t position) {
                const auto &list=plan.midiEvents;
                return std::lower_bound(list.begin(),list.end(),position,
                    [](const auto &event,auto at){return event.frame<at;})-list.begin();
            };
            if(consumed(original,frame)!=consumed(update.plan,target))throw PlaybackCompileStale{};
        }
        for(auto &replay:replays)if(replay)replay->advanceTo(target,cancel,false);
        const auto latest=context.renderCursor->read();
        if(!latest || !sameClock(anchor,*latest,mask,0))throw PlaybackCompileStale{};
        const auto latestMargin=std::max<std::uint64_t>(256,std::uint64_t(latest->callbackFrames)*2);
        if(latest->frame+latestMargin>=frame){current=*latest;continue;}
        const auto lookahead=std::max(fade,std::uint64_t(std::ceil(context.rate*.05)));
        for(auto &replay:replays)if(replay)replay->prepareStreamingHandoff(lookahead,anchor.loop,!context.offline,cancel);
        const auto preparedAt=context.renderCursor->read();
        if(!preparedAt || !sameClock(anchor,*preparedAt,mask,0) ||
           preparedAt->frame+std::max<std::uint64_t>(256,std::uint64_t(preparedAt->callbackFrames)*2)>=frame)
            throw PlaybackCompileStale{};
        for(auto &source:update.sources)if(replays[source.channel]){
            source.instrument=replays[source.channel]->takeInstrument();
            source.replayFrame=target;
        }
        update.adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,frame};
        return;
    }
    throw PlaybackCompileStale{};
}
bool belongsToSourceSwap(const PlaybackPlanUpdate &update,const PlaybackPlanUpdate::Delta &delta) noexcept {
    const auto mask=update.crossfadeSourceMask();
    const auto owns=[&](const auto &voice){
        return !voice.on.id || (voice.on.channel<32 && (mask&(std::uint32_t(1)<<voice.on.channel)));
    };
    return (delta.before.on.id || delta.after.on.id) && owns(delta.before) && owns(delta.after);
}
bool prepareAutomaticSf2Restore(PlaybackPlanUpdate &update,const Document &before,const Document &after,const PlaybackCompileContext &context,const PlaybackCancellation &cancel){
    cancel.check();
    std::uint32_t mask=0;for(std::size_t ch=0;ch<after.channels.size();++ch)if(after.channels[ch].kind=="sf2" && (update.midiControlMask&(std::uint32_t(1)<<ch)))mask|=std::uint32_t(1)<<ch;
    if(!mask)return false;
    const bool linear=update.linearProgramReplacement;
    const bool jointSwap=!linear && update.sourceMask;
    const auto unavailable=[&]{
        if(linear || jointSwap)throw std::runtime_error("SF2 history cannot be restored at the source handoff");
        return false;
    };
    if(!context.renderCursor || update.sf2Restore || !update.requiresUnchangedPrefix || update.loopBoundary ||
       (jointSwap && ((update.sourceMask&mask) || update.replaySourceMask ||
           std::any_of(update.sources.begin(),update.sources.end(),[](const auto &source){return bool(source.native);}))))
        return unavailable();
    // A note-only donor and a direct retarget can share a receiver. The
    // retargeted note must stay out of the packet so it keeps its DSP phase.
    for(const auto &d:update.deltas)if(!d.midiGateEdit){
        if(jointSwap && !d.midiPitchOnly && belongsToSourceSwap(update,d))continue;
        const auto channel=d.after.on.channel;
        if(!d.midiPitchOnly || channel>=32 || d.before.on.channel!=channel)return unavailable();
        const auto bit=std::uint32_t(1)<<channel;
        if((mask&bit) && (linear || (update.sf2ControlHistoryMask&bit)))return unavailable();
    }
    const auto observation=context.renderCursor->read();if(!observation || !observation->accepting || observation->mode!=PlaybackCursorMode::Playing || observation->generation!=context.generation || (linear && observation->loop))return unavailable();
    const auto anchor=*observation;
    // Closing a repeat may only remove old voices. Those voices still need
    // a timed packet so their fade runs at an empty native render boundary.
    const auto currentOnlyMask=update.sf2CurrentIterationMask&mask&~anchor.replayMask;
    const auto changedCurrentControls=currentOnlyMask&update.sf2ControlHistoryMask;
    bool needed=linear || jointSwap || (mask&update.requiredSf2RepeatRestore)!=0 || changedCurrentControls;
    for(const auto &d:update.deltas)if(d.after.on.id && (mask&(std::uint32_t(1)<<d.after.on.channel))){
        // A seek starts with held notes only. A gate that ended before it
        // on both scores could not leave a tail on this pass. Keep its new
        // events for the next loop, without synthesizing an unheard history.
        if(anchor.replayOrigin==Sf2ReplayOrigin::Seek && update.plan.events.paged() &&
           update.plan.midiEvents.empty() && !update.sf2ControlHistoryMask &&
           d.after.end<anchor.replayFrame && (!d.before.on.id || d.before.end<anchor.replayFrame))
            continue;
        const auto a=midiGateAt(d.before.gates,anchor.frame,anchor.consumed),b=midiGateAt(d.after.gates,anchor.frame,anchor.consumed);
        needed|=b.active && (!a.active || a.killed || replaceHistory(d,anchor.frame,anchor.consumed));
        needed|=!b.active && !b.killed && d.after.on.frame<=anchor.frame && replaceTail(d,anchor.frame,anchor.consumed);
    }
    if(!needed)return false;
    if(((anchor.replayMask|(anchor.noteReplayMask&update.sf2CurrentIterationMask))&mask)!=mask || anchor.replayFrame>anchor.frame || !std::isfinite(context.rate) || context.rate<=0)return unavailable();
    unsigned cache=255;for(unsigned ch=0;ch<32;++ch)if(mask&(std::uint32_t(1)<<ch)){
        if(anchor.cachedFrames[ch]>=64)return unavailable();if(cache==255)cache=anchor.cachedFrames[ch];else if(cache!=anchor.cachedFrames[ch])return unavailable();
    }
    // The event at the handoff decides whether this frame was consumed.
    // An exact snapshot avoids rebuilding the entire outgoing pitch sweep.
    const auto *saved=linear?nullptr:PlaybackNoteSnapshot::find(before,context);
    const auto fallback=linear || saved?RenderPlan{}:compilePlayback(before,context.rate,cancel);
    const auto &old=saved?*saved:fallback;
    std::array<std::unique_ptr<Sf2HistoryReplay>,32> replays;
    for(std::size_t ch=0;ch<after.channels.size();++ch)if(mask&(std::uint32_t(1)<<ch)){
        cancel.check();const auto &channel=after.channels[ch];const auto overrideFile=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?context.sourceOverride:std::filesystem::path{};
        auto source=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,true,overrideFile);
        auto replay=std::make_unique<Sf2HistoryReplay>(update.plan,ch,std::unique_ptr<Sf2Instrument>(static_cast<Sf2Instrument *>(source.release())),context.rate,cancel,Sf2ReplayMode::EngineTimeline);
        const auto originCache=(anchor.cachedFrames[ch]+unsigned((anchor.frame-anchor.replayFrame)%64))%64;
        const auto phase=(64-originCache)%64;if(phase)replay->prepareNativePhase(phase,cancel);
        if(anchor.replayOrigin!=Sf2ReplayOrigin::Linear)replay->startAt(anchor.replayFrame,anchor.replayOrigin==Sf2ReplayOrigin::Seek,cancel);
        else if(anchor.replayFrame)throw std::runtime_error("Invalid linear SF2 playback origin");
        replays[ch]=std::move(replay);
    }
    auto current=anchor;
    for(unsigned attempt=0;attempt<4;++attempt){
        cancel.check();// Keep preparation inside short loops instead of imposing a 200 ms minimum.
        // Callback safety margins remain mandatory; a missed boundary retries later.
        const auto preferred=std::uint64_t(std::ceil(context.rate*.2));
        const auto window=anchor.loop?std::min(preferred,(anchor.loopEnd-anchor.loopStart)/4):preferred;
        const auto lead=linear?linearProgramPreparationLead(current):std::max<std::uint64_t>(window,std::uint64_t(current.callbackFrames)*4);
        if(current.frame>std::uint64_t(INT64_MAX)-lead-128)throw std::runtime_error("SF2 restoration deadline exceeds timeline limits");
        const auto distance=current.frame-anchor.frame+lead;
        const auto boundary=anchor.frame+cache;
        auto frame=boundary+((distance+63)/64)*64;
        if(!linear && update.safeUntil!=UINT64_MAX){
            // The native handoff prepares a complete fade at the adoption
            // point. Fit it before the first changed event, rounding down
            // to a native boundary if the preferred lead is too long.
            const auto fade=Sf2PreparedRestore::fadeFrames;
            if(update.safeUntil<fade || update.safeUntil-fade<boundary)throw PlaybackCompileStale{};
            const auto last=boundary+((update.safeUntil-fade-boundary)/64)*64;
            frame=std::min(frame,last);
            const auto margin=std::max<std::uint64_t>(256,std::uint64_t(current.callbackFrames)*2);
            if(frame<=current.frame || frame-current.frame<=margin)throw PlaybackCompileStale{};
        }
        // This cursor has no safe adoption window; keep playing and retry
        // from a fresh clock instead of publishing an unprepared gate edit.
        if(anchor.loop && (frame>=anchor.loopEnd ||
           (jointSwap && anchor.loopEnd-frame<256)))throw PlaybackCompileStale{};
        if(linear && frame>=std::min({update.plan.length,update.previousLinearEnd,update.safeUntil}))return unavailable();
        const bool consumed=!linear && consumedAt(old,frame);
        for(auto &replay:replays)if(replay){replay->advanceTo(frame,cancel,consumed);if(!replay->instrument().synchronizeNativeBoundary())throw std::runtime_error("SF2 prepared replay did not reach a native boundary");}
        const auto latest=context.renderCursor->read();if(!latest || !sameClock(anchor,*latest,mask,update.sf2CurrentIterationMask))throw PlaybackCompileStale{};
        const auto margin=std::max<std::uint64_t>(256,std::uint64_t(latest->callbackFrames)*2);
        if(latest->frame+margin>=frame){current=*latest;continue;}
        auto packet=std::make_shared<Sf2PreparedRestore>(anchor,frame,consumed,currentOnlyMask);
        for(std::size_t ch=0;ch<after.channels.size();++ch)if(replays[ch]){
            packet->includeChannel(ch);std::vector<Sf2PreparedRestore::Note> notes;
            for(const auto &d:update.deltas)if(!d.midiPitchOnly && d.after.on.id && d.after.on.channel==ch){
                const auto gate=midiGateAt(d.after.gates,frame,consumed);
                const bool controlHistory=(changedCurrentControls&(std::uint32_t(1)<<ch))!=0;
                const bool belongsToReplay=d.after.on.frame>=anchor.replayFrame ||
                    midiGateAt(d.after.gates,anchor.replayFrame,false).active;
                const bool tail=!gate.active && !gate.killed && d.after.on.frame<=frame &&
                    ((controlHistory && belongsToReplay) || replaceTail(d,frame,consumed));
                if(!gate.active && !tail)continue;
                Sf2NoteRecipe recipe;const bool captured=replays[ch]->instrument().captureNoteRecipe(d.id,0,recipe);
                if(tail && replays[ch]->releasedNoteSilent(d.id)){
                    notes.push_back({d.id,0,0,false,true,true});continue;
                }
                if(tail && (!captured || !recipe.releasing || !recipe.noteOffSent))throw std::runtime_error("SF2 release-tail reconstruction is unavailable at this cursor");
                if(captured){
                    const auto layers=replays[ch]->instrument().physicalNoteLayers(d.id,recipe.instance);
                    if(tail && (!layers || !*layers))throw std::runtime_error("SF2 release-tail reconstruction is unavailable at this cursor");
                    const auto previous=midiGateAt(d.before.gates,frame,consumed);
                    // A removed document note can still own a native release tail.
                    // Resolve that current instance explicitly when undo adds it back.
                    const bool replacement=controlHistory || !d.before.on.id || tail ||
                        (previous.active && !previous.killed && (linear || replaceHistory(d,frame,consumed))) ||
                        (d.before.on.id && !previous.active && !previous.killed);
                    if(layers && (*layers || (!recipe.noteOffSent && replays[ch]->uniqueNoteOnset(d.id))))notes.push_back({d.id,recipe.instance,0,*layers==0,replacement});
                }
            }
            packet->addDonor(ch,std::move(replays[ch]),notes);
            packet->markScoreReplay(ch);
            if(changedCurrentControls&(std::uint32_t(1)<<ch))
                addPreparedHistoricalTails(*packet,update,context,anchor,ch,frame,128-notes.size(),cancel,
                    old,before.channels);
        }
        packet->prepareBoundaryMix(old,update.plan,cancel);
        cancel.check();update.adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,frame};update.sf2Restore=std::move(packet);return true;
    }
    throw PlaybackCompileStale{};
}
}
