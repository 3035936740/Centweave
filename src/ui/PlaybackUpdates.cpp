// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "instruments/BuiltinFactory.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/EngineProgramSources.h"
namespace cw {
void AppShell::cancelPlaybackCompilation(bool keepTimelinePublication){
    // Stop/pause must first let the callback finish adopting a selected
    // range. Program changes require their own prepared loop receiver.
    if(!keepTimelinePublication || (loopRangeActivation_ && engine_.hasPreparedProgramSources()))
        clearLoopRangeActivation();
    if(pendingSourceReplay_ && pendingSourceReplay_->loopPublication)pendingSourceReplay_->loopPublication->cancel();
    // Stop joins the callback below. Until then a score-only publication
    // may still win the race with cancel(), including a future note edit.
    if(!keepTimelinePublication || !pendingSourceReplay_ ||
       !(pendingSourceReplay_->midiEventsOnly || pendingSourceReplay_->tempoMapOnly ||
         pendingSourceReplay_->after==queuedScoreAfter_))
        pendingSourceReplay_.reset();
    if(!midiTake_ || !midiLoop_){
        if(pendingMidiLoopPublication_)pendingMidiLoopPublication_->receipt->cancel();
        pendingMidiLoopPublication_.reset();
        midiLoopPlaybackDocument_.reset();
    }
    sourceReplayRetries_=0;
    stoppedSong_.reset();
    playbackCompiler_.cancel();nativeSourceStaging_.cancelUnclaimed();playbackReady_.reset();playbackCompileTicket_=0;playbackRecompilePending_=false;playbackCompileError_.clear();
    queuedPluginRoutesOnly_=false;
    midiLoopRequestedEnd_=-1;midiLoopRequestedRevision_=UINT64_MAX;
    timedPlaybackWaitClock_=false;timedPlaybackRetries_=0;
}
void AppShell::settleStoppedPlaybackPublication(){
    if(loopRangeActivation_){
        // A stop between releasing the ruler and the first callback must
        // preserve the user's choice, but never override a later toggle.
        const bool arm=loopRangeActivation_->token==engine_.loopModeToken() &&
                       loopRangeActivation_->targets(document_);
        clearLoopRangeActivation();
        if(arm){loop_=true;engine_.setLoop(true);}
    }
    if(!pendingSourceReplay_)return;
    auto pending=std::move(*pendingSourceReplay_);
    pendingSourceReplay_.reset();
    if(pending.generation==engine_.playbackGeneration() &&
       pending.loopPublication->phase()==LoopPlaybackPublication::Phase::Adopted)
        preparedDocument_=std::move(pending.after);
}
void AppShell::settleTimedPlayback(bool report){
    if(!timedPlayback_)return;
    if(timedPlayback_->generation!=engine_.playbackGeneration()){
        timedPlayback_.reset();timedPlaybackWaitClock_=false;timedPlaybackRetries_=0;return;
    }
    if(timedPlayback_->packet->state()==Sf2PreparedRestore::State::Complete && !engine_.playbackUpdatePending()){
        preparedDocument_=timedPlayback_->after;timedPlayback_.reset();timedPlaybackWaitClock_=false;timedPlaybackRetries_=0;
        if(report)status_="Playback update applied.";
    }
}
bool AppShell::recoverTimedPlaybackRejection(){
    if(!playing_ || !timedPlayback_ || timedPlayback_->generation!=engine_.playbackGeneration() ||
       timedPlayback_->packet->state()!=Sf2PreparedRestore::State::Rejected)return false;
    const auto error=timedPlayback_->packet->error();
    if(error!=Sf2PreparedRestore::Error::Clock && error!=Sf2PreparedRestore::Error::Receiver &&
       error!=Sf2PreparedRestore::Error::Donor && error!=Sf2PreparedRestore::Error::Import)return false;
    auto rejected=*timedPlayback_;const auto retries=*rejected.after==document_?timedPlaybackRetries_+1:1;
    cancelPlaybackCompilation();timedPlaybackRetries_=retries;preparedDocument_=rejected.before;
    if(error!=Sf2PreparedRestore::Error::Clock){
        // Rejected packets have rolled back their staged receivers. Keep the
        // actual playing document; the editor still owns the desired changes.
        // Asset/capacity failures should not spin the clock-retry loop. DSP
        // errors remain independently reported by the engine's failure path.
        timedPlayback_.reset();timedPlaybackRetries_=0;
        switch(error){
            case Sf2PreparedRestore::Error::Receiver:status_="SF2 receiver cannot accept the update; original playback continues. Stop/play to apply edits.";break;
            case Sf2PreparedRestore::Error::Donor:status_="SF2 prepared asset no longer matches; original playback continues. Stop/play to reload.";break;
            default:status_="SF2 state import was rolled back; original playback continues. Stop/play to apply edits.";break;
        }
        playbackCompileError_=status_;return true;
    }
    if(retries>3){
        timedPlayback_.reset();status_="Live update delayed; original playback continues. Edit again or stop/play to apply.";return true;
    }
    timedPlayback_=std::move(rejected);timedPlaybackWaitClock_=true;playbackRecompilePending_=true;
    status_="Prepared playback update expired; retrying while original sound continues.";return true;
}
void AppShell::preserveRetiredSourceStates(){
    std::string error;engine_.preserveRetiredSourceStates(history_,document_,error);
    if(!error.empty()){pluginStateUnsaved_=true;playbackCompileError_=error;status_="Outgoing plugin state could not be retained for Undo.";}
}
void AppShell::clearPlaylistLoopPreviewStopped(){
    if(!playlistLoopPreview_)return;
    playlistLoopPreview_->resetStopped();
    preparedDocument_=playlistLoopPreview_->actual();
    playlistLoopPreview_.reset();
}
// If Space interrupts a dense tuning/tempo edit, the live compiler is
// cancelled with the transport. Reuse its worker to prepare only the exact
// stopped score. Receivers, device start and seek stay on the control thread.
static bool sameStoppedPitchInput(const Document &a,const Document &b){
    // Different notes may still use the same clock. Staging the first draft
    // as a *stopped* baseline lets Play splice just the later note changes.
    return a.bpm==b.bpm && a.tempo==b.tempo &&
           a.tempoAutomationEnabled==b.tempoAutomationEnabled &&
           a.tempoOutsideArrangement==b.tempoOutsideArrangement &&
           a.referenceHz==b.referenceHz && a.automation==b.automation &&
           a.channels==b.channels && a.mixer==b.mixer &&
           a.clips.size()==b.clips.size() && a.patterns.size()==b.patterns.size();
}
bool AppShell::prepareStoppedSong(bool playWhenReady){
    if(headlessAudio_ || !device_ || device_->running() || !preparedDocument_ || playing_ || takeRestorePending() ||
       paused_ || enginePreviewing_ || projectAudioLoad_ || addedAudioPending_ || closeApproved_ ||
       patternTransport_ || rollPreview_ || pendingPatternStart_ || auditioning_ || assetPreview_ ||
       recordingOwnsTimeline() || recordingOpen_ || inputSession_ || midiMonitoring() || latencyProbe_ ||
       playbackCompileTicket_ || playbackReady_ || pendingSourceReplay_ || timedPlayback_ ||
       audioExportActive() || !engine_.playbackTimingMatches(device_->sampleRate(),device_->pluginBridgeFrames()))
        return false;
    const auto generation=engine_.playbackGeneration();
    if(stoppedSong_ && stoppedSong_->generation==generation && sameStoppedPitchInput(*stoppedSong_->document,document_)){
        stoppedSong_->playWhenReady|=playWhenReady;
    }else{
        if(!engine_.needsStoppedPitchRebuild(*preparedDocument_,document_))return false;
        try{
            auto score=std::make_shared<const Document>(document_);
            const auto ticket=playbackCompiler_.submitStopped(score,device_->sampleRate());
            stoppedSong_=StoppedSongPreparation{std::move(score),ticket,generation,
                playWhenReady || (stoppedSong_ && stoppedSong_->playWhenReady)};
        }catch(const std::exception &){return false;} // Normal Play can still prepare from scratch.
    }
    if(playWhenReady)status_=L("Preparing playback update...");
    return true;
}
bool AppShell::cancelPendingSongStart(){
    if(!stoppedSong_ || !stoppedSong_->playWhenReady)return false;
    stoppedSong_->playWhenReady=false;
    status_="Stopped.";
    return true;
}
void AppShell::pollStoppedSong(){
    auto ready=playbackCompiler_.take();
    if(!ready)return;
    auto request=std::move(*stoppedSong_);
    stoppedSong_.reset();
    if(request.ticket!=ready->ticket || !preparedDocument_ || !device_ || device_->running() ||
       request.generation!=engine_.playbackGeneration() || playing_ || paused_ || enginePreviewing_ ||
       patternTransport_ || rollPreview_ || pendingPatternStart_ || projectAudioLoad_ || closeApproved_ ||
       recordingOwnsTimeline() || recordingOpen_ || inputSession_ || midiMonitoring() || latencyProbe_ ||
       audioExportActive())return;
    try{
        if(!sameStoppedPitchInput(*request.document,document_)){
            if(!prepareStoppedSong(request.playWhenReady) && request.playWhenReady)play();
            return;
        }
        if(ready->stoppedScore &&
           engine_.playbackTimingMatches(device_->sampleRate(),device_->pluginBridgeFrames()) &&
           engine_.refreshStoppedPlayback(*preparedDocument_,*request.document,ready->stoppedScore.get()))
            preparedDocument_=std::move(request.document);
        // If the draft changed underneath us, Play must use the current
        // document, including edits made while the previous job was busy.
        if(request.playWhenReady)play();
    }catch(const std::exception &e){status_=e.what();}
}
void AppShell::pollPlaybackCompilation(){
    if(stoppedSong_){pollStoppedSong();return;}
    if(loopRangeActivation_ && loopRangeActivation_->token!=engine_.loopModeToken())clearLoopRangeActivation();
    settleMidiLoopPublication();
    if(pendingSourceReplay_ && !engine_.playbackUpdatePending()){
        auto pending=std::move(*pendingSourceReplay_);pendingSourceReplay_.reset();
        if(playing_ && pending.generation==engine_.playbackGeneration()){
            const bool applied=pending.loopPublication->phase()==LoopPlaybackPublication::Phase::Adopted;
            if(applied){preparedDocument_=pending.after;sourceReplayRetries_=0;status_="Playback update applied.";}
            else {
                preparedDocument_=pending.before;
                if(*pending.before==document_){
                    // Undo returned to the graph that is already playing.
                    // An empty compilation would delay a deferred restart.
                    playbackRecompilePending_=false;
                    status_="Playback update applied.";
                }
                else if(pending.rescheduleAfterRestart){
                    // Give the deferred restart the next control visit.
                    playbackRecompilePending_=true;
                    return;
                }
                else if(pending.midiEventsOnly){status_="MIDI event edits will apply on the next playback.";}
                else if(pending.tempoMapOnly){
                    if(pending.loopPublication->phase()==LoopPlaybackPublication::Phase::ObsoleteHistory &&
                       onlyTempoMapChanged(*pending.before,document_) && ++sourceReplayRetries_<=3)
                        playbackRecompilePending_=true;
                    else status_="Tempo edits will apply on the next playback.";
                }
                else if(++sourceReplayRetries_<=3){playbackRecompilePending_=true;status_="Prepared playback update expired; retrying while original sound continues.";}
                else {
                    if(loopRangeActivation_ && loopRangeActivation_->targets(*pending.after))clearLoopRangeActivation();
                    status_="Live update delayed; original playback continues. Edit again or stop/play to apply.";
                }
            }
        }
    }
    if(pluginLoopPreview_){pollPluginLoopPreview();return;}
    if(playlistLoopPreview_){
        if(!loop_)playlistLoopPreview_->restore(playlistLoopPreview_->actual());
        playlistLoopPreview_->pump();
        preparedDocument_=playlistLoopPreview_->actual();
        if(!loop_){
            // Finish observing cancellation or an adoption that won the race.
            // Linear compilation must start from the plan actually in use.
            if(engine_.playbackUpdatePending())return;
            playlistLoopPreview_.reset();
            if(*preparedDocument_!=document_)updatePlaybackAfterEdit(*preparedDocument_,true);
        }else if(!playlistLoopPreview_->error().empty()){
            const auto error=playlistLoopPreview_->error();
            seekBeat_=playbackBeat();stop();
            preparedDocument_.reset();
            status_=error+" Playback stopped; edits retained.";
        }else if(playlistLoopPreview_->settled() && !engine_.playbackUpdatePending()){
            playlistLoopPreview_.reset();
            status_="Playback update applied.";
        }
        return;
    }
    settleTimedPlayback();
    nativeSourceStaging_.pump();
    if(timedPlaybackWaitClock_){
        if(!playing_ || !timedPlayback_){cancelPlaybackCompilation();return;}
        // Rejection/busy flags have been cleared by GUI retirement, but the
        // mailbox still describes the rejected callback until audio publishes
        // again. Never compile an immediate fallback from that stale snapshot.
        const auto clock=engine_.playbackCursorSnapshot();if(!clock || !clock->accepting)return;
        if(!timedPlayback_->packet->replayAvailable(*clock)){
            timedPlayback_.reset();timedPlaybackWaitClock_=false;playbackRecompilePending_=false;
            status_="Live update delayed; original playback continues. Edit again or stop/play to apply.";return;
        }
        timedPlayback_.reset();timedPlaybackWaitClock_=false;
    }
    if(playbackRecompilePending_){
        if(!playing_){cancelPlaybackCompilation();return;}
        if(engine_.playbackUpdatePending() || engine_.programOriginRestartPending() ||
           engine_.effectReplacementPending() || quiescingPluginRestart_ || deferredPluginRestarts_ ||
           (preparedDocument_ && onlyTempoMapChanged(*preparedDocument_,document_) &&
            engine_.linearPlaybackRestartPending()))return;
        playbackRecompilePending_=false;
        if(preparedDocument_)updatePlaybackAfterEdit(*preparedDocument_,true);
    }

    if(auto ready=playbackCompiler_.take())if(ready->ticket==playbackCompileTicket_)playbackReady_=std::move(ready);
    if(!playbackReady_)return;
    if(!playing_ || playbackReady_->generation!=engine_.playbackGeneration() || playbackReady_->ticket!=playbackCompileTicket_){cancelPlaybackCompilation();return;}
    // The take may have gained controller history after the worker started.
    // Apply the same eligibility check at the last point before publication.
    if(playbackReady_->loopBoundary && (!midiTake_ || !midiLoop_ || midiLoopNeedsFullHistory())){
        cancelPlaybackCompilation();
        return;
    }
    auto fail=[&](const char *message){
        playbackReady_.reset();playbackCompileTicket_=0;seekBeat_=playbackBeat();stop();
        if(preparedDocument_ && !AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_))preparedDocument_.reset();
        status_=message;
    };
    const auto deferMidiEvents=[&]{
        playbackReady_.reset();
        playbackCompileTicket_=0;
        status_="MIDI event edits will apply on the next playback.";
    };
    if(playbackReady_->retryMidi){
        if(engine_.playbackUpdatePending())return;
        if(loop_ && playbackReady_->retryAfterLoop){
            const auto &miss=*playbackReady_->retryAfterLoop;
            const auto current=engine_.playbackCursorSnapshot();
            if(!current || (current->loop && current->epoch==miss.epoch &&
                current->transportIteration==miss.transportIteration &&
                current->loopStart==miss.loopStart && current->loopEnd==miss.loopEnd))return;
        }
        const bool loopOverdub=playbackReady_->loopBoundary;
        const bool sourceReplay=playbackReady_->update &&
            (playbackReady_->update->programSourceReplacementMask || playbackReady_->update->hasGuardedNativeUpdate());
        if(sourceReplay){
            if(playbackReady_->update->futureTempoEdit && engine_.linearPlaybackRestartPending())return;
            const auto current=engine_.playbackCursorSnapshot();
            if(current && !current->accepting && (current->mode==PlaybackCursorMode::Playing ||
               current->mode==PlaybackCursorMode::SourceTransition))return;
        }
        playbackReady_.reset();playbackCompileTicket_=0;
        if(sourceReplay && ++sourceReplayRetries_>3){
            status_="Live update delayed; original playback continues. Edit again or stop/play to apply.";
            return;
        }
        if(loopOverdub){
            // Rebuild the staged take from the current capture clock. It is
            // not an edit to the saved document and may now have raw controls.
            midiLoopRequestedEnd_=-1;
            midiLoopRequestedRevision_=UINT64_MAX;
            if(preparedDocument_)updateMidiLoopPlayback();
        }else if(preparedDocument_){
            updatePlaybackAfterEdit(*preparedDocument_,true);
        }
        return;
    }
    const bool tempoEdit=preparedDocument_ && playbackReady_->after && onlyTempoMapChanged(*preparedDocument_,*playbackReady_->after);
    const auto deferTempo=[&]{
        playbackReady_.reset();
        playbackCompileTicket_=0;
        // A time-stretched source may own a non-transferable render history.
        // Preserve the base tempo control's existing beat-resume fallback.
        if(preparedDocument_ && preparedDocument_->bpm!=document_.bpm && !recordingOwnsTimeline()){
            liveBaseTempoDeadline_=std::chrono::steady_clock::now()+std::chrono::milliseconds(90);
            return;
        }
        status_="Tempo edits will apply on the next playback.";
    };
    if(!playbackReady_->error.empty()){
        if(playbackReady_->loopBoundary){
            midiError_=playbackReady_->error;playbackCompileError_=midiError_;
            playbackReady_.reset();playbackCompileTicket_=0;
            status_="Loop update failed; original playback and recording continue.";return;
        }
        if(tempoEdit){deferTempo();return;}
        if(playbackReady_->sourceChange || (playbackReady_->update && playbackReady_->update->hasGuardedNativeUpdate())){
            if(loopRangeActivation_ && playbackReady_->after && loopRangeActivation_->targets(*playbackReady_->after))clearLoopRangeActivation();
            playbackCompileError_=playbackReady_->error;playbackReady_.reset();playbackCompileTicket_=0;
            status_="Source update failed. Original sound continues; edits retained.";return;
        }
        if(playbackReady_->midiEventsOnly){deferMidiEvents();return;}
        const auto error=playbackReady_->error;midiError_=error;
        fail("Playback compilation failed. Playback stopped; edits retained.");return;
    }
    PlaybackQueueResult result;
    const bool tempoAtLoop=tempoEdit && engine_.loopEnabled() && playbackReady_->update && !playbackReady_->update->retimeAtPlayhead;
    const auto packet=playbackReady_->update?playbackReady_->update->sf2Restore:nullptr;
    const bool loopSource=playbackReady_->update && playbackReady_->update->programSourceReplacementMask;
    const bool firstProgramReceiver=playbackReady_->update && playbackReady_->update->createdLoopProgramMask;
    const bool replaySource=playbackReady_->update &&
        (loopSource || playbackReady_->update->hasGuardedNativeUpdate());
    const auto before=preparedDocument_;
    const bool routesOnly=before && playbackReady_->update && !playbackReady_->loopBoundary && !packet && !replaySource &&
        (!playbackReady_->update->outputRoutes.empty() || !playbackReady_->update->auxiliarySources.empty()) &&
        differsOnlyByPluginRoutes(*before,*playbackReady_->after);
    const bool futureMidi=playbackReady_->midiEventsOnly && !replaySource && !packet && playbackReady_->update &&
                          (firstProgramReceiver || playbackReady_->update->futureMidiMask);
    const bool loopSourceEdit=loopSource && playbackReady_->update->loopBoundary;
    const bool sourceHandoff=playbackReady_->update && playbackReady_->update->sourceMask &&
        !playbackReady_->loopBoundary;
    const bool guardedScore=playbackReady_->update && (playbackReady_->update->futureNativeVoiceEvents ||
        packet || (playbackReady_->update->loopRangeEdit && !engine_.hasPreparedProgramSources()));
    std::shared_ptr<LoopPlaybackPublication> sourcePublication;
    try{
        if(replaySource || futureMidi || playbackReady_->loopBoundary){
            playbackReady_->update->futureMidiPublication=futureMidi;
            auto &receipt=playbackReady_->update->loopPublication;
            if(!receipt)receipt=std::make_shared<LoopPlaybackPublication>();
            sourcePublication=receipt;
        }
        if(playbackReady_->update->loopRangeEdit){
            auto &update=*playbackReady_->update;
            const bool wasArming=update.activatesPreparedLoop();
            update.loopActivationToken.reset();
            if(loopRangeActivation_ && loopRangeActivation_->targets(*playbackReady_->after))
                update.loopActivationToken=loopRangeActivation_->token;
            if(update.programLoop && wasArming!=update.activatesPreparedLoop()){
                update.programLoop->reject();
                update.programLoop.reset();
            }
        }
        result=engine_.queueCompiledPlayback(playbackReady_->update,playbackReady_->generation);
    }
    catch(const std::exception &e){
        if(tempoEdit){deferTempo();return;}
        if(loopRangeActivation_ && loopRangeActivation_->targets(*playbackReady_->after))clearLoopRangeActivation();
        playbackCompileError_=e.what();playbackReady_.reset();playbackCompileTicket_=0;status_="Source update failed. Original sound continues; edits retained.";return;
    }
    if(result==PlaybackQueueResult::Busy)return;
    if(result==PlaybackQueueResult::Queued){
        queuedPluginRoutesOnly_=routesOnly;
        sourceHandoffQueued_=sourceHandoff;
        queuedScoreBefore_.reset();queuedScoreAfter_.reset();
        const bool ordinaryScore=!replaySource && !futureMidi && !packet;
        if((ordinaryScore || guardedScore) && !playbackReady_->loopBoundary && before && !sourceHandoff &&
           AudioEngine::sameStoppedPlaybackGraph(*before,*playbackReady_->after)){
            queuedScoreBefore_=before;
            queuedScoreAfter_=playbackReady_->after;
        }
        if(playbackReady_->loopBoundary){
            pendingMidiLoopPublication_=PendingMidiLoopPublication{playbackReady_->after,std::move(sourcePublication),
                playbackReady_->generation,playbackLoopRevision_,playbackLoopEnd_};
        }
        else if(replaySource || futureMidi)pendingSourceReplay_=PendingSourceReplay{before,playbackReady_->after,
            playbackReady_->generation,std::move(sourcePublication),futureMidi,loopSourceEdit,false,tempoEdit};
        else if(packet)timedPlayback_=TimedPlayback{packet,before,playbackReady_->after,playbackReady_->generation};
        else preparedDocument_=playbackReady_->after;
        playbackReady_.reset();
        playbackCompileTicket_=0;
        status_=tempoAtLoop?"Tempo update queued for the next loop.":"Playback update queued.";
        return;
    }
    if(result==PlaybackQueueResult::Stale){playbackReady_->retryMidi=true;return;}
    if(playbackReady_->loopBoundary){
        playbackReady_.reset();playbackCompileTicket_=0;
        midiError_="Loop update exceeds the supported scope; take retained.";
        playbackCompileError_=midiError_;status_="Loop update skipped; original playback and recording continue.";return;
    }
    if(tempoEdit){deferTempo();return;}
    if(replaySource || (playbackReady_->update && playbackReady_->update->replacementBindings)){
        if(loopRangeActivation_ && loopRangeActivation_->targets(*playbackReady_->after))clearLoopRangeActivation();
        playbackReady_.reset();playbackCompileTicket_=0;
        playbackCompileError_="Source replacement is incompatible with the current playback graph or remaining playback time.";
        status_="Source update failed. Original sound continues; edits retained.";
        return;
    }
    if(playbackReady_->midiEventsOnly){deferMidiEvents();return;}
    fail("Playback stopped: live update exceeds the supported scope.");
}
}
