// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "platform/FileDialogs.h"
#include <algorithm>
#include <cstdio>
namespace cw {
void AppShell::refreshResources(bool autoOpen){
    ++resourceEpoch_;resourcePlans_.clear();resourceSearch_={};resourceRows_.clear();resourceRow_=-1;
    resourceReplacement_.clear();resourceError_.clear();resourceNotice_.clear();resourceAutoOpen_=autoOpen;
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
    const auto replacement=pathFromUtf8(resourceReplacement_);const auto &selected=resourceRows_[std::size_t(resourceRow_)];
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
    auto f=dialog("resources",L("Project resources"),resourceOpen_,720,560);
    if(f){
        const auto &t=g().theme();
        auto run=[&](auto action){try{action();}catch(const std::exception &e){resourceError_=L(e.what());}};
        const bool busy=resourceFuture_.valid();
        f->pushDisabled(busy);
        if(f->button(L("Refresh resource list")))run([&]{refreshResources();});
        f->popDisabled();
        if(busy){f->sameLine();if(f->button(L("Cancel resource operation"))){resourceCancel_->store(true);resourceNotice_=L("Resource operation cancelled.");}f->text(L("Checking resources in background..."),t.accent);}
        f->dim(L("Relocation changes paths only. Notes, presets, expressions and routing are preserved."));
        f->pushDisabled(busy);
        {
            const float rowH=22;
            const gui::Rect box=f->row(190);
            g().inset(box);
            const gui::Rect head{box.x+1,box.y+1,box.w-2,rowH};
            g().dl().fill(head,t.panelDark);
            g().label({head.x+8,head.y,head.w-200,rowH},L("Resource owner"),t.textDim,t.smallFont);
            g().label({head.right()-190,head.y,70,rowH},L("Type"),t.textDim,t.smallFont);
            g().label({head.right()-114,head.y,110,rowH},L("Resource status"),t.textDim,t.smallFont);
            const gui::Rect list{box.x+1,head.bottom(),box.w-2,box.h-rowH-2};
            const auto origin=g().beginScroll("rows",list,float(resourceRows_.size())*rowH,resourceScroll_);
            for(std::size_t i=0;i<resourceRows_.size();++i){
                const auto &r=resourceRows_[i];
                gui::Gui::Scope scope(g(),std::uint64_t(i));
                const gui::Rect row{list.x,origin.y+float(i)*rowH,list.w-10,rowH};
                if(row.bottom()<list.y || row.y>list.bottom())continue;
                if(g().selectable(r.name+"##row",row,resourceRow_==int(i),f->enabled())){
                    resourceRow_=int(i);resourcePlans_.clear();resourceSearch_={};resourceReplacement_.clear();resourceError_.clear();resourceNotice_.clear();
                }
                g().label({row.right()-190,row.y,70,rowH},r.kind,t.textDim,t.smallFont);
                const bool found=r.status==ResourceStatus::Found;
                g().label({row.right()-114,row.y,110,rowH},L(found?"Resource found":r.status==ResourceStatus::Missing?"Resource missing":"Resource unavailable"),found?t.green:t.red,t.smallFont);
            }
            g().endScroll();
        }
        if(resourceRows_.empty())f->dim(L("No external instrument or effect resources."));
        if(resourceRow_>=0 && std::size_t(resourceRow_)<resourceRows_.size()){
            const auto selected=resourceRows_[std::size_t(resourceRow_)];
            f->valueRow(L("Current path"),pathToUtf8(selected.resolved));
            if(!selected.error.empty())f->text(selected.error,t.red);
            if(f->textField("##replacement-path",resourceReplacement_,L("Replacement path")))resourcePlans_.clear();
            auto choose=[this](const std::filesystem::path &path){if(!path.empty()){resourceReplacement_=pathToUtf8(path);resourcePlans_.clear();}};
            const bool plugin=selected.kind=="vst3" || selected.kind=="clap";
            if(f->button(L("Choose replacement...")))requestFile(plugin?FileDialogKind::PluginFile:FileDialogKind::AudioFile,choose);
            if(selected.kind=="vst3"){f->sameLine();if(f->button(L("Choose bundle folder...")))requestFile(FileDialogKind::Folder,choose);}
            f->sameLine();
            if(f->button(L("Search folder...")))requestFile(FileDialogKind::Folder,[this](const std::filesystem::path &folder){try{startResourceSearch(folder);}catch(const std::exception &e){resourceError_=L(e.what());}});
            if(f->checkbox(L("Update all uses of this path"),resourceAllUses_))resourcePlans_.clear();
            for(std::size_t i=0;i<resourceSearch_.candidates.size() && i<64;++i){
                const auto text=pathToUtf8(resourceSearch_.candidates[i]);
                gui::Gui::Scope scope(g(),std::uint64_t(i)+100000);
                if(f->selectable(text,text==resourceReplacement_,gui::Icon::File))choose(resourceSearch_.candidates[i]);
            }
            if(resourceSearch_.truncated)f->warning(L("Search limit reached. Choose a narrower folder."));
            if(resourceSearch_.visited){char text[96];std::snprintf(text,sizeof(text),"%zu / %zu",resourceSearch_.visited,resourceSearch_.candidates.size());f->valueRow(L("Searched entries / candidates"),text);}
            if(plugin)f->dim(L("Choose the original plugin. Isolated validation checks state and outputs; older projects do not store a plugin class fingerprint."));
            f->pushDisabled(resourceReplacement_.empty());
            if(f->button(L("Validate replacement")))run([&]{startResourceValidation();});
            f->popDisabled();
            f->sameLine();
            f->pushDisabled(resourcePlans_.empty());
            if(f->button(L("Apply relocation"),gui::ButtonStyle::Accent))run([&]{applyReadyResources();});
            f->popDisabled();
        }
        f->popDisabled();
        if(!resourceNotice_.empty())f->text(resourceNotice_,t.green);
        if(!resourceError_.empty())f->text(resourceError_,t.red);
    }
    endDialog("resources",f,560);
}
}
