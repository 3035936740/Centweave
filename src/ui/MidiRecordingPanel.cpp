// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/ProjectIO.h"
#include "ui/AppShell.h"
#include "core/MidiSysExProject.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/BuiltinFactory.h"
#include "plugins/PluginInputState.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
namespace cw {
double AppShell::midiRecordingBeat() const {
    if(midiLoop_){const auto beat=midiLoop_->beatAt(engine_.capturePosition());return midiTake_?std::min(beat,midiLoop_->limit(midiTake_->origin())):beat;}
    return TempoMap(document_).beatAt(double(engine_.position()) /
                                      (device_ ? device_->sampleRate() : 48000));
}
void AppShell::startMidiRecording() {
    if (document_.channels.empty()) {status_ = L("No instrument track");return;}
    if (midiTake_)
        return;
    if (!midiInput_ && !headlessAudio_)
        throw std::runtime_error("Connect MIDI input before recording");

    if (pluginTake_ || pluginLoopPreview_ || recordingOpen_ || recorder_ || recordingFuture_.valid() || dragging_ || clipDragging_ ||
        velocityDragging_ || automationDragging_ || rangeDragging_ || mixBefore_)
        throw std::runtime_error("Finish current edit or audio recording first");
    if (playing_ && midiCountInBars_)
        throw std::runtime_error("Stop playback before count-in recording");
    applyQueuedRecordingLoopRange();
    midiLoop_.reset();
    if(loop_){
        midiLoop_.emplace(document_,device_?device_->sampleRate():48000);
        if(playing_ && (engine_.position()<midiLoop_->first || engine_.position()>midiLoop_->last))throw std::runtime_error("Move playback inside the loop range before recording");
        if(!playing_ && (seekBeat_<midiLoop_->start || seekBeat_>=midiLoop_->end)){seekBeat_=midiLoop_->start;paused_=false;}
    }
    // Arm the input before playback so the first captured byte uses the audio clock.
    struct ArmMonitor {
        AppShell &app;
        MidiMonitor previous;
        ~ArmMonitor(){
            if(previous!=MidiMonitor::Explicit)
                app.midiMonitor_=app.midiTake_ || app.midiAudioEngine_?MidiMonitor::Automatic:previous;
        }
    } monitor{*this,std::exchange(midiMonitor_,MidiMonitor::Explicit)};
    std::optional<PluginInputContinuation> continued;
    const auto &source=document_.channels[channelIndex_];
    if((isPluginKind(source.kind)) && !midiHistoryQuarantined_){
        AudioEngine *previous=nullptr;std::size_t previousChannel=0;MiniaudioBackend *previousDevice=nullptr;
        if(midiAudioEngine_ && midiAudioTrack_==source.id){previous=midiAudioEngine_;previousChannel=midiAudioChannel_;previousDevice=previous==&engine_?device_.get():auditionDevice_.get();}
        else if((playing_ || enginePreviewing_) && preparedDocument_ && channelIndex_<preparedDocument_->channels.size() && preparedDocument_->channels[channelIndex_].id==source.id){previous=&engine_;previousChannel=channelIndex_;previousDevice=device_.get();}
        else if(auditioning_ && auditionChannel_==source.id){previous=&auditionEngine_;previousChannel=auditionChannelIndex_;previousDevice=auditionDevice_.get();}
        if(previous && previous->pluginInputSourceMatches(previousChannel,source) && previous->pluginInputParameterEpoch(previousChannel)){
            if(previousDevice && !previousDevice->stop())throw std::runtime_error("Audio stop failed; check device connection.");
            if(midiInput_)midiInput_->setAudioSink(nullptr,nullptr);
            try{
                drainMidiInput();
                continued=previous->capturePluginInputContinuation(previousChannel,true);
                (void)savePluginInputState(source,*continued); // Validate before Play can retire the source session.
            }catch(...){
                if(midiInput_ && midiAudioEngine_)midiInput_->setAudioSink([](void *target,const MidiStampedMessage &m) noexcept {return static_cast<AudioEngine*>(target)->enqueueMidiInput(m);},midiAudioEngine_,midiAudioEpoch_);
                if(previousDevice)previousDevice->start();throw;
            }
        }
    }
    if (!playing_)
        play(midiCountInBars_);
    if (!playing_)
        throw std::runtime_error("No audio device. WAV export is available.");
    // The device owns instrument processing. Freeze it before replaying potentially
    // large pre-record CC histories directly (the live queue holds only 255 events).
    if(device_ && !device_->stop()){
        device_.reset();inputSession_=false;playing_=false;
        throw std::runtime_error("Audio stop failed; check device connection.");
    }
    releaseMidiNotes();
    const auto origin=midiRecordingBeat();
    midiError_.clear();
    midiTakeInputState_.reset();
    try{
        const auto &channel=document_.channels[channelIndex_];
        auto *instrument=engine_.instrument(channelIndex_);
        const bool plugin=isPluginKind(channel.kind);
        const bool pluginExpression=plugin && instrument &&
            (instrument->supportsMpeMasterExpression(false) || instrument->supportsPressure()) &&
            (instrument->supportsMpeMasterExpression(true) || instrument->supportsBrightness());
        // Opaque SysEx can change the receiver state outside the expression scheduler.
        const bool independent=channel.kind=="sf2" || channel.kind=="sampler" || (pluginExpression && !midiRecordSysEx_);
        auto take=std::make_unique<MidiTakeRecorder>(channel.id,origin,independent);
        for(unsigned source=0;source<16;++source){
            take->captureMasterPitch(source,midiPerformance_.masterPitchCents(source),origin);
            if(independent)for(bool brightness:{false,true})
                if(auto value=midiPerformance_.masterExpression(source,brightness))
                    take->captureMasterExpression(source,*value,brightness,origin);
        }
        auto controls=std::make_unique<MidiControlTake>(channel.id,origin,remainingProjectSysExBytes(document_));
        if(plugin){
            if(midiHistoryQuarantined_)throw std::runtime_error("Reconnect MIDI input before recording quarantined plugin history");
            const auto history=pluginInputDeviceHistory(midiControlInput_,midiInputOwner(document_.channels[channelIndex_].id));
            if(continued){
                // releaseMidiNotes/Play may have drained more driver copies since
                // capture. Add only unseen targets; keep host edits in place and
                // never resurrect a previously rejected Program or controller.
                const auto merged=mergePluginInputDeviceHistory(*continued,midiControlInput_.generation(),history);
                engine_.primePluginInputContinuation(channelIndex_,merged,inputPluginPool());
            }else if(engine_.primePluginInputDeviceHistory(channelIndex_,history,midiControlInput_.generation(),{},inputPluginPool()))midiError_="Unavailable historical plugin controls skipped; previous valid sound retained";
            const auto initial=engine_.capturePluginInputContinuation(channelIndex_);
            if(!initial.controls.empty() || initial.origin!=document_.channels[channelIndex_].pluginState)
                midiTakeInputState_=savePluginInputState(document_.channels[channelIndex_],initial);
        }
        else if(instrument)for(unsigned source=0;source<16;++source)instrument->endMidiControls({0,source});
        const auto accepted=engine_.acceptedPluginInputHistory();std::size_t expanded=0;
        const auto owner=midiInputOwner(document_.channels[channelIndex_].id);
        const auto native=midiControlInput_.nativeProjection();const auto &prefix=plugin?midiControlInput_.history():native.history();
        MidiPerformance historyPerformance;
        for(const auto &entry:prefix){
            const auto &message=entry.message;
            if(plugin && entry.consumed){historyPerformance.dispatch(message,[](MidiAction){});continue;}
            if(!entry.consumed && !matchesMidiControlOwner(entry.track,owner)){historyPerformance.dispatch(message,[](MidiAction){});continue;}
            const auto targets=entry.consumed?(1u<<(message.status&15)):(entry.targets?entry.targets:historyPerformance.controllerTargets(message.status&15));
            for(unsigned source=0;source<16;++source)if(targets&(1u<<source)){
                if(!entry.consumed){
                    const bool program=(message.status&240)==192;
                    if(plugin){if(!continued && expanded>=accepted.size())throw std::runtime_error("Plugin input history prefix does not match restored input");++expanded;continue;} // Stored once in the initial state, never duplicated at beat zero.
                    else if(instrument && (program?instrument->supportsMidiProgramChange():instrument->supportsMidiController(message.key))){
                        if(program)if(auto *sf2=dynamic_cast<Sf2Instrument*>(instrument);sf2 && !sf2->hasMidiProgram({0,source},message.key)){
                            midiError_="Unavailable historical Program Change skipped; previous valid sound retained";
                            continue; // This failed request predates the take, not a recorded event.
                        }
                        if(!(program?instrument->programChange({0,source},message.key):instrument->controlChange({0,source},message.key,message.value)))throw std::runtime_error("Failed to restore MIDI channel state before recording");
                    }else midiError_=program?"Program Change retained; this instrument does not support program playback yet":"CC retained; this instrument does not support controller playback yet";
                }
                controls->capture({(message.status&240)|source,message.key,message.value},origin,entry.consumed);
            }
            historyPerformance.dispatch(message,[](MidiAction){});
        }
        if(plugin)for(const auto &entry:native.history())if(entry.consumed){
            const auto &message=entry.message;controls->capture(message,origin,true);
        }
        if(midiControlInput_.hasUnsupportedMpeRaw())midiError_="MPE raw MIDI routing is partial; original input history is retained, member voice lifetimes are not isolated";
        collectMidiSysExErrors(); // Faults already pending before the take belong to the input session.
        midiTakeSysExLoss_=false;
        midiTakeTimingLoss_=false;
        midiTake_=std::move(take);midiControlTake_=std::move(controls);midiTakeSysEx_=midiRecordSysEx_;
    }catch(...){midiTakeInputState_.reset();if(device_)device_->start();throw;}
    midiRecordFrame_ = midiLoop_?engine_.capturePosition():engine_.position();
    midiTakeAdvanceMs_=midiRecordingAdvance(midiConnectedName_,midiConnectedInterface_);
    engine_.setMidiLoopRecording(bool(midiLoop_));
    midiLoopPattern_=newId();midiLoopClip_=newId();midiLoopRevision_=0;midiLoopPublishedRevision_=UINT64_MAX;midiLoopPublishedEnd_=-1;
    midiLoopRequestedEnd_=-1;
    midiLoopRequestedRevision_=UINT64_MAX;
    midiLoopPlaybackDocument_.reset();
    pendingMidiLoopPublication_.reset();
    if(device_)device_->start();
    status_ = "Recording MIDI take";
}
void AppShell::finishMidiRecording(bool keep) {
    if (!midiTake_)
        return;
    detachMidiAudio(true,MidiDrain::FinishTake); // Keep messages whose positions are known.
    // Freeze the callback before observing the final unfolded position.
    if(device_ && !device_->stop()){device_.reset();inputSession_=false;}
    const auto stateBefore=document_;
    bool stateFailed=false;
    try{engine_.captureStates(document_);}catch(const std::exception &e){stateFailed=true;midiError_=e.what();}
    if(!keep){
        const bool looping=bool(midiLoop_),stateChanged=stateBefore!=document_;
        midiTake_.reset();midiControlTake_.reset();midiTakeInputState_.reset();midiLoop_.reset();if(looping)preparedDocument_.reset();stop();changed(stateBefore);
        status_=stateFailed?"MIDI take discarded; plugin state capture failed. Open MIDI input for details.":stateChanged?"MIDI take discarded; current plugin state retained":"MIDI take discarded; project unchanged";return;
    }
    const double beat = midiRecordingBeat(), origin = midiTake_->origin();
    const auto &raw = midiTake_->finish(std::max({beat, origin, midiTake_->latestBeat()}));
    const bool looping=bool(midiLoop_),rawLoop=looping && ((midiControlTake_ && midiControlTake_->hasRaw()) || bool(midiTakeInputState_) || !midiTake_->masterPitch().empty() || !midiTake_->masterExpression().empty());
    // Raw controls must keep their unfolded history: modulo folding would move a
    // later pass's CC to an earlier pass and lose inherited state at the seam.
    const auto notes=looping && !rawLoop?midiLoop_->fold(raw,origin,std::max(beat,midiTake_->latestBeat())):raw;
    auto controls=midiControlTake_?midiControlTake_->events():std::vector<MidiControlEvent>{};
    if(looping && !rawLoop && !controls.empty()){
        const double finish=std::min(midiLoop_->limit(origin),std::max(beat,std::nextafter(midiControlTake_->latestBeat(),std::numeric_limits<double>::infinity())));
        controls=foldMidiControls(controls,origin,midiLoop_->start,midiLoop_->length,finish);
    }
    if (!keep || (notes.empty() && controls.empty() && midiTake_->masterPitch().empty() && midiTake_->masterExpression().empty() && (!midiControlTake_ || midiControlTake_->sysExEvents().empty()))) {
        midiTake_.reset();midiControlTake_.reset();midiTakeInputState_.reset();midiLoop_.reset();
        if(looping)preparedDocument_.reset();
        stop();changed(stateBefore);
        status_=stateFailed?"MIDI take kept; plugin state capture failed. Open MIDI input for details.":
            midiTakeTimingLoss_?"MIDI take is empty. Some events lacked an audio clock position.":
            midiTakeSysExLoss_?"MIDI take is empty. Some SysEx messages could not be recorded.":
            stateBefore!=document_?"MIDI recording empty; current plugin state retained":"MIDI recording empty; project unchanged";
        return;
    }
    auto before = document_, next = document_;
    Pattern pattern;
    pattern.id = looping?midiLoopPattern_:newId();
    pattern.name = std::string(L("MIDI take")) + " " + std::to_string(next.patterns.size() + 1);
    pattern.arrangementOnly = true;
    pattern.notes = notes;
    pattern.midiControls=std::move(controls);
    pattern.masterPitch=midiTake_->masterPitch();
    pattern.masterExpression=midiTake_->masterExpression();
    if(midiTakeInputState_)pattern.pluginInputStates.push_back(*midiTakeInputState_);
    if(midiControlTake_)pattern.midiSysEx=midiControlTake_->sysExEvents();
    if(midiControlTake_)pattern.midiCaptureId=midiControlTake_->captureId();
    Clip clip;
    clip.id = looping?midiLoopClip_:newId();
    clip.patternId = pattern.id;
    clip.channelId = midiTake_->channel();
    clip.start = Beat::fromDouble(looping?midiLoop_->start:origin);
    double length = std::max(1. / 480, beat - origin);
    for (const auto &note : notes)
        length = std::max(length, note.start.value() + note.duration.value());
    for(const auto &event:pattern.midiControls)length=std::max(length,event.at.value()+1./480);
    for(const auto &event:pattern.masterPitch)length=std::max(length,event.at.value()+1./480);
    for(const auto &event:pattern.masterExpression)length=std::max(length,event.at.value()+1./480);
    for(const auto &event:pattern.midiSysEx)length=std::max(length,event.at.value()+1./480);
    clip.length = Beat::fromDouble(looping?midiLoop_->length:length);
    auto track = std::find_if(next.channels.begin(), next.channels.end(),
                              [&](const auto &channel) { return channel.id == clip.channelId; });
    if (track == next.channels.end())
        throw std::runtime_error("Recorded MIDI target track is missing");
    clip.row = int(track - next.channels.begin());
    next.patterns.push_back(std::move(pattern));
    if(rawLoop){
        const double finish=std::min(midiLoop_->limit(origin),origin+length);
        const auto first=std::uint64_t(std::max(0.,std::floor((origin-midiLoop_->start)/midiLoop_->length+1e-9)));
        for(auto pass=first;pass<first+512;++pass){
            const double passStart=midiLoop_->start+double(pass)*midiLoop_->length;
            const double sourceStart=std::max(origin,passStart),sourceEnd=std::min(finish,passStart+midiLoop_->length);
            if(sourceStart>=finish)break;
            if(sourceEnd<=sourceStart)continue;
            auto part=clip;if(pass!=first)part.id=newId();
            part.sourceOffset=Beat::fromDouble(sourceStart-origin);
            part.start=Beat::fromDouble(midiLoop_->start+sourceStart-passStart);
            part.length=Beat::fromDouble(sourceEnd-sourceStart);
            if(part.length.value()>0)next.clips.push_back(std::move(part));
        }
    }else next.clips.push_back(clip);
    validate(next);
    midiTake_.reset();midiControlTake_.reset();midiTakeInputState_.reset();midiLoop_.reset();
    if(looping)preparedDocument_.reset();
    stop();
    document_ = std::move(next);
    patternIndex_ = document_.patterns.size() - 1;
    clipSelection_ = clip.id;
    playlistVisible_ = true;
    changed(before);
    status_ = stateFailed?"MIDI take kept; plugin state capture failed. Open MIDI input for details.":
        midiTakeTimingLoss_?"MIDI take kept. Some events lacked an audio clock position.":
        midiTakeSysExLoss_?"MIDI take kept with missing SysEx messages.":"MIDI take recorded; Undo removes the take";
}
bool AppShell::midiLoopNeedsFullHistory() const {
    const auto &channel=document_.channels[channelIndex_];
    const bool nativeControls=channel.kind=="sf2" || channel.kind=="sampler";
    // Existing and newly staged private pools replay the initial state/source
    // windows. Opaque capture and unknown MPE routing retain the take without
    // publishing it into the current graph.
    if((isPluginKind(channel.kind)) && engine_.supportsPluginLoopPublication(channelIndex_) &&
       !midiTakeSysEx_ && !midiControlInput_.hasUnsupportedMpeRaw() &&
       (!midiControlTake_ || midiControlTake_->sysExEvents().empty()))return false;
    return midiTakeInputState_ || (midiTake_ && !nativeControls && !midiTake_->masterExpression().empty()) ||
           (midiControlTake_ && (!midiControlTake_->sysExEvents().empty() || (midiControlTake_->hasRaw() && !nativeControls))) ||
           (midiTake_ && !midiTake_->masterPitch().empty() && !isBuiltinInstrument(channel));
}
void AppShell::settleMidiLoopPublication(){
    if(!pendingMidiLoopPublication_ || engine_.playbackUpdatePending())return;
    auto pending=std::move(*pendingMidiLoopPublication_);
    pendingMidiLoopPublication_.reset();
    if(!midiTake_ || !midiLoop_ || pending.generation!=engine_.playbackGeneration())return;
    if(pending.receipt->phase()==LoopPlaybackPublication::Phase::Adopted){
        midiLoopPlaybackDocument_=std::move(pending.document);
        midiLoopPublishedEnd_=pending.end;
        midiLoopPublishedRevision_=pending.revision;
    }else if(pending.receipt->phase()!=LoopPlaybackPublication::Phase::Failed &&
             midiLoopRequestedEnd_==pending.end && midiLoopRequestedRevision_==pending.revision){
        // The audio boundary discarded this request. The saved take and the
        // last audible overlay still exist, so the completed pass can retry.
        midiLoopRequestedEnd_=-1;
        midiLoopRequestedRevision_=UINT64_MAX;
    }
}
void AppShell::updateMidiLoopPlayback(){
    if(!midiTake_ || !midiLoop_ || engine_.countInRemaining())return;
    settleMidiLoopPublication();
    // Only histories with an available native or complete plugin-pool path may
    // publish. Unsupported histories remain in the take until Keep.
    if(midiLoopNeedsFullHistory()){
        engine_.deferMidiLoopPublication();
        if(playbackCompileTicket_ || playbackReady_)cancelPlaybackCompilation();
        return;
    }
    if(playbackCompileTicket_ || pendingMidiLoopPublication_)return;
    const auto finish=std::min(midiLoop_->completedEnd(engine_.capturePosition()),midiLoop_->limit(midiTake_->origin()));
    if(finish<=midiTake_->origin() || (finish==midiLoopRequestedEnd_ && midiLoopRequestedRevision_==midiLoopRevision_))return;
    const auto origin=midiTake_->origin();
    auto notes=midiTake_->snapshot(finish);
    auto controls=midiControlTake_?midiControlTake_->snapshot(finish,false):std::vector<MidiControlEvent>{};
    auto pitches=midiTake_->masterPitchSnapshot(finish,false);
    auto expressions=midiTake_->masterExpressionSnapshot(finish);
    if(notes.empty() && controls.empty() && expressions.empty() && pitches.empty())return;
    const bool rawControls=std::any_of(controls.begin(),controls.end(),[](const auto &event){return !event.consumed;});
    Pattern pattern;pattern.id=midiLoopPattern_;pattern.name="MIDI loop overdub";pattern.arrangementOnly=true;
    Clip clip;clip.id=midiLoopClip_;clip.patternId=pattern.id;clip.channelId=midiTake_->channel();
    clip.start=Beat::fromDouble(midiLoop_->start);clip.length=Beat::fromDouble(midiLoop_->length);clip.row=int(channelIndex_);
    const bool unfolded=!pitches.empty() || !expressions.empty() || rawControls || midiTakeInputState_;
    if(!unfolded){
        pattern.notes=midiLoop_->fold(notes,origin,finish);
        if(pattern.notes.empty())return;
    }else{
        // Separate source windows preserve each pass's inherited controller
        // state and prevent later master bends from retuning earlier notes.
        pattern.notes=std::move(notes);
        pattern.midiControls=std::move(controls);
        if(midiControlTake_)pattern.midiCaptureId=midiControlTake_->captureId();
        pattern.masterPitch=std::move(pitches);
        pattern.masterExpression=std::move(expressions);
        if(midiTakeInputState_)pattern.pluginInputStates.push_back(*midiTakeInputState_);
    }
    if(midiLoopPlaybackDocument_ && !midiLoopPlaybackDocument_->patterns.empty() &&
       midiLoopPlaybackDocument_->patterns.back()==pattern){
        // Keep the active receivers and their tails when only the capture
        // clock advanced. A later nonempty pass still uses its real offset.
        midiLoopRequestedEnd_=finish;
        midiLoopRequestedRevision_=midiLoopRevision_;
        return;
    }
    auto next=document_;
    if(!unfolded)next.clips.push_back(std::move(clip));
    else{
        const auto first=std::uint64_t(std::max(0.,std::floor((origin-midiLoop_->start)/midiLoop_->length+1e-9)));
        for(auto pass=first;pass<first+512;++pass){
            const double boundary=midiLoop_->start+double(pass)*midiLoop_->length;
            const double begin=std::max(origin,boundary),end=std::min(finish,boundary+midiLoop_->length);
            if(begin>=finish)break;
            auto window=clip;
            if(pass!=first)window.id+=":"+std::to_string(pass-first);
            window.sourceOffset=Beat::fromDouble(begin-origin);
            window.start=Beat::fromDouble(midiLoop_->start+begin-boundary);
            window.length=Beat::fromDouble(end-begin);
            if(window.length.value()>0)next.clips.push_back(std::move(window));
        }
    }
    next.patterns.push_back(std::move(pattern));
    playbackReady_.reset();playbackLoopEnd_=finish;playbackLoopRevision_=midiLoopRevision_;
    const auto &audible=midiLoopPlaybackDocument_?midiLoopPlaybackDocument_:preparedDocument_;
    playbackCompileTicket_=playbackCompiler_.submit(audible,std::make_shared<const Document>(std::move(next)),engine_.playbackCompileContext(),true);
    midiLoopRequestedEnd_=finish;midiLoopRequestedRevision_=midiLoopRevision_;
}
void AppShell::midiRecordingPanel() {
    if (!midiTake_)
        return;
    const auto inputSound=engine_.liveProgramInputStatus();
    const bool failedInputSound=inputSound && inputSound->failed;
    const float height = (midiLoop_ ? 400.f : 300.f)+(midiError_.empty()?0.f:70.f)+(midiTakeSysEx_?28.f:0.f)+(midiTakeSysExLoss_?44.f:0.f)
        +(midiTakeTimingLoss_?44.f:0.f)+(failedInputSound?100.f:0.f);
    const auto loopEditorHeight=(nextRecordingLoopEditor_?99.f:0.f)+(nextRecordingLoopRange_?55.f:0.f);
    if (g().beginModal("midi-recording", L("Recording MIDI take"), 480, height+28.f+loopEditorHeight)) {
        const auto &t = g().theme();
        Form f(g(), g().windowContent().shrink(14, 10), 150);
        const double rate = device_ ? device_->sampleRate() : 48000;
        char text[128];
        if (engine_.countInRemaining()) {
            std::snprintf(text, sizeof(text), "%s: %.2f s", L("Count-in"), double(engine_.countInRemaining()) / rate);
            f.text(text, t.accent);
            f.dim(L("Count-in keys are ignored; play after the countdown"));
        } else
            f.text(L("Recording MIDI take"), t.red);
        f.valueRow(L("Target track"), document_.channels[channelIndex_].name);
        f.valueRow(L("Recorded notes"), std::to_string(midiTake_->size()));
        f.valueRow(L("Recorded MIDI events"),std::to_string(midiControlTake_?midiControlTake_->events().size():0));
        if(midiTakeSysEx_)f.valueRow(L("Recorded SysEx messages"),std::to_string(midiControlTake_?midiControlTake_->sysExEvents().size():0));
        if(midiTakeSysExLoss_)f.wrapped(L("Some SysEx messages could not be recorded. Keep saves the events received so far."),t.red);
        if(midiTakeTimingLoss_)f.wrapped(L("Some events lacked an audio clock position."),t.red);
        std::snprintf(text, sizeof(text), "%.3f", midiLoop_ ? midiLoop_->start + std::fmod(midiTake_->origin() - midiLoop_->start, midiLoop_->length) : midiTake_->origin());
        f.valueRow(L("Start / beats"), text);
        std::snprintf(text, sizeof(text), "%.3f", midiLoop_ ? TempoMap(document_).beatAt(double(engine_.position()) / rate) : midiRecordingBeat());
        f.valueRow(L("Position / beats"), text);
        if (midiLoop_) {
            std::snprintf(text, sizeof(text), "%.3f - %.3f", midiLoop_->start, midiLoop_->end);
            f.valueRow(L("MIDI loop range"), text);
            std::snprintf(text, sizeof(text), "%.0f", std::min(512., 1 + std::floor((midiRecordingBeat() - midiLoop_->start) / midiLoop_->length + 1e-9) - std::floor((midiTake_->origin() - midiLoop_->start) / midiLoop_->length + 1e-9)));
            f.valueRow(L("Loop pass"), text);
            f.dim(L("Limits: 10 minutes, 512 passes, 8192 input notes; 32768 folded segments."));
            if(midiLoopNeedsFullHistory()){
                f.dim(L("Raw MIDI loop takes are saved on Keep."));
                f.dim(L("New passes play after recording stops."));
            }
            else f.dim(L("Completed passes join playback at a later loop boundary. Held keys stay live; Keep merges the passes into one part."));
            // Keep the loop editor under the pointer while background compilation finishes.
            if (playbackCompileTicket_ || nextRecordingLoopEditor_)
                f.dim(playbackCompileTicket_ ? L("Preparing playback update...") : " ");
        }
        f.dim(L("Pedals are recorded as note length; latency is not calibrated."));
        recordingLoopRangeControls(f);
        try {
            if(failedInputSound){
                f.wrapped(L(inputSound->reason.empty()?"Live Program input failed; reconnect input to recover":inputSound->reason.c_str()),t.red);
                if(f.button(L("Keep take and repair MIDI events"),gui::ButtonStyle::Danger)){
                    finishMidiRecording(true);
                    // Preserve the device journal, but never replay its failed
                    // command into a repaired project or keyboard audition.
                    midiInput_.reset();midiPendingPort_=nullptr;midiPendingShort_.reset();midiPendingSysEx_.reset();midiConnectedName_.clear();
                    midiConnectedInterface_.clear();
                    midiPerformance_.resetInput([](MidiAction){});midiHistoryQuarantined_=true;
                    midiEventError_=inputSound->reason.empty()?"Live Program input failed; reconnect input to recover":inputSound->reason;
                    midiError_.clear();
                    // Treat this as an editable MIDI request failure. The
                    // original plugin preset and raw recorded events survive.
                    preparedDocument_.reset();pluginFailure_=true;nativeMidiFailure_=true;midiEventsOpen_=true;
                    status_="MIDI take kept. Repair the events and retry playback.";
                }
            }
            if(!midiTake_) {g().endModal();return;}
            if (f.button(L("Stop and keep MIDI take"), gui::ButtonStyle::Accent))
                finishMidiRecording(true);
            f.sameLine();
            if (midiTake_ && f.button(L("Discard MIDI take")))
                finishMidiRecording(false);
        } catch (const std::exception &e) {
            midiError_ = e.what();
        }
        if (!midiError_.empty())
            f.wrapped(L(midiError_.c_str()), t.red);
    }
    g().endModal();
}
} // namespace cw
