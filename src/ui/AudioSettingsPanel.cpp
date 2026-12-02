// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <fstream>
#include <cstdio>
#include <iomanip>
#include "platform/Process.h"
namespace cw {
std::filesystem::path AppShell::pluginWorkerExecutable(bool force) const {
    if(!isolatePlugins_ && !force)return {};
    auto path=currentExecutable();
    if(path.empty())throw std::runtime_error("Plugin worker executable unavailable");
    return path;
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
    audioDraft_ = audioSettings_;
    isolatePluginsDraft_ = isolatePlugins_;
    protectDirectVst3PlaybackDraft_ = protectDirectVst3Playback_;
    coverDirectVst3OpeningRestartsDraft_ = coverDirectVst3OpeningRestarts_;
    directVst3ProtectionFramesDraft_ = directVst3ProtectionFrames_;
    audioError_.clear();
    try {
        if (!headlessAudio_)
            audioOutputs_ = MiniaudioBackend::outputs();
    } catch (const std::exception &e) {
        audioError_ = L(e.what());
    }
    audioSettingsOpen_ = true;
}
void AppShell::audioSettingsPanel() {
    auto f = dialog("audio-settings", L("Audio settings"), audioSettingsOpen_, 540);
    if (f) {
        const auto &t = g().theme();
        std::string selected = audioDraft_.outputId.empty() ? L("System default") : L("Unavailable output");
        for (const auto &entry : audioOutputs_)
            if (entry.id == audioDraft_.outputId)
                selected = entry.name;
        if (f->beginCombo(L("Output device"), selected)) {
            if (f->option(L("System default"), audioDraft_.outputId.empty()))
                audioDraft_.outputId.clear();
            for (const auto &entry : audioOutputs_) {
                gui::Gui::Scope scope(g(), entry.id);
                if (f->option(entry.name, entry.id == audioDraft_.outputId))
                    audioDraft_.outputId = entry.id;
            }
            f->endCombo();
        }
        if (f->button(L("Refresh devices"))) {
            try {
                if (!headlessAudio_)
                    audioOutputs_ = MiniaudioBackend::outputs();
                audioError_.clear();
            } catch (const std::exception &e) {
                audioError_ = L(e.what());
            }
        }
        const unsigned rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
        if (f->beginCombo(L("Sample rate"), std::to_string(audioDraft_.sampleRate) + " Hz")) {
            for (auto rate : rates)
                if (f->option(std::to_string(rate) + " Hz", rate == audioDraft_.sampleRate))
                    audioDraft_.sampleRate = rate;
            f->endCombo();
        }
        const unsigned buffers[] = {64, 128, 256, 512, 1024, 2048};
        if (f->beginCombo(L("Buffer frames"), std::to_string(audioDraft_.bufferFrames))) {
            for (auto frames : buffers)
                if (f->option(std::to_string(frames), frames == audioDraft_.bufferFrames))
                    audioDraft_.bufferFrames = frames;
            f->endCombo();
        }
        f->checkbox(L("Isolate audio plugins"), isolatePluginsDraft_);
        if(isolatePluginsDraft_){
            f->dim(L("Plugins run in separate processes. Bridge latency follows device timing and is compensated per instance. Experimental."));
        }else{
            f->checkbox(L("Protect direct VST3 playback"),protectDirectVst3PlaybackDraft_);
            if(protectDirectVst3PlaybackDraft_){
                if(f->beginCombo(L("VST3 protection frames"),std::to_string(directVst3ProtectionFramesDraft_))){
                    for(const auto frames:{directVst3PlaybackProtectionShortFrames,directVst3PlaybackProtectionFrames})
                        if(f->option(std::to_string(frames),frames==directVst3ProtectionFramesDraft_))
                            directVst3ProtectionFramesDraft_=frames;
                    f->endCombo();
                }
                char protection[160];
                const double rate=audioDraft_.sampleRate?audioDraft_.sampleRate:48000.;
                std::snprintf(protection,sizeof(protection),L("Reserves %u frames (%.1f ms) for plugin changes. Adds monitoring delay."),
                              directVst3ProtectionFramesDraft_,1000.*directVst3ProtectionFramesDraft_/rate);
                f->dim(protection);
            }else{
                f->checkbox(L("Cover direct VST3 restarts"),coverDirectVst3OpeningRestartsDraft_);
                f->dim(L("Prepares audio in the background. May increase startup time and CPU use."));
            }
        }
        if (device_) {
            f->heading(device_->name());
            char text[160];
            std::snprintf(text, sizeof(text), L("Engine: %.0f Hz; native: %u Hz / %u frames"), device_->sampleRate(), device_->nativeSampleRate(), device_->period());
            f->text(text);
            std::snprintf(text, sizeof(text), L("Native period: %.2f ms"), 1000. * device_->period() / device_->nativeSampleRate());
            f->text(text);
            std::snprintf(text, sizeof(text), L("Plugin bridge per instance: %u frames / %.2f ms"), device_->pluginBridgeFrames(), 1000. * device_->pluginBridgeFrames() / device_->sampleRate());
            f->text(text);
        } else
            f->warning(L("No audio device"));
        f->dim(L("The system audio server may adjust the buffer or resample. Applying stops playback."));
        if (!audioError_.empty())
            f->text(audioError_, t.red);
        if (f->button(L("Apply"), gui::ButtonStyle::Accent)) {
            try {
                // Prepare stopped device first; failure leaves current playback and device intact.
                auto replacement = headlessAudio_ ? nullptr : std::make_unique<MiniaudioBackend>(engine_, audioDraft_);
                capturePluginStates();
                const double cursor = playbackBeat();
                stop();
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
                audioSettingsOpen_ = false;
            } catch (const std::exception &e) {
                audioError_ = L(e.what());
            }
        }
        f->sameLine();
        if (f->button(L("Cancel")))
            audioSettingsOpen_ = false;
    }
    endDialog("audio-settings", f);
}
} // namespace cw
