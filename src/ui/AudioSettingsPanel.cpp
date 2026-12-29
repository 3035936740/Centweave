// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/PluginFormat.h"
#include <fstream>
#include <cstdio>
#include <iomanip>
#include "platform/Process.h"
namespace cw {
void AppShell::pollSystemAudioOutput() {
#ifdef _WIN32
    if(headlessAudio_ || !audioSettings_.outputId.empty() || recordingOwnsTimeline() || latencyProbe_ ||
       quiescingPluginRestart_ || deferredPluginRestarts_ || engine_.effectReplacementPending() ||
       engine_.effectControlEditPending() || engine_.programOriginRestartPending() || liveSourceRestartPending_)return;
    const auto now=std::chrono::steady_clock::now();
    if(now<nextSystemAudioCheck_)return;
    nextSystemAudioCheck_=now+std::chrono::milliseconds(500);

    try {
        const auto loopPreview=auditioning_ && auditionEngine_.loopEnabled()?rollPreview_:std::nullopt;
        if(assetPreview_ && assetPreview_->device && assetPreview_->device->systemDefaultOutputChanged())
            stopAssetPreview();
        if(device_ && device_->systemDefaultOutputChanged()) {
            const bool resumeSong=playing_, resumePreview=enginePreviewing_, wasPaused=paused_;
            const bool duplex=device_->duplex();
            std::optional<AudioInputSettings> input;
            if(duplex)input=AudioInputSettings{device_->inputEndpoint(),unsigned(recordingChannels_)};
            auto next=std::make_unique<MiniaudioBackend>(engine_,audioSettings_,input);
            const auto oldRate=device_->sampleRate();
            const bool sameTiming=next->sampleRate()==oldRate && next->pluginBridgeFrames()==device_->pluginBridgeFrames();
            if(sameTiming && device_->stop()) {
                if(resumeSong || resumePreview) {
                    try {next->start();}
                    catch(...) {device_->start();throw;}
                }
                device_=std::move(next);
            } else {
                const auto timeline=preparedDocument_;
                std::uint64_t frame=0;
                stop(&frame,StopReason::ProjectSnapshot);
                if(resumeSong || wasPaused)rememberStoppedPlayback(frame,oldRate,timeline?*timeline:document_);
                engine_.captureStates(document_,false,nullptr,true);
                preparedDocument_.reset();
                device_=std::move(next);
                inputSession_=duplex;
                if(duplex)engine_.setInputMonitor(monitorEnabled_,monitorRoute_,monitorDb_);
                if(resumeSong)play();
                else if(resumePreview) {
                    if(duplex)startInputSession(nullptr,false);
                    else ensurePluginPreview();
                }
            }
            status_=L("Switched to the Windows default audio output.");
        }
        if(auditionDevice_ && auditionDevice_->systemDefaultOutputChanged()) {
            auto next=std::make_unique<MiniaudioBackend>(auditionEngine_,audioSettings_);
            const bool sameTiming=next->sampleRate()==auditionDevice_->sampleRate() &&
                next->pluginBridgeFrames()==auditionDevice_->pluginBridgeFrames();
            const bool stopped=auditionDevice_->stop();
            if(stopped && sameTiming && auditioning_) {
                try {next->start();}
                catch(...) {auditionDevice_->start();throw;}
            } else if(!stopped || !sameTiming) {
                if(!stopped)auditionDevice_.reset(); // Join before returning a borrowed source.
                if(patternSourceMask_ || !patternPluginEditors_.empty())stop(nullptr,StopReason::ProjectSnapshot);
                else{
                    if(midiAudioEngine_==&auditionEngine_)detachMidiAudio();
                    if(!keyboardMain_)keyboardOff();
                    auditioning_=false;
                    auditionChannel_.clear();
                    rollPreview_.reset();
                }
            }
            auditionDevice_=std::move(next);
        }
        if(loopPreview && !rollPreview_ && !playing_)playRollRange(*loopPreview,true);
    } catch(const std::exception &error) {
        nextSystemAudioCheck_=now+std::chrono::seconds(2);
        status_=std::string(L("Could not switch to the Windows audio output."))+" "+error.what();
    }
#endif
}
std::filesystem::path AppShell::pluginWorkerExecutable(bool force) const {
    if(!isolatePlugins_ && !force)return {};
    auto path=currentExecutable();
    if(path.empty())throw std::runtime_error("Plugin worker executable unavailable");
    return path;
}
std::filesystem::path AppShell::offlinePluginWorkerExecutable() const {
#ifdef _WIN32
    // Fresh workers keep export instances independent of in-process playback.
    return pluginWorkerExecutable(true);
#else
    return pluginWorkerExecutable();
#endif
}
void AppShell::loadAudioSettings() {
    std::ifstream file(user_ / "audio-settings.txt");
    AudioDeviceSettings value;
    if (file >> value.sampleRate >> value.bufferFrames >> std::quoted(value.outputId))
        if (value.sampleRate >= 8000 && value.sampleRate <= 384000 && value.bufferFrames >= 32 &&
            value.bufferFrames <= 8192)
            audioSettings_ = value;
    std::ifstream midi(user_/"midi-recording-offsets.txt");
    midiRecordingAdvances_=readMidiRecordingAdvances(midi);
    int isolation=0;
    if((file >> isolation) && (isolation==0 || isolation==1))isolatePlugins_=isolation==1;
    int protection=0;
    protectDirectVst3Playback_=bool(file >> protection) && protection==1;
    unsigned protectionFrames=0;
    directVst3ProtectionFrames_=(file >> protectionFrames) && protectionFrames==directVst3PlaybackProtectionShortFrames?
        directVst3PlaybackProtectionShortFrames:directVst3PlaybackProtectionFrames;
    int openingCover=0;
    coverDirectVst3OpeningRestarts_=bool(file >> openingCover) && openingCover==1;
}
void AppShell::openAudioSettings() {
    openBasicSettings(SettingsSection::Audio);
}
void AppShell::prepareAudioSettings() {
    audioDraft_ = audioSettings_;
    isolatePluginsDraft_ = isolatePlugins_;
    protectDirectVst3PlaybackDraft_ = protectDirectVst3Playback_;
    coverDirectVst3OpeningRestartsDraft_ = coverDirectVst3OpeningRestarts_;
    directVst3ProtectionFramesDraft_ = directVst3ProtectionFrames_;
    audioError_.clear();
    audioInputSettingsError_.clear();
    if (headlessAudio_) return;
    try {
        audioOutputs_ = MiniaudioBackend::outputs();
    } catch (const std::exception &e) {
        audioError_ = L(e.what());
    }
    try {
        inputDevices_ = MiniaudioBackend::inputs();
    } catch (const std::exception &e) {
        audioInputSettingsError_ = L(e.what());
    }
}
void AppShell::audioSettingsPanel() {
    auto f = dialog("audio-settings", L("Audio settings"), audioSettingsOpen_, 540);
    if (f) {
        drawAudioSettings(*f);
        f->sameLine();
        if (f->button(L("Cancel"))) audioSettingsOpen_ = false;
    }
    endDialog("audio-settings", f);
}

void AppShell::commitAudioSettings(std::unique_ptr<MiniaudioBackend> replacement,double cursor,bool guided){
    auditionDevice_.reset();
    device_ = std::move(replacement);
    headlessInput_.reset();
    inputSession_ = inputRunning_ = false;
    audioSettings_ = audioDraft_;
    isolatePlugins_ = isolatePluginsDraft_;
    protectDirectVst3Playback_ = protectDirectVst3PlaybackDraft_;
    coverDirectVst3OpeningRestarts_ = coverDirectVst3OpeningRestartsDraft_;
    directVst3ProtectionFrames_ = directVst3ProtectionFramesDraft_;
    seekBeat_ = cursor;
    preparedDocument_.reset();
    std::ofstream file(user_ / "audio-settings.txt");
    file << audioSettings_.sampleRate << ' ' << audioSettings_.bufferFrames << ' ' << std::quoted(audioSettings_.outputId) << ' ' << (isolatePlugins_ ? 1 : 0)
         << ' ' << (protectDirectVst3Playback_ ? 1 : 0) << ' ' << directVst3ProtectionFrames_
         << ' ' << (coverDirectVst3OpeningRestarts_ ? 1 : 0);
    status_ = L("Audio settings applied. Press Space to resume.");
    if (!file)
        status_ = L("Audio settings applied; preferences could not be saved.");
    audioError_.clear();
    audioSettingsOpen_ = false;
    if(guided && guide_.settings==SettingsCue::ApplyAudio)guide_.settings=SettingsCue::Close;
}

void AppShell::drawAudioSettings(Form &form) {
    const auto &t = g().theme();
    const bool hardwareBusy = recordingOwnsTimeline() || exportFuture_.valid() || latencyProbe_ || latencyFuture_.valid() ||
        quiescingPluginRestart_ || deferredPluginRestarts_ || engine_.effectReplacementPending() ||
        engine_.effectControlEditPending() || engine_.programOriginRestartPending() || liveSourceRestartPending_;
    form.heading(L("Playback output"));
    form.pushDisabled(hardwareBusy);
    const bool guided=guide_.open && guide_.wanted=="settings-panel" && guide_.lesson=="settings-audio" && !guide_.observed;
    if(guided && hardwareBusy)guide_.prompt="Finish the active operation before applying audio settings.";
    std::string selected = audioDraft_.outputId.empty() ? L("System default") : L("Unavailable output");
    for (const auto &entry : audioOutputs_)
        if (entry.id == audioDraft_.outputId)
            selected = entry.name;
    const bool outputOpen=form.beginCombo(L("Output device"), selected);
    if (outputOpen) {
        if (form.option(L("System default"), audioDraft_.outputId.empty()))
            audioDraft_.outputId.clear();
        for (const auto &entry : audioOutputs_) {
            gui::Gui::Scope scope(g(), entry.id);
            if (form.option(entry.name, entry.id == audioDraft_.outputId))
                audioDraft_.outputId = entry.id;
        }
        form.endCombo();
    }
    if(guided && !hardwareBusy && guide_.settings==SettingsCue::Output){
        guideMark("settings-panel",form.lastRect().cutLeft(form.labelWidth()));
        if(guide_.layer)guide_.prompt="Open Output device to see where the sound goes. Keep System default if it already works. Esc closes the list.";
        if(outputOpen)guide_.settings=SettingsCue::Input;
    }
    if (form.button(L("Refresh output devices"))) {
        try {
            if (!headlessAudio_)
                audioOutputs_ = MiniaudioBackend::outputs();
            audioError_.clear();
        } catch (const std::exception &e) {
            audioError_ = L(e.what());
        }
    }
    const unsigned rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
    if (form.beginCombo(L("Sample rate"), std::to_string(audioDraft_.sampleRate) + " Hz")) {
        for (auto rate : rates)
            if (form.option(std::to_string(rate) + " Hz", rate == audioDraft_.sampleRate))
                audioDraft_.sampleRate = rate;
        form.endCombo();
    }
    const unsigned buffers[] = {64, 128, 256, 512, 1024, 2048};
    if (form.beginCombo(L("Buffer frames"), std::to_string(audioDraft_.bufferFrames))) {
        for (auto frames : buffers)
            if (form.option(std::to_string(frames), frames == audioDraft_.bufferFrames))
                audioDraft_.bufferFrames = frames;
        form.endCombo();
    }
    form.popDisabled();
    if (device_) {
        form.valueRow(L("Active output"), device_->name());
        char text[160];
        std::snprintf(text, sizeof(text), L("Engine: %.0f Hz; native: %u Hz / %u frames"), device_->sampleRate(), device_->nativeSampleRate(), device_->period());
        form.text(text);
        std::snprintf(text, sizeof(text), L("Native period: %.2f ms"), 1000. * device_->period() / device_->nativeSampleRate());
        form.text(text);
        std::snprintf(text, sizeof(text), L("Plugin bridge per instance: %u frames / %.2f ms"), device_->pluginBridgeFrames(), 1000. * device_->pluginBridgeFrames() / device_->sampleRate());
        form.text(text);
    } else form.warning(L("No audio device"));
    form.dim(L("The system audio server may adjust the buffer or resample. Applying stops playback."));
#ifdef _WIN32
    if(audioDraft_.outputId.empty())form.dim(L("Follows Windows output changes. Active recording keeps its current device."));
#endif
    form.separator();
    form.heading(L("Recording input"));
    audioInputControls(form, audioInputSettingsError_);
    if (device_ && device_->duplex()) form.valueRow(L("Active input"), device_->inputName());
    if (form.button(L("Input monitoring..."))) showPanel("input-monitor",inputPanelOpen_);
    form.sameLine();
    if (form.button(L("Recording latency..."))) showPanel("latency",latencyPanelOpen_);
    if (!audioInputSettingsError_.empty()) form.text(audioInputSettingsError_, t.red);
    form.separator();
    form.heading(L("Plugin processing"));
    form.pushDisabled(hardwareBusy);
    form.checkbox(L("Isolate audio plugins"), isolatePluginsDraft_);
    if(isolatePluginsDraft_){
        form.dim(L("Plugins run in separate processes. Bridge latency follows device timing and is compensated per instance. Experimental."));
    }else{
        form.checkbox(L("Protect direct VST3 playback"),protectDirectVst3PlaybackDraft_);
        if(protectDirectVst3PlaybackDraft_){
            if(form.beginCombo(L("VST3 protection frames"),std::to_string(directVst3ProtectionFramesDraft_))){
                for(const auto frames:{directVst3PlaybackProtectionShortFrames,directVst3PlaybackProtectionFrames})
                    if(form.option(std::to_string(frames),frames==directVst3ProtectionFramesDraft_))
                        directVst3ProtectionFramesDraft_=frames;
                form.endCombo();
            }
            char protection[160];
            const double rate=audioDraft_.sampleRate?audioDraft_.sampleRate:48000.;
            std::snprintf(protection,sizeof(protection),L("Reserves %u frames (%.1f ms) for plugin changes. Adds monitoring delay."),
                          directVst3ProtectionFramesDraft_,1000.*directVst3ProtectionFramesDraft_/rate);
            form.dim(protection);
        }else{
            form.checkbox(L("Cover direct VST3 restarts"),coverDirectVst3OpeningRestartsDraft_);
            form.dim(L("Prepares audio in the background. May increase startup time and CPU use."));
        }
    }
    form.popDisabled();
    if (!audioError_.empty())
        form.text(audioError_, t.red);
    if (hardwareBusy) form.dim(L("Finish the active operation before applying audio settings."));
    form.pushDisabled(hardwareBusy);
    if (form.button(L("Apply"), gui::ButtonStyle::Accent)) {
        try {
            // Prepare stopped device first; failure leaves current playback and device intact.
            auto replacement = headlessAudio_ ? nullptr : std::make_unique<MiniaudioBackend>(engine_, audioDraft_);
            const double cursor=playbackBeat();
            const bool plugins=std::ranges::any_of(document_.channels,[](const Channel &c){return isPluginKind(c.kind);}) ||
                std::ranges::any_of(document_.mixer,[](const auto &bus){return !bus.effects.empty();});
            if(replacement && plugins && !document_.channels.empty()){
                // An applied device or bridge change invalidates the old prepared
                // graph. Stage the entire chain now so the next Space can reuse it.
                if(isolatePluginsDraft_)pluginWorkerExecutable(true);
                if(!beginAudioGraphEdit(L("Audio settings"),L("Preparing audio"),[this,cursor,guided]{
                    auto &edit=*audioGraphEdit_;
                    commitAudioSettings(std::move(edit.replacementDevice),cursor,guided);
                    edit.modified=true;
                    edit.song=false;
                    edit.pattern.reset();
                    edit.appliedStatus=status_;
                }))throw std::runtime_error("Finish the active operation before applying audio settings.");
                audioGraphEdit_->replacementDevice=std::move(replacement);
            }else{
                capturePluginStates();
                stop();
                commitAudioSettings(std::move(replacement),cursor,guided);
            }
        } catch (const std::exception &e) {
            audioError_ = L(e.what());
        }
    }
    if(guided && !hardwareBusy && guide_.settings==SettingsCue::ApplyAudio){
        if(audioDraft_.outputId==audioSettings_.outputId)guide_.settings=SettingsCue::Close;
        else {
            guideMark("settings-panel",form.lastRect());
            if(guide_.layer)guide_.prompt="You chose a different output. Apply stops playback and switches devices. Close with X instead to leave the output unchanged.";
        }
    }
    form.popDisabled();
}
} // namespace cw
