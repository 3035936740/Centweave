// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/AutomationEdit.h"
#include "core/EffectAutomationTarget.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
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
void AppShell::finishAutomationDrag() {
    if (!automationDragging_)
        return;
    automationDragging_ = false;
    changed(automationBefore_);
}
void AppShell::automationPanel(gui::Rect area) {
    using gui::Rect;
    using gui::Vec2;
    const auto &t = g().theme();
    auto &dl = g().dl();
    if (!g().down(0))
        finishAutomationDrag();
    dl.fill(area, t.panelDark);
    dl.hline(area.x, area.right(), area.y, t.border, 2);
    const auto channelId = automationParameter_ == 4 ? automationEffectId_ : (automationParameter_ == 2 || automationParameter_==5) ? std::string{} : document_.channels[channelIndex_].id;
    const std::string parameter = automationParameter_==5 ? eqAutomationKey(automationEq_) : automationParameter_>=3 ? "plugin:"+std::to_string(automationPluginId_) : automationParameter_ == 1 ? "pan" : "gainDb";
    static const char *labelKeys[]{"Volume dB", "Pan", "Master volume dB", "Parameter automation", "Effect automation", "EQ automation"};
    gui::Row bar({area.x + 6, area.y + 5, area.w - 12, 22}, 4);
    {
        const std::string owner = automationParameter_ == 2 ? L("Master") : automationParameter_==5 ? L("EQ automation") : automationParameter_==4 ? L("Effect automation") : document_.channels[channelIndex_].name;
        g().icon({bar.x, bar.area.y + 4, 14, 14}, gui::Icon::Automation, t.accent);
        bar.next(16);
        g().label(bar.next(112), owner, t.textBright, t.smallFont);
        std::vector<std::string> items;
        for (auto *key : labelKeys) items.push_back(L(key));
        if (g().combo("automation-param", bar.next(150), automationParameter_, std::span<const std::string>(items))) {
            automationPoint_.clear();
            return;
        }
    }
    const Rect info{area.x + 6, area.y + 30, area.w - 12, 22};
    auto message = [&](const char *text) {g().label(info, L(text), t.textDim, t.smallFont);};
    if(automationParameter_==4 && !effectLocation(document_,automationEffectId_)){message("Choose a parameter in the mixer effect panel.");return;}
    if(automationParameter_==3 && document_.channels[channelIndex_].kind!="clap" && document_.channels[channelIndex_].kind!="vst3"){message("Choose a parameter in the plugin panel.");return;}
    if(automationParameter_==5 && automationEq_.bus>=document_.mixer.size()){message("Choose an EQ parameter in the mixer.");return;}
    {
        char target[96]{};
        if(automationParameter_==5)std::snprintf(target,sizeof(target),"%s %u / EQ %u / %s",L("Insert"),unsigned(automationEq_.bus),unsigned(automationEq_.band+1),automationEq_.parameter==EqParameter::Frequency?"Hz":automationEq_.parameter==EqParameter::GainDb?"dB":"Q");
        else if(automationParameter_>=3)std::snprintf(target,sizeof(target),"ID %u",automationPluginId_);
        if(target[0])g().label(bar.next(140),target,t.textDim,t.smallFont);
    }
    auto lane = std::find_if(document_.automation.begin(), document_.automation.end(), [&](auto &v) { return v.channelId == channelId && v.parameter == parameter; });
    const bool hasLane = lane != document_.automation.end();
    if(g().button(L("Copy curve"), bar.next(80), gui::ButtonStyle::Normal, hasLane)) {automationClipboard_=*lane;status_=L("Curve copied.");}
    const bool compatible=automationClipboard_ && automationClipboard_->parameter==parameter;
    const bool paste=g().button(L(hasLane ? "Replace curve" : "Paste curve"), bar.next(96), gui::ButtonStyle::Normal, compatible,
                                L("Copies the full curve with independent points. Only matching parameters can be pasted; replacement can be undone."));
    const bool pasteAtCursor=g().button(L(hasLane ? "Replace at cursor" : "Paste at cursor"), bar.next(116), gui::ButtonStyle::Normal, compatible && !automationClipboard_->points.empty(),
                                        L("Aligns the first copied point to the playhead and replaces the full target curve. Earlier positions hold the first value."));
    if(paste || pasteAtCursor) {
        auto before=document_;
        try {pasteAutomation(document_,*automationClipboard_,channelId,parameter,pasteAtCursor ? std::optional<Beat>{Beat::fromDouble(playbackBeat())} : std::nullopt);automationPoint_.clear();changed(before);}
        catch(const std::exception &e) {status_=L(e.what());}
        return;
    }
    if (!hasLane) {
        if(automationParameter_>=3){message(automationParameter_==5?"Choose an EQ parameter in the mixer.":automationParameter_==4?"Choose a parameter in the mixer effect panel.":"Choose a parameter in the plugin panel.");return;}
        if (g().button(L("Create curve"), {info.x, info.y, 110, 22}, gui::ButtonStyle::Accent)) {
            auto before = document_;
            stop();
            const double value = parameter == "pan" ? document_.channels[channelIndex_].pan
                : std::clamp(20 * std::log10(std::max(.001, automationParameter_ == 2 ? document_.masterGain : document_.channels[channelIndex_].gain)), -60., 12.);
            document_.automation.push_back({newId(), channelId, parameter, true, false, {{newId(), Beat{}, value}, {newId(), Beat(8), value}}});
            changed(before);
        }
        g().label({info.x + 120, info.y, info.w - 120, 22}, L("Draw automation points; drag to edit; right-click removes."), t.textDim, t.smallFont);
        return;
    }
    gui::Row tools(info, 4);
    g().checkbox(L("Read automation"), tools.next(130), lane->enabled);
    g().checkbox(L("Step curve"), tools.next(100), lane->step);
    if (g().button(L("Delete curve"), tools.next(90), gui::ButtonStyle::Danger)) {
        auto before = document_;
        stop();
        document_.automation.erase(lane);
        automationPoint_.clear();
        changed(before);
        return;
    }
    const Rect transformButton = tools.next(110);
    if(g().button(L("Transform curve"), transformButton, gui::ButtonStyle::Normal, !lane->points.empty())) {
        automationTransformOrigin_=lane->points.front().at;automationTransformStart_=automationTransformOrigin_.value();
        automationTransformNumerator_=automationTransformDenominator_=1;g().openPopup("automation-transform");
    }
    if(g().beginPopup("automation-transform", transformButton, 420, 236)) {
        Form f(g(), g().popupContent().shrink(10), 170);
        f.dim(L("Moves the first point and scales all later distances. Values, point IDs and other curves stay unchanged."));
        f.number(L("Curve start beat"),automationTransformStart_,0,1000000,.25,"%.6f");
        f.integer(L("Time scale numerator"),automationTransformNumerator_,1,1024);
        f.integer(L("Time scale denominator"),automationTransformDenominator_,1,1024);
        std::optional<Document> candidate;
        try {
            auto start=automationTransformStart_==automationTransformOrigin_.value() ? automationTransformOrigin_ : Beat::fromDouble(automationTransformStart_);
            candidate=document_;transformAutomation(*candidate,lane->id,start,Beat(automationTransformNumerator_,automationTransformDenominator_));
            const auto &points=std::find_if(candidate->automation.begin(),candidate->automation.end(),[&](const auto &v){return v.id==lane->id;})->points;
            char text[128];std::snprintf(text,sizeof(text),L("Preview range: %.6f - %.6f beats"),points.front().at.value(),points.back().at.value());
            f.text(text);
        } catch(const std::exception &e) {candidate.reset();f.warning(L(e.what()));}
        bool applied=false;
        f.pushDisabled(!candidate || *candidate==document_);
        if(f.button(L("Apply transform"),gui::ButtonStyle::Accent)) {auto before=document_;document_=std::move(*candidate);changed(before);applied=true;g().closePopup();}
        f.popDisabled();
        f.sameLine();
        if(f.button(L("Cancel")))g().closePopup();
        g().endPopup();
        if(applied)return;
    }
    const auto eqBand=automationParameter_==5?document_.mixer[automationEq_.bus].eq[automationEq_.band]:EqBand{};
    const double staticValue=automationParameter_==5 ? (automationEq_.parameter==EqParameter::Frequency?eqBand.hz:automationEq_.parameter==EqParameter::GainDb?eqBand.gainDb:eqBand.q) : automationParameter_>=3 ? .5 : parameter=="pan" ? document_.channels[channelIndex_].pan :
        20*std::log10(std::max(1e-30,automationParameter_==2 ? document_.masterGain : document_.channels[channelIndex_].gain));
    automationPreview_=automationValueAtBeat(*lane,playbackBeat(),staticValue);
    const char *unit = automationParameter_==5 ? (automationEq_.parameter==EqParameter::Frequency?"Hz":automationEq_.parameter==EqParameter::GainDb?"dB":"Q") : automationParameter_>=3 ? L("Normalized value") : parameter=="pan" ? L("Pan") : "dB";
    double minimum = automationParameter_>=3 ? 0 : parameter == "pan" ? -1 : -60, maximum = automationParameter_>=3 ? 1 : parameter == "pan" ? 1 : 12;
    if(automationParameter_==5){minimum=automationEq_.parameter==EqParameter::Frequency?20:automationEq_.parameter==EqParameter::GainDb?-24:.1;maximum=automationEq_.parameter==EqParameter::Frequency?20000:automationEq_.parameter==EqParameter::GainDb?24:10;}
    auto selected = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) { return p.id == automationPoint_; });
    if (selected != lane->points.end() && tools.remaining() > 200) {
        double at = selected->at.value(), value = selected->value;
        const double low = selected == lane->points.begin() ? 0 : (selected - 1)->at.value() + .00001;
        const double high = selected + 1 == lane->points.end() ? 1000000 : (selected + 1)->at.value() - .00001;
        g().label(tools.next(34), L("Beat"), t.textDim, t.smallFont);
        if (g().number("point-beat", tools.next(84), at, low, std::max(low, high), .25, "%.3f"))
            selected->at = Beat::fromDouble(std::clamp(at, low, high));
        if (g().number("point-value", tools.next(84), value, minimum, maximum, (maximum - minimum) / 200, "%.2f", true, unit))
            selected->value = value;
    }
    {
        char text[160];
        std::snprintf(text, sizeof(text), L("Cursor preview: %.2f %s | %s"), automationPreview_, unit, L(lane->enabled && !lane->points.empty() ? "Curve reading" : "Static value"));
        const Rect r = tools.rest();
        g().label(r, text, t.textDim, t.smallFont, gui::Align::Right);
        if (g().hoverable(r))
            g().tooltip(std::string(L(lane->enabled && !lane->points.empty() ? "Curve replaces the static control during playback/export; disable reading to use the static value." : "Curve is retained; playback/export uses the static value.")) + "\n" +
                        L("Cursor preview is before plugin latency compensation, mute and downstream processing; it is not an audio meter."));
    }
    // ----- curve canvas aligned with the playlist grid
    const float header = 126;
    const Rect canvas{area.x, area.y + 58, area.w, std::max(30.f, area.h - 62)};
    const Rect plot{canvas.x + header, canvas.y + 4, canvas.w - header, canvas.h - 8};
    dl.fill(plot, t.lcd);
    auto x = [&](double beat) { return plot.x + float(beat - playlistFirstBeat_) * playlistBeatWidth_; };
    auto y = [&](double value) { return plot.y + float((maximum - value) / (maximum - minimum)) * plot.h; };
    g().label({canvas.x + 6, plot.y, header - 50, 16}, L(labelKeys[automationParameter_]), t.textDim, t.smallFont);
    for (int i = 0; i <= 4; ++i) {
        const float yy = plot.y + plot.h * float(i) / 4;
        char label[32];
        std::snprintf(label, sizeof(label), automationParameter_>=3 ? "%.2f" : "%.0f", maximum - (maximum - minimum) * i / 4);
        dl.textIn(g().font(), {canvas.x + header - 46, yy - 7, 40, 14}, label, t.textDim, t.smallFont, gui::Align::Right);
        dl.hline(plot.x, plot.right(), std::floor(yy), t.lcdGhost);
    }
    dl.pushClip(plot.grow(4));
    int hit = -1;
    const auto mouse = g().mouse();
    std::vector<Vec2> line;
    if (!lane->points.empty()) line.push_back({plot.x, y(lane->points.front().value)});
    for (std::size_t i = 0; i < lane->points.size(); ++i) {
        const auto &p = lane->points[i];
        const Vec2 here{x(p.at.value()), y(p.value)};
        if (i && lane->step) line.push_back({here.x, line.back().y});
        line.push_back(here);
        if (std::abs(mouse.x - here.x) < 9 && std::abs(mouse.y - here.y) < 9) hit = int(i);
    }
    if (!lane->points.empty()) line.push_back({plot.right(), y(lane->points.back().value)});
    if (line.size() > 1) dl.polyline(line.data(), line.size(), t.lcdText, 2);
    for (const auto &p : lane->points) {
        const bool on = p.id == automationPoint_;
        dl.circle({x(p.at.value()), y(p.value)}, on ? 5.f : 4.f, on ? t.accent : t.lcdText);
    }
    dl.vline(x(playbackBeat()), plot.y, plot.bottom(), t.playhead);
    dl.popClip();
    const auto press = g().behavior(g().id("automation-canvas"), plot);
    auto beatAt = [&] {
        const double beat = std::max(0., double(playlistFirstBeat_ + (mouse.x - plot.x) / playlistBeatWidth_));
        return document_.timeSnap && !g().alt() ? std::round(beat * 4) / 4 : beat;
    };
    auto valueAt = [&] {return std::clamp(maximum - (mouse.y - plot.y) / plot.h * (maximum - minimum), minimum, maximum);};
    if (press.hovered) {
        g().setCursor(hit >= 0 ? gui::Cursor::Move : gui::Cursor::Crosshair);
        g().hint(L("Draw automation points; drag to edit; right-click removes."));
    }
    if (press.rightClicked && hit >= 0) {
        auto before = document_;
        stop();
        lane->points.erase(lane->points.begin() + hit);
        changed(before);
        automationPoint_.clear();
        return;
    }
    if (press.pressed) {
        automationBefore_ = document_;
        stop();
        if (hit < 0 && lane->points.size() < 10000) {
            const double beat = beatAt();
            auto existing = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) { return std::abs(p.at.value() - beat) < 1e-6; });
            if (existing != lane->points.end())
                automationPoint_ = existing->id;
            else {
                lane->points.push_back({newId(), Beat::fromDouble(beat), valueAt()});
                automationPoint_ = lane->points.back().id;
                std::sort(lane->points.begin(), lane->points.end(), [](auto &a, auto &b) { return a.at.value() < b.at.value(); });
            }
        } else if (hit >= 0)
            automationPoint_ = lane->points[std::size_t(hit)].id;
        automationDragging_ = !automationPoint_.empty();
        selected = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) { return p.id == automationPoint_; });
    }
    if (automationDragging_ && selected != lane->points.end() && g().down(0)) {
        const double low = selected == lane->points.begin() ? 0 : (selected - 1)->at.value() + .00001;
        const double high = selected + 1 == lane->points.end() ? 1000000 : (selected + 1)->at.value() - .00001;
        selected->at = Beat::fromDouble(std::clamp(beatAt(), low, high));
        selected->value = valueAt();
    }
}
} // namespace cw
