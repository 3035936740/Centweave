// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "platform/FileDialogs.h"
#include "plugins/OutputRouting.h"
#include "plugins/PluginHost.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <tuple>
namespace cw {
using gui::Rect;
using gui::Vec2;
void AppShell::setEffectInputRoutes(std::size_t bus,std::size_t slot,std::vector<PluginInputRoute> routes){
    auto proposed=document_;proposed.mixer.at(bus).effects.at(slot).inputRoutes=routes;validate(proposed);
    if(playing_ && preparedDocument_ && engine_.effect(bus,slot) && compatiblePlaybackDocuments(*preparedDocument_,proposed)){
        const auto before=document_;document_.mixer[bus].effects[slot].inputRoutes=std::move(routes);changed(before);return;
    }
    stop();capturePluginStates();const auto before=document_;
    document_.mixer[bus].effects[slot].inputRoutes=std::move(routes);
    engine_.releasePrepared();preparedDocument_.reset();changed(before);
    status_="Playback stopped; plugin input routing updated.";
}
void AppShell::mixerPanel() {
    if (!mixerWin_.open)
        return;
    mixerWin_.rect.w=std::max(260.f,mixerWin_.rect.w);mixerWin_.rect.h=std::max(180.f,mixerWin_.rect.h);
    if (!g().beginWindow("mixer", L("Mixer"), mixerWin_.rect, &mixerWin_.open, gui::WindowCanMaximize, gui::Icon::Mixer,{260,180})) {
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    auto &dl = g().dl();
    Rect content = g().windowContent();
    mixerSelection_=std::clamp(mixerSelection_,0,int(document_.mixer.size())-1);
    const bool compact=content.w<600;
    if(compact){
        const Rect bar=content.takeTop(30);dl.gradient(bar,t.panelLight,t.panel);
        if(g().iconButton("strips-view",gui::Icon::Mixer,{bar.x+4,bar.y+3,26,24},!mixerDetails_,L("Mixer strips")))mixerDetails_=false;
        if(g().iconButton("details-view",gui::Icon::Gear,{bar.x+34,bar.y+3,26,24},mixerDetails_,L("Routing and effects")))mixerDetails_=true;
        std::vector<std::string> buses;for(std::size_t i=0;i<document_.mixer.size();++i){char label[64];if(i)std::snprintf(label,sizeof(label),L("Insert %d"),int(i));else std::snprintf(label,sizeof(label),"%s",L("Master"));buses.emplace_back(label);}
        g().combo("selected-insert",{bar.x+68,bar.y+3,std::max(50.f,bar.w-76),24},mixerSelection_,buses,true,L("Mixer insert"));
        content=content.cutTop(30);
        if(mixerDetails_){mixerSelection_=std::clamp(mixerSelection_,0,int(document_.mixer.size())-1);mixerInsertPanel(content);g().endWindow();return;}
    }
    const float detailW = compact?0:std::clamp(content.w * .36f, 260.f, 360.f);
    const Rect strips{content.x, content.y, content.w - detailW, content.h};
    const Rect detail{strips.right(), content.y, detailW, content.h};
    dl.fill(strips, t.panelDark);
    mixerSelection_ = std::clamp(mixerSelection_, 0, int(document_.mixer.size()) - 1);
    // ----- strips
    const float stripW = 70, gap = 3;
    const float contentW = float(document_.mixer.size()) * (stripW + gap) + stripW + 10;
    auto &verticalScroll=dialogScroll_["mixer-strips"];
    const float stripHeight=std::max(228.f,strips.h);
    const bool horizontal=contentW>strips.w-(stripHeight>strips.h?10.f:0.f);
    const auto origin = g().beginScroll("strips", strips, stripHeight, verticalScroll, contentW, &mixerScroll_);
    for (std::size_t i = 0; i < document_.mixer.size(); ++i) {
        auto &strip = document_.mixer[i];
        gui::Gui::Scope scope(g(), std::uint64_t(i));
        const float sx = origin.x + 4 + float(i) * (stripW + gap) + (i ? 8.f : 0.f);
        const Rect r{sx, origin.y + 4, stripW, stripHeight - 8 - (horizontal ? 10.f : 0.f)};
        if (r.right() < strips.x || r.x > strips.right())
            continue;
        const bool selected = mixerSelection_ == int(i);
        dl.roundGradient(r, 2, selected ? gui::lighten(t.panel, .07f) : t.panel, selected ? t.panel : t.panelAlt);
        dl.roundStroke(r, 2, selected ? t.accent : t.border);
        // Name / select.
        char title[48];
        if (i == 0) std::snprintf(title, sizeof(title), "%s", L("Master"));
        else std::snprintf(title, sizeof(title), L("Insert %d"), int(i));
        const Rect nameRect{r.x + 2, r.y + 2, r.w - 4, 18};
        const auto press = g().behavior(g().id("select"), nameRect);
        dl.fill(nameRect, selected ? t.accentDim : t.panelDark);
        g().label(nameRect, title, selected ? t.textBright : t.text, t.smallFont, gui::Align::Center);
        if (press.pressed) mixerSelection_ = int(i);
        // Inputs count line.
        int inputs = 0;
        for (const auto &channel : document_.channels) inputs += channel.mixer == int(i);
        if (i && inputs) {
            char text[16];
            std::snprintf(text, sizeof(text), "%d in", inputs);
            g().label({r.x, r.y + 20, r.w, 12}, text, t.green, 9, gui::Align::Center);
        }
        double gain = i == 0 ? document_.masterGain : strip.gain, pan = strip.pan;
        bool mute = strip.muted, solo = strip.solo, edited = false;
        // Pan knob.
        if (g().knob("pan", {r.cx() - 14, r.y + 34, 28, 28}, pan, -1, 1, 0, L("Pan"), gui::KnobStyle::Bipolar)) edited = true;
        // Fader and meter.
        const float bottomBlock = 60;
        const Rect faderArea{r.x + 6, r.y + 68, r.w - 12, std::max(40.f, r.h - 68 - bottomBlock)};
        const float peak = std::max((playing_ || enginePreviewing_) ? engine_.busPeak(i) : 0.f, auditioning_ ? auditionEngine_.busPeak(i) : 0.f);
        g().meter({faderArea.right() - 10, faderArea.y + 9, 9, faderArea.h - 18}, peak, peak, true);
        double faderDb = gain > 0 ? std::max(-60., 20 * std::log10(gain)) : -60.;
        char hint[48];
        std::snprintf(hint, sizeof(hint), "%.1f dB", faderDb);
        if (g().fader("fader", {faderArea.x, faderArea.y, faderArea.w - 14, faderArea.h}, faderDb, -60, i == 0 ? 0. : 6.0206, 0, hint)) {
            gain = faderDb <= -60 ? 0 : std::pow(10., faderDb / 20);
            edited = true;
        }
        // dB readout and mute/solo.
        double db = gain > 0 ? 20 * std::log10(gain) : -96.;
        if (g().number("db", {r.x + 4, r.bottom() - 56, r.w - 8, 20}, db, -96, i == 0 ? 0. : 20 * std::log10(2.), .1, "%.1f")) {
            gain = db <= -96 ? 0 : std::pow(10., db / 20);
            edited = true;
        }
        const Rect toggles{r.x + 4, r.bottom() - 32, r.w - 8, 26};
        bool audible = !mute;
        if (g().led("mute", {toggles.x + 4, toggles.y + 4, 18, 18}, audible, L("Mute"))) {mute = !audible;edited = true;}
        if (i && g().iconButton("solo", gui::Icon::Headphones, {toggles.right() - 26, toggles.y + 2, 22, 22}, solo, L("Solo"), true, t.yellow)) {solo = !solo;edited = true;}
        if (edited) {
            if (!mixBefore_) mixBefore_ = document_;
            if (i == 0) document_.masterGain = gain;
            else strip.gain = gain;
            strip.pan = pan;
            strip.muted = mute;
            strip.solo = solo;
            mixEdited_ = true;
        }
        // Drop a channel button here to route it to this insert.
        std::string payload;
        if (g().dropTarget(r, "channel", &payload)) {
            const auto found = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &c) {return c.id == payload;});
            if (found != document_.channels.end()) {
                if (!mixBefore_) mixBefore_ = document_;
                found->mixer = int(i);
                mixEdited_ = true;
            }
        }
    }
    {
        const float sx = origin.x + 12 + float(document_.mixer.size()) * (stripW + gap);
        const Rect add{sx, origin.y + 4, 28, 28};
        if (g().iconButton("add-insert", gui::Icon::Plus, add, false, L("Add insert"), document_.mixer.size() < 33)) {
            stop();
            const auto before = document_;
            document_.mixer.push_back(MixerStrip{});
            changed(before);
        }
    }
    g().endScroll();
    if(!compact)mixerInsertPanel(detail);
    g().endWindow();
}

void AppShell::mixerInsertPanel(Rect area) {
    const auto &t = g().theme();
    auto &dl = g().dl();
    dl.fill(area, t.panel);
    dl.vline(area.x, area.y, area.bottom(), t.border);
    auto &stored = dialogContent_["mixer-insert"];
    const auto origin = g().beginScroll("insert", area, stored, effectsScroll_);
    Form f(g(), {origin.x + 10, origin.y + 8, area.w - 20 - (stored > area.h ? 10.f : 0.f), 100000}, 110);
    const std::size_t bus = std::size_t(mixerSelection_);
    {
        char title[64];
        if (bus == 0) std::snprintf(title, sizeof(title), "%s", L("Master"));
        else std::snprintf(title, sizeof(title), L("Insert %d"), int(bus));
        f.heading(title);
    }
    {
        std::string inputs;
        for (const auto &channel : document_.channels)
            if (channel.mixer == int(bus)) inputs += (inputs.empty() ? "" : ", ") + channel.name;
        f.valueRow(L("Inputs"), inputs.empty() ? std::string("-") : inputs);
        f.valueRow(L("Output"), L(bus ? "Output: Master" : "Output: Audio device"));
        int route = document_.channels[channelIndex_].mixer;
        if (f.integer((std::string(L("Route selected channel")) + "##route").c_str(), route, 0, int(document_.mixer.size()) - 1)) {
            if (!mixBefore_) mixBefore_ = document_;
            document_.channels[channelIndex_].mixer = route;
            mixEdited_ = true;
        }
        f.dim(document_.channels[channelIndex_].name + "  |  " + L("Drag a channel button onto a strip to route it."));
    }
    // ----- plugin effect slots
    f.heading(L("Effects"));
    if (f.button(L("Add plugin effect")))
        requestFile(FileDialogKind::PluginFile, [this, bus](const std::filesystem::path &path) {
            try {
                scanPluginIsolated(path, user_ / "plugin-scan-cache");
                stop();
                auto &effects = document_.mixer[bus].effects;
                if (effects.size() >= 8) throw std::runtime_error("Eight effect slots maximum");
                const auto before = document_;
                effects.push_back({newId(), pathToUtf8(path), {}, 0, true});
                changed(before);
            } catch (const std::exception &e) {status_ = e.what();}
        });
    f.sameLine();
    if (f.button(L("Reverb / lookahead limiter..."))) builtinEffectsOpen_ = true;
    std::optional<std::tuple<std::string, std::uint32_t, double>> selectAutomation;
    std::optional<std::size_t> removeEffect;
    std::optional<std::pair<std::size_t,std::vector<PluginInputRoute>>> inputChange;
    for (std::size_t slot = 0; slot < document_.mixer[bus].effects.size(); ++slot) {
        auto &effect = document_.mixer[bus].effects[slot];
        const auto stableId = effect.id;
        gui::Gui::Scope scope(g(), stableId);
        const Rect row = f.row(24);
        g().checkbox("##enabled", {row.x, row.y + 1, 22, 22}, effect.enabled);
        if (g().button(pathToUtf8(pathFromUtf8(effect.asset).stem()) + "##open", {row.x + 26, row.y, row.w - 82, 24}, gui::ButtonStyle::Normal, true, L("Open plugin"))) {
            try {
                ensurePluginPreview();
                if (auto *plugin = engine_.effect(bus, slot); plugin && !openPluginEditor(plugin)) status_ = "Plugin editor unavailable";
            } catch (const std::exception &e) {status_ = e.what();}
        }
        const bool expanded = effectsExpanded_.contains(stableId);
        if (g().iconButton("expand", expanded ? gui::Icon::ChevronDown : gui::Icon::ChevronRight, {row.right() - 52, row.y, 24, 24}, expanded, L("Effect parameters"))) {
            if (expanded) effectsExpanded_.erase(stableId);
            else effectsExpanded_.insert(stableId);
        }
        if (g().iconButton("remove", gui::Icon::Trash, {row.right() - 24, row.y, 24, 24}, false, L("Remove"))) removeEffect = slot;
        if (!expanded) continue;
        try {
            ensurePluginPreview();
            auto *plugin = engine_.effect(bus, slot);
            if (!plugin) continue;
            f.indent(12);
            const auto inputPorts=plugin->inputBusInfo();
            const bool hasAuxiliary=inputPorts.size()>1 &&
                std::any_of(inputPorts.begin()+1,inputPorts.end(),[](const auto &port){return !port.main;});
            if(hasAuxiliary || !effect.inputRoutes.empty()){
                f.heading(L("Auxiliary inputs"));
                f.wrapped(L("Pre-FX / pre-fader. Sends switch live on existing plugin inputs; port changes need rebuilding."),t.textDisabled);
                std::vector<std::string> sources{L("No send")};
                for(std::size_t source=1;source<document_.mixer.size();++source){char label[64];std::snprintf(label,sizeof(label),L("Insert %d"),int(source));sources.emplace_back(label);}
                auto draft=effect.inputRoutes;bool edited=false;
                auto maps=[&](const PluginInputRoute &route,std::size_t index){
                    return isPluginAuxiliaryInput(inputPorts,index) &&
                        (route.stableId?inputPorts[index].stableId && inputPorts[index].id==route.input:route.input==index);
                };
                f.pushDisabled(recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid());
                for(std::size_t input=1;input<inputPorts.size();++input){
                    if(!isPluginAuxiliaryInput(inputPorts,input))continue;
                    gui::Gui::Scope inputScope(g(),"aux-"+std::to_string(input));
                    const auto found=std::find_if(draft.begin(),draft.end(),[&](const auto &route){return maps(route,input);});
                    int source=found==draft.end()?0:found->source;
                    if(f.combo(inputPorts[input].name,source,sources)){
                        std::erase_if(draft,[&](const auto &route){return maps(route,input);});
                        if(source)draft.push_back({inputPorts[input].stableId?inputPorts[input].id:std::uint32_t(input),source,inputPorts[input].stableId});
                        edited=true;
                    }
                }
                auto unavailable=[&](const PluginInputRoute &route){for(std::size_t input=1;input<inputPorts.size();++input)if(maps(route,input))return false;return true;};
                bool missing=false;for(const auto &route:draft)if(unavailable(route)){char label[96];std::snprintf(label,sizeof(label),L("Input %u -> Insert %d"),unsigned(route.input),route.source);f.valueRow(L("Unavailable input"),label);missing=true;}
                if(missing && f.smallButton(L("Remove unavailable input sends"))){std::erase_if(draft,unavailable);edited=true;}
                f.popDisabled();
                if(edited)inputChange=std::pair{slot,std::move(draft)};
            }
            if (pluginTake_) {
                if (pluginTakeBus_ == bus && pluginTakeSlot_ == slot) {
                    if (f.button(L("Keep automation take"), gui::ButtonStyle::Accent)) finishPluginAutomationTake(true);
                    f.sameLine();
                    if (f.button(L("Discard automation take"))) finishPluginAutomationTake(false);
                }
            } else {
                f.combo(L("Automation write mode"), pluginWriteMode_, {"Touch", "Write"});
                f.pushDisabled(!playing_ || pluginLoopPreview_ || recorder_ || midiTake_ || exportFuture_.valid());
                f.checkbox(L("Use plugin edit events"), pluginRecordOutput_);
                if (f.button(L(pluginRecordOutput_ ? "Record plugin edit events" : "Record parameter controls"))) startPluginAutomationTake(bus, slot);
                f.popDisabled();
            }
            const bool processing = playing_ || enginePreviewing_;
            for (auto &parameter : (processing ? plugin->parameterSnapshot() : plugin->parameters())) {
                gui::Gui::Scope parameterScope(g(), std::uint64_t(parameter.id) + 0x51ed27u);
                const auto valueId=g().id("value"),automationId=g().id("automate");
                const bool interacting=g().isActive(valueId) || g().wasActive(valueId) ||
                                       g().isActive(automationId) || g().wasActive(automationId);
                if(parameter.hidden && !interacting)continue;
                const Rect pr = f.row(20);
                if(!pr.overlaps(g().clip()) && !interacting)continue;
                const bool takeTarget = pluginTakeBus_==bus && pluginTakeSlot_==slot;
                const bool ownedByEditor = takeTarget && (pluginLoopFinalizing_ || (pluginTake_ && pluginTakeOutput_));
                const bool live = !parameter.readOnly && !ownedByEditor && (!processing || plugin->supportsLiveParameter(parameter.id));
                const float labelW = std::min(110.f, pr.w * .4f);
                g().label({pr.x, pr.y, labelW - 4, pr.h}, parameter.name, live ? t.text : t.textDisabled, t.smallFont);
                double value = parameter.value;
                const Rect slider{pr.x + labelW, pr.y, pr.w - labelW - 24, pr.h};
                const bool edited = g().slider("value", slider, value, 0, 1, "%.3f", live);
                if (g().activated("value")) captureEffectAutomation(bus, slot, PluginEditKind::Begin, parameter.id);
                if (edited) {
                    captureEffectAutomation(bus, slot, PluginEditKind::Value, parameter.id, value);
                    try {
                        const bool capturing = pluginTake_ && eqTakeBus_==SIZE_MAX && !pluginTakeOutput_ && pluginTakeBus_==bus && pluginTakeSlot_==slot;
                        const bool liveMixerEdit = playing_ && !pluginTake_ && !pluginLoopPreview_;
                        if (processing && !(liveMixerEdit ? engine_.editLiveEffectParameter(bus,slot,parameter,value) :
                                                           plugin->setLiveParameter(parameter.id,value))) {
                            status_ = "Plugin control queue full or parameter unavailable";
                            if (pluginTake_) pluginTake_->invalidate();
                        } else {
                            if (!processing) plugin->setParameter(parameter.id, value);
                            if (!liveMixerEdit && !capturing) engine_.rememberEffectManualParameter(bus,slot,parameter.id,value);
                        }
                    } catch (const std::exception &e) {status_ = e.what();if (pluginTake_) pluginTake_->invalidate();}
                    pluginStateUnsaved_ = true;
                }
                if (g().deactivated("value")) captureEffectAutomation(bus, slot, PluginEditKind::End, parameter.id);
                if (g().iconButton("automate", gui::Icon::Automation, {pr.right() - 20, pr.y, 20, 20}, false, L("Parameter automation"), plugin->supportsParameterAutomation(parameter.id)))
                    selectAutomation = std::tuple{stableId, parameter.id, parameter.value};
            }
            f.indent(-12);
        } catch (const std::exception &e) {status_ = e.what();}
    }
    if(inputChange && !removeEffect)try{setEffectInputRoutes(bus,inputChange->first,std::move(inputChange->second));}catch(const std::exception &e){status_=e.what();}
    if (removeEffect) {
        stop();
        const auto before = document_;
        auto &effects = document_.mixer[bus].effects;
        const auto targetId = effects[*removeEffect].id;
        effects.erase(effects.begin() + std::ptrdiff_t(*removeEffect));
        document_.automation.erase(std::remove_if(document_.automation.begin(), document_.automation.end(), [&](const auto &a) {return a.channelId == targetId;}), document_.automation.end());
        changed(before);
    }
    if (selectAutomation && !removeEffect) {
        try {selectEffectAutomation(std::get<0>(*selectAutomation), std::get<1>(*selectAutomation), std::get<2>(*selectAutomation));} catch (const std::exception &e) {status_ = e.what();}
    }
    // ----- built-in strip effects (edited as a draft; one undo snapshot per gesture)
    auto fx = document_.mixer[bus];
    bool fxEdited = false;
    std::optional<bool> finishEqTake;
    f.heading("EQ");
    const bool recordingEq = pluginTake_ && eqTakeBus_ == bus;
    if (recordingEq) {
        if (f.button(L("Keep automation take"), gui::ButtonStyle::Accent)) finishEqTake = true;
        f.sameLine();
        if (f.button(L("Discard automation take"))) finishEqTake = false;
    } else if (!pluginTake_ && !pluginLoopPreview_) {
        f.combo(L("Automation write mode"), pluginWriteMode_, {"Touch", "Write"});
        f.pushDisabled(!playing_ || recorder_ || midiTake_ || exportFuture_.valid() || !fx.eqEnabled);
        if (f.button(L("Record EQ controls"))) {try {startEqAutomationTake(bus);} catch (const std::exception &e) {status_ = e.what();}}
        f.popDisabled();
    }
    f.pushDisabled(recordingEq);
    fxEdited |= f.checkbox(L("EQ enabled"), fx.eqEnabled);
    f.popDisabled();
    auto eqDisplay = fx.eq;
    if (recordingEq)
        for (std::size_t band = 0; band < 3; ++band) eqDisplay[band] = {eqTakeValues_[band * 3], eqTakeValues_[band * 3 + 1], eqTakeValues_[band * 3 + 2]};
    if (fx.eqEnabled) {
        const Rect graph = f.row(96);
        dl.fill(graph, t.lcd);
        dl.stroke(graph, t.border);
        auto px = [&](double hz) {return graph.x + float(std::log(hz / 20) / std::log(1000.)) * graph.w;};
        auto py = [&](double gain) {return graph.cy() - float(gain) * graph.h / 48;};
        for (double hz : {100., 1000., 10000.}) dl.vline(std::floor(px(hz)), graph.y, graph.bottom(), t.lcdGhost);
        dl.hline(graph.x, graph.right(), std::floor(py(0)), t.lcdGhost);
        const double rate = device_ ? device_->sampleRate() : 48000;
        std::vector<Vec2> curve;
        for (int i = 0; i < 128; ++i) {
            const double hz = 20 * std::pow(1000., i / 127.);
            double magnitude = 1;
            const std::complex<double> z = std::polar(1., -2 * std::numbers::pi * hz / rate);
            for (auto &band : eqDisplay) {
                const double a = std::pow(10., band.gainDb / 40), w = 2 * std::numbers::pi * std::min(band.hz, rate * .45) / rate, alpha = std::sin(w) / (2 * band.q), c = std::cos(w);
                magnitude *= std::abs(((1 + alpha * a) - 2 * c * z + (1 - alpha * a) * z * z) / ((1 + alpha / a) - 2 * c * z + (1 - alpha / a) * z * z));
            }
            curve.push_back({px(hz), std::clamp(py(20 * std::log10(std::max(magnitude, 1e-9))), graph.y, graph.bottom())});
        }
        dl.polyline(curve.data(), curve.size(), t.lcdText, 2);
        const auto mouse = g().mouse();
        int nearestBand = -1;
        float nearest = 16;
        for (int i = 0; i < 3; ++i) {
            const Vec2 point{px(eqDisplay[std::size_t(i)].hz), py(eqDisplay[std::size_t(i)].gainDb)};
            dl.circle(point, 4.5f, i == eqDragBand_ ? t.accent : t.clipColors[std::size_t(i)]);
            const float distance = std::hypot(mouse.x - point.x, mouse.y - point.y);
            if (distance < nearest) {nearest = distance;nearestBand = i;}
        }
        const auto press = g().behavior(g().id("eq-graph"), graph);
        if (press.hovered) g().hint(L("Drag a band point: left/right frequency, up/down gain"));
        auto target = [&](EqParameter parameter) {return EqAutomationTarget{std::size_t(eqDragBus_), std::size_t(eqDragBand_), parameter};};
        if (press.pressed) {
            eqDragBand_ = nearestBand;
            eqDragBus_ = int(bus);
            if (eqDragBand_ >= 0) {captureEqAutomation(target(EqParameter::Frequency), PluginEditKind::Begin);captureEqAutomation(target(EqParameter::GainDb), PluginEditKind::Begin);}
        }
        if (eqDragBand_ >= 0 && eqDragBus_ == int(bus) && press.held) {
            const double hz = std::clamp(20 * std::pow(1000., (mouse.x - graph.x) / graph.w), 20., 20000.);
            const double db = std::clamp(double((graph.cy() - mouse.y) * 48 / graph.h), -24., 24.);
            if (recordingEq) {captureEqAutomation(target(EqParameter::Frequency), PluginEditKind::Value, hz);captureEqAutomation(target(EqParameter::GainDb), PluginEditKind::Value, db);}
            else {fx.eq[std::size_t(eqDragBand_)].hz = hz;fx.eq[std::size_t(eqDragBand_)].gainDb = db;fxEdited = true;}
        }
        if (eqDragBand_ >= 0 && !g().down(0)) {
            captureEqAutomation(target(EqParameter::Frequency), PluginEditKind::End);
            captureEqAutomation(target(EqParameter::GainDb), PluginEditKind::End);
            eqDragBand_ = -1;
        }
    }
    std::optional<EqAutomationTarget> selectEq;
    for (int band = 0; band < 3; ++band) {
        gui::Gui::Scope scope(g(), std::uint64_t(band) + 7000);
        const Rect row = f.row(46);
        g().label({row.x, row.y, 40, 14}, "EQ " + std::to_string(band + 1), t.clipColors[std::size_t(band)], t.smallFont);
        struct Control {const char *key;EqParameter parameter;double lo, hi, step, def;const char *format;};
        const Control controls[] = {{"hz", EqParameter::Frequency, 20, 20000, 10, 1000, "%.0f Hz"}, {"db", EqParameter::GainDb, -24, 24, .1, 0, "%.1f dB"}, {"q", EqParameter::Q, .1, 10, .01, .707, "Q %.2f"}};
        const float w = (row.w - 4) / 3;
        for (int c = 0; c < 3; ++c) {
            const auto &control = controls[c];
            auto &manual = control.parameter == EqParameter::Frequency ? fx.eq[std::size_t(band)].hz : control.parameter == EqParameter::GainDb ? fx.eq[std::size_t(band)].gainDb : fx.eq[std::size_t(band)].q;
            const auto id = std::size_t(band) * 3 + std::size_t(control.parameter);
            double value = recordingEq ? eqTakeValues_[id] : manual;
            const Rect box{row.x + float(c) * (w + 2), row.y + 16, w - 22, 22};
            const EqAutomationTarget eqTarget{bus, std::size_t(band), control.parameter};
            const bool edited = g().number(control.key, box, value, control.lo, control.hi, control.step, control.format);
            if (g().activated(control.key)) captureEqAutomation(eqTarget, PluginEditKind::Begin);
            if (edited) {
                if (recordingEq) captureEqAutomation(eqTarget, PluginEditKind::Value, value);
                else {manual = value;fxEdited = true;}
            }
            if (g().deactivated(control.key)) captureEqAutomation(eqTarget, PluginEditKind::End);
            const std::string automateKey = std::string("automate-") + control.key;
            if (g().iconButton(automateKey, gui::Icon::Automation, {box.right() + 1, box.y + 1, 20, 20}, false, L("Automate"))) selectEq = eqTarget;
        }
    }
    f.heading(L("Compressor"));
    fxEdited |= f.checkbox(L("Compressor"), fx.compressorEnabled);
    fxEdited |= f.slider(L("Threshold"), fx.thresholdDb, -60, 0, "%.1f dB");
    fxEdited |= f.slider(L("Ratio"), fx.ratio, 1, 20, "%.1f:1");
    {
        std::vector<std::string> sources{L("Self (no external input)")};
        for (int i = 1; i < int(document_.mixer.size()); ++i) sources.push_back(std::string(L("Insert")) + " " + std::to_string(i));
        int index = std::max(0, fx.sidechain);
        if (f.combo(L("Sidechain insert"), index, sources)) {fx.sidechain = index == 0 ? -1 : index;fxEdited = true;}
    }
    fxEdited |= f.number(L("Attack"), fx.attackMs, .1, 2000, .1, "%.1f", "ms");
    fxEdited |= f.number(L("Release"), fx.releaseMs, 1, 10000, 1, "%.0f", "ms");
    {
        const double reduction = engine_.gainReduction(bus);
        char text[32];
        std::snprintf(text, sizeof(text), "GR %.1f dB", reduction);
        f.progress(float(std::clamp(std::abs(reduction) / 24., 0., 1.)), text);
    }
    f.heading(L("Stereo delay"));
    fxEdited |= f.checkbox(L("Stereo delay"), fx.delayEnabled);
    fxEdited |= f.number(L("Delay time"), fx.delayMs, 1, 2000, 1, "%.0f", "ms");
    if (f.smallButton("1/8")) {fx.delayMs = std::clamp(30000 / document_.bpm, 1., 2000.);fxEdited = true;}
    f.sameLine();
    if (f.smallButton("1/4")) {fx.delayMs = std::clamp(60000 / document_.bpm, 1., 2000.);fxEdited = true;}
    fxEdited |= f.slider(L("Feedback"), fx.delayFeedback, 0, .95, "%.2f");
    fxEdited |= f.slider(L("Wet mix"), fx.delayMix, 0, 1, "%.2f");
    if (fxEdited) {
        if (!mixBefore_) mixBefore_ = document_;
        document_.mixer[bus] = std::move(fx);
        mixEdited_ = true;
    }
    const float used = f.used() + 20;
    if (std::abs(stored - used) > .5f) {stored = used;g().requestRedraw(0);}
    g().endScroll();
    if (finishEqTake) finishPluginAutomationTake(*finishEqTake);
    if (selectEq) {try {selectEqAutomation(*selectEq);} catch (const std::exception &e) {status_ = e.what();}}
}
} // namespace cw
