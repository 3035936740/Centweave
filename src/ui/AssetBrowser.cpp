// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "platform/windows/FileDialogs.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <imgui.h>
namespace cw {
void AppShell::startWaveform(){
    if(waveformFuture_.valid())return;
    const auto path=sf2Path();waveformJobAsset_=document_.channels[channelIndex_].asset;
    waveformCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=waveformCancel_;
    waveformFuture_=std::async(std::launch::async,[path,cancel]{return SampleAsset::waveform(path,256,cancel.get());});
    status_=L("Loading waveform in background...");
}
void AppShell::pollWaveform(){
    if(!waveformFuture_.valid() || waveformFuture_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    const bool notify=!pluginFailure_ && channelIndex_<document_.channels.size() && document_.channels[channelIndex_].asset==waveformJobAsset_;
    try{auto result=waveformFuture_.get();if(!waveformCancel_->load()){waveform_=std::move(result);waveformAsset_=waveformJobAsset_;if(notify)status_="Decoded sample waveform (peak envelope).";}}
    catch(const std::exception &e){if(!waveformCancel_->load() && notify)status_=e.what();}
}
void AppShell::refreshBrowser() {
    try {
        browserEntries_ = listAssets(browserDirectory_);
        auto text = pathToUtf8(browserDirectory_);
        std::snprintf(browserPath_.data(), browserPath_.size(), "%s", text.c_str());
        savePreferences();
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::useAsset(const std::filesystem::path &file, std::optional<std::size_t> replace) {
    try {
        if(!replace || *replace>=document_.channels.size())stop();
        auto before = document_;
        channelIndex_ = assignAsset(document_, file, replace);
        selected_.clear();
        waveform_.clear();
        auto path = pathToUtf8(sf2Path());
        std::snprintf(sfPath_.data(), sfPath_.size(), "%s", path.c_str());
        changed(before);
        status_ = replace ? "Instrument replaced; notes preserved."
                          : "Instrument added. Draw notes in its lane; Play validates the asset.";
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::assetDropTarget(std::optional<std::size_t> replace) {
    if (ImGui::BeginDragDropTarget()) {
        if (auto *payload = ImGui::AcceptDragDropPayload("CW_ASSET")) {
            if (payload->DataSize > 0 &&
                static_cast<const char *>(payload->Data)[payload->DataSize - 1] == 0)
                useAsset(pathFromUtf8(static_cast<const char *>(payload->Data)), replace);
        }
        ImGui::EndDragDropTarget();
    }
}
void AppShell::previewAsset(const std::filesystem::path &file,bool fullLength) {
    try {
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if (auditionDevice_)
            auditionDevice_->stop();
        Document preview;
        assignAsset(preview, file, 0);
        preview.masterGain = document_.masterGain;
        preview.mixer = document_.mixer;
        preview.channels[0].mixer = 0;
        preview.patterns[0].notes.push_back(
            {newId(), Beat(0), Beat(1), Pitch{}, .8, preview.channels[0].id});
        preview.clips[0].length = Beat(2);
        if(fullLength){
            const auto sample=SampleAsset::inspect(file);
            const auto length=Beat::fromDouble(TempoMap(preview).beatAt(double(sample.frames)/sample.sampleRate));
            preview.patterns[0].notes.back().duration=length;
            preview.patterns[0].notes.back().velocity=1;
            preview.clips[0].length=length;
            auto &parameters=preview.channels[0].sampler;
            parameters.attack=parameters.decay=parameters.release=0;parameters.sustain=1;
        }
        auditionEngine_.prepare(preview, file,
                                (auditionDevice_ ? auditionDevice_->sampleRate() : 48000), false, pluginWorkerExecutable(),auditionDevice_?auditionDevice_->pluginBridgeFrames():512);
        auditionEngine_.setLoop(false);
        if (auditionDevice_)
            auditionDevice_->start();
        auditioning_ = true;
        auditionChannel_.clear();
        status_ = "Previewing sample; project notes unchanged.";
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::prepareKeyboardAudition() {
    keyboardMain_ = playing_ || (enginePreviewing_ && !paused_);
    keyboardChannel_ = keyboardMain_ ? channelIndex_ : 0;
    if (!keyboardMain_) {
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if (!auditioning_ || auditionChannel_ != document_.channels[channelIndex_].id) {
            if (auditionDevice_)
                auditionDevice_->stop();
            Document preview;
            preview.channels = {document_.channels[channelIndex_]};
            preview.mixer = document_.mixer;
            preview.masterGain = document_.masterGain;
            preview.patterns[0].notes.clear();
            auditionEngine_.prepare(preview, base_,
                                    (auditionDevice_ ? auditionDevice_->sampleRate() : 48000), false, pluginWorkerExecutable(),auditionDevice_?auditionDevice_->pluginBridgeFrames():512);
            auditionEngine_.setAuditionOnly(true);
            auditionEngine_.setLoop(false);
            if (auditionDevice_)
                auditionDevice_->start();
            auditioning_ = true;
            auditionChannel_ = document_.channels[channelIndex_].id;
        }
    }
}
void AppShell::keyboardOn(double hz) {
    if(latencyProbe_)return;
    try {
        keyboardOff();
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        prepareKeyboardAudition();
        keyboardId_ = (std::uint64_t(1) << 63) | previewCounter_++;
        if (!(keyboardMain_ ? engine_ : auditionEngine_)
                 .previewNote(keyboardId_, keyboardChannel_, hz, .8, true))
            throw std::runtime_error("Audition queue is full");
        status_ = "Keyboard audition; release to stop the note.";
    } catch (const std::exception &e) {
        status_ = e.what();
        keyboardId_ = 0;
    }
}
void AppShell::keyboardOff() {
    if (keyboardId_) {
        (keyboardMain_ ? engine_ : auditionEngine_)
            .previewNote(keyboardId_, keyboardChannel_, 440, .8, false);
        keyboardId_ = 0;
    }
    activeKey_ = -1;
}
void AppShell::browser() {
    ImGui::TextUnformatted(L("Sample browser"));
    if (ImGui::Button(L("Choose folder"))) {
        try {
            auto dir = chooseAudioFolder();
            if (!dir.empty()) {
                browserDirectory_ = dir;
                refreshBrowser();
            }
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("Up")) && browserDirectory_.has_parent_path()) {
        browserDirectory_ = browserDirectory_.parent_path();
        refreshBrowser();
    }
    ImGui::SameLine();
    if (ImGui::Button(L("Refresh")))
        refreshBrowser();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##browser-path", browserPath_.data(), browserPath_.size(),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        browserDirectory_ = pathFromUtf8(browserPath_.data());
        refreshBrowser();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##search", L("Search WAV / SF2"), browserSearch_.data(),
                             browserSearch_.size());
    ImGui::Checkbox(L("Preview on click"), &autoPreview_);
    ImGui::BeginChild("##files", ImVec2(0, std::max(120.f, ImGui::GetContentRegionAvail().y - 118)),
                      ImGuiChildFlags_Borders);
    browserBoxes_.clear();
    std::filesystem::path navigate;
    for (auto &entry : browserEntries_) {
        auto name = pathToUtf8(entry.path.filename());
        auto folded = name, search = std::string(browserSearch_.data());
        std::transform(folded.begin(), folded.end(), folded.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        std::transform(search.begin(), search.end(), search.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        if (!search.empty() && folded.find(search) == std::string::npos)
            continue;
        auto label = (entry.directory                  ? "[+] "
                      : assetKind(entry.path) == "sf2" ? "[SF2] "
                                                       : "[WAV] ") +
                     name;
        ImGui::PushID(pathToUtf8(entry.path).c_str());
        if (ImGui::Selectable(label.c_str(), selectedAsset_ == entry.path,
                              ImGuiSelectableFlags_AllowDoubleClick)) {
            if (entry.directory) {
                if (ImGui::IsMouseDoubleClicked(0))
                    navigate = entry.path;
            } else {
                selectedAsset_ = entry.path;
                if (autoPreview_ && assetKind(entry.path) == "sampler")
                    previewAsset(entry.path);
                if (ImGui::IsMouseDoubleClicked(0))
                    useAsset(entry.path, channelIndex_);
            }
        }
        auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        browserBoxes_.push_back({entry.path, {min.x, min.y, max.x, max.y}});
        if (!entry.directory && ImGui::BeginDragDropSource()) {
            auto path = pathToUtf8(std::filesystem::absolute(entry.path));
            ImGui::SetDragDropPayload("CW_ASSET", path.c_str(), path.size() + 1);
            ImGui::TextUnformatted(name.c_str());
            ImGui::TextUnformatted(L("Drop on a channel to replace its instrument"));
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(pathToUtf8(entry.path).c_str());
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (!navigate.empty()) {
        browserDirectory_ = navigate;
        refreshBrowser();
    }
    if (ImGui::Button(L("Choose sample"))) {
        try {
            auto file = chooseAudioFile();
            if (!file.empty()) {
                selectedAsset_ = file;
                browserDirectory_ = file.parent_path();
                refreshBrowser();
                useAsset(file, channelIndex_);
            }
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    if (!selectedAsset_.empty()) {
        if (ImGui::Button(L("Preview")))
            previewAsset(selectedAsset_);
        ImGui::SameLine();
        if (ImGui::Button(L("Replace channel")))
            useAsset(selectedAsset_, channelIndex_);
        if (ImGui::Button(L("Add channel")))
            useAsset(selectedAsset_, {});
    }
    ImGui::TextWrapped(
        "%s", L("Drag files into Channels or onto the piano roll. Double-click to replace."));
}
} // namespace cw
