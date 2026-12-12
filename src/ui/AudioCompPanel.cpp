// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/AudioCompEdit.h"
#include "core/Paths.h"
#include "core/PatternEdit.h"
#include "project/AudioComp.h"
#include "instruments/sampler/SampleAsset.h"
#include <cstdio>
namespace cw {
void AppShell::newCompFromTakes(std::optional<std::size_t> channel){
    if(document_.audioComps.size()>=64)throw std::runtime_error("Audio comp limit exceeded");auto comp=audioCompFromTakes(document_,channel.value_or(channelIndex_));const auto before=document_;compSelected_=comp.id;compSplitSeconds_=double(comp.frames)/comp.rate/2;document_.audioComps.push_back(std::move(comp));changed(before);closeChannelSettings(channel);showPanel("audio-comp",compOpen_);compError_.clear();
}
void AppShell::newCompFromFile(const std::filesystem::path &path){
    const auto info=SampleAsset::inspect(path);AudioComp c;c.id=newId();c.name=pathToUtf8(path.stem())+" [comp]";c.channelId=newId();c.patternId=newId();c.noteId=newId();c.at=recordingBeat(playbackBeat());c.rate=audioSettings_.sampleRate;c.takes={{newId(),pathToUtf8(path.filename()),pathToUtf8(std::filesystem::absolute(path)),unsigned(info.sampleRate),0,info.frames,0}};c.frames=compTakeFrames(c.takes[0],c.rate);c.sections={{newId(),c.takes[0].id,0,c.frames,0,1}};validateAudioComp(c);
    if(document_.audioComps.size()>=64)throw std::runtime_error("Audio comp limit exceeded");const auto before=document_;compSelected_=c.id;compSplitSeconds_=double(c.frames)/c.rate/2;document_.audioComps.push_back(std::move(c));changed(before);showPanel("audio-comp",compOpen_);compError_.clear();
}
void AppShell::loadCompWaveform(const CompTake &take){
    if(compWaveFuture_.valid())throw std::runtime_error("Wait for waveform loading to finish");compWaveCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=compWaveCancel_;const auto base=base_;
    compWaveFuture_=std::async(std::launch::async,[take,cancel,base]{auto path=pathFromUtf8(take.asset);if(path.is_relative())path=base/path;const auto info=SampleAsset::inspect(path);if(info.sampleRate!=take.rate)throw std::runtime_error("Comp source no longer matches its saved range");return CompWave{take,SampleAsset::waveform(path,512,cancel.get(),take.firstFrame,take.frames)};});
}
void AppShell::startCompRender(){
    if(recorder_ || midiTake_ || pluginTake_ || recordingFuture_.valid() || exportFuture_.valid() || compFuture_.valid())throw std::runtime_error("Finish the active operation before rendering a comp");
    const auto found=std::find_if(document_.audioComps.begin(),document_.audioComps.end(),[&](const auto &c){return c.id==compSelected_;});if(found==document_.audioComps.end())throw std::runtime_error("Select an audio comp");
    const auto folder=storageDirectory(StorageLocation::Recordings);std::filesystem::create_directories(folder);const auto output=folder/("Comp-"+newId()+".wav");const auto base=base_;compCancel_=std::make_shared<std::atomic<bool>>(false);compProgress_=std::make_shared<std::atomic<float>>(0);auto cancel=compCancel_;auto progress=compProgress_;compError_.clear();
    compFuture_=std::async(std::launch::async,[recipe=*found,base,output,cancel,progress]() mutable {
        renderAudioComp(recipe,base,output,cancel.get(),progress.get());
        return CompJob{std::move(recipe),output};
    });
}
void AppShell::applyReadyComp(){
    if(!compReady_)return;
    if(recorder_ || midiTake_ || pluginTake_ || recordingFuture_.valid() || exportFuture_.valid())throw std::runtime_error("Finish the active operation before applying a comp");
    const auto result=*compReady_;stop();auto next=applyAudioComp(document_,result.recipe,result.output);
    if(next.patterns.size()>document_.patterns.size()){
        next.patterns.back().arrangementOnly=true;
        bindAudioClipChannel(next.patterns.back(),result.recipe.channelId);
    }
    const auto before=document_;document_=std::move(next);changed(before);channelIndex_=std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &c){return c.id==result.recipe.channelId;})-document_.channels.begin();playlistVisible_=true;compReady_.reset();status_="Comp rendered and applied; original recordings retained.";
}
void AppShell::compPanel(){
    if(compWaveFuture_.valid() && compWaveFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        if(compWaveCancel_->load())compWaveFuture_={};
        else try{compWave_=compWaveFuture_.get();}catch(const std::exception &e){compError_=L(e.what());}
    }
    if(compFuture_.valid() && compFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        if(compCancel_->load())compFuture_={};
        else try{
            compReady_=compFuture_.get();
            if(!recorder_ && !midiTake_ && !pluginTake_ && !recordingFuture_.valid() && !exportFuture_.valid())applyReadyComp();
            else compError_=L("Comp is ready. Finish the active operation before applying it.");
        }catch(const std::exception &e){compError_=L(e.what());}
    }
    auto f=dialog("audio-comp",L("Take Comping"),compOpen_,880,740);if(f)compEditor(*f);endDialog("audio-comp",f);
}
void AppShell::compEditor(Form &f){
    const bool busy=recorder_ || midiTake_ || pluginTake_ || recordingFuture_.valid() || exportFuture_.valid() || compFuture_.valid();
    auto action=[&](auto fn){try{fn();compError_.clear();}catch(const std::exception &e){compError_=L(e.what());}};
    f.dim(L("Choose takes by dragging across a lane. The comp keeps its length and original recordings."));
    f.pushDisabled(busy);
    f.pushDisabled(channelIndex_>=document_.channels.size() || !document_.channels[channelIndex_].recordedTakes || document_.audioComps.size()>=64);
    if(f.button(L("Create comp from takes")))action([&]{newCompFromTakes();});f.popDisabled();f.sameLine();
    if(f.button(L("New comp from WAV...")))requestFile(FileDialogKind::AudioFile,[this](const auto &path){try{newCompFromFile(path);}catch(const std::exception &e){compError_=e.what();}});
    f.popDisabled();
    if(compReady_){f.wrapped(pathToUtf8(compReady_->output));f.pushDisabled(busy);if(f.button(L("Apply rendered comp")))action([&]{applyReadyComp();});f.sameLine();if(f.button(L("Keep comp file only")))compReady_.reset();f.popDisabled();}
    if(document_.audioComps.empty()){f.dim(L("Create a comp from loop takes or add independent recordings."));if(!compError_.empty())f.warning(compError_);return;}
    int selected=0;std::vector<std::string> names;for(std::size_t i=0;i<document_.audioComps.size();++i){names.push_back(document_.audioComps[i].name);if(document_.audioComps[i].id==compSelected_)selected=int(i);}if(f.combo(L("Comp recipe"),selected,names)){compSection_=0;compTake_=0;}compSelected_=document_.audioComps[selected].id;auto &c=document_.audioComps[selected];
    f.pushDisabled(busy);f.textField(L("Comp name"),c.name);f.number(L("Seam duration (ms)"),c.fadeMs,0,200,1,"%.2f");f.checkbox(L("Equal-power crossfades"),c.equalPower);f.sameLine();f.checkbox(L("Fade output edges"),c.fadeEdges);f.sameLine();f.checkbox(L("Mute original tracks"),c.muteOriginals);
    const auto &theme=g().theme();const auto box=f.row(210);g().inset(box);const auto origin=g().beginScroll("comp-lanes",box,float(c.takes.size()*34+22),compScroll_);const float label=140,gridWidth=box.w-label-18;
    g().dl().pushClip(box);
    for(std::size_t i=0;i<c.takes.size();++i){auto &take=c.takes[i];gui::Gui::Scope scope(g(),take.id);const gui::Rect row{origin.x+2,origin.y+22+float(i)*34,box.w-18,32},grid{row.x+label,row.y,gridWidth,32};if(row.bottom()<box.y || row.y>box.bottom())continue;
        g().dl().fill(row,i==std::size_t(compTake_)?theme.panelDark:theme.panelInset);g().label({row.x+4,row.y,label-8,row.h},take.name,theme.textDim);
        const auto color=theme.clipColors[i%theme.clipColors.size()];const auto start=std::max(0.,take.timelineSeconds*c.rate),end=std::min(double(c.frames),take.timelineSeconds*c.rate+double(compTakeFrames(take,c.rate)));
        if(end>start)g().dl().fill({grid.x+float(start/c.frames)*grid.w,grid.y+2,float((end-start)/c.frames)*grid.w,grid.h-4},gui::withAlpha(color,.16f));
        if(compWave_ && compWave_->take==take){for(std::size_t n=0;n<compWave_->peaks.size();++n){const auto pos=take.timelineSeconds*c.rate+double(n)*compTakeFrames(take,c.rate)/compWave_->peaks.size();if(pos<0 || pos>c.frames)continue;const auto x=grid.x+float(pos/c.frames)*grid.w,h=std::min(1.f,compWave_->peaks[n])*12;g().dl().vline(x,grid.cy()-h,grid.cy()+h,gui::withAlpha(color,.65f));}}
        for(const auto &region:c.sections)if(region.takeId==take.id)g().dl().roundFill({grid.x+float(double(region.first)/c.frames)*grid.w,grid.y+7,std::max(1.f,float(double(region.end-region.first)/c.frames)*grid.w),grid.h-14},2,gui::withAlpha(color,.7f));
        const auto input=g().behavior(g().id("comp-lane"),grid,!busy);auto at=[&]{return std::uint64_t(std::llround(std::clamp(double((g().mouse().x-grid.x)/grid.w),0.,1.)*c.frames));};
        if(input.pressed){compTake_=int(i);compDragging_=true;compDragTake_=take.id;compDragFrame_=at();}
        if(compDragging_ && compDragTake_==take.id){const auto frame=at();const auto first=std::min(frame,compDragFrame_),last=std::max(frame,compDragFrame_);g().dl().stroke({grid.x+float(double(first)/c.frames)*grid.w,grid.y,std::max(1.f,float(double(last-first)/c.frames)*grid.w),grid.h},theme.accent);if(!g().down(0)){compDragging_=false;action([&]{if(last-first>=2)chooseCompRange(c,take.id,first,last);else{const auto section=std::find_if(c.sections.begin(),c.sections.end(),[&](const auto &r){return frame>=r.first && frame<r.end;});if(section!=c.sections.end())chooseCompRange(c,take.id,section->first,section->end);}});g().dl().popClip();g().endScroll();f.popDisabled();return;}}
    }
    g().dl().popClip();g().endScroll();compTake_=std::clamp(compTake_,0,int(c.takes.size())-1);
    f.pushDisabled(compWaveFuture_.valid());if(f.button(L("Load selected take waveform")))action([&]{loadCompWaveform(c.takes[compTake_]);});f.popDisabled();f.sameLine();
    if(f.button(L("Add recording...")))requestFile(FileDialogKind::AudioFile,[this,id=c.id](const auto &path){try{const auto info=SampleAsset::inspect(path);const auto found=std::find_if(document_.audioComps.begin(),document_.audioComps.end(),[&](const auto &r){return r.id==id;});if(found==document_.audioComps.end())throw std::runtime_error("Select an audio comp");auto before=document_;found->takes.push_back({newId(),pathToUtf8(path.filename()),pathToUtf8(std::filesystem::absolute(path)),unsigned(info.sampleRate),0,info.frames,0});try{validate(document_);}catch(...){document_=std::move(before);throw;}changed(before);}catch(const std::exception &e){compError_=e.what();}});
    std::vector<std::string> sections;for(std::size_t i=0;i<c.sections.size();++i){char label[96];std::snprintf(label,sizeof(label),"%zu | %.3f - %.3f s",i+1,double(c.sections[i].first)/c.rate,double(c.sections[i].end)/c.rate);sections.push_back(label);}compSection_=std::clamp(compSection_,0,int(sections.size())-1);f.combo(L("Comp section"),compSection_,sections);
    auto &section=c.sections[compSection_];std::vector<std::string> takes;int chosen=0;for(std::size_t i=0;i<c.takes.size();++i){takes.push_back(c.takes[i].name);if(c.takes[i].id==section.takeId)chosen=int(i);}if(f.combo(L("Section take"),chosen,takes)){action([&]{chooseCompRange(c,c.takes[chosen].id,section.first,section.end);});f.popDisabled();return;}
    double source=double(section.source)/c.rate;const auto &take=*std::find_if(c.takes.begin(),c.takes.end(),[&](const auto &t){return t.id==section.takeId;});if(f.number(L("Source offset (seconds)"),source,0,double(compTakeFrames(take,c.rate)-(section.end-section.first))/c.rate,.01,"%.6f"))section.source=std::uint64_t(std::llround(source*c.rate));f.number(L("Section gain"),section.gain,0,4,.05,"%.3f");
    f.number(L("Split at (seconds)"),compSplitSeconds_,0,double(c.frames)/c.rate,.01,"%.6f");if(f.button(L("Split comp section"))){action([&]{splitCompSection(c,std::uint64_t(std::llround(compSplitSeconds_*c.rate)));});f.popDisabled();return;}
    f.popDisabled();
    const auto seams=planCompSeams(c);unsigned edges=0;for(const auto &seam:seams)edges+=seam.halfOverlap==0 && seam.edgeFade!=0;if(edges)f.warning(L("Some joins have no source handles: edge fades will preserve timing."));
    if(compFuture_.valid()){f.progress(compProgress_->load(),L("Rendering comp..."));if(f.button(L("Cancel comp rendering")))compCancel_->store(true);}else{f.pushDisabled(busy);if(f.button(L("Render and apply comp"),gui::ButtonStyle::Accent))action([&]{startCompRender();});f.popDisabled();}
    if(compWaveFuture_.valid()){f.dim(L("Loading take waveform..."));if(f.button(L("Cancel waveform loading")))compWaveCancel_->store(true);}if(!compError_.empty())f.warning(compError_);
}
} // namespace cw
