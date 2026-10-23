// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::exportMasteringControls(){
    auto box=[](auto &bounds){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();bounds={a.x,a.y,b.x,b.y};};
    const bool open=ImGui::CollapsingHeader(L("Loudness and dither"));box(exportMasteringBox_);if(!open)return;
    const char *labels[]={"Off","True-peak normalization","Integrated loudness (LUFS)"};
    int selected=static_cast<int>(exportMastering_.normalization);
    ImGui::SetNextItemWidth(210);const bool combo=ImGui::BeginCombo(L("Normalization"),L(labels[selected]));box(exportNormalizationBox_);
    if(combo){for(int i=0;i<3;++i){if(ImGui::Selectable(L(labels[i]),selected==i))exportMastering_.normalization=static_cast<ExportNormalization>(i);box(exportNormalizationItems_[i]);}ImGui::EndCombo();}
    ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar,true);
    if(exportMastering_.normalization==ExportNormalization::IntegratedLoudness){
        ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Target loudness (LUFS)"),&exportMastering_.targetLufs,0,0,"%.1f");box(exportLufsBox_);
        exportMastering_.targetLufs=std::isfinite(exportMastering_.targetLufs)?std::clamp(exportMastering_.targetLufs,-70.,0.):-14.;
    }
    if(exportMastering_.normalization!=ExportNormalization::None){
        ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("True-peak ceiling (dBTP)"),&exportMastering_.targetPeakDbtp,0,0,"%.1f");box(exportPeakCeilingBox_);
        exportMastering_.targetPeakDbtp=std::isfinite(exportMastering_.targetPeakDbtp)?std::clamp(exportMastering_.targetPeakDbtp,-60.,0.):-1.;
        ImGui::TextWrapped("%s",L("Applies one gain to the rendered mix. The true-peak ceiling may limit the loudness target; dynamics are preserved."));
    }
    ImGui::PopItemFlag();bool dither=exportMastering_.dither==ExportDither::Tpdf;
    ImGui::BeginDisabled(exportEncodingIndex_==0);if(ImGui::Checkbox(L("TPDF dither (PCM WAV)"),&dither))exportMastering_.dither=dither?ExportDither::Tpdf:ExportDither::None;box(exportDitherBox_);ImGui::EndDisabled();
    ImGui::TextWrapped("%s",L("Dither is applied once after normalization for 16/24-bit PCM WAV. Audio processing precedes lossy encoding; MIDI is unchanged. Lossy encoding may change true peaks."));
}
void AppShell::appendMasteringResult(){
    const auto &report=exportMasteringReport_;if(!report.completed)return;
    status_=L(status_.c_str());char value[96]{};
    if(report.after.integratedLufs){std::snprintf(value,sizeof(value),"%.1f LUFS",*report.after.integratedLufs);status_+=" ";status_+=value;}
    if(report.after.truePeak>0){std::snprintf(value,sizeof(value),"%.2f dBTP",20*std::log10(report.after.truePeak));status_+=" / ";status_+=value;}
    std::snprintf(value,sizeof(value),"%+.2f dB",report.gainDb);status_+="; ";status_+=L("Gain");status_+=" ";status_+=value;
    if(report.peakLimited){status_+="; ";status_+=L("Limited by true-peak ceiling");}
    else if(!report.targetReached){status_+="; ";status_+=L("Loudness target not reached");}
    if(report.ditherApplied)status_+="; TPDF";
    if(report.preLossyEncoding){status_+="; ";status_+=L("Measured before lossy encoding");}
    if(report.clippedSamples){status_+="; ";status_+=L("PCM clipped samples");status_+=" "+std::to_string(report.clippedSamples);}
}
}
