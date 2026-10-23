// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "platform/windows/FileDialogs.h"
#include "plugins/PluginHost.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <imgui.h>
#include <numbers>
#include <tuple>
namespace cw {
void AppShell::mixerPanel() {
    auto *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + 272, viewport->Pos.y + viewport->Size.y - mixerHeight_ - 52));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x - 280, mixerHeight_));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + 272, viewport->Pos.y + viewport->Size.y - mixerHeight_ - 60));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x - 280, 8));
    ImGui::Begin("##mixer-splitter", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::InvisibleButton("##resize", ImVec2(ImGui::GetContentRegionAvail().x, 8));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (ImGui::IsItemActive())
        mixerHeight_ = std::clamp(mixerHeight_ - ImGui::GetIO().MouseDelta.y, 230.f,
                                  std::max(230.f, viewport->Size.y - 350));
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x + 272, viewport->Pos.y + viewport->Size.y - mixerHeight_ - 52));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x - 280, mixerHeight_));
    const float faderHeight = std::max(80.f, mixerHeight_ - 156);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 2));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 2));
    ImGui::Begin("##mixer", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(L("Mixer"));
    ImGui::SameLine();
    ImGui::TextDisabled("%s", L("Instrument -> Insert -> Master"));
    if (ImGui::Button(L("Add insert")) && document_.mixer.size() < 33) {
        stop();
        document_.mixer.push_back(MixerStrip{});
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(92);
    int route = document_.channels[channelIndex_].mixer;
    if (ImGui::InputInt(L("Route selected channel"), &route)) {
        if (!mixBefore_)
            mixBefore_ = document_;
        document_.channels[channelIndex_].mixer =
            std::clamp(route, 0, int(document_.mixer.size() - 1));
        mixEdited_ = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", document_.channels[channelIndex_].name.c_str());
    ImGui::BeginChild("##mixer-strips", ImVec2(ImGui::GetContentRegionAvail().x - 210, 0),
                      ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    for (std::size_t i = 0; i < document_.mixer.size(); ++i) {
        if (i)
            ImGui::SameLine(0, 8);
        ImGui::PushID(int(i));
        ImGui::BeginGroup();
        char title[48];
        if (i == 0)
            std::snprintf(title, sizeof(title), "%s", L("Master"));
        else
            std::snprintf(title, sizeof(title), L("Insert %d"), int(i));
        if (ImGui::Selectable(title, mixerSelection_ == int(i), 0, ImVec2(72, 18)))
            mixerSelection_ = int(i);
        auto &strip = document_.mixer[i];
        float gain = float(i == 0 ? document_.masterGain : strip.gain), pan = float(strip.pan);
        bool mute = strip.muted, solo = strip.solo;
        bool edited = false;
        auto pos = ImGui::GetCursorScreenPos();
        float peak = std::max((playing_ || enginePreviewing_) ? engine_.busPeak(i) : 0.f,
                              auditioning_ ? auditionEngine_.busPeak(i) : 0.f);
        auto *draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(ImVec2(pos.x + 46, pos.y), ImVec2(pos.x + 55, pos.y + faderHeight),
                            light_ ? IM_COL32(216, 224, 238, 255) : IM_COL32(35, 45, 60, 255), 3);
        for (int db : {0, -6, -12, -24, -48}) {
            auto tick = pos.y + float(-db) / 60 * faderHeight;
            draw->AddLine(ImVec2(pos.x + 46, tick), ImVec2(pos.x + 60, tick),
                          IM_COL32(111, 132, 153, 140));
            char text[12];
            std::snprintf(text, sizeof(text), "%d", db);
            draw->AddText(ImGui::GetFont(), 9, ImVec2(pos.x + 60, tick - 4),
                          IM_COL32(115, 132, 151, 200), text);
        }
        float height =
            std::clamp((20 * std::log10(std::max(peak, .001f)) + 60) / 60, 0.f, 1.f) * faderHeight;
        draw->AddRectFilled(ImVec2(pos.x + 46, pos.y + faderHeight - height),
                            ImVec2(pos.x + 55, pos.y + faderHeight),
                            peak > 1 ? IM_COL32(230, 85, 90, 255) : IM_COL32(82, 181, 155, 255), 3);
        float faderDb = gain > 0 ? std::max(-60.f, 20.f * std::log10(gain)) : -60.f;
        if (ImGui::VSliderFloat("##volume", ImVec2(30, faderHeight), &faderDb, -60,
                                i == 0 ? 0.f : 6.0206f, "")) {
            gain = faderDb <= -60 ? 0 : std::pow(10.f, faderDb / 20);
            edited = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%.1f dB", faderDb);
        float db = gain > 0 ? 20.f * std::log10(gain) : -96.f;
        ImGui::SetNextItemWidth(72);
        if (ImGui::InputFloat("##gain-db", &db, 0, 0, "%.1f dB",
                              ImGuiInputTextFlags_EnterReturnsTrue) &&
            std::isfinite(db)) {
            db = std::clamp(db, -96.f, i == 0 ? 0.f : 20.f * std::log10(2.f));
            gain = db <= -96.f ? 0.f : std::pow(10.f, db / 20.f);
            edited = true;
        }
        if (i == 0) {
            auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            masterDbBox_ = {a.x, a.y, b.x, b.y};
        }
        ImGui::SetNextItemWidth(72);
        edited |= ImGui::SliderFloat("##pan", &pan, -1, 1, "%.1f");
        edited |= ImGui::Checkbox("M", &mute);
        if (i) {
            ImGui::SameLine();
            edited |= ImGui::Checkbox("S", &solo);
        }
        if (edited) {
            if (!mixBefore_)
                mixBefore_ = document_;
            if (i == 0)
                document_.masterGain = gain;
            else
                strip.gain = gain;
            strip.pan = pan;
            strip.muted = mute;
            strip.solo = solo;
            mixEdited_ = true;
        }
        ImGui::EndGroup();
        if (ImGui::BeginDragDropTarget()) {
            if (auto *payload = ImGui::AcceptDragDropPayload("CW_CHANNEL")) {
                auto *id = static_cast<const char *>(payload->Data);
                auto found = std::find_if(document_.channels.begin(), document_.channels.end(),
                                          [&](auto &c) { return c.id == id; });
                if (found != document_.channels.end()) {
                    if (!mixBefore_)
                        mixBefore_ = document_;
                    found->mixer = int(i);
                    mixEdited_ = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##insert-detail", ImVec2(0, 0), ImGuiChildFlags_Borders);
    mixerSelection_ = std::clamp(mixerSelection_, 0, int(document_.mixer.size() - 1));
    ImGui::Text("%s %d", L("Selected insert"), mixerSelection_);
    ImGui::Separator();
    ImGui::TextUnformatted(L("Inputs"));
    for (auto &channel : document_.channels)
        if (channel.mixer == mixerSelection_)
            ImGui::BulletText("%s", channel.name.c_str());
    ImGui::Separator();
    ImGui::TextUnformatted(mixerSelection_ ? L("Output: Master") : L("Output: Audio device"));
    if (ImGui::Button(L("Add plugin effect"))) {
        try {
            auto path = choosePluginFile();
            if (!path.empty()) {
                scanPluginIsolated(path, user_ / "plugin-scan-cache");
                stop();
                auto &effects = document_.mixer[mixerSelection_].effects;
                if (effects.size() >= 8)
                    throw std::runtime_error("Eight effect slots maximum");
                effects.push_back({newId(), pathToUtf8(path), {}, 0, true});
            }
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    std::optional<std::tuple<std::string,std::uint32_t,double>> selectAutomation;
    std::optional<std::size_t> removeEffect;
    for (std::size_t slot = 0; slot < document_.mixer[mixerSelection_].effects.size(); ++slot) {
        auto &effect = document_.mixer[mixerSelection_].effects[slot];
        const auto stableId=effect.id;
        ImGui::PushID(int(slot));
        ImGui::Checkbox("##enabled", &effect.enabled);
        ImGui::SameLine();
        if (ImGui::Button(pathToUtf8(pathFromUtf8(effect.asset).stem()).c_str())) {
            try {
                ensurePluginPreview();
                if (auto *plugin = engine_.effect(mixerSelection_, slot);
                    plugin && !openPluginEditor(plugin))
                    status_ = "Plugin editor unavailable";
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x"))
            removeEffect = slot;
        if (ImGui::TreeNode(L("Effect parameters"))) {
            try {
                ensurePluginPreview();
                if (auto *plugin = engine_.effect(mixerSelection_, slot)){
                    if(pluginTake_){
                        if(pluginTakeBus_==std::size_t(mixerSelection_) && pluginTakeSlot_==slot){
                            if(ImGui::Button(L("Keep automation take")))finishPluginAutomationTake(true);
                            ImGui::SameLine();if(ImGui::Button(L("Discard automation take")))finishPluginAutomationTake(false);
                        }
                    }else{
                        ImGui::SetNextItemWidth(100);
                        if(ImGui::BeginCombo(L("Automation write mode"),pluginWriteMode_==0?"Touch":"Write")){
                            if(ImGui::Selectable("Touch",pluginWriteMode_==0))pluginWriteMode_=0;
                            if(ImGui::Selectable("Write",pluginWriteMode_==1))pluginWriteMode_=1;
                            ImGui::EndCombo();
                        }
                        ImGui::BeginDisabled(!playing_ || loop_ || recorder_ || midiTake_ || exportFuture_.valid());
                        ImGui::Checkbox(L("Use plugin edit events"),&pluginRecordOutput_);
                        if(ImGui::Button(L(pluginRecordOutput_?"Record plugin edit events":"Record parameter controls")))startPluginAutomationTake(mixerSelection_,slot);
                        ImGui::EndDisabled();
                    }
                    for (auto &parameter : ((playing_ || enginePreviewing_)?plugin->parameterSnapshot():plugin->parameters())) {
                        ImGui::PushID(int(parameter.id));
                        float value = float(parameter.value);
                        ImGui::SetNextItemWidth(130);
                        const bool processing=playing_ || enginePreviewing_;
                        ImGui::BeginDisabled(processing && !plugin->supportsLiveParameter(parameter.id));
                        const bool edited=ImGui::SliderFloat(parameter.name.c_str(), &value, 0, 1, "%.3f");
                        if(ImGui::IsItemActivated())captureEffectAutomation(mixerSelection_,slot,PluginEditKind::Begin,parameter.id);
                        if(edited){captureEffectAutomation(mixerSelection_,slot,PluginEditKind::Value,parameter.id,value);
                            try{if(processing){if(!plugin->setLiveParameter(parameter.id,value)){status_="Plugin control queue full or parameter unavailable";if(pluginTake_)pluginTake_->invalidate();}}
                            else plugin->setParameter(parameter.id,value);
                            }catch(const std::exception &e){status_=e.what();if(pluginTake_)pluginTake_->invalidate();}
                    pluginStateUnsaved_=true;
                        }
                        if(ImGui::IsItemDeactivated())captureEffectAutomation(mixerSelection_,slot,PluginEditKind::End,parameter.id);
                        ImGui::EndDisabled();
                        if(ImGui::GetContentRegionAvail().x>340)ImGui::SameLine();ImGui::BeginDisabled(!plugin->supportsParameterAutomation(parameter.id));
                        if(ImGui::SmallButton(L("Parameter automation")))selectAutomation=std::tuple{stableId,parameter.id,parameter.value};
                        ImGui::EndDisabled();
                        ImGui::PopID();
                    }
                }
            } catch (const std::exception &e) {
                status_ = e.what();
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeEffect) {
        stop();
        const auto before=document_;
        auto &effects = document_.mixer[mixerSelection_].effects;
        const auto targetId=effects[*removeEffect].id;
        effects.erase(effects.begin() + *removeEffect);
        document_.automation.erase(std::remove_if(document_.automation.begin(),document_.automation.end(),[&](const auto &a){return a.channelId==targetId;}),document_.automation.end());
        changed(before);
    }
    if(selectAutomation && !removeEffect){try{selectEffectAutomation(std::get<0>(*selectAutomation),std::get<1>(*selectAutomation),std::get<2>(*selectAutomation));}catch(const std::exception &e){status_=e.what();}}
    if(ImGui::Button(L("Reverb / lookahead limiter...")))builtinEffectsOpen_=true;
    // Edit a small strip draft; the full undo snapshot is only needed on change.
    auto fx = document_.mixer[mixerSelection_];
    bool fxEdited = false;
    std::optional<bool> finishEqTake;
    if(pluginTake_ && eqTakeBus_==std::size_t(mixerSelection_)){
        if(ImGui::Button(L("Keep automation take")))finishEqTake=true;
        ImGui::SameLine();if(ImGui::Button(L("Discard automation take")))finishEqTake=false;
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();eqDiscardBox_={a.x,a.y,b.x,b.y};}
    }else if(!pluginTake_){
        ImGui::SetNextItemWidth(100);if(ImGui::BeginCombo(L("Automation write mode"),pluginWriteMode_==0?"Touch":"Write")){
            if(ImGui::Selectable("Touch",pluginWriteMode_==0))pluginWriteMode_=0;
            if(ImGui::Selectable("Write",pluginWriteMode_==1))pluginWriteMode_=1;ImGui::EndCombo();}
        ImGui::BeginDisabled(!playing_ || loop_ || recorder_ || midiTake_ || exportFuture_.valid() || !fx.eqEnabled);
        if(ImGui::Button(L("Record EQ controls"))){try{startEqAutomationTake(mixerSelection_);}catch(const std::exception &e){status_=e.what();}}
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();eqRecordBox_={a.x,a.y,b.x,b.y};}
        ImGui::EndDisabled();
    }
    const bool recordingEq=pluginTake_ && eqTakeBus_==std::size_t(mixerSelection_);
    ImGui::BeginDisabled(recordingEq);fxEdited |= ImGui::Checkbox("EQ", &fx.eqEnabled);ImGui::EndDisabled();
    auto eqDisplay=fx.eq;if(recordingEq)for(std::size_t band=0;band<3;++band)eqDisplay[band]={eqTakeValues_[band*3],eqTakeValues_[band*3+1],eqTakeValues_[band*3+2]};
    if (fx.eqEnabled) {
        auto pos = ImGui::GetCursorScreenPos();
        float width = ImGui::GetContentRegionAvail().x, height = 88;
        auto *draw = ImGui::GetWindowDrawList();
        ImGui::InvisibleButton("##eq-curve", ImVec2(width, height));
        draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(18, 34, 43, 255),
                            3);
        auto px = [&](double hz) {
            return pos.x + float(std::log(hz / 20) / std::log(1000.)) * width;
        };
        auto py = [&](double gain) { return pos.y + height / 2 - float(gain) * height / 48; };
        for (double hz : {100., 1000., 10000.})
            draw->AddLine(ImVec2(px(hz), pos.y), ImVec2(px(hz), pos.y + height),
                          IM_COL32(56, 84, 98, 160));
        draw->AddLine(ImVec2(pos.x, py(0)), ImVec2(pos.x + width, py(0)),
                      IM_COL32(100, 133, 146, 160));
        double rate = device_ ? device_->sampleRate() : 48000;
        for (int i = 0; i < 128; ++i) {
            double hz = 20 * std::pow(1000., i / 127.), magnitude = 1;
            std::complex<double> z = std::polar(1., -2 * std::numbers::pi * hz / rate);
            for (auto &band : eqDisplay) {
                double a = std::pow(10., band.gainDb / 40),
                       w = 2 * std::numbers::pi * std::min(band.hz, rate * .45) / rate,
                       alpha = std::sin(w) / (2 * band.q), c = std::cos(w);
                magnitude *= std::abs(((1 + alpha * a) - 2 * c * z + (1 - alpha * a) * z * z) /
                                      ((1 + alpha / a) - 2 * c * z + (1 - alpha / a) * z * z));
            }
            draw->PathLineTo(
                ImVec2(px(hz), std::clamp(py(20 * std::log10(std::max(magnitude, 1e-9))), pos.y,
                                          pos.y + height)));
        }
        draw->PathStroke(IM_COL32(117, 221, 188, 255), 2.f, ImDrawFlags_None);
        int active = -1;
        float nearest = 16;
        for (int i = 0; i < 3; ++i) {
            auto point = ImVec2(px(eqDisplay[i].hz), py(eqDisplay[i].gainDb));
            draw->AddCircleFilled(point, 4, IM_COL32(176, 166, 245, 255));
            float distance = std::hypot(ImGui::GetIO().MousePos.x - point.x,
                                        ImGui::GetIO().MousePos.y - point.y);
            if (distance < nearest) {
                nearest = distance;
                active = i;
            }
        }
        static int draggingBand=-1,draggingBus=-1;
        if(ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)){
            draggingBand=active;draggingBus=mixerSelection_;
            if(draggingBand>=0){captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::Frequency},PluginEditKind::Begin);captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::GainDb},PluginEditKind::Begin);}
        }
        if(draggingBand>=0 && draggingBus==mixerSelection_ && ImGui::IsMouseDown(0) && ImGui::IsItemActive()){
            const auto mouse=ImGui::GetIO().MousePos;
            const auto hz=std::clamp(20*std::pow(1000.,(mouse.x-pos.x)/width),20.,20000.);
            const auto db=std::clamp(double((pos.y+height/2-mouse.y)*48/height),-24.,24.);
            if(recordingEq){captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::Frequency},PluginEditKind::Value,hz);captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::GainDb},PluginEditKind::Value,db);}
            else{fx.eq[draggingBand].hz=hz;fx.eq[draggingBand].gainDb=db;fxEdited=true;}
        }
        if(draggingBand>=0 && !ImGui::IsMouseDown(0)){
            captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::Frequency},PluginEditKind::End);captureEqAutomation({std::size_t(draggingBus),std::size_t(draggingBand),EqParameter::GainDb},PluginEditKind::End);draggingBand=-1;
        }
    }
    std::optional<EqAutomationTarget> selectEq;
    for (int band = 0; band < 3; ++band) {
        ImGui::PushID(band);
        auto control=[&](const char *label,EqParameter parameter,double &manual,float speed,float minimum,float maximum,const char *format){
            const auto id=std::size_t(band)*3+std::size_t(parameter);float value=float(recordingEq?eqTakeValues_[id]:manual);
            ImGui::SetNextItemWidth(65);const bool edited=ImGui::DragFloat(label,&value,speed,minimum,maximum,format);
            if(parameter==EqParameter::GainDb){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();eqGainBoxes_[band]={a.x,a.y,b.x,b.y};}
            const EqAutomationTarget target{std::size_t(mixerSelection_),std::size_t(band),parameter};
            if(ImGui::IsItemActivated())captureEqAutomation(target,PluginEditKind::Begin);
            if(edited){if(recordingEq)captureEqAutomation(target,PluginEditKind::Value,value);else{manual=value;fxEdited=true;}}
            if(ImGui::IsItemDeactivated())captureEqAutomation(target,PluginEditKind::End);
        };
        control("Hz",EqParameter::Frequency,fx.eq[band].hz,10,20,20000,"%.0f");ImGui::SameLine();
        control("dB",EqParameter::GainDb,fx.eq[band].gainDb,.1f,-24,24,"%.1f");
        control("Q",EqParameter::Q,fx.eq[band].q,.01f,.1f,10,"%.2f");
        if(ImGui::SmallButton(L("Automate Hz")))selectEq=EqAutomationTarget{std::size_t(mixerSelection_),std::size_t(band),EqParameter::Frequency};
        ImGui::SameLine();if(ImGui::SmallButton(L("Automate dB")))selectEq=EqAutomationTarget{std::size_t(mixerSelection_),std::size_t(band),EqParameter::GainDb};
        ImGui::SameLine();if(ImGui::SmallButton(L("Automate Q")))selectEq=EqAutomationTarget{std::size_t(mixerSelection_),std::size_t(band),EqParameter::Q};
        ImGui::PopID();
    }
    fxEdited |= ImGui::Checkbox(L("Compressor"), &fx.compressorEnabled);
    float threshold = float(fx.thresholdDb), ratio = float(fx.ratio);
    ImGui::SetNextItemWidth(130);
    if (ImGui::SliderFloat(L("Threshold"), &threshold, -60, 0, "%.1f dB")) {
        fx.thresholdDb = threshold;
        fxEdited = true;
    }
    ImGui::SetNextItemWidth(130);
    if (ImGui::SliderFloat(L("Ratio"), &ratio, 1, 20, "%.1f:1")) {
        fx.ratio = ratio;
        fxEdited = true;
    }
    std::string sourceName = fx.sidechain < 0
                                 ? L("Self (no external input)")
                                 : std::string(L("Insert")) + " " + std::to_string(fx.sidechain);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(L("Sidechain insert"), sourceName.c_str())) {
        if (ImGui::Selectable(L("Self (no external input)"), fx.sidechain < 0)) {
            fx.sidechain = -1;
            fxEdited = true;
        }
        for (int i = 1; i < int(document_.mixer.size()); ++i) {
            auto label = std::string(L("Insert")) + " " + std::to_string(i);
            if (ImGui::Selectable(label.c_str(), fx.sidechain == i)) {
                fx.sidechain = i;
                fxEdited = true;
            }
        }
        ImGui::EndCombo();
    }
    float attack = float(fx.attackMs), release = float(fx.releaseMs);
    ImGui::SetNextItemWidth(95);
    if (ImGui::DragFloat(L("Attack"), &attack, .1f, .1f, 2000, "%.1f ms")) {
        fx.attackMs = attack;
        fxEdited = true;
    }
    ImGui::SetNextItemWidth(95);
    if (ImGui::DragFloat(L("Release"), &release, 1, 1, 10000, "%.0f ms")) {
        fx.releaseMs = release;
        fxEdited = true;
    }
    ImGui::Text("GR %.1f dB", engine_.gainReduction(mixerSelection_));
    fxEdited |= ImGui::Checkbox(L("Stereo delay"), &fx.delayEnabled);
    float ms = float(fx.delayMs), feedback = float(fx.delayFeedback), mix = float(fx.delayMix);
    ImGui::SetNextItemWidth(105);
    bool delayTimeEdited = ImGui::DragFloat(L("Delay time"), &ms, 1, 1, 2000, "%.0f ms");
    if (ImGui::SmallButton("1/8")) {
        ms = float(30000 / document_.bpm);
        delayTimeEdited = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("1/4")) {
        ms = float(60000 / document_.bpm);
        delayTimeEdited = true;
    }
    ImGui::SetNextItemWidth(105);
    if (ImGui::SliderFloat(L("Feedback"), &feedback, 0, .95f, "%.2f")) {
        fx.delayFeedback = feedback;
        fxEdited = true;
    }
    ImGui::SetNextItemWidth(105);
    if (ImGui::SliderFloat(L("Wet mix"), &mix, 0, 1, "%.2f")) {
        fx.delayMix = mix;
        fxEdited = true;
    }
    if (delayTimeEdited) {
        fx.delayMs = std::clamp(double(ms), 1., 2000.);
        fxEdited = true;
    }
    if (fxEdited) {
        if (!mixBefore_)
            mixBefore_ = document_;
        document_.mixer[mixerSelection_] = std::move(fx);
        mixEdited_ = true;
    }
    if(finishEqTake)finishPluginAutomationTake(*finishEqTake);
    if(selectEq){try{selectEqAutomation(*selectEq);}catch(const std::exception &e){status_=e.what();}}
    ImGui::EndChild();
    ImGui::End();
    ImGui::PopStyleVar(2);
}
} // namespace cw
