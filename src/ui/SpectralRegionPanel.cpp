// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <cstdio>
#include <algorithm>
namespace cw {
void AppShell::commitSpectralRegions(std::vector<SpectralRegion> regions){
    validateSpectralRegions(regions);
    if(regions==spectralRegions_)return;
    if(spectralRegionUndo_.size()==64)spectralRegionUndo_.erase(spectralRegionUndo_.begin());
    spectralRegionUndo_.push_back(spectralRegions_);spectralRegionRedo_.clear();
    spectralRegions_=std::move(regions);spectralRenderedStale_=true;
}
void AppShell::spectralRegionPanel(Form &f){
    const auto &t=g().theme();
    const bool busy=spectrumFuture_.valid() || spectralRenderFuture_.valid();
    f.heading(L("Time-frequency regions"));
    f.dim(L("Times are relative to analysis start. Overlaps add dB, limited to -120 to +24 dB."));
    {
        const float rowH=20;
        const gui::Rect box=f.row(rowH*float(std::max<std::size_t>(spectralRegions_.size(),1)+1)+4);
        g().inset(box);
        const float columns[]={0,.2f,.5f,.82f};
        const char *headers[]={L("Region"),L("Seconds"),"Hz","dB"};
        g().dl().fill({box.x+1,box.y+1,box.w-2,rowH},t.panelDark);
        for(int c=0;c<4;++c)g().label({box.x+6+columns[c]*box.w,box.y+1,box.w*.3f,rowH},headers[c],t.textDim,t.smallFont);
        for(std::size_t i=0;i<spectralRegions_.size();++i){
            const auto &region=spectralRegions_[i];
            gui::Gui::Scope scope(g(),std::uint64_t(i));
            const gui::Rect row{box.x+1,box.y+1+rowH*float(i+1),box.w-2,rowH};
            const auto label=std::to_string(i+1)+(region.enabled?"":" [off]");
            if(g().selectable(label+"##region",row,spectralRegionIndex_==int(i),!busy)){spectralRegionIndex_=int(i);spectralRegionDraft_=region;}
            char text[64];
            std::snprintf(text,sizeof(text),"%.3f - %.3f",region.startSeconds,region.endSeconds);g().label({row.x+6+columns[1]*row.w,row.y,row.w*.3f,rowH},text,t.text,t.smallFont);
            std::snprintf(text,sizeof(text),"%.1f - %.1f",region.lowerHz,region.upperHz);g().label({row.x+6+columns[2]*row.w,row.y,row.w*.32f,rowH},text,t.text,t.smallFont);
            std::snprintf(text,sizeof(text),"%.2f",region.gainDb);g().label({row.x+6+columns[3]*row.w,row.y,row.w*.18f,rowH},text,t.text,t.smallFont);
        }
    }
    f.pushDisabled(busy || !spectrumResult_);
    auto &draft=spectralRegionDraft_;
    f.number(L("Region start / s"),draft.startSeconds,0,1e6,.01,"%.3f");
    f.number(L("Region end / s"),draft.endSeconds,0,1e6,.01,"%.3f");
    f.number(L("Band from / Hz"),draft.lowerHz,0,1e6,1,"%.1f");
    f.number(L("Band to / Hz"),draft.upperHz,0,1e6,1,"%.1f");
    f.number(L("Band gain / dB"),draft.gainDb,-120,24,.1,"%.2f");
    f.number(L("Edge fade / s"),draft.fadeSeconds,0,60,.01,"%.3f");
    f.checkbox(L("Region enabled"),draft.enabled);
    if(f.button(L("Add region")))try{auto next=spectralRegions_;next.push_back(draft);commitSpectralRegions(std::move(next));spectralRegionIndex_=int(spectralRegions_.size())-1;}catch(const std::exception &e){spectrumError_=e.what();}
    f.sameLine();
    f.pushDisabled(spectralRegionIndex_<0 || spectralRegionIndex_>=int(spectralRegions_.size()));
    if(f.button(L("Apply region")))try{auto next=spectralRegions_;next[std::size_t(spectralRegionIndex_)]=draft;commitSpectralRegions(std::move(next));}catch(const std::exception &e){spectrumError_=e.what();}
    f.sameLine();
    if(f.button(L("Remove region"))){auto next=spectralRegions_;next.erase(next.begin()+spectralRegionIndex_);commitSpectralRegions(std::move(next));spectralRegionIndex_=-1;}
    f.popDisabled();
    f.pushDisabled(spectralRegionUndo_.empty());
    if(f.button(L("Undo region edit"))){spectralRegionRedo_.push_back(spectralRegions_);spectralRegions_=std::move(spectralRegionUndo_.back());spectralRegionUndo_.pop_back();spectralRegionIndex_=-1;spectralRenderedStale_=true;}
    f.popDisabled();
    f.sameLine();
    f.pushDisabled(spectralRegionRedo_.empty());
    if(f.button(L("Redo region edit"))){spectralRegionUndo_.push_back(spectralRegions_);spectralRegions_=std::move(spectralRegionRedo_.back());spectralRegionRedo_.pop_back();spectralRegionIndex_=-1;spectralRenderedStale_=true;}
    f.popDisabled();
    f.popDisabled();
    f.dim(L("Region edges use STFT window centers; changes spread over one FFT window. Render to hear edits."));
}
}
