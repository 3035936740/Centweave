// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <imgui.h>
#include <algorithm>
namespace cw {
void AppShell::commitSpectralRegions(std::vector<SpectralRegion> regions){
    validateSpectralRegions(regions);
    if(regions==spectralRegions_)return;
    if(spectralRegionUndo_.size()==64)spectralRegionUndo_.erase(spectralRegionUndo_.begin());
    spectralRegionUndo_.push_back(spectralRegions_);spectralRegionRedo_.clear();
    spectralRegions_=std::move(regions);spectralRenderedStale_=true;
}
void AppShell::spectralRegionPanel(){
    if(!spectralRegionOpen_)return;
    ImGui::SetNextWindowSize(ImVec2(580,510),ImGuiCond_FirstUseEver);
    const auto *viewport=ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(std::max(viewport->WorkPos.x,std::min(viewport->WorkPos.x+840,viewport->WorkPos.x+viewport->WorkSize.x-580)),std::max(viewport->WorkPos.y,std::min(viewport->WorkPos.y+90,viewport->WorkPos.y+viewport->WorkSize.y-510))),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Time-frequency regions"),&spectralRegionOpen_)){ImGui::End();return;}
    const bool busy=spectrumFuture_.valid() || spectralRenderFuture_.valid();
    ImGui::TextWrapped("%s",L("Times are relative to analysis start. Overlaps add dB, limited to -120 to +24 dB."));
    if(ImGui::BeginTable("##spectral-regions",4,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg|ImGuiTableFlags_ScrollY,ImVec2(0,130))){
        ImGui::TableSetupColumn(L("Region"));ImGui::TableSetupColumn(L("Seconds"));ImGui::TableSetupColumn("Hz");ImGui::TableSetupColumn("dB");ImGui::TableHeadersRow();
        for(std::size_t i=0;i<spectralRegions_.size();++i){const auto &region=spectralRegions_[i];ImGui::PushID(int(i));ImGui::TableNextRow();ImGui::TableNextColumn();const auto label=std::to_string(i+1)+(region.enabled?"":" [off]");if(ImGui::Selectable(label.c_str(),spectralRegionIndex_==int(i),ImGuiSelectableFlags_SpanAllColumns) && !busy){spectralRegionIndex_=int(i);spectralRegionDraft_=region;}
            ImGui::TableNextColumn();ImGui::Text("%.3f - %.3f",region.startSeconds,region.endSeconds);ImGui::TableNextColumn();ImGui::Text("%.1f - %.1f",region.lowerHz,region.upperHz);ImGui::TableNextColumn();ImGui::Text("%.2f",region.gainDb);ImGui::PopID();}
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(busy || !spectrumResult_);
    auto &draft=spectralRegionDraft_;
    ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Region start / s"),&draft.startSeconds);ImGui::SameLine();ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Region end / s"),&draft.endSeconds);
    ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Band from / Hz"),&draft.lowerHz);ImGui::SameLine();ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Band to / Hz"),&draft.upperHz);
    ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Band gain / dB"),&draft.gainDb);ImGui::SameLine();ImGui::SetNextItemWidth(100);ImGui::InputDouble(L("Edge fade / s"),&draft.fadeSeconds);
    ImGui::Checkbox(L("Region enabled"),&draft.enabled);
    auto box=[](){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    if(ImGui::Button(L("Add region")))try{auto next=spectralRegions_;next.push_back(draft);commitSpectralRegions(std::move(next));spectralRegionIndex_=int(spectralRegions_.size())-1;}catch(const std::exception &e){spectrumError_=e.what();}
    spectralRegionAddBox_=box();ImGui::SameLine();
    ImGui::BeginDisabled(spectralRegionIndex_<0 || spectralRegionIndex_>=int(spectralRegions_.size()));
    if(ImGui::Button(L("Apply region")))try{auto next=spectralRegions_;next[std::size_t(spectralRegionIndex_)]=draft;commitSpectralRegions(std::move(next));}catch(const std::exception &e){spectrumError_=e.what();}
    spectralRegionApplyBox_=box();ImGui::SameLine();
    if(ImGui::Button(L("Remove region"))){auto next=spectralRegions_;next.erase(next.begin()+spectralRegionIndex_);commitSpectralRegions(std::move(next));spectralRegionIndex_=-1;}
    spectralRegionDeleteBox_=box();ImGui::EndDisabled();
    ImGui::BeginDisabled(spectralRegionUndo_.empty());
    if(ImGui::Button(L("Undo region edit"))){spectralRegionRedo_.push_back(spectralRegions_);spectralRegions_=std::move(spectralRegionUndo_.back());spectralRegionUndo_.pop_back();spectralRegionIndex_=-1;spectralRenderedStale_=true;}
    spectralRegionUndoBox_=box();ImGui::EndDisabled();ImGui::SameLine();ImGui::BeginDisabled(spectralRegionRedo_.empty());
    if(ImGui::Button(L("Redo region edit"))){spectralRegionUndo_.push_back(spectralRegions_);spectralRegions_=std::move(spectralRegionRedo_.back());spectralRegionRedo_.pop_back();spectralRegionIndex_=-1;spectralRenderedStale_=true;}
    spectralRegionRedoBox_=box();ImGui::EndDisabled();ImGui::EndDisabled();
    ImGui::TextWrapped("%s",L("Region edges use STFT window centers; changes spread over one FFT window. Render to hear edits."));
    if(!spectrumError_.empty())ImGui::TextWrapped("%s",spectrumError_.c_str());
    ImGui::End();
}
}
