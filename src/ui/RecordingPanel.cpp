// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "core/PatternEdit.h"
#include "core/InstrumentNames.h"
#include "core/AudioLoopRecording.h"
#include "core/AudioPunchRecording.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include "engine/RecordingAlignment.h"
#include "platform/FileDialogs.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
namespace cw {
void AppShell::confirmRecordingAdded(const std::filesystem::path &wav){
    recoveryWriter_.flush();const auto error=recoveryWriter_.takeError();if(!error.empty())throw std::runtime_error(error);
    const auto journal=recordingJournalPath(wav);if(std::filesystem::exists(journal))acknowledgeRecording(journal);
}
void AppShell::importLoopRecordedTake(const std::filesystem::path &wav,const RecordingLoopOrigin &loop,unsigned rate,std::int64_t advance,const std::filesystem::path &snapshotPath){
    if(document_.channels.size()>=32)throw std::runtime_error("32 instrument channel limit");
    const auto info=SampleAsset::inspect(wav);
    if(info.sampleRate!=rate)throw std::runtime_error("Loop recording sample rate does not match its checkpoint");
    const auto snapshot=loadProject(snapshotPath);
    auto takes=splitRecordedAudioLoop(snapshot,loop,rate,info.frames,advance);
    auto next=document_;Channel channel;channel.id=newId();channel.name=uniqueInstrumentName(next.channels, pathToUtf8(wav.stem()));channel.kind="sampler";channel.asset=pathToUtf8(wav);
    channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
    channel.mixer=std::min(int(next.channels.size()+1),int(next.mixer.size()-1));channel.recordedTakes=std::move(takes);
    next.channels.push_back(std::move(channel));const auto index=next.channels.size()-1;
    selectRecordedAudioTake(next,index,next.channels.back().recordedTakes->selected);
    next.patterns.back().arrangementOnly = true;
    bindAudioClipChannel(next.patterns.back(),next.channels[index].id);
    validate(next);
    stop();const auto before=document_;document_=std::move(next);channelIndex_=index;
    const auto &pattern=document_.channels[index].recordedTakes->patternId;
    patternIndex_=std::find_if(document_.patterns.begin(),document_.patterns.end(),[&](const auto &p){return p.id==pattern;})-document_.patterns.begin();
    changed(before);openChannelSettings();playlistVisible_=true;
}
void AppShell::importPunchRecordedTake(const std::filesystem::path &wav,const RecordingPunchOrigin &origin,unsigned rate,std::int64_t advance,std::span<const std::uint64_t> boundaries,const std::filesystem::path &snapshotPath){
    const auto info=SampleAsset::inspect(wav);if(info.sampleRate!=rate)throw std::runtime_error("Punch recording sample rate does not match its checkpoint");
    const auto snapshot=loadProject(snapshotPath);
    auto next=addRecordedPunchTrack(document_,snapshot,origin,rate,info.frames,advance,boundaries,pathToUtf8(wav),pathToUtf8(wav.stem()));
    for(std::size_t i = document_.patterns.size(); i < next.patterns.size(); ++i) {
        next.patterns[i].arrangementOnly = true;
        bindAudioClipChannel(next.patterns[i],next.channels.back().id);
    }
    stop();const auto before=document_;document_=std::move(next);channelIndex_=document_.channels.size()-1;patternIndex_=document_.patterns.size()-1;
    changed(before);playlistVisible_=true;
}
void AppShell::importRecordedTake(const std::filesystem::path &wav,double fallbackBeat){
    const auto journal=recordingJournalPath(wav);
    if(std::filesystem::exists(journal)){
        const auto take=readRecordingTake(journal);
        if(take.punch){importPunchRecordedTake(wav,*take.punch,take.rate,take.compensationFrames,take.punchBoundaries,take.snapshot);return;}
        if(take.loop){importLoopRecordedTake(wav,*take.loop,take.rate,take.compensationFrames,take.snapshot);return;}
        if(take.placementSpecified){importAudioClips({&wav,1},take.beat,take.sourceOffsetSeconds,/*recordedTake=*/true);return;}
    }
    importAudioClips({&wav,1},fallbackBeat,0,/*recordedTake=*/true);
}
bool AppShell::recordingDeviceInterrupted() const {
    return !headlessAudio_ && !captureDevice_ &&
           (!device_ || !device_->duplex() || !device_->running() || device_->deviceEvents().streamDisrupted());
}
void AppShell::finishRecording(bool immediate,bool deviceInterrupted) {
    if (!recorder_)
        return;
    auto *input=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
    deviceInterrupted=deviceInterrupted || recordingDeviceInterrupted();
    if(!immediate && !deviceInterrupted && !recordingPunchActive_ && recorder_->accepting() && input && input->requestPostroll()){
        recordingPostroll_=true;status_="Capturing latency post-roll...";return;
    }
    const bool incompleteTail=recorder_->accepting() && !recordingPunchActive_ && recordingPostrollFrames_>0;
    const bool cancelledBeforePunch=recordingPunchActive_ && input && recorder_->frames()==0;
    if (captureDevice_)
        captureDevice_->stop();
    captureDevice_.reset();
    AudioDeviceEvents::Snapshot deviceEvents;
    unsigned nativeRate=0;
    if(device_ && device_->duplex()){
        const bool stopped=device_->stop();
        deviceEvents=device_->deviceEvents();
        nativeRate=device_->nativeInputSampleRate();
        deviceInterrupted=deviceInterrupted || !stopped || deviceEvents.streamDisrupted();
        if(!stopped)device_.reset();
        else device_->attachRecorder(nullptr);
    }
    if(headlessInput_)headlessInput_->attachRecorder(nullptr);
    auto recorder = std::move(recorder_);
    recordingPlayback_ = false;recordingPunchActive_=recordingPostroll_=false;recordingPostrollFrames_=0;
    stop();
    seekBeat_ = recordingBeat_;
    if(deviceInterrupted)recordingReturnInput_=false;
    if(!recordingReturnInput_)try{closeInputSession();}catch(const std::exception &e){inputError_=e.what();}
    recordingFuture_ = std::async(std::launch::async, [recorder = std::move(recorder),cancelledBeforePunch,incompleteTail,deviceInterrupted,deviceEvents,nativeRate]() mutable {
        RecordingResult result;result.cancelledBeforePunch=cancelledBeforePunch;
        result.captureDiscontinuities=deviceEvents.captureDiscontinuities;
        result.captureGapFrames=deviceEvents.captureGapFrames;
        result.captureNativeRate=nativeRate;
        const auto captureGap=deviceEvents.captureDiscontinuities
            ? std::optional(RecordingCaptureGap{nativeRate,deviceEvents.captureGapFrames}) : std::nullopt;
        const auto interruption=deviceInterrupted || captureGap
            ? std::optional(RecordingDeviceInterruption{captureGap}) : std::nullopt;
        try { recorder->finish(interruption); } catch (const std::exception &e) { result.error=e.what(); }
        result.frames=recorder->frames();
        result.dropped=recorder->droppedFrames();
        result.paddedInput=recorder->paddedInputFrames();
        if(result.error.empty()){
            if(deviceInterrupted)result.error="Audio device interrupted the recording. WAV retained for review.";
            else if(incompleteTail)result.error="Recording stopped before latency post-roll completed; WAV retained.";
            else if(result.paddedInput)result.error="Missing audio input was filled with silence. WAV retained for review.";
        }
        recorder.reset();
        return result;
    });
    status_="Finishing recording...";
}
void AppShell::recordingPanel() {
    if (recordingFuture_.valid() &&
        recordingFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            recordingResult_ = recordingFuture_.get();
            recordingPartial_ = true;
            if (!recordingResult_.error.empty())
                throw std::runtime_error(recordingResult_.error);
            if(recordingResult_.cancelledBeforePunch && !recordingResult_.frames){
                acknowledgeRecording(recordingJournalPath(recordingPath_));recordingPartial_=false;
                status_="Punch recording cancelled before capturing input; files retained.";
            }else {
            if (recordingResult_.frames < 2)
                throw std::runtime_error("Recording is empty");
            importRecordedTake(recordingPath_, recordingBeat_);
            recordingPartial_ = false;
            playlistVisible_ = true;
            status_ = std::string(L("Recorded WAV: ")) + pathToUtf8(recordingPath_);
            try{confirmRecordingAdded(recordingPath_);}catch(const std::exception &e){recordingError_=std::string(L("Take added; checkpoint kept: "))+e.what();}
            }
        } catch (const std::exception &e) {
            recordingError_ = std::string(L(e.what())) + "\n" + pathToUtf8(recordingPath_);
        }
    }
    if(recordingReturnInput_ && !recorder_ && !recordingFuture_.valid()){
        recordingReturnInput_=false;
        try{startInputSession(nullptr,false);}catch(const std::exception &e){inputError_=e.what();}
    }
    if(recorder_){const auto *bridge=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
        if(bridge && bridge->recordingPhase()==RecordingPhase::Postroll)recordingPostroll_=true;}
    if(recorder_ && recordingDeviceInterrupted())
        finishRecording(true,true);
    else if(recorder_ && !recorder_->accepting())
        finishRecording();
    auto f = dialog("recording", L("Record audio"), recordingOpen_, 540);
    if (f) {
    const auto guideAction=[&](std::string_view action) {
        if(!guide_.open || guide_.wanted!=action)return;
        const auto button=f->lastRect();
        if(button.intersect(g().clip()).h>=button.h-1)guideMark(action,button);
        else if(button.bottom()>g().clip().bottom()) {
            guide_.avoid=g().windowContent();
            guide_.prompt="Scroll down in Record audio to see the recording controls.";
        }
    };
    if(!recorder_)f->warning(L("Close this window before using Play, Space or PAT / SONG."));
    if(guide_.open && guide_.lesson!="record-take") {
        guide_.beforeRecording=guide_.wanted;
        guide_.wanted=recorder_?"record-stop":"record-close";
        guide_.target={};guide_.layer=nullptr;
    }
    const auto &t = g().theme();
    auto showPaddedInput=[&](std::uint64_t frames){
        if(!frames)return;
        char text[128];
        std::snprintf(text,sizeof(text),L("Missing input frames filled with silence: %llu"),static_cast<unsigned long long>(frames));
        f->warning(text);
    };
    f->dim(L(recordingManualPunchEnabled_?"Transport continues between punches. Mark regions while recording; the full dry WAV is retained.":recordingPunchEnabled_?"Only input in the Punch range is saved at its available target beat. WAV capture stays dry.":"Creates a new audio track at the starting playhead. WAV capture stays dry; monitoring uses the Mixer."));
    if(recordingPunchEnabled_){char text[96];std::snprintf(text,sizeof(text),"%.6f - %.6f",punchInBeat_,punchOutBeat_);f->valueRow(L("Punch In / Out"),text);}
    const bool active = bool(recorder_) || recordingFuture_.valid();
    // Resolve the retained take first; input setup is not actionable until it is handled.
    if(!recordingPartial_ && !active){
        f->heading(L("Input"));
        audioInputControls(*f, recordingError_);
        f->heading(L("Take"));
        f->pushDisabled(recordingPunchEnabled_ || recordingLoopEnabled_ || recordingManualPunchEnabled_);
        f->checkbox(L("Play accompaniment while recording"), recordingAccompaniment_);
        f->popDisabled();
        if(f->checkbox(L("Loop audio takes"),recordingLoopEnabled_) && recordingLoopEnabled_){recordingPunchEnabled_=recordingManualPunchEnabled_=false;recordingAccompaniment_=true;}
        if(recordingLoopEnabled_){
            recordingAccompaniment_=true;
            f->dim(L("Record from loop start. Keep each pass in one WAV and choose a take in channel settings. Up to 512 passes."));
            if(!document_.loopRange)f->warning(L("Set a loop range before loop audio recording"));
        }
        if(f->checkbox(L("Punch In / Out"),recordingPunchEnabled_) && recordingPunchEnabled_){recordingLoopEnabled_=recordingManualPunchEnabled_=false;recordingAccompaniment_=true;loop_=false;engine_.setLoop(false);}
        if(f->checkbox(L("Manual Punch In / Out"),recordingManualPunchEnabled_) && recordingManualPunchEnabled_){recordingLoopEnabled_=recordingPunchEnabled_=false;recordingAccompaniment_=true;loop_=false;engine_.setLoop(false);}
        if(recordingPunchEnabled_){
            recordingAccompaniment_=true;
            f->number(L("Punch In (quarter-note beat, zero-based)"),punchInBeat_,0,1000000,.25,"%.6f");
            f->number(L("Punch Out (quarter-note beat, zero-based)"),punchOutBeat_,0,1000000,.25,"%.6f");
            f->pushDisabled(!document_.loopRange);
            if(f->button(L("Use loop range for Punch"))){punchInBeat_=document_.loopStart.value();punchOutBeat_=document_.loopEnd.value();}
            f->popDisabled();
            f->dim(L("Linear playback starts at the playhead. Only the Punch range is saved; playback stops after the compensated Punch Out."));
        }
        f->dim(L(recordingLoopEnabled_?"Matching saved latency is applied to every loop pass.":"Accompaniment requires loop off. Matching saved latency is applied at recording start."));
        f->integer(L("Maximum seconds"), recordingSeconds_, 1, int(std::min(300u, 33554432u / audioSettings_.sampleRate)));
        char rate[64];
        std::snprintf(rate, sizeof(rate), L("Recording rate: %u Hz"), audioSettings_.sampleRate);
        f->text(rate, t.textDim);
        f->heading(L("Monitoring"));
        inputMonitorControls(*f);
        if(f->button(L("Input monitoring..."))){showPanel("input-monitor",inputPanelOpen_);recordingOpen_=false;}
    }
    if(active)inputMonitorControls(*f);
    f->separator();
    f->pushDisabled(active);
    if(f->button(L("Find unfinished recordings"))){showPanel("recording-recovery",recordingRecoveryOpen_);refreshRecordingRecovery();recordingOpen_=false;}
    f->popDisabled();
    f->sameLine();
    if (f->button(L("Open recording folder"))) {
        try {
            auto folder=storageDirectory(StorageLocation::Recordings);
            std::filesystem::create_directories(folder);
            if (!headlessAudio_) openFolder(folder);
        } catch(const std::exception &e) { recordingError_=L(e.what()); }
    }
    if (!recordingPath_.empty()) {
        f->sameLine();
        if (f->button(L("Copy recording path"))) {
            g().setClipboard(pathToUtf8(recordingPath_));
            status_=L("Recording path copied.");
        }
        f->wrapped(pathToUtf8(recordingPath_), t.textDim);
    }
    if (recorder_) {
        f->text(L(recordingPostroll_?"Capturing latency post-roll...":"Space ends recording and adds the take."), t.red);
        const auto *input=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
        char text[128];
        if (const auto advance=recorder_->compensationFrames(); advance!=0) {
            std::snprintf(text,sizeof(text),"%s %+.3f ms (%+lld %s)",
                          L("Applied recording compensation"),1000.*advance/recorder_->sampleRate(),
                          static_cast<long long>(advance),L("frames"));
            f->text(text);
        }
        if(recordingPunchActive_ && input){
            if(input->recordingPhase()==RecordingPhase::Waiting){
                const auto window=input->recordingWindow();const auto at=input->recordingPosition();
                std::snprintf(text,sizeof(text),"%s: %.3f s",L("Waiting for Punch In"),double(window.first-std::min(window.first,at))/recordingRate_);
                f->text(text, t.accent);
            }else f->text(L("Punch capture active"), t.red);
        }
        if(recorder_->manualPunch()){
            f->text(L(recorder_->punchOpen()?"Punch capture active":"Punch armed; waiting for Punch In"),recorder_->punchOpen()?t.red:t.accent);
            f->valueRow(L("Punch regions"),std::to_string(recorder_->punchSegments()));
            f->pushDisabled(recorder_->punchPending() || recordingPostroll_ || !recorder_->accepting() || (!recorder_->punchOpen() && recorder_->punchSegments()>=512));
            if(f->button(L(recorder_->punchOpen()?"Punch Out":"Punch In"),gui::ButtonStyle::Accent)){
                if(!recorder_->requestPunch(!recorder_->punchOpen()))status_=L("Punch request was not accepted; try after the current callback.");
            }
            f->popDisabled();
            if(recorder_->punchPending())f->dim(L("Waiting for the audio callback to confirm the Punch boundary."));
            if(recorder_->punchSegments()>=512 && !recorder_->punchOpen())f->warning(L("512 Punch regions reached. Stop and add the recording."));
        }
        if(recordingLoop_){
            const auto pass=std::min<std::uint64_t>(512,recorder_->frames()/recordingLoop_->frames+1);
            f->valueRow(L("Recording pass"),std::to_string(pass));
        }
        const double seconds = double(recorder_->frames()) / recordingRate_;
        std::snprintf(text,sizeof(text),L("Recording: %.2f seconds"), seconds);f->text(text);
        std::snprintf(text,sizeof(text),L("Dropped frames: %llu"), static_cast<unsigned long long>(recorder_->droppedFrames()));f->text(text);
        std::snprintf(text,sizeof(text),"%s: %.2f s",L("Recovery checkpoint"),double(recorder_->checkpointedFrames())/recordingRate_);f->text(text);
        showPaddedInput(recorder_->paddedInputFrames());
        if(!recorder_->recoveryHealthy())f->warning(L("Recording continues, but checkpoint updates failed. Keep the WAV after stopping."));
        const float peak=std::clamp(input?input->peak():recorder_->peak(), 0.f, 1.f);
        g().meter(f->row(12),peak,peak,false);
        if(recordingPostroll_)f->dim(L("New accompaniment notes have stopped. Input continues for the saved positive latency compensation."));
        recordingLoopRangeControls(*f);
        if (f->button(L(recordingPostroll_?"Stop immediately; keep partial WAV":"Stop and add take"), gui::ButtonStyle::Danger))
            finishRecording(recordingPostroll_);
        guideAction("record-stop");
    } else if (recordingFuture_.valid()) {
        f->text(L("Finishing recording..."), t.accent);
    } else {
        if (!recordingError_.empty())
            f->text(recordingError_, t.red);
        if (recordingPartial_) {
            char text[128];
            std::snprintf(text,sizeof(text),L("Captured frames: %llu; dropped frames: %llu"),static_cast<unsigned long long>(recordingResult_.frames),static_cast<unsigned long long>(recordingResult_.dropped));
            f->text(text);
            showPaddedInput(recordingResult_.paddedInput);
            if(recordingResult_.captureDiscontinuities){
                const auto gap=recordingResult_.captureGapFrames;
                const auto rate=recordingResult_.captureNativeRate;
                if(gap && rate){
                    std::snprintf(text,sizeof(text),L("First device capture gap: %llu frames at %u Hz"),
                                  static_cast<unsigned long long>(*gap),rate);
                    f->warning(text);
                }else f->warning(L("The device reported a capture discontinuity without a reliable gap size."));
            }
            f->warning(L("Partial recording may be incomplete. Preview the retained WAV before using it."));
            f->pushDisabled(document_.channels.size() >= 32 || recordingResult_.frames < 2);
            if (f->button(L("Add retained recording"))) {
                try {
                    importRecordedTake(recordingPath_, recordingBeat_);
                    playlistVisible_=true;
                    recordingPartial_=false;
                    recordingError_.clear();
                    status_=L("Retained recording added; verify its audio.");
                    try{confirmRecordingAdded(recordingPath_);}catch(const std::exception &e){recordingError_=std::string(L("Take added; checkpoint kept: "))+e.what();}
                } catch (const std::exception &e) {
                    recordingError_=std::string(L(e.what()))+"\n"+pathToUtf8(recordingPath_);
                }
            }
            f->popDisabled();
            f->sameLine();
            if (f->button(L("Keep file only"))) {try{acknowledgeRecording(recordingJournalPath(recordingPath_));recordingPartial_=false;recordingError_.clear();}catch(const std::exception &e){recordingError_=L(e.what());} }
        }
        f->pushDisabled(document_.channels.size() >= 32 || recordingPartial_);
        if (f->button(L("Start recording"), gui::ButtonStyle::Danger)) {
            try {
                if(latencyProbe_ || latencyFuture_.valid())throw std::runtime_error("Finish latency calibration first");
                if(recordingPunchEnabled_ && (!std::isfinite(punchInBeat_) || !std::isfinite(punchOutBeat_) || punchInBeat_<0 || punchOutBeat_<=punchInBeat_ || punchOutBeat_>1000000))throw std::runtime_error("Invalid punch recording range");
                if (document_.channels.size() >= 32)
                    throw std::runtime_error("32 instrument channel limit");
                if (recordingAccompaniment_ && loop_ && !recordingLoopEnabled_)
                    throw std::runtime_error("Turn loop off before recording accompaniment");
                if (midiTake_ || pluginTake_ || pluginLoopPreview_)
                    throw std::runtime_error("Finish MIDI recording first");
                std::filesystem::create_directories(storageDirectory(StorageLocation::Recordings));
                recordingPath_ = storageDirectory(StorageLocation::Recordings) / ("Take-" + newId() + ".wav");
                recordingRate_ = audioSettings_.sampleRate;
                recordingLoop_.reset();
                if(recordingLoopEnabled_){recordingLoop_=compileAudioRecordingLoop(document_,recordingRate_);recordingAccompaniment_=true;}
                recordingBeat_ = recordingLoop_?recordingLoop_->startBeat:playbackBeat();
                capturePluginStates();stop();seekBeat_=recordingBeat_;if(recordingLoop_)loop_=true;
                auto snapshot=recordingPath_;snapshot+=".project.cwv";saveProject(document_,snapshot,base_);
                recordingReturnInput_=inputSession_;
                startInputSession(nullptr,recordingAccompaniment_,false);
                recordingRate_=unsigned(engine_.playbackCompileContext().rate);
                const auto key=preparedLatencyDeviceKey();
                if(!key && device_ && device_->deviceEvents().streamDisrupted())
                    throw std::runtime_error("Audio input changed before recording. Prepare it again.");
                const auto *profile=key ? findLatencyProfile(latencyProfiles_,*key) : nullptr;
                const auto hardware=profile && profile->enabled ? profile->advanceFrames : 0;
                const auto advance=hardware+(recordingAccompaniment_?std::int64_t(engine_.latencyFrames()):0);
                auto maximum=std::uint64_t(recordingRate_)*recordingSeconds_;
                RecordingWindow window;RecordingPostroll postroll;
                const auto manualPunch=recordingManualPunchEnabled_?std::optional<RecordingPunchOrigin>(RecordingPunchOrigin{engine_.position()}):std::nullopt;
                const bool ordinaryAccompaniment=recordingAccompaniment_ && !recordingLoop_ && !recordingPunchEnabled_ && !manualPunch;
                // Use the armed transport frame, including seek rounding, before audio starts.
                auto placement=ordinaryAccompaniment
                    ?recordingPlacementAtFrame(TempoMap(document_),engine_.position(),recordingRate_,advance)
                    :recordingPlacement(document_,recordingBeat_,recordingRate_,advance);
                if(recordingLoop_){
                    recordingLoop_=compileAudioRecordingLoop(document_,recordingRate_);
                    const auto tail=std::uint64_t(std::max<std::int64_t>(0,advance));
                    if(tail>33554432 || maximum>33554432-tail)throw std::runtime_error("Recording duration plus latency post-roll exceeds the frame limit");
                    maximum=loopRecordingLimit(*recordingLoop_,advance,maximum+tail);
                    if(maximum<=tail+1)throw std::runtime_error("Loop recording is too short after compensation");
                    if(tail){postroll={maximum-tail,tail};window.last=maximum;}
                    placement={recordingLoop_->startBeat,0};
                    engine_.setLoop(true);
                    engine_.seek(recordingLoop_->firstFrame,
                                 device_?device_->playbackServiceFrames():audioSettings_.bufferFrames);
                }else if(recordingPunchEnabled_){
                    const auto punch=compilePunchRecording(document_,recordingRate_,engine_.position(),punchInBeat_,punchOutBeat_,advance,maximum);
                    window=punch.window;maximum=punch.frames;placement={punch.beat,0};
                }else if(advance>0){
                    const auto tail=std::uint64_t(advance);
                    if(maximum>33554432 || tail>33554432-maximum)throw std::runtime_error("Recording duration plus latency post-roll exceeds the frame limit");
                    postroll={maximum,tail};maximum+=tail;window.last=maximum;
                }
                if(manualPunch)placement={TempoMap(document_).beatAt(double(manualPunch->playbackStartFrame)/recordingRate_),0};
                auto recorder = std::make_unique<AudioRecorder>(
                    recordingPath_, recordingRate_, unsigned(recordingChannels_),
                    maximum,262144,RecordingOrigin{placement.beat,pathToUtf8(snapshot.filename()),placement.sourceOffsetSeconds,advance,
                        ordinaryAccompaniment || recordingPunchEnabled_ || bool(recordingLoop_) || bool(manualPunch),recordingLoop_,manualPunch});
                if(device_)device_->attachRecorder(recorder.get(),window,postroll);else headlessInput_->attachRecorder(recorder.get(),window,postroll);
                try{if(device_)device_->start();}catch(...){device_.reset();headlessInput_.reset();throw;}
                inputRunning_=true;playing_=recordingAccompaniment_;enginePreviewing_=!recordingAccompaniment_;
                recordingPlayback_=recordingAccompaniment_;recordingPunchActive_=recordingPunchEnabled_;recordingPostroll_=false;recordingPostrollFrames_=postroll.frames;
                recorder_ = std::move(recorder);
                recordingResult_ = {};
                recordingError_.clear();
                status_=recordingPunchActive_?"Punch recording running.":"Recording audio input.";
            } catch (const std::exception &e) {
                recordingPlayback_=recordingPunchActive_=recordingPostroll_=false;inputRunning_=false;playing_=false;enginePreviewing_=false;
                seekBeat_=recordingBeat_;
                recordingError_ = L(e.what());
                if(!recordingReturnInput_ && inputSession_)try{closeInputSession();}catch(const std::exception &closeError){inputError_=closeError.what();}
            }
        }
        f->popDisabled();
        f->sameLine();
        guideAction("record-start");
        if (f->button(L("Close")))
            recordingOpen_ = false;
        if(guide_.open && guide_.wanted=="record-close"){
            // The saved take and recovery actions can push Close below the fold.
            const auto close=f->lastRect();
            if(close.intersect(g().clip()).h>=close.h-1)guideMark("record-close",close);
            else {
                guideCloseButton(dialogRects_.at("recording"));
                guide_.prompt="Close this window before using Play, Space or PAT / SONG.";
            }
        }
    }
    }
    endDialog("recording", f);
}
void AppShell::openRecording() {
    if (!recordingPartial_) recordingError_.clear();
    inputDevices_.clear();
    try {
        if (!headlessAudio_)
            inputDevices_ = MiniaudioBackend::inputs();
    } catch (const std::exception &e) {
        recordingError_ = L(e.what());
    }
    showPanel("recording",recordingOpen_);
}
} // namespace cw
