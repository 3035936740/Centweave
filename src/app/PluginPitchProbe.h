// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/PluginPitchTest.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace cw {
// Offline diagnostic only. A plugin accepting an event says nothing about
// whether its DSP applies that event to one voice, every voice or no voice.
inline nlohmann::json probePluginPitch(IInstrument &instrument,unsigned inputChannel=0) {
    using Chord=pitchTest::Keys;
    using Triple=pitchTest::Frequencies;
    using pitchTest::chords;
    using pitchTest::tonic;
    const auto &ratios=pitchTest::justRatios;
    nlohmann::json result;
    SpectrumSettings settings;
    settings.fftSize=65536;
    settings.maxWindows=1;
    settings.minimumHz=180;
    settings.maximumHz=680;
    settings.thresholdDb=-90;
    pitchTest::Renderer renderer(instrument);
    const auto measure=[&](const char *label,Chord keys,Triple offsets,int count,bool reverse=false,bool held=false){
        nlohmann::json test={{"case",label},{"reverse",reverse}};
        Triple attack{}, target{};
        for(int i=0;i<count;++i) {
            target[i]=440*std::exp2((keys[i]-69+offsets[i]/100)/12.);
            attack[i]=held?440*std::exp2((keys[i]-69)/12.):target[i];
        }
        const auto &capture=renderer.capture(std::span(attack).first(count),inputChannel,reverse,
                                             std::span(target).first(held?count:0));
        const auto &accepted=renderer.accepted;
        const auto spectrum=analyzeSpectrum(capture,settings);
        double strongest=-180;
        for(const auto &peak:spectrum.peaks)strongest=std::max(strongest,peak.db);
        Triple measured{};
        for(int i=0;i<count;++i){
            const double equal=440*std::exp2((keys[i]-69)/12.);
            SpectralPeak best{0,-180};
            for(const auto &peak:spectrum.peaks)
                if(peak.db>best.db && std::abs(1200*std::log2(peak.hz/equal))<85)best=peak;
            const bool found=accepted[i] && best.hz>0 && best.db>=strongest-40;
            measured[i]=found?1200*std::log2(best.hz/equal):NAN;
            test["voices"].push_back({{"key",keys[i]},{"accepted",accepted[i]},
                {"targetCents",offsets[i]},{"measuredCents",measured[i]},
                {"measuredHz",found?nlohmann::json(best.hz):nlohmann::json(nullptr)}});
        }
        result["measurements"].push_back(std::move(test));
        return measured;
    };
    const auto reference=measure("single",tonic,{},1);
    const auto bent=measure("single",tonic,{35,0,0},1);
    const auto normal=measure("poly",tonic,{},3);
    const Triple detune{-30,0,30};
    const auto forward=measure("poly",tonic,detune,3);
    const auto reverse=measure("poly",tonic,detune,3,true);
    bool independent=true,global=true,unchanged=true;
    for(int i=0;i<3;++i){
        const double a=forward[i]-normal[i],b=reverse[i]-normal[i];
        independent &= std::abs(a-detune[i])<3 && std::abs(b-detune[i])<3;
        global &= std::abs(a-30)<3 && std::abs(b+30)<3;
        unchanged &= std::abs(a)<3 && std::abs(b)<3;
    }
    const double response=bent[0]-reference[0];
    result["singleShiftCents"]=response;
    result["observedResponse"]=independent?"independent":
        global?"last event bends all voices":
        unchanged && std::abs(response)<3?"no measurable tuning":
        unchanged && std::abs(response-35)<3?"single only":"inconclusive";
    result["scope"]="Default or selected patch, sustained fundamentals only. Null indicates an unresolved voice.";
    for(bool just:{false,true})for(int i=0;i<4;++i){
        Triple offsets{};
        if(just)for(int j=0;j<3;++j)
            offsets[j]=1200*std::log2(ratios[i][j])-100*(chords[i][j]-60);
        measure(just?"JI":"12-EDO",chords[i],offsets,3);
    }
    if(instrument.supportsLivePitch()){
        const auto held=measure("held",tonic,detune,3,false,true);
        bool follows=true,stationary=true;
        for(int i=0;i<3;++i){
            const double delta=held[i]-normal[i];
            follows &= std::abs(delta-detune[i])<3;
            stationary &= std::abs(delta)<3;
        }
        result["heldResponse"]=follows?"independent":stationary?"unchanged":"inconclusive";
    }else result["heldResponse"]="not advertised";
    // Keep the original probe order and append the two enharmonic JI roots.
    settings.maximumHz=950;
    for(const auto &cadence:pitchTest::cadences) {
        if(cadence.tonicRatio==1.)continue;
        for(bool just:{false,true}) {
            if(!just && cadence.flatSpelling)continue;
            for(std::size_t i=0;i<chords.size();++i) {
                auto keys=chords[i];
                Triple offsets{};
                for(std::size_t j=0;j<keys.size();++j) {
                    keys[j]+=6;
                    if(just)offsets[j]=1200*std::log2(cadence.tonicRatio*ratios[i][j])-100*(keys[j]-60);
                }
                measure(just?cadence.justGroup:cadence.equalGroup,keys,offsets,3);
            }
        }
    }
    return result;
}
} // namespace cw
