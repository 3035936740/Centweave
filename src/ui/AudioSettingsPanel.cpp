// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <fstream>
#include <imgui.h>
#include <iomanip>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
namespace cw {
std::filesystem::path AppShell::pluginWorkerExecutable(bool force) const {
    if(!isolatePlugins_ && !force)return {};
    std::wstring path(32768,L'\0');
    const auto count=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if(!count || count>=path.size())throw std::runtime_error("Plugin worker executable unavailable");
    path.resize(count);return std::filesystem::path(path);
}
void AppShell::loadAudioSettings() {
    std::ifstream file(user_ / "audio-settings.txt");
    AudioDeviceSettings value;
    if (file >> value.sampleRate >> value.bufferFrames >> std::quoted(value.outputId))
        if (value.sampleRate >= 8000 && value.sampleRate <= 384000 && value.bufferFrames >= 32 &&
            value.bufferFrames <= 8192)
            audioSettings_ = value;
    int isolation=0;
    if(file >> isolation)isolatePlugins_=isolation==1;
}
void AppShell::audioSettingsPanel() {
    if (ImGui::Button(L("Audio settings"))) {
        audioDraft_ = audioSettings_;
        isolatePluginsDraft_=isolatePlugins_;
        audioError_.clear();
        try {
            if (!headlessAudio_)
                audioOutputs_ = MiniaudioBackend::outputs();
        } catch (const std::exception &e) {
            audioError_ = L(e.what());
        }
        ImGui::OpenPopup("AudioSettings");
    }
    auto captureBox = [](auto &box) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        box = {a.x, a.y, b.x, b.y};
    };
    captureBox(audioButtonBox_);
    audioSettingsOpen_ = false;
    ImGui::SetNextWindowSize(ImVec2(540, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("AudioSettings"))
        return;
    audioSettingsOpen_ = true;
    ImGui::TextUnformatted(L("Audio settings"));
    ImGui::Separator();
    std::string selected =
        audioDraft_.outputId.empty() ? L("System default") : L("Unavailable output");
    for (const auto &entry : audioOutputs_)
        if (entry.id == audioDraft_.outputId)
            selected = entry.name;
    ImGui::SetNextItemWidth(350);
    if (ImGui::BeginCombo(L("Output device"), selected.c_str())) {
        if (ImGui::Selectable(L("System default"), audioDraft_.outputId.empty()))
            audioDraft_.outputId.clear();
        for (const auto &entry : audioOutputs_)
            if (ImGui::Selectable(entry.name.c_str(), entry.id == audioDraft_.outputId))
                audioDraft_.outputId = entry.id;
        ImGui::EndCombo();
    }
    if (ImGui::Button(L("Refresh devices"))) {
        try {
            if (!headlessAudio_)
                audioOutputs_ = MiniaudioBackend::outputs();
            audioError_.clear();
        } catch (const std::exception &e) {
            audioError_ = L(e.what());
        }
    }
    const unsigned rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
    ImGui::SetNextItemWidth(150);
    if (ImGui::BeginCombo(L("Sample rate"), std::to_string(audioDraft_.sampleRate).c_str())) {
        for (auto rate : rates)
            if (ImGui::Selectable(std::to_string(rate).c_str(), rate == audioDraft_.sampleRate))
                audioDraft_.sampleRate = rate;
        ImGui::EndCombo();
    }
    const unsigned buffers[] = {64, 128, 256, 512, 1024, 2048};
    ImGui::SetNextItemWidth(150);
    if (ImGui::BeginCombo(L("Buffer frames"), std::to_string(audioDraft_.bufferFrames).c_str())) {
        for (auto frames : buffers)
            if (ImGui::Selectable(std::to_string(frames).c_str(),
                                  frames == audioDraft_.bufferFrames))
                audioDraft_.bufferFrames = frames;
        ImGui::EndCombo();
    }
    ImGui::Checkbox(L("Isolate audio plugins"), &isolatePluginsDraft_);
    ImGui::TextWrapped("%s", L("Plugins run in separate processes. Bridge latency follows device timing and is compensated per instance. Experimental."));
    if (device_) {
        ImGui::TextWrapped("%s", device_->name().c_str());
        ImGui::Text(L("Engine: %.0f Hz; native: %u Hz / %u frames"), device_->sampleRate(),
                    device_->nativeSampleRate(), device_->period());
        ImGui::Text(L("Native period: %.2f ms"),
                    1000. * device_->period() / device_->nativeSampleRate());
        ImGui::Text(L("Plugin bridge per instance: %u frames / %.2f ms"),device_->pluginBridgeFrames(),1000.*device_->pluginBridgeFrames()/device_->sampleRate());
    }
    ImGui::TextWrapped(
        "%s", L("WASAPI shared mode may adjust the buffer or resample. Applying stops playback."));
    if (!audioError_.empty())
        ImGui::TextWrapped("%s", audioError_.c_str());
    if (ImGui::Button(L("Apply"))) {
        try {
            // Prepare stopped device first; failure leaves current playback and device intact.
            auto replacement =
                headlessAudio_ ? nullptr : std::make_unique<MiniaudioBackend>(engine_, audioDraft_);
            capturePluginStates();
            const double cursor = playbackBeat();
            stop();
            auditionDevice_.reset();
            device_ = std::move(replacement);
            headlessInput_.reset();inputSession_=inputRunning_=false;
            audioSettings_ = audioDraft_;
            isolatePlugins_=isolatePluginsDraft_;
            seekBeat_ = cursor;
            preparedDocument_.reset();
            std::ofstream file(user_ / "audio-settings.txt");
            file << audioSettings_.sampleRate << ' ' << audioSettings_.bufferFrames << ' '
                 << std::quoted(audioSettings_.outputId) << ' ' << (isolatePlugins_?1:0);
            status_ = L("Audio settings applied. Press Space to resume.");
            if (!file)
                status_ = L("Audio settings applied; preferences could not be saved.");
            ImGui::CloseCurrentPopup();
        } catch (const std::exception &e) {
            audioError_ = L(e.what());
        }
    }
    captureBox(audioApplyBox_);
    ImGui::SameLine();
    if (ImGui::Button(L("Cancel")))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
} // namespace cw
