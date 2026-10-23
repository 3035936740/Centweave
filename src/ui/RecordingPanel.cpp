// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "engine/RecordingAlignment.h"
#include "platform/windows/FileDialogs.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <chrono>
#include <imgui.h>
namespace cw {
void AppShell::confirmRecordingAdded(const std::filesystem::path &wav){
    recoveryWriter_.flush();const auto error=recoveryWriter_.takeError();if(!error.empty())throw std::runtime_error(error);
    const auto journal=recordingJournalPath(wav);if(std::filesystem::exists(journal))acknowledgeRecording(journal);
}
void AppShell::importRecordedTake(const std::filesystem::path &wav,double fallbackBeat){
    const auto journal=recordingJournalPath(wav);
    if(std::filesystem::exists(journal)){
        const auto take=readRecordingTake(journal);
        if(take.placementSpecified){importAudioClip(wav,take.beat,0,take.sourceOffsetSeconds);return;}
    }
    importAudioClip(wav,fallbackBeat,0);
}
void AppShell::finishRecording(bool immediate) {
    if (!recorder_)
        return;
    auto *input=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
    if(!immediate && !recordingPunchActive_ && recorder_->accepting() && input && input->requestPostroll()){
        recordingPostroll_=true;status_="Capturing latency post-roll...";return;
    }
    const bool incompleteTail=recorder_->accepting() && !recordingPunchActive_ && recordingPostrollFrames_>0;
    const bool cancelledBeforePunch=recordingPunchActive_ && input && recorder_->frames()==0;
    if (captureDevice_)
        captureDevice_->stop();
    captureDevice_.reset();
    if(device_ && device_->duplex()){
        if(!device_->stop())device_.reset();
        else device_->attachRecorder(nullptr);
    }
    if(headlessInput_)headlessInput_->attachRecorder(nullptr);
    auto recorder = std::move(recorder_);
    recordingPlayback_ = false;recordingPunchActive_=recordingPostroll_=false;recordingPostrollFrames_=0;
    stop();
    seekBeat_ = recordingBeat_;
    if(!recordingReturnInput_)try{closeInputSession();}catch(const std::exception &e){inputError_=e.what();}
    recordingFuture_ = std::async(std::launch::async, [recorder = std::move(recorder),cancelledBeforePunch,incompleteTail]() mutable {
        RecordingResult result;result.cancelledBeforePunch=cancelledBeforePunch;
        try { recorder->finish(); } catch (const std::exception &e) { result.error=e.what(); }
        if(incompleteTail && result.error.empty())result.error="Recording stopped before latency post-roll completed; WAV retained.";
        result.frames=recorder->frames();
        result.dropped=recorder->droppedFrames();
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
    if (recorder_ && !recorder_->accepting())
        finishRecording();
    if (ImGui::Button(L("Record audio"))) {
        if (!recordingPartial_) recordingError_.clear();
        inputDevices_.clear();
        try {
            if (!headlessAudio_)
                inputDevices_ = MiniaudioBackend::inputs();
        } catch (const std::exception &e) {
            recordingError_ = L(e.what());
        }
        ImGui::OpenPopup("Recording");
    }
    auto box = [](auto &target) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        target = {a.x, a.y, b.x, b.y};
    };
    box(recordButtonBox_);
    recordingOpen_ = false;
    ImGui::SetNextWindowSize(ImVec2(540, 0), ImGuiCond_Appearing);
    auto title = std::string(L("Record audio")) + "###Recording";
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;
    recordingOpen_ = true;
    ImGui::TextUnformatted(L("Record audio"));
    ImGui::TextWrapped("%s",L(recordingPunchEnabled_?"Only input in the Punch range is saved at its available target beat. WAV capture stays dry.":"Creates a new audio track at the starting playhead. WAV capture stays dry; monitoring uses the Mixer."));
    if(recordingPunchEnabled_)ImGui::Text("%s: %.6f - %.6f",L("Punch In / Out"),punchInBeat_,punchOutBeat_);
    const bool active = bool(recorder_) || recordingFuture_.valid();
    // Resolve the retained take first; input setup is not actionable until it is handled.
    if(!recordingPartial_ && !active){
    const auto setupHeight=std::max(160.f,std::min(430.f,ImGui::GetMainViewport()->WorkSize.y-330.f));
    if(ImGui::BeginChild("##recording-setup",ImVec2(0,setupHeight),ImGuiChildFlags_Borders)){
    ImGui::BeginDisabled(active || inputSession_);
    std::string selected = inputId_.empty() ? L("System default") : L("Unavailable input");
    for (const auto &entry : inputDevices_)
        if (entry.id == inputId_)
            selected = entry.name;
    ImGui::SetNextItemWidth(330);
    if (ImGui::BeginCombo(L("Input device"), selected.c_str())) {
        if (ImGui::Selectable(L("System default"), inputId_.empty()))
            inputId_.clear();
        for (const auto &entry : inputDevices_) {
            ImGui::PushID(entry.id.c_str());
            if (ImGui::Selectable(entry.name.c_str(), inputId_ == entry.id))
                inputId_ = entry.id;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button(L("Refresh devices"))) {
        try {
            if (!headlessAudio_)
                inputDevices_ = MiniaudioBackend::inputs();
            recordingError_.clear();
        } catch (const std::exception &e) {
            recordingError_ = L(e.what());
        }
    }
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo(L("Input channels"), L(recordingChannels_ == 1 ? "Mono" : "Stereo"))) {
        if (ImGui::Selectable(L("Mono"), recordingChannels_ == 1))
            recordingChannels_ = 1;
        if (ImGui::Selectable(L("Stereo"), recordingChannels_ == 2))
            recordingChannels_ = 2;
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(active);
    ImGui::BeginDisabled(recordingPunchEnabled_);
    ImGui::Checkbox(L("Play accompaniment while recording"), &recordingAccompaniment_);
    ImGui::EndDisabled();
    if(ImGui::Checkbox(L("Punch In / Out"),&recordingPunchEnabled_) && recordingPunchEnabled_){recordingAccompaniment_=true;loop_=false;engine_.setLoop(false);}
    box(punchEnableBox_);
    if(recordingPunchEnabled_){
        recordingAccompaniment_=true;
        ImGui::SetNextItemWidth(175);ImGui::InputDouble(L("Punch In (quarter-note beat, zero-based)"),&punchInBeat_,0,0,"%.6f");box(punchInBox_);punchInBox_[2]=punchInBox_[0]+175;
        ImGui::SetNextItemWidth(175);ImGui::InputDouble(L("Punch Out (quarter-note beat, zero-based)"),&punchOutBeat_,0,0,"%.6f");box(punchOutBox_);punchOutBox_[2]=punchOutBox_[0]+175;
        ImGui::BeginDisabled(!document_.loopRange);
        if(ImGui::Button(L("Use loop range for Punch"))){punchInBeat_=document_.loopStart.value();punchOutBeat_=document_.loopEnd.value();}
        box(punchRangeBox_);ImGui::EndDisabled();
        ImGui::TextWrapped("%s",L("Linear playback starts at the playhead. Only the Punch range is saved; playback stops after the compensated Punch Out."));
    }
    ImGui::TextWrapped("%s", L("Accompaniment requires loop off. Matching saved latency is applied at recording start."));
    ImGui::SetNextItemWidth(150);
    ImGui::InputInt(L("Maximum seconds"), &recordingSeconds_);
    recordingSeconds_ = std::clamp(recordingSeconds_, 1,
                                   int(std::min(300u, 33554432u / audioSettings_.sampleRate)));
    ImGui::Text(L("Recording rate: %u Hz"), audioSettings_.sampleRate);
    ImGui::EndDisabled();
    inputMonitorControls();
    ImGui::BeginDisabled(active);
    if(ImGui::Button(L("Input monitoring..."))){inputPanelOpen_=true;ImGui::CloseCurrentPopup();}
    ImGui::EndDisabled();
    }
    ImGui::EndChild();
    }
    if(active)inputMonitorControls();
    ImGui::BeginDisabled(active);
    if(ImGui::Button(L("Find unfinished recordings"))){recordingRecoveryOpen_=true;refreshRecordingRecovery();ImGui::CloseCurrentPopup();}
    box(recordingRecoveryListBox_);ImGui::EndDisabled();
    if (ImGui::Button(L("Open recording folder"))) {
        try {
            auto folder=user_/"recordings";
            std::filesystem::create_directories(folder);
            if (!headlessAudio_) openFolder(folder);
        } catch(const std::exception &e) { recordingError_=L(e.what()); }
    }
    if (!recordingPath_.empty()) {
        ImGui::SameLine();
        if (ImGui::Button(L("Copy recording path"))) {
            auto path=pathToUtf8(recordingPath_);
            ImGui::SetClipboardText(path.c_str());
            status_=L("Recording path copied.");
        }
        box(recordCopyPathBox_);
        ImGui::TextWrapped("%s",pathToUtf8(recordingPath_).c_str());
    }
    if (recorder_) {
        ImGui::TextUnformatted(L(recordingPostroll_?"Capturing latency post-roll...":"Space ends recording and adds the take."));
        const auto *input=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
        if(recordingPunchActive_ && input){
            if(input->recordingPhase()==RecordingPhase::Waiting){
                const auto window=input->recordingWindow();const auto at=input->recordingPosition();
                ImGui::Text("%s: %.3f s",L("Waiting for Punch In"),double(window.first-std::min(window.first,at))/recordingRate_);
            }else ImGui::TextUnformatted(L("Punch capture active"));
        }
        const double seconds = double(recorder_->frames()) / recordingRate_;
        ImGui::Text(L("Recording: %.2f seconds"), seconds);
        ImGui::Text(L("Dropped frames: %llu"), static_cast<unsigned long long>(recorder_->droppedFrames()));
        ImGui::Text("%s: %.2f s",L("Recovery checkpoint"),double(recorder_->checkpointedFrames())/recordingRate_);
        if(!recorder_->recoveryHealthy())ImGui::TextWrapped("%s",L("Recording continues, but checkpoint updates failed. Keep the WAV after stopping."));
        ImGui::ProgressBar(std::clamp(input?input->peak():recorder_->peak(), 0.f, 1.f), ImVec2(-1, 18),
                           L("Input level"));
        if(recordingPostroll_)ImGui::TextWrapped("%s",L("New accompaniment notes have stopped. Input continues for the saved positive latency compensation."));
        if (ImGui::Button(L(recordingPostroll_?"Stop immediately; keep partial WAV":"Stop and add take")))
            finishRecording(recordingPostroll_);
        box(recordStopBox_);
    } else if (recordingFuture_.valid()) {
        ImGui::TextUnformatted(L("Finishing recording..."));
    } else {
        if (!recordingError_.empty())
            ImGui::TextWrapped("%s", recordingError_.c_str());
        if (recordingPartial_) {
            ImGui::Text(L("Captured frames: %llu; dropped frames: %llu"),
                        static_cast<unsigned long long>(recordingResult_.frames),
                        static_cast<unsigned long long>(recordingResult_.dropped));
            ImGui::TextWrapped("%s", L("Partial recording may be incomplete. Preview the retained WAV before using it."));
            ImGui::BeginDisabled(document_.channels.size() >= 32 || recordingResult_.frames < 2);
            if (ImGui::Button(L("Add retained recording"))) {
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
            box(recordRecoverBox_);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(L("Keep file only"))) {try{acknowledgeRecording(recordingJournalPath(recordingPath_));recordingPartial_=false;recordingError_.clear();}catch(const std::exception &e){recordingError_=L(e.what());} }
        }
        ImGui::BeginDisabled(document_.channels.size() >= 32 || recordingPartial_);
        if (ImGui::Button(L("Start recording"))) {
            try {
                if(latencyProbe_ || latencyFuture_.valid())throw std::runtime_error("Finish latency calibration first");
                if(recordingPunchEnabled_ && (!std::isfinite(punchInBeat_) || !std::isfinite(punchOutBeat_) || punchInBeat_<0 || punchOutBeat_<=punchInBeat_ || punchOutBeat_>1000000))throw std::runtime_error("Invalid punch recording range");
                if (document_.channels.size() >= 32)
                    throw std::runtime_error("32 instrument channel limit");
                if (recordingAccompaniment_ && loop_)
                    throw std::runtime_error("Turn loop off before recording accompaniment");
                if (midiTake_ || pluginTake_)
                    throw std::runtime_error("Finish MIDI recording first");
                std::filesystem::create_directories(user_ / "recordings");
                recordingPath_ = user_ / "recordings" / ("Take-" + newId() + ".wav");
                recordingRate_ = audioSettings_.sampleRate;
                recordingBeat_ = playbackBeat();capturePluginStates();stop();seekBeat_=recordingBeat_;
                auto snapshot=recordingPath_;snapshot+=".project.cwv";saveProject(document_,snapshot);
                recordingReturnInput_=inputSession_;
                startInputSession(nullptr,recordingAccompaniment_,false);
                const auto key=latencyDeviceKey();
                const auto hardware=latencyProfile_ && latencyProfile_->enabled && latencyProfile_->device==key?latencyProfile_->advanceFrames:0;
                const auto advance=hardware+(recordingAccompaniment_?std::int64_t(engine_.latencyFrames()):0);
                auto placement=recordingPlacement(document_,recordingBeat_,recordingRate_,advance);
                auto maximum=std::uint64_t(recordingRate_)*recordingSeconds_;
                RecordingWindow window;RecordingPostroll postroll;
                if(recordingPunchEnabled_){
                    const auto punch=compilePunchRecording(document_,recordingRate_,engine_.position(),punchInBeat_,punchOutBeat_,advance,maximum);
                    window=punch.window;maximum=punch.frames;placement={punch.beat,0};
                }else if(advance>0){
                    const auto tail=std::uint64_t(advance);
                    if(maximum>33554432 || tail>33554432-maximum)throw std::runtime_error("Recording duration plus latency post-roll exceeds the frame limit");
                    postroll={maximum,tail};maximum+=tail;window.last=maximum;
                }
                auto recorder = std::make_unique<AudioRecorder>(
                    recordingPath_, recordingRate_, unsigned(recordingChannels_),
                    maximum,262144,RecordingOrigin{placement.beat,pathToUtf8(snapshot.filename()),placement.sourceOffsetSeconds,advance,recordingPunchEnabled_});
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
        box(recordStartBox_);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(L("Close")))
            ImGui::CloseCurrentPopup();
        box(recordCloseBox_);
    }
    ImGui::EndPopup();
}
} // namespace cw
