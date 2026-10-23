// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "platform/windows/FileDialogs.h"
#include <algorithm>
#include <cstdio>
#include <imgui.h>
namespace cw {
void AppShell::refreshResources(bool autoOpen){
    ++resourceEpoch_;resourcePlans_.clear();resourceSearch_={};resourceRows_.clear();resourceRow_=-1;
    resourceReplacement_.fill(0);resourceError_.clear();resourceNotice_.clear();resourceAutoOpen_=autoOpen;
    if(resourceFuture_.valid()){if(resourceCancel_)resourceCancel_->store(true);resourceAuditPending_=true;return;}
    resourceAuditPending_=false;auto refs=projectResourceReferences(document_,base_);
    resourceCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=resourceCancel_;
    resourceJob_=ResourceJob::Audit;resourceJobEpoch_=resourceEpoch_;
    resourceFuture_=std::async(std::launch::async,[refs=std::move(refs),cancel]() mutable {
        ResourceJobResult result;result.rows=auditProjectResources(std::move(refs),cancel.get());return result;
    });
}
void AppShell::startResourceSearch(const std::filesystem::path &folder){
    if(resourceFuture_.valid() || resourceRow_<0 || std::size_t(resourceRow_)>=resourceRows_.size())return;
    auto resource=resourceRows_[std::size_t(resourceRow_)];resourcePlans_.clear();resourceSearch_={};resourceError_.clear();resourceNotice_.clear();
    resourceCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=resourceCancel_;
    resourceJob_=ResourceJob::Search;resourceJobEpoch_=resourceEpoch_;
    resourceFuture_=std::async(std::launch::async,[resource=std::move(resource),folder,cancel]{
        ResourceJobResult result;result.search=findResourceCandidates(resource,folder,cancel.get());return result;
    });
}
void AppShell::startResourceValidation(){
    if(resourceFuture_.valid() || resourceRow_<0 || std::size_t(resourceRow_)>=resourceRows_.size())return;
    if(recorder_ || recordingOpen_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error(L("Finish recording or export before relocating resources."));
    stop();capturePluginStates();resourcePlans_.clear();resourceError_.clear();resourceNotice_.clear();
    const auto replacement=pathFromUtf8(resourceReplacement_.data());const auto &selected=resourceRows_[std::size_t(resourceRow_)];
    std::vector<ResourceRelinkPlan> plans;
    for(const auto &r:resourceRows_)if(r.ownerId==selected.ownerId || (resourceAllUses_ && r.kind==selected.kind && r.resolved==selected.resolved))
        plans.push_back(planResourceRelink(document_,r,replacement));
    auto executable=pluginWorkerExecutable(true);
    resourceCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=resourceCancel_;
    resourceJob_=ResourceJob::Validate;resourceJobEpoch_=resourceEpoch_;
    resourceFuture_=std::async(std::launch::async,[plans=std::move(plans),executable,cancel]() mutable {
        for(const auto &plan:plans)validateResourceRelink(plan,executable,cancel.get());
        ResourceJobResult result;result.plans=std::move(plans);return result;
    });
}
void AppShell::applyReadyResources(){
    if(resourceFuture_.valid() || resourcePlans_.empty())return;
    if(recorder_ || recordingOpen_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid())throw std::runtime_error(L("Finish recording or export before relocating resources."));
    stop();capturePluginStates();auto before=document_;
    applyResourceRelinks(document_,resourcePlans_);
    engine_.releasePrepared();auditionEngine_.releasePrepared();preparedDocument_.reset();pluginFailure_=false;
    if(waveformCancel_)waveformCancel_->store(true);
    waveform_.clear();waveformAsset_.clear();
    const auto path=pathToUtf8(sf2Path());std::snprintf(sfPath_.data(),sfPath_.size(),"%s",path.c_str());
    changed(std::move(before));refreshResources();status_=L("Resource paths updated. Save the project to keep them.");
}
void AppShell::resourcePanel(){
    if(resourceFuture_.valid() && resourceFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        const auto job=resourceJob_;resourceJob_=ResourceJob::None;
        try{
            auto result=resourceFuture_.get();
            if(resourceJobEpoch_==resourceEpoch_ && !resourceCancel_->load()){
                if(job==ResourceJob::Audit){
                    resourceRows_=std::move(result.rows);resourceRow_=resourceRows_.empty()?-1:0;
                    const auto missing=std::find_if(resourceRows_.begin(),resourceRows_.end(),[](const auto &r){return r.status!=ResourceStatus::Found;});
                    if(missing!=resourceRows_.end()){resourceRow_=int(missing-resourceRows_.begin());if(resourceAutoOpen_)resourceOpen_=true;}
                }else if(job==ResourceJob::Search){resourceSearch_=std::move(result.search);resourceNotice_=L("Search finished. Select a candidate, then validate it.");}
                else if(job==ResourceJob::Validate){resourcePlans_=std::move(result.plans);resourceNotice_=L("Validation passed. Apply relocation to update the project.");}
            }
        }catch(const std::exception &e){if(resourceJobEpoch_==resourceEpoch_ && !resourceCancel_->load())resourceError_=L(e.what());}
        if(resourceAuditPending_){const auto autoOpen=resourceAutoOpen_;refreshResources(autoOpen);}
    }
    if(!resourceOpen_)return;
    ImGui::SetNextWindowSize(ImVec2(810,600),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Project resources"),&resourceOpen_)){ImGui::End();return;}
    {
        auto run=[&](auto action){try{action();}catch(const std::exception &e){resourceError_=L(e.what());}};
        const bool busy=resourceFuture_.valid();
        ImGui::BeginDisabled(busy);
        if(ImGui::Button(L("Refresh resource list")))run([&]{refreshResources();});
        ImGui::EndDisabled();
        if(busy){ImGui::SameLine();if(ImGui::Button(L("Cancel resource operation"))){resourceCancel_->store(true);resourceNotice_=L("Resource operation cancelled.");}ImGui::TextUnformatted(L("Checking resources in background..."));}
        ImGui::TextWrapped("%s",L("Relocation changes paths only. Notes, presets, expressions and routing are preserved."));
        ImGui::BeginDisabled(resourceFuture_.valid());
        if(ImGui::BeginTable("##resources",3,ImGuiTableFlags_BordersInnerH|ImGuiTableFlags_RowBg|ImGuiTableFlags_ScrollY,ImVec2(0,170))){
            ImGui::TableSetupColumn(L("Resource owner"),ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(L("Type"),ImGuiTableColumnFlags_WidthFixed,70);
            ImGui::TableSetupColumn(L("Resource status"),ImGuiTableColumnFlags_WidthFixed,110);ImGui::TableHeadersRow();
            for(std::size_t i=0;i<resourceRows_.size();++i){const auto &r=resourceRows_[i];ImGui::PushID(int(i));ImGui::TableNextRow();ImGui::TableNextColumn();
                if(ImGui::Selectable(r.name.c_str(),resourceRow_==int(i),ImGuiSelectableFlags_SpanAllColumns)){
                    resourceRow_=int(i);resourcePlans_.clear();resourceSearch_={};resourceReplacement_.fill(0);resourceError_.clear();resourceNotice_.clear();
                }
                ImGui::TableNextColumn();ImGui::TextUnformatted(r.kind.c_str());ImGui::TableNextColumn();
                ImGui::TextUnformatted(L(r.status==ResourceStatus::Found?"Resource found":r.status==ResourceStatus::Missing?"Resource missing":"Resource unavailable"));ImGui::PopID();
            }ImGui::EndTable();
        }
        if(resourceRows_.empty())ImGui::TextDisabled("%s",L("No external instrument or effect resources."));
        if(resourceRow_>=0 && std::size_t(resourceRow_)<resourceRows_.size()){
            const auto &selected=resourceRows_[std::size_t(resourceRow_)];
            ImGui::TextWrapped("%s: %s",L("Current path"),pathToUtf8(selected.resolved).c_str());
            if(!selected.error.empty())ImGui::TextWrapped("%s",selected.error.c_str());
            ImGui::SetNextItemWidth(-1);
            if(ImGui::InputText("##replacement-path",resourceReplacement_.data(),resourceReplacement_.size()))resourcePlans_.clear();
            auto choose=[&](const std::filesystem::path &path){if(!path.empty()){const auto text=pathToUtf8(path);if(text.size()>=resourceReplacement_.size())throw std::runtime_error("Replacement path too long");std::snprintf(resourceReplacement_.data(),resourceReplacement_.size(),"%s",text.c_str());resourcePlans_.clear();}};
            if(ImGui::Button(L("Choose replacement...")))run([&]{choose(selected.kind=="vst3" || selected.kind=="clap"?choosePluginFile():chooseAudioFile());});
            if(selected.kind=="vst3"){ImGui::SameLine();if(ImGui::Button(L("Choose bundle folder...")))run([&]{choose(chooseAudioFolder());});}
            ImGui::SameLine();if(ImGui::Button(L("Search folder...")))run([&]{const auto folder=chooseAudioFolder();if(!folder.empty())startResourceSearch(folder);});
            if(ImGui::Checkbox(L("Update all uses of this path"),&resourceAllUses_))resourcePlans_.clear();
            if(!resourceSearch_.candidates.empty()){
                if(ImGui::BeginChild("##candidates",ImVec2(0,85),ImGuiChildFlags_Borders))for(const auto &candidate:resourceSearch_.candidates){const auto text=pathToUtf8(candidate);if(ImGui::Selectable(text.c_str(),text==resourceReplacement_.data()))run([&]{choose(candidate);});}ImGui::EndChild();
            }
            if(resourceSearch_.truncated)ImGui::TextWrapped("%s",L("Search limit reached. Choose a narrower folder."));
            if(resourceSearch_.visited)ImGui::Text("%s: %zu / %zu",L("Searched entries / candidates"),resourceSearch_.visited,resourceSearch_.candidates.size());
            if(selected.kind=="vst3" || selected.kind=="clap")ImGui::TextWrapped("%s",L("Choose the original plugin. Isolated validation checks state and outputs; older projects do not store a plugin class fingerprint."));
            ImGui::BeginDisabled(resourceFuture_.valid() || !resourceReplacement_[0]);
            if(ImGui::Button(L("Validate replacement")))run([&]{startResourceValidation();});
            auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();resourceValidateBox_={a.x,a.y,b.x,b.y};ImGui::EndDisabled();
            ImGui::SameLine();ImGui::BeginDisabled(resourceFuture_.valid() || resourcePlans_.empty());
            if(ImGui::Button(L("Apply relocation")))run([&]{applyReadyResources();});
            a=ImGui::GetItemRectMin();b=ImGui::GetItemRectMax();resourceApplyBox_={a.x,a.y,b.x,b.y};ImGui::EndDisabled();
        }
        ImGui::EndDisabled();
        if(!resourceNotice_.empty())ImGui::TextWrapped("%s",resourceNotice_.c_str());
        if(!resourceError_.empty())ImGui::TextWrapped("%s",resourceError_.c_str());
    }
    ImGui::End();
}
}
