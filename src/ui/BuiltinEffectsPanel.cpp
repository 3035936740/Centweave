// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::builtinEffectsPanel(){
    auto f=dialog("builtin-effects",L("Built-in reverb and limiter"),builtinEffectsOpen_,500);
    if(f){
        mixerSelection_=std::clamp(mixerSelection_,0,int(document_.mixer.size())-1);
        std::vector<std::string> targets{L("Master")};
        for(std::size_t i=1;i<document_.mixer.size();++i)targets.push_back(std::string(L("Insert"))+" "+std::to_string(i));
        f->combo(L("Mixer track"),mixerSelection_,targets);
        f->dim(L("Prepared bypass and limiter lookahead within its latency budget update live. First activation or larger lookahead requires preparation."));
        auto draft=document_.mixer[std::size_t(mixerSelection_)];bool edited=false;
        f->pushDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid());
        auto value=[&](const char *label,double &target,double minimum,double maximum,double step){edited|=f->number(L(label),target,minimum,maximum,step,"%.3f");};
        f->heading(L("Built-in reverb"));
        edited|=f->checkbox(L("Built-in reverb"),draft.reverbEnabled);
        value("Reverb wet mix",draft.reverbMix,0,1,.01);value("Room size / ms",draft.reverbRoomMs,10,200,1);
        value("Decay RT60 / seconds",draft.reverbRt60,.03,60,.05);value("Pre-delay / ms",draft.reverbPreDelayMs,0,500,1);
        f->heading(L("Reverb tone and diffusion"));
        value("Reverb low cut / Hz",draft.reverbLowCutHz,10,500,1);value("Reverb high cut / Hz",draft.reverbHighCutHz,1000,20000,10);
        value("Reverb damping",draft.reverbDamping,1,10,.1);value("Reverb detune",draft.reverbDetune,0,50,.5);value("Early reflections",draft.reverbEarly,0,2.5,.05);
        f->heading(L("Lookahead limiter"));
        edited|=f->checkbox(L("Lookahead limiter"),draft.limiterEnabled);
        value("Limiter ceiling / dBFS",draft.limiterCeilingDb,-24,0,.1);value("Lookahead / ms",draft.limiterLookaheadMs,1,20,.1);
        value("Limiter release / ms",draft.limiterReleaseMs,1,1000,1);value("Limiter drive / dB",draft.limiterDriveDb,-12,24,.1);
        const double reduction=engine_.limiterReduction(std::size_t(mixerSelection_));
        char text[48];std::snprintf(text,sizeof(text),"GR %.2f dB",reduction);
        f->progress(float(std::clamp(std::abs(reduction)/24.,0.,1.)),text);
        f->dim(L("Stereo-linked sample-peak limiter. True-peak oversampling is not enabled."));
        if(engine_.hasPreparedLimiter(std::size_t(mixerSelection_))){
            const bool pending=playing_ && engine_.canUpdateLimiterLookahead(std::size_t(mixerSelection_),draft.limiterLookaheadMs) && engine_.activeLimiterLookaheadMs(std::size_t(mixerSelection_))!=draft.limiterLookaheadMs;
            f->dim(L(pending?"Preparing limiter lookahead; existing audio continues.":"Limiter lookahead ready; prepared latency is retained."));
        }
        f->popDisabled();
        if(edited){
            const auto &current=document_.mixer[std::size_t(mixerSelection_)];
            const bool rebuild=(draft.reverbEnabled!=current.reverbEnabled && !engine_.hasPreparedReverb(std::size_t(mixerSelection_))) || (draft.limiterEnabled!=current.limiterEnabled && !engine_.hasPreparedLimiter(std::size_t(mixerSelection_))) || (draft.limiterLookaheadMs!=current.limiterLookaheadMs && !engine_.canUpdateLimiterLookahead(std::size_t(mixerSelection_),draft.limiterLookaheadMs));
            if(rebuild){stop();engine_.releasePrepared();preparedDocument_.reset();}
            if(!mixBefore_)mixBefore_=document_;
            copyBuiltinEffects(draft,document_.mixer[std::size_t(mixerSelection_)]);mixEdited_=true;
        }
    }
    endDialog("builtin-effects",f);
}
}
