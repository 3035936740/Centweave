// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <imgui.h>
#include <algorithm>
namespace cw {
void AppShell::builtinEffectsPanel(){
    if(!builtinEffectsOpen_)return;
    ImGui::SetNextWindowSize(ImVec2(540,680),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Built-in reverb and limiter"),&builtinEffectsOpen_)){ImGui::End();return;}
    mixerSelection_=std::clamp(mixerSelection_,0,int(document_.mixer.size())-1);
    if(mixerSelection_==0)ImGui::TextUnformatted(L("Master"));else ImGui::Text("%s %d",L("Insert"),mixerSelection_);
    ImGui::TextWrapped("%s",L("Enabling effects or changing pre-delay/lookahead stops playback to rebuild compensation."));
    auto draft=document_.mixer[std::size_t(mixerSelection_)];bool edited=false;
    ImGui::BeginDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid());
    auto box=[](){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    edited|=ImGui::Checkbox(L("Built-in reverb"),&draft.reverbEnabled);reverbEnableBox_=box();
    auto value=[&](const char *label,double &target,double minimum,double maximum){ImGui::SetNextItemWidth(120);auto next=target;if(ImGui::InputDouble(L(label),&next,0,0,"%.3f",ImGuiInputTextFlags_EnterReturnsTrue) && std::isfinite(next)){target=std::clamp(next,minimum,maximum);edited=true;}};
    value("Reverb wet mix",draft.reverbMix,0,1);value("Room size / ms",draft.reverbRoomMs,10,200);
    value("Decay RT60 / seconds",draft.reverbRt60,.03,60);value("Pre-delay / ms",draft.reverbPreDelayMs,0,500);
    if(ImGui::TreeNode(L("Reverb tone and diffusion"))){
        value("Reverb low cut / Hz",draft.reverbLowCutHz,10,500);value("Reverb high cut / Hz",draft.reverbHighCutHz,1000,20000);
        value("Reverb damping",draft.reverbDamping,1,10);value("Reverb detune",draft.reverbDetune,0,50);value("Early reflections",draft.reverbEarly,0,2.5);ImGui::TreePop();
    }
    ImGui::Separator();edited|=ImGui::Checkbox(L("Lookahead limiter"),&draft.limiterEnabled);limiterEnableBox_=box();
    value("Limiter ceiling / dBFS",draft.limiterCeilingDb,-24,0);value("Lookahead / ms",draft.limiterLookaheadMs,1,20);builtinLookaheadBox_=box();
    value("Limiter release / ms",draft.limiterReleaseMs,1,1000);value("Limiter drive / dB",draft.limiterDriveDb,-12,24);
    ImGui::Text("GR %.2f dB",engine_.limiterReduction(std::size_t(mixerSelection_)));
    ImGui::TextWrapped("%s",L("Stereo-linked sample-peak limiter. True-peak oversampling is not enabled."));
    ImGui::EndDisabled();
    if(edited){
        const auto &current=document_.mixer[std::size_t(mixerSelection_)];
        const bool rebuild=draft.reverbEnabled!=current.reverbEnabled || draft.limiterEnabled!=current.limiterEnabled || draft.reverbPreDelayMs!=current.reverbPreDelayMs || draft.limiterLookaheadMs!=current.limiterLookaheadMs;
        if(rebuild){stop();engine_.releasePrepared();preparedDocument_.reset();}
        if(!mixBefore_)mixBefore_=document_;
        copyBuiltinEffects(draft,document_.mixer[std::size_t(mixerSelection_)]);mixEdited_=true;
    }
    ImGui::End();
}
}
