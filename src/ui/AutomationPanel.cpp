// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/AutomationEdit.h"
#include "core/EffectAutomationTarget.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <imgui.h>
namespace cw {
void AppShell::selectEffectAutomation(const std::string &id,std::uint32_t parameter,double value){
    stop();
    if(!effectLocation(document_,id))throw std::runtime_error("Effect automation target missing");
    auto before=document_,next=document_;const auto target="plugin:"+std::to_string(parameter);
    const auto lane=std::find_if(next.automation.begin(),next.automation.end(),[&](const auto &a){return a.channelId==id && a.parameter==target;});
    if(lane==next.automation.end())next.automation.push_back({newId(),id,target,true,false,{{newId(),Beat{},value},{newId(),Beat(8),value}}});
    validate(next);document_=std::move(next);
    automationEffectId_=id;automationPluginId_=parameter;automationParameter_=4;automationVisible_=true;automationPoint_.clear();
    changed(before);
}
void AppShell::selectEqAutomation(EqAutomationTarget target){
    stop();if(target.bus>=document_.mixer.size() || target.band>=3)throw std::runtime_error("EQ automation target missing");
    const auto &band=document_.mixer[target.bus].eq[target.band];
    const double value=target.parameter==EqParameter::Frequency?band.hz:target.parameter==EqParameter::GainDb?band.gainDb:band.q;
    auto before=document_,next=document_;const auto key=eqAutomationKey(target);
    if(std::none_of(next.automation.begin(),next.automation.end(),[&](const auto &lane){return lane.channelId.empty() && lane.parameter==key;}))next.automation.push_back({newId(),"",key,true,false,{{newId(),Beat{},value},{newId(),Beat(8),value}}});
    validate(next);document_=std::move(next);automationEq_=target;automationParameter_=5;automationVisible_=true;automationPoint_.clear();changed(before);
}
void AppShell::automationPanel() {
    if (automationDragging_ && !ImGui::IsMouseDown(0)) {
        automationDragging_ = false;
        changed(automationBefore_);
    }
    ImGui::Separator();
    const auto channelId = automationParameter_ == 4 ? automationEffectId_ : (automationParameter_ == 2 || automationParameter_==5) ? std::string{} : document_.channels[channelIndex_].id;
    const std::string parameter = automationParameter_==5 ? eqAutomationKey(automationEq_) : automationParameter_>=3 ? "plugin:"+std::to_string(automationPluginId_) : automationParameter_ == 1 ? "pan" : "gainDb";
    ImGui::Text("%s / %s", L("Automation"), automationParameter_ == 2 ? L("Master") : automationParameter_==5 ? L("EQ automation") : automationParameter_==4 ? L("Effect automation") : document_.channels[channelIndex_].name.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    const char *labels[]{L("Volume dB"), L("Pan"), L("Master volume dB"),L("Parameter automation"),L("Effect automation"),L("EQ automation")};
    if (ImGui::Combo("##automation-param", &automationParameter_, labels, 6)) {
        automationPoint_.clear();
        return;
    }
    if(automationParameter_==4 && !effectLocation(document_,automationEffectId_)){
        ImGui::TextDisabled("%s",L("Choose a parameter in the mixer effect panel."));return;
    }
    if(automationParameter_==3 && document_.channels[channelIndex_].kind!="clap" && document_.channels[channelIndex_].kind!="vst3"){
        ImGui::TextDisabled("%s",L("Choose a parameter in the plugin panel."));return;
    }
    if(automationParameter_==5){if(automationEq_.bus>=document_.mixer.size()){ImGui::TextDisabled("%s",L("Choose an EQ parameter in the mixer."));return;}
        ImGui::Text("%s %u / EQ %u / %s",L("Insert"),unsigned(automationEq_.bus),unsigned(automationEq_.band+1),automationEq_.parameter==EqParameter::Frequency?"Hz":automationEq_.parameter==EqParameter::GainDb?"dB":"Q");
    }else if(automationParameter_>=3)ImGui::Text("ID %u",automationPluginId_);
    auto lane =
        std::find_if(document_.automation.begin(), document_.automation.end(),
                     [&](auto &v) { return v.channelId == channelId && v.parameter == parameter; });
    ImGui::SameLine();
    ImGui::BeginDisabled(lane==document_.automation.end());
    if(ImGui::SmallButton(L("Copy curve"))) {automationClipboard_=*lane;status_=L("Curve copied.");}
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationCopyBox_={a.x,a.y,b.x,b.y};}
    ImGui::EndDisabled();ImGui::SameLine();
    const bool compatible=automationClipboard_ && automationClipboard_->parameter==parameter;
    ImGui::BeginDisabled(!compatible);
    bool paste=ImGui::SmallButton(L(lane==document_.automation.end() ? "Paste curve" : "Replace curve"));
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationPasteBox_={a.x,a.y,b.x,b.y};}
    ImGui::EndDisabled();
    if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",L("Copies the full curve with independent points. Only matching parameters can be pasted; replacement can be undone."));
    ImGui::SameLine();
    ImGui::BeginDisabled(!compatible || automationClipboard_->points.empty());
    bool pasteAtCursor=ImGui::SmallButton(L(lane==document_.automation.end() ? "Paste at cursor" : "Replace at cursor"));
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationPasteCursorBox_={a.x,a.y,b.x,b.y};}
    ImGui::EndDisabled();
    if(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",L("Aligns the first copied point to the playhead and replaces the full target curve. Earlier positions hold the first value."));
    if(paste || pasteAtCursor) {
        auto before=document_;
        try {pasteAutomation(document_,*automationClipboard_,channelId,parameter,pasteAtCursor ? std::optional<Beat>{Beat::fromDouble(playbackBeat())} : std::nullopt);automationPoint_.clear();changed(before);}
        catch(const std::exception &e) {status_=L(e.what());}
        return;
    }
    if (lane == document_.automation.end()) {
        if(automationParameter_>=3){ImGui::TextDisabled("%s",L(automationParameter_==5?"Choose an EQ parameter in the mixer.":automationParameter_==4?"Choose a parameter in the mixer effect panel.":"Choose a parameter in the plugin panel."));return;}
        if (ImGui::Button(L("Create curve"))) {
            auto before = document_;
            stop();
            double value =
                parameter == "pan"
                    ? document_.channels[channelIndex_].pan
                    : std::clamp(
                          20 * std::log10(std::max(.001, automationParameter_ == 2 ? document_.masterGain : document_.channels[channelIndex_].gain)),
                          -60., 12.);
            document_.automation.push_back({newId(),
                                            channelId,
                                            parameter,
                                            true,
                                            false,
                                            {{newId(), Beat{}, value}, {newId(), Beat(8), value}}});
            changed(before);
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationCreateBox_={a.x,a.y,b.x,b.y};}
        ImGui::TextDisabled("%s", L("Draw automation points; drag to edit; right-click removes."));
        return;
    }
    ImGui::Checkbox(L("Read automation"), &lane->enabled);
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationReadBox_={a.x,a.y,b.x,b.y};}
    ImGui::SameLine();
    ImGui::Checkbox(L("Step curve"), &lane->step);
    ImGui::SameLine();
    if (ImGui::SmallButton(L("Delete curve"))) {
        auto before = document_;
        stop();
        document_.automation.erase(lane);
        automationPoint_.clear();
        changed(before);
        return;
    }
    ImGui::SameLine();ImGui::BeginDisabled(lane->points.empty());
    if(ImGui::SmallButton(L("Transform curve"))) {
        automationTransformOrigin_=lane->points.front().at;automationTransformStart_=automationTransformOrigin_.value();
        automationTransformNumerator_=automationTransformDenominator_=1;ImGui::OpenPopup("##automation-transform");
    }
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationTransformBox_={a.x,a.y,b.x,b.y};}
    ImGui::EndDisabled();
    if(ImGui::BeginPopup("##automation-transform")) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+440);
        ImGui::TextWrapped("%s",L("Moves the first point and scales all later distances. Values, point IDs and other curves stay unchanged."));
        ImGui::PopTextWrapPos();
        ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Curve start beat"),&automationTransformStart_,0,0,"%.6f");
        ImGui::SetNextItemWidth(120);ImGui::InputInt(L("Time scale numerator"),&automationTransformNumerator_);
        ImGui::SetNextItemWidth(120);ImGui::InputInt(L("Time scale denominator"),&automationTransformDenominator_);
        ImGui::TextDisabled("%s",L("Time ratio: 2/1 doubles duration; 1/2 halves it. Both integers must be 1-1024."));
        std::optional<Document> candidate;std::string error;
        try {
            if(automationTransformNumerator_<1 || automationTransformNumerator_>1024 || automationTransformDenominator_<1 || automationTransformDenominator_>1024)
                throw std::invalid_argument("Invalid automation time scale");
            auto start=automationTransformStart_==automationTransformOrigin_.value() ? automationTransformOrigin_ : Beat::fromDouble(automationTransformStart_);
            candidate=document_;transformAutomation(*candidate,lane->id,start,Beat(automationTransformNumerator_,automationTransformDenominator_));
            const auto &points=std::find_if(candidate->automation.begin(),candidate->automation.end(),[&](const auto &v){return v.id==lane->id;})->points;
            ImGui::Text(L("Preview range: %.6f - %.6f beats"),points.front().at.value(),points.back().at.value());
        } catch(const std::exception &e) {candidate.reset();error=L(e.what());}
        if(!error.empty()) ImGui::TextWrapped("%s",error.c_str());
        bool applied=false;
        ImGui::BeginDisabled(!candidate || *candidate==document_);
        if(ImGui::Button(L("Apply transform"))) {
            auto before=document_;document_=std::move(*candidate);changed(before);applied=true;ImGui::CloseCurrentPopup();
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationTransformApplyBox_={a.x,a.y,b.x,b.y};}
        ImGui::EndDisabled();ImGui::SameLine();
        if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();automationTransformCancelBox_={a.x,a.y,b.x,b.y};}
        ImGui::EndPopup();if(applied) return;
    }
    const auto eqBand=automationParameter_==5?document_.mixer[automationEq_.bus].eq[automationEq_.band]:EqBand{};
    const double staticValue=automationParameter_==5 ? (automationEq_.parameter==EqParameter::Frequency?eqBand.hz:automationEq_.parameter==EqParameter::GainDb?eqBand.gainDb:eqBand.q) : automationParameter_>=3 ? .5 : parameter=="pan" ? document_.channels[channelIndex_].pan :
        20*std::log10(std::max(1e-30,automationParameter_==2 ? document_.masterGain : document_.channels[channelIndex_].gain));
    automationPreview_=automationValueAtBeat(*lane,playbackBeat(),staticValue);
    ImGui::Text(L("Cursor preview: %.2f %s | %s"),automationPreview_,automationParameter_==5 ? (automationEq_.parameter==EqParameter::Frequency?"Hz":automationEq_.parameter==EqParameter::GainDb?"dB":"Q") : automationParameter_>=3 ? L("Normalized value") : parameter=="pan" ? L("Pan") : "dB",
        L(lane->enabled && !lane->points.empty() ? "Curve reading" : "Static value"));
    if(lane->enabled && !lane->points.empty())
        ImGui::TextDisabled("%s",L("Curve replaces the static control during playback/export; disable reading to use the static value."));
    else ImGui::TextDisabled("%s",L("Curve is retained; playback/export uses the static value."));
    if(ImGui::IsItemHovered()) ImGui::SetTooltip("%s",L("Cursor preview is before plugin latency compensation, mute and downstream processing; it is not an audio meter."));
    auto available = ImGui::GetContentRegionAvail();
    auto origin = ImGui::GetCursorScreenPos();
    const float left = origin.x + 126, top = origin.y + 5, height = 90;
    const float right = origin.x + std::max(180.f, available.x);
    double minimum = automationParameter_>=3 ? 0 : parameter == "pan" ? -1 : -60, maximum = automationParameter_>=3 ? 1 : parameter == "pan" ? 1 : 12;
    if(automationParameter_==5){minimum=automationEq_.parameter==EqParameter::Frequency?20:automationEq_.parameter==EqParameter::GainDb?-24:.1;maximum=automationEq_.parameter==EqParameter::Frequency?20000:automationEq_.parameter==EqParameter::GainDb?24:10;}
    auto x = [&](double beat) { return left + float(beat - firstBeat_) * beatWidth_; };
    auto y = [&](double value) {
        return top + float((maximum - value) / (maximum - minimum)) * height;
    };
    ImGui::InvisibleButton("##automation-canvas", ImVec2(available.x, height + 12),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = ImGui::IsItemHovered();
    auto mouse = ImGui::GetIO().MousePos;
    auto *draw = ImGui::GetWindowDrawList();
    automationBox_ = {left, top, right, top + height};
    draw->AddRectFilled(ImVec2(left, top), ImVec2(right, top + height),
                        light_ ? IM_COL32(226, 235, 240, 255) : IM_COL32(19, 42, 51, 255));
    draw->AddText(origin, IM_COL32(137, 174, 186, 255), labels[automationParameter_]);
    for (int i = 0; i <= 4; ++i) {
        float yy = top + height * i / 4;
        char label[32];
        std::snprintf(label, sizeof(label), automationParameter_>=3 ? "%.2f" : "%.0f", maximum - (maximum - minimum) * i / 4);
        draw->AddText(ImVec2(origin.x + 80, yy - 5), IM_COL32(137, 174, 186, 255), label);
        draw->AddLine(ImVec2(left, yy), ImVec2(right, yy), IM_COL32(77, 108, 118, 150));
    }
    draw->PushClipRect(ImVec2(left, top - 5), ImVec2(right, top + height + 5), true);
    int hit = -1;
    for (size_t i = 0; i < lane->points.size(); ++i) {
        auto &p = lane->points[i];
        auto here = ImVec2(x(p.at.value()), y(p.value));
        if (i) {
            auto &prior = lane->points[i - 1];
            auto previous = ImVec2(x(prior.at.value()), y(prior.value));
            if (lane->step) {
                draw->AddLine(previous, ImVec2(here.x, previous.y), IM_COL32(143, 218, 181, 255),
                              2);
                draw->AddLine(ImVec2(here.x, previous.y), here, IM_COL32(143, 218, 181, 255), 2);
            } else
                draw->AddLine(previous, here, IM_COL32(143, 218, 181, 255), 2);
        }
        draw->AddCircleFilled(here, p.id == automationPoint_ ? 5.f : 4.f,
                              IM_COL32(186, 169, 239, 255));
        if (std::abs(mouse.x - here.x) < 9 && std::abs(mouse.y - here.y) < 9)
            hit = int(i);
    }
    if (!lane->points.empty()) {
        draw->AddLine(ImVec2(left, y(lane->points.front().value)),
                      ImVec2(x(lane->points.front().at.value()), y(lane->points.front().value)),
                      IM_COL32(143, 218, 181, 255), 2);
        draw->AddLine(ImVec2(x(lane->points.back().at.value()), y(lane->points.back().value)),
                      ImVec2(right, y(lane->points.back().value)), IM_COL32(143, 218, 181, 255), 2);
    }
    double cursor = playbackBeat();
    draw->AddLine(ImVec2(x(cursor), top), ImVec2(x(cursor), top + height),
                  IM_COL32(242, 192, 98, 255));
    draw->PopClipRect();
    bool inCanvas = hovered && mouse.x >= left && mouse.x <= right;
    auto beatAt = [&] {
        double beat = std::max(0., double(firstBeat_ + (mouse.x - left) / beatWidth_));
        return document_.timeSnap && !ImGui::GetIO().KeyAlt ? std::round(beat * 4) / 4 : beat;
    };
    auto valueAt = [&] {
        return std::clamp(maximum - (mouse.y - top) / height * (maximum - minimum), minimum,
                          maximum);
    };
    if (inCanvas && ImGui::IsMouseClicked(1) && hit >= 0) {
        auto before = document_;
        stop();
        lane->points.erase(lane->points.begin() + hit);
        changed(before);
        automationPoint_.clear();
    }
    if (inCanvas && ImGui::IsMouseClicked(0)) {
        automationBefore_ = document_;
        stop();
        if (hit < 0 && lane->points.size() < 10000) {
            double beat = beatAt();
            auto existing = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) {
                return std::abs(p.at.value() - beat) < 1e-6;
            });
            if (existing != lane->points.end())
                automationPoint_ = existing->id;
            else {
                lane->points.push_back({newId(), Beat::fromDouble(beat), valueAt()});
                automationPoint_ = lane->points.back().id;
                std::sort(lane->points.begin(), lane->points.end(),
                          [](auto &a, auto &b) { return a.at.value() < b.at.value(); });
            }
        } else if (hit >= 0)
            automationPoint_ = lane->points[hit].id;
        automationDragging_ = !automationPoint_.empty();
    }
    auto selected = std::find_if(lane->points.begin(), lane->points.end(),
                                 [&](auto &p) { return p.id == automationPoint_; });
    if (automationDragging_ && selected != lane->points.end()) {
        if (ImGui::IsMouseDown(0)) {
            double low = selected == lane->points.begin() ? 0 : (selected - 1)->at.value() + .00001;
            double high =
                selected + 1 == lane->points.end() ? 1000000 : (selected + 1)->at.value() - .00001;
            selected->at = Beat::fromDouble(std::clamp(beatAt(), low, high));
            selected->value = valueAt();
        } else {
            automationDragging_ = false;
            changed(automationBefore_);
        }
    }
    if (selected != lane->points.end()) {
        double at = selected->at.value(), value = selected->value;
        ImGui::SetNextItemWidth(90);
        if (ImGui::InputDouble(L("Beat"), &at, 0, 0, "%.3f") && std::isfinite(at)) {
            double low = selected == lane->points.begin() ? 0 : (selected - 1)->at.value() + .00001;
            double high =
                selected + 1 == lane->points.end() ? 1000000 : (selected + 1)->at.value() - .00001;
            selected->at = Beat::fromDouble(std::clamp(at, low, high));
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        if (ImGui::InputDouble(parameter == "pan" ? L("Pan") : "dB", &value, 0, 0, "%.2f") &&
            std::isfinite(value))
            selected->value = std::clamp(value, minimum, maximum);
    } else
        ImGui::TextDisabled("%s", L("Draw automation points; drag to edit; right-click removes."));
}
} // namespace cw
