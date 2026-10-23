// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include <algorithm>
#include <imgui.h>
namespace cw {
void AppShell::refreshRecordingRecovery(bool autoOpen){
    if(recordingRecoveryFuture_.valid())return;
    recordingRecoveryAutoOpen_=autoOpen;recordingRecoveryError_.clear();recordingRecoveryRows_.clear();recordingRecoveryRow_=-1;recoveredRecording_.reset();
    const auto folder=user_/"recordings";recordingRecoveryCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=recordingRecoveryCancel_;
    recordingRecoveryFuture_=std::async(std::launch::async,[folder,cancel]{RecordingRecoveryJob result;result.scan=scanRecordings(folder,cancel.get());return result;});
}
void AppShell::startRecordingRecovery(){
    if(recordingRecoveryFuture_.valid() || recordingRecoveryRow_<0 || std::size_t(recordingRecoveryRow_)>=recordingRecoveryRows_.size())return;
    const auto take=recordingRecoveryRows_[std::size_t(recordingRecoveryRow_)];
    if(take.active)throw std::runtime_error("Recording is still active");
    recoveredJournal_=take.journal;recoveredRecording_.reset();recordingRecoveryError_.clear();
    const auto target=take.journal.parent_path()/("Recovered-"+newId()+".wav");
    recordingRecoveryCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=recordingRecoveryCancel_;
    recordingRecoveryFuture_=std::async(std::launch::async,[take,target,cancel]{RecordingRecoveryJob result;result.recovered=recoverRecording(take.journal,target,cancel.get());return result;});
}
void AppShell::addRecoveredRecording(){
    if(!recoveredRecording_ || recordingRecoveryFuture_.valid())return;
    if(recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || pendingProjectAction_!=ProjectAction::None)throw std::runtime_error("Finish the active operation before adding recovered audio");
    const auto recovered=*recoveredRecording_;importAudioClip(recovered.path,recovered.beat,0,recovered.sourceOffsetSeconds);playlistVisible_=true;recoveredRecording_.reset();
    try{confirmRecordingAdded(recovered.path);acknowledgeRecording(recoveredJournal_);refreshRecordingRecovery();status_="Recovered recording added; save the project.";}
    catch(const std::exception &e){recordingRecoveryError_=std::string(L("Take added; checkpoint kept: "))+e.what();}
}
void AppShell::recordingRecoveryPanel(){
    if(recordingRecoveryFuture_.valid() && recordingRecoveryFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        try{auto result=recordingRecoveryFuture_.get();if(!recordingRecoveryCancel_->load()){
            if(result.recovered)recoveredRecording_=std::move(result.recovered);
            else {recordingRecoveryRows_=std::move(result.scan.takes);recordingRecoveryTruncated_=result.scan.truncated;recordingRecoveryRow_=recordingRecoveryRows_.empty()?-1:0;
                const auto pending=std::find_if(recordingRecoveryRows_.begin(),recordingRecoveryRows_.end(),[](const auto &r){return !r.active && (r.confirmed>=2 || !r.error.empty());});
                if(pending!=recordingRecoveryRows_.end()){recordingRecoveryRow_=int(pending-recordingRecoveryRows_.begin());if(recordingRecoveryAutoOpen_)recordingRecoveryOpen_=true;}
            }
        }}catch(const std::exception &e){if(!recordingRecoveryCancel_->load())recordingRecoveryError_=L(e.what());}
        recordingRecoveryAutoOpen_=false;
    }
    if(!recordingRecoveryOpen_)return;
    ImGui::SetNextWindowSize(ImVec2(720,570),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Recording recovery"),&recordingRecoveryOpen_)){ImGui::End();return;}
    auto run=[&](auto action){try{action();}catch(const std::exception &e){recordingRecoveryError_=L(e.what());}};
    auto box=[](){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    const bool busy=recordingRecoveryFuture_.valid();ImGui::BeginDisabled(busy);
    if(ImGui::Button(L("Rescan recordings")))run([&]{refreshRecordingRecovery();});ImGui::EndDisabled();
    if(busy){ImGui::SameLine();if(ImGui::Button(L("Cancel recording recovery")))recordingRecoveryCancel_->store(true);ImGui::TextUnformatted(L("Checking or copying recording data..."));}
    ImGui::TextWrapped("%s",L("Recovery creates a new WAV. Original audio and project snapshots are retained."));
    ImGui::TextWrapped("%s",L("Only checkpointed frames are recovered; the newest audio may be missing."));
    ImGui::BeginDisabled(recordingRecoveryFuture_.valid());
    if(ImGui::BeginChild("##recording-takes",ImVec2(0,130),ImGuiChildFlags_Borders)){
        for(std::size_t i=0;i<recordingRecoveryRows_.size();++i){const auto &take=recordingRecoveryRows_[i];ImGui::PushID(int(i));
            const auto name=pathToUtf8((take.wav.empty()?take.journal:take.wav).filename());
            if(ImGui::Selectable(name.c_str(),int(i)==recordingRecoveryRow_)){recordingRecoveryRow_=int(i);recoveredRecording_.reset();recordingRecoveryError_.clear();}
            ImGui::SameLine();ImGui::TextDisabled("%s",L(take.active?"Recording in progress":take.closed?"Closed take":"Interrupted take"));ImGui::PopID();
        }
        if(recordingRecoveryRows_.empty())ImGui::TextUnformatted(L("No unfinished recordings found."));
    }ImGui::EndChild();
    if(recordingRecoveryTruncated_)ImGui::TextWrapped("%s",L("Recording scan limit reached; some files were not listed."));
    if(recordingRecoveryRow_>=0 && std::size_t(recordingRecoveryRow_)<recordingRecoveryRows_.size()){
        const auto take=recordingRecoveryRows_[std::size_t(recordingRecoveryRow_)];
        ImGui::TextWrapped("%s",pathToUtf8(take.wav).c_str());
        ImGui::Text("%s: %.6f",L(take.placementSpecified?"Target beat":"Original beat"),take.beat);
        ImGui::Text("%s: %llu / %llu",L("Checkpointed / captured frames"),static_cast<unsigned long long>(take.confirmed),static_cast<unsigned long long>(take.captured));
        if(take.compensationFrames)ImGui::Text("%s: %lld | %s: %.6f s",L("Recording advance frames"),static_cast<long long>(take.compensationFrames),L("Source trim"),take.sourceOffsetSeconds);
        if(take.rate)ImGui::Text("%.3f s | %u Hz | %u ch",double(take.confirmed)/take.rate,take.rate,take.channels);
        ImGui::Text("%s: %llu",L("Dropped frames"),static_cast<unsigned long long>(take.dropped));
        if(!take.error.empty())ImGui::TextWrapped("%s",L(take.error.c_str()));
        const bool active=recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || pendingProjectAction_!=ProjectAction::None;
        ImGui::BeginDisabled(active || take.active || take.confirmed<2 || !take.error.empty());
        if(ImGui::Button(L("Recover WAV copy")))run([&]{startRecordingRecovery();});recordingRecoveryStartBox_=box();ImGui::EndDisabled();
        ImGui::SameLine();ImGui::BeginDisabled(active || take.active || take.snapshot.empty());
        if(ImGui::Button(L("Open recording project snapshot")))run([&]{requestProjectAction(ProjectAction::Open,take.snapshot);});recordingRecoverySnapshotBox_=box();ImGui::EndDisabled();
        if(recoveredRecording_){
            ImGui::TextWrapped("%s",pathToUtf8(recoveredRecording_->path).c_str());
            ImGui::Text("%s: %llu",L("Recovered frames"),static_cast<unsigned long long>(recoveredRecording_->frames));
            if(recoveredRecording_->missingFrames)ImGui::Text("%s: %llu",L("Missing checkpointed frames"),static_cast<unsigned long long>(recoveredRecording_->missingFrames));
            ImGui::BeginDisabled(active || document_.channels.size()>=32);
            if(ImGui::Button(L("Add recovered recording")))run([&]{addRecoveredRecording();});recordingRecoveryAddBox_=box();ImGui::EndDisabled();
        }
        ImGui::BeginDisabled(active || take.active);
        if(ImGui::Button(L("Keep recording files only")))run([&]{acknowledgeRecording(take.journal);refreshRecordingRecovery();});recordingRecoveryKeepBox_=box();ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    if(!recordingRecoveryError_.empty())ImGui::TextWrapped("%s",recordingRecoveryError_.c_str());
    ImGui::End();
}
}
