// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::exportMasteringControls(Form &f){
    f.heading(L("Loudness and dither"));
    static const char *labels[]={"Off","True-peak normalization","Integrated loudness (LUFS)"};
    int selected=static_cast<int>(exportMastering_.normalization);
    if(f.combo(L("Normalization"),selected,{L(labels[0]),L(labels[1]),L(labels[2])}))exportMastering_.normalization=static_cast<ExportNormalization>(std::clamp(selected,0,2));
    if(exportMastering_.normalization==ExportNormalization::IntegratedLoudness)
        f.number(L("Target loudness (LUFS)"),exportMastering_.targetLufs,-70,0,.1,"%.1f");
    if(exportMastering_.normalization!=ExportNormalization::None){
        f.number(L("True-peak ceiling (dBTP)"),exportMastering_.targetPeakDbtp,-60,0,.1,"%.1f");
        f.dim(L("Applies one gain to the rendered mix. The true-peak ceiling may limit the loudness target; dynamics are preserved."));
    }
    bool dither=exportMastering_.dither==ExportDither::Tpdf;
    f.pushDisabled(exportEncodingIndex_==0);
    if(f.checkbox(L("TPDF dither (PCM WAV)"),dither))exportMastering_.dither=dither?ExportDither::Tpdf:ExportDither::None;
    f.popDisabled();
    f.dim(L("Dither is applied once after normalization for 16/24-bit PCM WAV. Audio processing precedes lossy encoding; MIDI is unchanged. Lossy encoding may change true peaks."));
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
