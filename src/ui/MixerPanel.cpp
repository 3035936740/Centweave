// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/EffectAutomationTarget.h"
#include "gui/FaderGeometry.h"
#include "core/Paths.h"
#include "platform/FileDialogs.h"
#include "plugins/OutputRouting.h"
#include "plugins/PluginHost.h"
#include "ui/AppShell.h"
#include "ui/MixLight.h"
#include "core/ChannelSolo.h"
#include <kiss_fftr.h>
#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <tuple>
namespace cw {
using gui::Rect;
using gui::Vec2;
namespace {
void drawMixerSpectrum(gui::Gui &g, Rect graph, const AudioEngine &engine, double rate) {
    constexpr unsigned frames = MixerAudioTap::frames;
    static const std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>, decltype(&std::free)>
        plan(kiss_fftr_alloc(frames, 0, nullptr, nullptr), &std::free);
    if (!plan) return;
    MixerAudioTap::Stereo samples;
    if (!engine.mixerTapSamples(samples)) return;
    static const auto window = [] {
        std::array<double, frames> values;
        for (unsigned i = 0; i < frames; ++i)
            values[i] = .5 - .5 * std::cos(2 * std::numbers::pi * i / (frames - 1));
        return values;
    }();
    std::array<kiss_fft_scalar, frames> input;
    std::array<kiss_fft_cpx, frames / 2 + 1> output;
    std::array<double, frames / 2 + 1> power{};
    for (unsigned channel = 0; channel < 2; ++channel) {
        for (unsigned i = 0; i < frames; ++i) {
            const float sample = samples[i * 2 + channel];
            input[i] = std::isfinite(sample) ? sample * window[i] : 0.;
        }
        kiss_fftr(plan.get(), input.data(), output.data());
        for (unsigned i = 1; i < power.size(); ++i)
            power[i] = std::max(power[i], output[i].r * output[i].r + output[i].i * output[i].i);
    }

    auto &draw = g.dl();
    const auto color = g.theme().clipColors[0];
    std::array<Vec2, 190> points;
    double previousBin = 20. * frames / rate;
    for (unsigned i = 0; i < points.size(); ++i) {
        const double fraction = double(i) / (points.size() - 1);
        const double bin = std::min(20. * std::pow(1000., fraction) * frames / rate, double(frames / 2));
        double value = std::lerp(power[unsigned(bin)], power[std::min(unsigned(bin) + 1, frames / 2)], bin - std::floor(bin));
        for (unsigned k = unsigned(std::ceil(previousBin)); k < unsigned(bin); ++k)
            value = std::max(value, power[k]);
        previousBin = bin;
        const double db = 10 * std::log10(std::max(value * 16 / double(frames * frames), 1e-10));
        const float x = graph.x + graph.w * float(fraction);
        const float y = graph.bottom() - graph.h * float(std::clamp((db + 80) / 80, 0., 1.));
        points[i] = {x, y};
        if (i) draw.vline(x, y, graph.bottom(), gui::withAlpha(color, .22f), graph.w / float(points.size() - 1));
    }
    draw.polyline(points.data(), points.size(), gui::withAlpha(color, .85f));
}
} // namespace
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

bool AppShell::canDeleteMixerInsert(std::size_t bus) const {
    return bus > 0 && bus < document_.mixer.size() &&
           !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid() && !latencyProbe_ &&
           !fileRequest_ && pendingProjectAction_ == ProjectAction::None &&
           !mixBefore_ && !dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ &&
           !automationDragging_ && !expressionBefore_ &&
           !quiescingPluginRestart_ && !deferredPluginRestarts_ && !liveSourceRestartPending_ &&
           !engine_.effectReplacementPending() && !engine_.effectControlEditPending() &&
           !engine_.programOriginRestartPending();
}

void AppShell::addMixerInsert() {
    if(document_.mixer.size()>=33)return;
    beginAudioGraphEdit(L("Adding mixer insert..."),std::to_string(document_.mixer.size()),[this]{
        if(document_.mixer.size()>=33)return;
        auto before=document_;
        document_.mixer.emplace_back();
        changed(std::move(before));
    });
}

void AppShell::removeMixerEffect(std::size_t bus,std::size_t slot) {
    if(bus>=document_.mixer.size() || slot>=document_.mixer[bus].effects.size())return;
    const auto &effect=document_.mixer[bus].effects[slot];
    beginAudioGraphEdit(L("Removing mixer effect..."),pathToUtf8(pathFromUtf8(effect.asset).stem()),
        [this,bus,id=effect.id]{
            if(bus>=document_.mixer.size())return;
            auto &chain=document_.mixer[bus].effects;
            const auto found=std::ranges::find(chain,id,&PluginSlot::id);
            if(found==chain.end())return;
            auto before=document_;
            chain.erase(found);
            std::erase_if(document_.automation,[&](const auto &lane){return lane.channelId==id;});
            changed(std::move(before));
        });
}

void AppShell::deleteMixerInsert(std::size_t bus) {
    if (!canDeleteMixerInsert(bus)) return;
    beginAudioGraphEdit(L("Removing mixer insert..."),std::to_string(bus),[this,bus]{applyDeleteMixerInsert(bus);});
}

void AppShell::applyDeleteMixerInsert(std::size_t bus) {
    if (!canDeleteMixerInsert(bus)) return;
    try {
        auto before = document_;

        auto next = before;
        const auto &removedEffects = before.mixer[bus].effects;
        next.mixer.erase(next.mixer.begin() + std::ptrdiff_t(bus));
        const int removed = int(bus);
        auto remapRoute = [removed](int route, int fallback) {
            if (route == removed) return fallback;
            return route > removed ? route - 1 : route;
        };
        for (auto &channel : next.channels) {
            channel.mixer = remapRoute(channel.mixer, 0);
            for (auto &route : channel.pluginOutputRoutes) route = remapRoute(route, 0);
        }
        for (auto &strip : next.mixer) {
            strip.sidechain = remapRoute(strip.sidechain, -1);
            for (auto &effect : strip.effects) {
                std::erase_if(effect.inputRoutes, [&](const auto &route) {return route.source == removed;});
                for (auto &route : effect.inputRoutes) route.source = remapRoute(route.source, -1);
            }
        }
        std::erase_if(next.automation, [&](const auto &lane) {
            const auto eq = eqAutomationTarget(lane.parameter);
            const auto builtin = builtinEffectTarget(lane.parameter);
            const auto fader = mixerFaderTarget(lane.parameter);
            return (eq && eq->bus == bus) || (fader && fader->bus == bus) || (builtin && builtin->bus == bus) ||
                   std::any_of(removedEffects.begin(), removedEffects.end(), [&](const auto &effect) {
                       return effect.id == lane.channelId;
                   });
        });
        for (auto &lane : next.automation) {
            if (auto fader = mixerFaderTarget(lane.parameter); fader && fader->bus > bus) {
                --fader->bus;
                lane.parameter = mixerFaderKey(*fader);
            }
            if (auto eq = eqAutomationTarget(lane.parameter); eq && eq->bus > bus) {
                --eq->bus;
                lane.parameter = eqAutomationKey(*eq);
            }
            if(auto builtin = builtinEffectTarget(lane.parameter); builtin && builtin->bus > bus) {
                --builtin->bus;
                lane.parameter = builtinEffectKey(*builtin);
            }
        }
        validate(next);

        document_ = std::move(next);
        updateMixerTopologyUi(before, bus);
        if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
        if (auditionEngine_.takePluginStateDirty() && auditionStateEditable()) pluginStateUnsaved_ = true;
        changed(std::move(before));
    } catch (const std::exception &error) {
        status_ = error.what();
    }
}

void AppShell::updateMixerTopologyUi(const Document &before, std::optional<std::size_t> deletedBus) {
    for (auto &request : pluginImports_) {
        if (request.destination != PluginDestination::Effect || !request.bus || request.bus == SIZE_MAX) continue;
        if (!deletedBus || request.bus == *deletedBus) request.bus = SIZE_MAX;
        else if (request.bus > *deletedBus) --request.bus;
    }
    if (!deletedBus || mixerSelection_ == int(*deletedBus)) {
        mixerSelection_ = 0;
        effectsScroll_ = 0;
    } else if (mixerSelection_ > int(*deletedBus)) {
        --mixerSelection_;
    }

    // History restores positional EQ keys. Match the same curve by its stable lane ID.
    auto remapEq = [&](EqAutomationTarget target, std::string_view laneId) {
        if (target.bus == 0 || target.bus == SIZE_MAX) return target;
        if (deletedBus) {
            if (target.bus == *deletedBus) target.bus = SIZE_MAX;
            else if (target.bus > *deletedBus) --target.bus;
            return target;
        }
        const auto lane = std::find_if(document_.automation.begin(), document_.automation.end(),
                                       [&](const auto &a) {return a.id == laneId;});
        if (lane != document_.automation.end())
            if (const auto eq = eqAutomationTarget(lane->parameter)) return *eq;
        target.bus = SIZE_MAX;
        return target;
    };
    std::string_view eqLaneId;
    if (!deletedBus && automationEq_.bus != 0 && automationEq_.bus != SIZE_MAX) {
        const auto key = eqAutomationKey(automationEq_);
        const auto lane = std::find_if(before.automation.begin(), before.automation.end(),
                                       [&](const auto &a) {return a.channelId.empty() && a.parameter == key;});
        if (lane != before.automation.end()) eqLaneId = lane->id;
    }
    automationEq_ = remapEq(automationEq_, eqLaneId);
    if ((automationParameter_ == 5 && automationEq_.bus == SIZE_MAX) ||
        (automationParameter_ == 4 && !effectLocation(document_, automationEffectId_)))
        automationPoint_.clear();
    if (automationClipboard_) {
        if (const auto builtin = builtinEffectTarget(automationClipboard_->parameter)) {
            const auto lane = std::ranges::find(document_.automation, automationClipboard_->id, &AutomationLane::id);
            if(lane == document_.automation.end())automationClipboard_.reset();
            else automationClipboard_->parameter = lane->parameter;
        }
        else if (const auto eq = eqAutomationTarget(automationClipboard_->parameter)) {
            const auto target = remapEq(*eq, automationClipboard_->id);
            if (target.bus == SIZE_MAX) automationClipboard_.reset();
            else if (target != *eq) automationClipboard_->parameter = eqAutomationKey(target);
        }
    }
    effectFeedbackCutoff_ = {};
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
        if(guide_.open && guide_.wanted=="mix-effect" && !mixerDetails_ && !guide_.observed){
            guide_.prompt="Click the gear at the top left of the mixer to show Routing and effects.";
            guideMark("mix-effect",{bar.x+34,bar.y+3,26,24});
        }else if(mixerDetails_ && guide_.open && guide_.wanted.starts_with("mix-") &&
                 guide_.wanted!="mix-effect" && !guide_.observed){
            guide_.prompt="Click Mixer strips at the top left of the mixer to show the faders and lights.";
            guideMark(guide_.wanted,{bar.x+4,bar.y+3,26,24});
        }
        if(g().iconButton("strips-view",gui::Icon::Mixer,{bar.x+4,bar.y+3,26,24},!mixerDetails_,L("Mixer strips")))mixerDetails_=false;
        if(g().iconButton("details-view",gui::Icon::Gear,{bar.x+34,bar.y+3,26,24},mixerDetails_,L("Routing and effects")))mixerDetails_=true;
        std::vector<std::string> buses;for(std::size_t i=0;i<document_.mixer.size();++i){char label[64];if(i)std::snprintf(label,sizeof(label),L("Insert %d"),int(i));else std::snprintf(label,sizeof(label),"%s",L("Master"));buses.emplace_back(label);}
        g().combo("selected-insert",{bar.x+68,bar.y+3,std::max(50.f,bar.w-76),24},mixerSelection_,buses,true,L("Mixer insert"));
        content=content.cutTop(30);
        if(mixerDetails_){mixerSelection_=std::clamp(mixerSelection_,0,int(document_.mixer.size())-1);mixerInsertPanel(content);g().endWindow();return;}
    }
    float detailW = 0;
    constexpr float dividerWidth = 8;
    if (!compact) {
        const float automatic = std::clamp(content.w * .36f, 260.f, 360.f);
        const float maximum = content.w - 200 - dividerWidth;
        detailW = std::clamp(mixerDetailWidth_.value_or(automatic), 244.f, maximum);
        const auto handleAt = [&](float width) {
            return Rect{content.right() - width - dividerWidth, content.y, dividerWidth, content.h};
        };
        const auto handle = handleAt(detailW);
        const auto grip = g().behavior(g().id("mixer-divider"), handle);
        if (grip.pressed) mixerSplitGrab_ = handle.right() - g().mouse().x;
        if (grip.held) {
            detailW = std::clamp(content.right() - g().mouse().x - mixerSplitGrab_, 244.f, maximum);
            mixerDetailWidth_ = detailW;
        }
        if (grip.doubleClicked || g().controlResetMenu("mixer-divider", handle)) {
            mixerDetailWidth_.reset();
            detailW = automatic;
        }
        if (grip.hovered || grip.held) {
            g().setCursor(gui::Cursor::ResizeH);
            g().hint(L("Drag to resize mixer sections"));
        }
        const auto splitter = handleAt(detailW);
        dl.fill(splitter, t.panelInset);
        const auto color = grip.held || grip.hovered ? t.accent : t.border;
        dl.vline(splitter.cx(), splitter.y, splitter.bottom(), color);
        dl.vline(splitter.cx() + 2, splitter.cy() - 13, splitter.cy() + 13, grip.held ? t.accent : t.textDim);
    }
    const Rect strips{content.x, content.y, content.w - detailW - (compact ? 0 : dividerWidth), content.h};
    const Rect detail{content.right() - detailW, content.y, detailW, content.h};
    dl.fill(strips, t.panelDark);
    mixerSelection_ = std::clamp(mixerSelection_, 0, int(document_.mixer.size()) - 1);
    // ----- strips
    const float stripW = 70, gap = 3;
    const float contentW = float(document_.mixer.size()) * (stripW + gap) + stripW + 10;
    auto &verticalScroll=dialogScroll_["mixer-strips"];
    const float stripHeight=std::max(228.f,strips.h);
    const bool horizontal=contentW>strips.w-(stripHeight>strips.h?10.f:0.f);
    if(guide_.open && guide_.position && guide_.wanted.starts_with("mix-") && !guide_.observed){
        // In a short dock the lights are below a second scroll boundary.
        // Reveal the target once, leaving manual scrolling alone afterwards.
        const bool light=guide_.wanted=="mix-mute";
        verticalScroll=light?std::max(0.f,stripHeight-strips.h+(horizontal?10.f:0.f)):0.f;
        const auto &buses=document_.mixer;
        const auto solo=std::find_if(buses.begin()+1,buses.end(),[](const auto &bus){return bus.solo;});
        const float index=light && solo!=buses.end()?float(solo-buses.begin()):1.f;
        const float left=12.f+index*(stripW+gap);
        const auto width=strips.w-(stripHeight>strips.h?10.f:0.f);
        if(left<mixerScroll_ || left+stripW>mixerScroll_+width)
            mixerScroll_=std::max(0.f,left-(width-stripW)*.5f);
    }
    const auto origin = g().beginScroll("strips", strips, stripHeight, verticalScroll, contentW, &mixerScroll_);
    std::optional<std::size_t> deleteInsert;
    const auto inserts=std::span(document_.mixer).subspan(1);
    const bool insertSolo=std::ranges::any_of(inserts,&MixerStrip::solo);
    std::optional<std::pair<std::size_t,bool>> lightClick;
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
        const Rect panControl{r.cx() - 14, r.y + 34, 28, 28};
        const float bottomBlock = 60;
        const Rect faderArea{r.x + 6, r.y + 68, r.w - 12, std::max(40.f, r.h - 68 - bottomBlock)};
        const Rect faderControl{faderArea.x, faderArea.y, faderArea.w - 14, faderArea.h};
        const Rect dbControl{r.x + 4, r.bottom() - 56, r.w - 8, 20};
        const Rect toggles{r.x + 4, r.bottom() - 32, r.w - 8, 26};
        const Rect muteControl{toggles.x + 4, toggles.y + 4, 18, 18};
        const Rect soloControl{toggles.right() - 26, toggles.y + 2, 22, 22};
        if(i && (insertSolo?strip.solo:i==1))guideMark("mix-mute",muteControl);
        if (i == 1) {
            guideMark("mix-pan", panControl);
            guideMark("mix-strip", nameRect);
        }
        const bool overAutomationControl = g().hoverable(panControl) || g().hoverable(faderControl) || g().hoverable(dbControl) ||
            g().hoverable(muteControl) || (i && g().hoverable(soloControl));
        const bool canAutomate = !recordingOwnsTimeline() && !exportFuture_.valid();
        bool automateGain = false, automatePan = false;
        if (g().pressed(1) && !g().anyActive() && !overAutomationControl && g().hoverable(r)) {
            g().unfocus();
            g().openPopup("insert-menu");
        }
        if (g().beginPopup("insert-menu", {g().mouse().x, g().mouse().y, 1, 1}, 250, 0, gui::Side::Cursor)) {
            g().menuLabel(title);
            if (g().menuItem(L("Reset to default"))) {
                if (!mixBefore_) mixBefore_ = document_;
                if (i == 0) document_.masterGain = Document::defaultMasterGain;
                strip.gain = 1.;
                strip.pan = 0.;
                strip.muted = strip.solo = false;
                mixEdited_ = true;
            }
            automateGain = g().menuItem(L("Automate volume"), {}, false, canAutomate, gui::Icon::Automation);
            automatePan = g().menuItem(L("Automate pan"), {}, false, canAutomate, gui::Icon::Automation);
            if (i != 0) g().menuLabel(L("Routes to this insert move to Master."));
            if (i != 0 && g().menuItem(L("Delete Insert"), {}, false, canDeleteMixerInsert(i), gui::Icon::Trash))
                deleteInsert = i;
            g().endPopup();
        }
        // Inputs count line.
        int inputs = 0;
        for (const auto &channel : document_.channels) inputs += channel.mixer == int(i);
        if (i && inputs) {
            char text[16];
            std::snprintf(text, sizeof(text), "%d in", inputs);
            g().label({r.x, r.y + 20, r.w, 12}, text, t.green, 9, gui::Align::Center);
        }
        double gain = i == 0 ? document_.masterGain : strip.gain, pan = strip.pan;
        bool edited = false;
        // Pan knob.
        if (g().knob("pan", panControl, pan, -1, 1, 0, L("Pan"), gui::KnobStyle::Bipolar, "%.2f", true, canAutomate ? &automatePan : nullptr)) edited = true;
        // Fader and meter.
        const float peak = std::max({(playing_ || enginePreviewing_) ? engine_.busPeak(i) : 0.f,
            auditioning_ ? auditionEngine_.busPeak(i) : 0.f,
            assetPreview_ && i==0 ? assetPreview_->engine.busPeak(0) : 0.f,
            scorePreviewPlaying_ && scorePreviewAudio_ ? scorePreviewAudio_->engine.busPeak(i) : 0.f});
        g().meter({faderArea.right() - 10, faderArea.y + 9, 9, faderArea.h - 18}, peak, peak, true);
        double faderDb = gain > 0 ? std::max(-60., 20 * std::log10(gain)) : -60.;
        char hint[48];
        std::snprintf(hint, sizeof(hint), "%.1f dB", faderDb);
        const double defaultDb = i ? 0. : 20 * std::log10(Document::defaultMasterGain);
        const double maxDb = MixerStrip::maxGainDb;
        const auto gainAtDb = [](double db) {return std::min(MixerStrip::maxGain,std::pow(10.,db/20.));};
        if (g().fader("fader", faderControl, faderDb, -60, maxDb, defaultDb, hint, canAutomate ? &automateGain : nullptr)) {
            gain = faderDb <= -60 ? 0 : gainAtDb(faderDb);
            edited = true;
        }
        if(i==1 && guide_.open && guide_.wanted=="mix-level" && !guide_.observed && !guide_.layer){
            const auto cap=gui::faderCap(faderControl,faderDb,-60,maxDb);
            if(cap.y<strips.y || cap.bottom()>strips.bottom()-(horizontal?10.f:0.f)){
                if(!g().down()){
                    verticalScroll=std::max(0.f,verticalScroll+cap.cy()-strips.cy());
                    g().requestRedraw();
                }
            }else guideMark("mix-level",cap);
        }
        // dB readout and mute/solo.
        double db = gain > 0 ? 20 * std::log10(gain) : -96.;
        if (g().number("db", dbControl, db, -96, maxDb, .1, "%.1f", true, {}, {defaultDb, canAutomate ? &automateGain : nullptr})) {
            gain = db <= -96 ? 0 : gainAtDb(db);
            edited = true;
        }
        bool audible = !channelMutedByMix(strip.muted,strip.solo,i && insertSolo);
        if(i) {
            const bool left=g().led("mute",muteControl,audible,L("Click to mute this track. Right-click to toggle solo."),t.green);
            const bool headphones=g().iconButton("solo",gui::Icon::Headphones,soloControl,strip.solo,L("Solo"),true,t.green);
            const bool right=g().pressed(1) && (g().hoverable(muteControl) || g().hoverable(soloControl));
            if(left || right || headphones) {
                if(!mixBefore_)mixBefore_=document_;
                lightClick={{i,right || headphones}};
                mixEdited_=true;
            }
        } else if(g().led("mute",muteControl,audible,L("Mute"),t.green,{true})) {
            if(!mixBefore_)mixBefore_=document_;
            strip.muted=!audible;
            mixEdited_=true;
        }
        if(i==1 && guide_.open && !guide_.observed && (guide_.wanted=="mix-pan" || guide_.wanted=="mix-level")){
            const bool level=guide_.wanted=="mix-level";
            if(edited && (level?gain!=strip.gain:pan!=strip.pan))guide_.armed=true;
            if(guide_.armed && !g().down())guide_.observed=true;
        }
        if (edited) {
            if (!mixBefore_) mixBefore_ = document_;
            if (i == 0) document_.masterGain = gain;
            else strip.gain = gain;
            strip.pan = pan;
            mixEdited_ = true;
        }
        if (automateGain || automatePan) selectMixAutomation(i, automatePan, true);
        // Drop a channel button here to route it to this insert.
        std::string payload;
        if (g().dropTarget(r, "factory-effect", &payload)) {
            mixerSelection_ = int(i);
            useBrowserPlugin(pathFromUtf8(payload), {}, i);
        }
        if (g().dropTarget(r, "channel", &payload)) {
            const auto found = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &c) {return c.id == payload;});
            if (found != document_.channels.end()) {
                if (!mixBefore_) mixBefore_ = document_;
                found->mixer = int(i);
                mixEdited_ = true;
            }
        }
    }
    // The LED draws before reporting the click. Finish the entire row with
    // the same mute/solo state, then commit once before this frame's mix update.
    if(lightClick)clickMixLight(inserts,document_.mixer[lightClick->first],lightClick->second);
    {
        const float sx = origin.x + 12 + float(document_.mixer.size()) * (stripW + gap);
        const Rect add{sx, origin.y + 4, 28, 28};
        if (g().iconButton("add-insert", gui::Icon::Plus, add, false, L("Add insert"), document_.mixer.size() < 33)) {
            addMixerInsert();
        }
    }
    g().endScroll();
    if(!compact && !deleteInsert)mixerInsertPanel(detail);
    g().endWindow();
    if (deleteInsert) {
        deleteMixerInsert(*deleteInsert);
        g().requestRedraw(0);
    }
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
        const auto banner=f.row(28);
        dl.gradient(banner,t.toolbarTop,t.toolbarBottom);
        gui::drawSkin(dl,banner,t,gui::SkinSurface::Toolbar);
        dl.stroke(banner,t.border);
        dl.fill(banner.takeLeft(3),t.accent);
        const auto info=banner.shrink(10,0);
        g().label(info.takeLeft(info.w*.44f),title,t.textBright,t.titleFont+1);
        g().label(info.takeRight(info.w*.56f),L(bus?"Output: Master":"Output: Audio device"),t.textDim,t.smallFont,gui::Align::Right);
    }
    {
        std::string inputs;
        for(const auto &channel:document_.channels)
            if(channel.mixer==int(bus))inputs+=(inputs.empty()?"":", ")+channel.name;
        // A single selected input is already identified by the routing row.
        if(document_.channels.empty() || document_.channels[channelIndex_].mixer!=int(bus) ||
           inputs!=document_.channels[channelIndex_].name){
            const auto row=f.row(19);
            g().label(row.takeLeft(74),L("Inputs"),t.textDim,t.smallFont);
            g().label(row.cutLeft(76),inputs.empty()?"—":inputs,t.text,t.smallFont,gui::Align::Right);
            if(g().hoverable(row) && !inputs.empty())g().tooltip(inputs);
        }
        if(!document_.channels.empty()){
            auto &channel=document_.channels[channelIndex_];
            int route=channel.mixer;
            const auto routing=f.row(24);
            const auto field=routing.takeRight(60);
            const auto label=routing.cutRight(68);
            const float width=std::min(label.w*.55f,g().font().measure(L("Route selected channel"),t.smallFont)+8);
            g().label(label.takeLeft(width),L("Route selected channel"),t.textDim,t.smallFont);
            g().label(label.cutLeft(width),channel.name,t.text,t.smallFont,gui::Align::Right);
            if(g().hoverable(label))g().tooltip(channel.name+"  ·  "+L("Drag a channel button onto a strip to route it."));
            if(g().integer("route",field,route,0,int(document_.mixer.size())-1,true,{},{Channel::defaultMixer})){
                if(!mixBefore_)mixBefore_=document_;
                channel.mixer=route;
                mixEdited_=true;
            }
        }
    }
    // Keep controls on a shared grid, including when duplicate names are used.
    const auto caption=std::string(L("Effects"))+"  "+std::to_string(document_.mixer[bus].effects.size())+"/8";
    const float captionW=g().font().measure(caption,t.smallFont)+10;
    const float actionW=std::max(g().font().measure(L("Add plugin effect"),t.fontSize),
                                 g().font().measure(L("Built-in effects..."),t.fontSize))+14;
    const bool compact=captionW+actionW*2+6<=f.width();
    const auto section=f.row(compact?24:18);
    g().label(section.takeLeft(compact?captionW:section.w),caption,t.accent,t.smallFont);
    const auto actions=compact?section.cutLeft(captionW):f.row(24);
    const float actionWidth=std::floor((actions.w-6)*.5f);
    if(g().button(L("Add plugin effect"),actions.takeLeft(actionWidth)))g().openPopup("mixer-add-effect");
    if(g().beginPopup("mixer-add-effect",{g().mouse().x,g().mouse().y,1,1},218,0,gui::Side::Cursor)) {
        const bool canAdd=document_.mixer[bus].effects.size()<8 && !recordingOwnsTimeline() && !exportFuture_.valid();
        factoryPluginMenu(canAdd,bus);
        if(g().menuItem(L("Browse for plugin..."),{},false,canAdd,gui::Icon::Folder))
            requestFile(FileDialogKind::PluginFile, [this, bus](const std::filesystem::path &path) {
                try {
                    queuePluginImport({path, PluginDestination::Effect, {}, bus});
                } catch(const std::exception &e) {status_=e.what();}
            });
        g().endPopup();
    }
    const auto button=actions.cutLeft(actionWidth+6);
    if(g().button(L("Built-in effects..."),button))showPanel("builtin-effects",builtinEffectsOpen_);
    if(guide_.open && guide_.wanted=="mix-effect" && !guide_.observed && !guide_.layer){
        if(button.y<area.y || button.bottom()>area.bottom()){
            effectsScroll_=std::max(0.f,effectsScroll_+button.cy()-area.cy());
            g().requestRedraw();
        }
    }
    guideMark("mix-effect",button);
    std::optional<std::tuple<std::string, std::uint32_t, double, std::string>> selectAutomation;
    std::optional<std::size_t> removeEffect;
    std::optional<bool> finishEffectTake;
    std::optional<std::pair<std::size_t,std::vector<PluginInputRoute>>> inputChange;
    for (std::size_t slot = 0; slot < document_.mixer[bus].effects.size(); ++slot) {
        auto &effect = document_.mixer[bus].effects[slot];
        const auto stableId = effect.id;
        const PresetTarget preset{PresetTarget::Kind::PluginEffect, stableId};
        gui::Gui::Scope scope(g(), stableId);
        const bool expanded=effectsExpanded_.contains(stableId);
        const Rect row=f.row(26);
        dl.fill(row,expanded?t.panelLight:t.panelAlt);
        dl.stroke(row,t.border);
        dl.fill(row.takeLeft(3),!effect.enabled?t.border:expanded?t.accent:t.green);
        const auto inner=row.shrink(4,2);
        // Changing the recorded slot's enabled state invalidates the entire take.
        const bool lockBypass = (pluginTake_ || pluginLoopFinalizing_) && pluginTakeBus_ == bus && pluginTakeSlot_ == slot;
        const auto toggle = inner.takeLeft(21);
        g().checkbox("##enabled",toggle,effect.enabled,!lockBypass);
        if (lockBypass && pluginTake_ && g().hoverable(toggle))
            g().tooltip(L("Space ends recording and adds the take."));
        const auto open=inner.cutLeft(22).cutRight(78);
        const auto name=pathToUtf8(pathFromUtf8(effect.asset).stem());
        auto title=name;
        if(const auto presetTitle=presetName(preset);!presetTitle.empty())title+=" · "+presetTitle;
        if(g().button("##open",open,gui::ButtonStyle::Normal,true,std::string(L("Open plugin"))+" · "+title))
            pendingPluginEditorId_=stableId;
        g().label(open.takeLeft(28),"0"+std::to_string(slot+1),effect.enabled?t.accent:t.textDisabled,t.smallFont,gui::Align::Center);
        g().label(open.cutLeft(30).cutRight(5),title,effect.enabled?t.textBright:t.textDisabled,t.fontSize);
        const auto options=inner.takeRight(76).takeLeft(24);
        if(presetMenu(preset,options,g().iconButton("presets",gui::Icon::MoreVertical,options,false,L("Presets")),true)){
            g().endScroll();
            return;
        }
        if(g().iconButton("expand",expanded?gui::Icon::ChevronDown:gui::Icon::ChevronRight,
                          inner.takeRight(50).takeLeft(24),expanded,L("Effect parameters"))){
            if(expanded)effectsExpanded_.erase(stableId);
            else effectsExpanded_.insert(stableId);
        }
        if(g().iconButton("remove",gui::Icon::Trash,inner.takeRight(24),false,L("Remove")))removeEffect=slot;
        if (!expanded) continue;
        try {
            // Drawing an expanded slot must not stop a paused transport or
            // start the audio device again immediately after Space.
            if(!preparedDocument_ || !engine_.effectMatches(bus,slot,effect) || !engine_.effect(bus,slot)){
                if(!effect.enabled || playing_ || enginePreviewing_ || paused_ || exportFuture_.valid() || takeRestorePending())continue;
                ensurePluginPreview();
            }
            auto *plugin = engine_.effect(bus, slot);
            if (!plugin || !engine_.effectMatches(bus,slot,effect)) continue;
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
                    if (f.button(L("Keep automation take"), gui::ButtonStyle::Accent)) finishEffectTake = true;
                    f.sameLine();
                    if (f.button(L("Discard automation take"))) finishEffectTake = false;
                }
            } else {
                f.combo(L("Automation write mode"), pluginWriteMode_, {L("Touch"), L("Write"), L("Latch")});
                f.pushDisabled(!playing_ || pluginLoopPreview_ || recorder_ || midiTake_ || exportFuture_.valid());
                f.checkbox(L("Use plugin edit events"), pluginRecordOutput_);
                if (f.button(L(pluginRecordOutput_ ? "Record plugin edit events" : "Record parameter controls"))) startPluginAutomationTake(bus, slot);
                f.popDisabled();
            }
            const bool processing = playing_ || enginePreviewing_;
            if(!processing)g().requestRedraw(.25);
            const auto interactingWithParameter=[&]{
                const auto valueId=g().id("value"),automationId=g().id("automate");
                return g().isActive(valueId) || g().wasActive(valueId) || g().focused()==valueId ||
                       g().isActive(automationId) || g().wasActive(automationId);
            };
            KeepHiddenPluginParameter keepHidden;
            if(g().anyActive() || g().hadActive() || g().focused())keepHidden=[&](std::uint32_t parameter){
                gui::Gui::Scope scope(g(), std::uint64_t(parameter) + 0x51ed27u);
                return interactingWithParameter();
            };
            const PluginParameterDisplay display(*plugin,processing,keepHidden,panelCommitPending(*plugin));
            if(!display.fresh)g().requestRedraw(.05);
            for (const auto &parameter : display.values) {
                gui::Gui::Scope parameterScope(g(), std::uint64_t(parameter.id) + 0x51ed27u);
                const Rect pr = f.row(20);
                if(!pr.overlaps(g().clip()) && !interactingWithParameter())continue;
                const bool takeTarget = pluginTakeBus_==bus && pluginTakeSlot_==slot;
                const bool ownedByEditor = takeTarget && pluginTake_ && pluginTakeOutput_;
                const bool armed = !takeTarget || !pluginTake_ || (!pluginTake_->failed() && pluginTake_->armedParameter(parameter.id));
                const bool live = display.fresh && !parameter.readOnly && armed && !ownedByEditor && !(takeTarget && pluginLoopFinalizing_) && (!processing || plugin->supportsLiveParameter(parameter.id));
                const float labelW = std::min(110.f, pr.w * .4f);
                g().label({pr.x, pr.y, labelW - 4, pr.h}, parameter.name, live ? t.text : t.textDisabled, t.smallFont);
                double value = parameter.value;
                const Rect slider{pr.x + labelW, pr.y, pr.w - labelW - 24, pr.h};
                bool automate = false;
                const bool canAutomate = display.fresh && !parameter.readOnly && !pluginTake_ && !pluginLoopPreview_ && plugin->supportsParameterAutomation(parameter.id);
                const bool edited = parameterSlider(display,*plugin,parameter,slider,live,processing,canAutomate,automate,value,bus,slot);
                if (g().activated("value")) captureEffectAutomation(bus, slot, PluginEditKind::Begin, parameter.id);
                if (ownedByEditor && !parameter.readOnly && g().hoverable(slider))
                    g().tooltip(L("Use the plugin editor while recording plugin events."));
                if (edited && live && captureEffectAutomation(bus, slot, PluginEditKind::Value, parameter.id, value)) {
                    try {
                        const bool capturing = pluginTake_ && eqTakeBus_==SIZE_MAX && !pluginTakeOutput_ && pluginTakeBus_==bus && pluginTakeSlot_==slot;
                        const bool liveMixerEdit = playing_ && (capturing || (!pluginTake_ && !pluginLoopPreview_));
                        const auto idleEdit=processing ? std::optional<double>{} : plugin->applyProjectParameter(parameter.id,value);
                        const bool accepted=!processing ? idleEdit.has_value() :
                            liveMixerEdit ? engine_.editLiveEffectParameter(bus,slot,parameter,value,capturing) :
                                            plugin->setLiveParameter(parameter.id,value);
                        if (!accepted) {
                            status_ = "Plugin control queue full or parameter unavailable";
                            if (pluginTake_) pluginTake_->invalidate();
                        } else {
                            if(idleEdit)value=*idleEdit;
                            pluginStateUnsaved_ = true;
                            pendingPatternSync_.insert(plugin);
                            if (!liveMixerEdit && !capturing) engine_.rememberEffectManualParameter(bus,slot,parameter.id,value);
                            rememberEffectTweak(bus,slot,parameter.id,value);
                        }
                    } catch (const std::exception &e) {status_ = e.what();if (pluginTake_) pluginTake_->invalidate();}
                }
                if (g().deactivated("value")) captureEffectAutomation(bus, slot, PluginEditKind::End, parameter.id);
                if (g().iconButton("automate", gui::Icon::Automation, {pr.right() - 20, pr.y, 20, 20}, false, L("Parameter automation"), canAutomate) ||
                    automate)
                    selectAutomation = std::tuple{stableId, parameter.id, parameter.value, parameter.name};
            }
            f.indent(-12);
        } catch (const std::exception &e) {status_ = e.what();}
    }
    if(inputChange && !removeEffect)try{setEffectInputRoutes(bus,inputChange->first,std::move(inputChange->second));}catch(const std::exception &e){status_=e.what();}
    if (removeEffect)removeMixerEffect(bus,*removeEffect);
    if (selectAutomation && !removeEffect) {
        const auto &[id,parameter,value,name]=*selectAutomation;
        try {selectEffectAutomation(id,parameter,value,name);} catch (const std::exception &e) {status_ = e.what();}
    }
    const float used = f.used() + 20;
    if (std::abs(stored - used) > .5f) {stored = used;g().requestRedraw(0);}
    g().endScroll();
    // Publishing a take can replace the graph. Finish after the last access to the slot.
    if (finishEffectTake) finishPluginAutomationTake(*finishEffectTake,true);
}

void AppShell::builtinEqPanel(Form &f, std::size_t bus, bool editable) {
    const auto &t = g().theme();
    auto &dl = g().dl();
    auto fx = document_.mixer[bus];
    bool fxEdited = false;
    std::optional<bool> finishEqTake;
    const bool recordingEq = pluginTake_ && eqTakeBus_ == bus;
    if (recordingEq) {
        if (f.button(L("Keep automation take"), gui::ButtonStyle::Accent)) finishEqTake = true;
        f.sameLine();
        if (f.button(L("Discard automation take"))) finishEqTake = false;
    } else if (!pluginTake_ && !pluginLoopPreview_) {
        f.combo(L("Automation write mode"), pluginWriteMode_, {L("Touch"), L("Write"), L("Latch")});
        f.pushDisabled(!playing_ || recorder_ || midiTake_ || exportFuture_.valid() || !fx.eqEnabled);
        if (f.button(L("Record EQ controls"))) {try {startEqAutomationTake(bus);} catch (const std::exception &e) {status_ = e.what();}}
        f.popDisabled();
    }
    f.pushDisabled(recordingEq || !editable);
    fxEdited |= f.checkbox(L("EQ enabled"), fx.eqEnabled, MixerStrip{}.eqEnabled);
    f.sameLine();
    f.pushDisabled(fx.eqBandCount >= maxEqBands);
    if (f.button(L("Add EQ band"))) {
        ++fx.eqBandCount;
        fxEdited = true;
    }
    f.popDisabled();
    f.popDisabled();
    auto eqDisplay = fx.eq;
    if (recordingEq)
        for (std::size_t band = 0; band < fx.eqBandCount; ++band) eqDisplay[band] = {eqTakeValues_[band * 3], eqTakeValues_[band * 3 + 1], eqTakeValues_[band * 3 + 2]};
    {
        const Rect graph = f.row(142);
        dl.fill(graph, t.lcd);
        dl.stroke(graph, t.border);
        auto px = [&](double hz) {return graph.x + float(std::log(hz / 20) / std::log(1000.)) * graph.w;};
        auto py = [&](double gain) {return graph.cy() - float(gain) * graph.h / 48;};
        for (double hz : {100., 1000., 10000.}) dl.vline(std::floor(px(hz)), graph.y, graph.bottom(), t.lcdGhost);
        dl.hline(graph.x, graph.right(), std::floor(py(0)), t.lcdGhost);
        const double rate = device_ ? device_->sampleRate() : 48000;
        g().pushClip(graph);
        drawMixerSpectrum(g(), graph, engine_, rate);
        g().label(graph.shrink(6, 1).takeTop(15), L("Mixer spectrum"), t.textDim, t.smallFont);
        std::vector<Vec2> curve;
        for (int i = 0; i < 128; ++i) {
            const double hz = 20 * std::pow(1000., i / 127.);
            double magnitude = 1;
            const std::complex<double> z = std::polar(1., -2 * std::numbers::pi * hz / rate);
            for (const auto &band : std::span(eqDisplay).first(fx.eqEnabled ? fx.eqBandCount : 0u)) {
                const double a = std::pow(10., band.gainDb / 40), w = 2 * std::numbers::pi * std::min(band.hz, rate * .45) / rate, alpha = std::sin(w) / (2 * band.q), c = std::cos(w);
                magnitude *= std::abs(((1 + alpha * a) - 2 * c * z + (1 - alpha * a) * z * z) / ((1 + alpha / a) - 2 * c * z + (1 - alpha / a) * z * z));
            }
            curve.push_back({px(hz), std::clamp(py(20 * std::log10(std::max(magnitude, 1e-9))), graph.y, graph.bottom())});
        }
        dl.polyline(curve.data(), curve.size(), fx.eqEnabled ? t.lcdText : t.textDim, 2);
        const auto mouse = g().mouse();
        int nearestBand = -1;
        float nearest = 16;
        for (int i = 0; i < int(fx.eqBandCount); ++i) {
            const Vec2 point{px(eqDisplay[std::size_t(i)].hz), py(eqDisplay[std::size_t(i)].gainDb)};
            if (fx.eqEnabled) dl.circle(point, 4.5f, i == eqDragBand_ ? t.accent : t.clipColors[std::size_t(i)]);
            const float distance = std::hypot(mouse.x - point.x, mouse.y - point.y);
            if (distance < nearest) {nearest = distance;nearestBand = i;}
        }
        g().popClip();
        const auto press = g().behavior(g().id("eq-graph"), graph, fx.eqEnabled && (editable || recordingEq));
        if (press.hovered) g().hint(L("Drag a band point: left/right frequency, up/down gain"));
        auto target = [&](EqParameter parameter) {return EqAutomationTarget{std::size_t(eqDragBus_), std::size_t(eqDragBand_), parameter};};
        if (press.pressed) {
            eqDragBand_ = nearestBand;
            eqDragBus_ = int(bus);
            if (eqDragBand_ >= 0) {captureEqAutomation(target(EqParameter::Frequency), PluginEditKind::Begin);captureEqAutomation(target(EqParameter::GainDb), PluginEditKind::Begin);}
        }
        // A final move and button-up can arrive in the same GUI frame.
        // Sample it before End, but never sample a cancelled drag.
        const auto delta = g().mouseDelta();
        const bool movedOnRelease = press.released && g().released(0) && !press.pressed &&
                                    (delta.x != 0 || delta.y != 0);
        if (eqDragBand_ >= 0 && eqDragBus_ == int(bus) && (press.held || movedOnRelease)) {
            const double hz = std::clamp(20 * std::pow(1000., (mouse.x - graph.x) / graph.w), 20., 20000.);
            const double db = std::clamp(double((graph.cy() - mouse.y) * 48 / graph.h), -24., 24.);
            if (recordingEq) {
                // The press frame's delta includes motion toward the point.
                // Only a later drag edits an axis in Touch and Latch.
                const bool write=pluginWriteMode_==int(AutomationWriteMode::Write);
                if(write || (!press.pressed && delta.x!=0))
                    captureEqAutomation(target(EqParameter::Frequency),PluginEditKind::Value,hz);
                if(write || (!press.pressed && delta.y!=0))
                    captureEqAutomation(target(EqParameter::GainDb),PluginEditKind::Value,db);
            }
            else {fx.eq[std::size_t(eqDragBand_)].hz = hz;fx.eq[std::size_t(eqDragBand_)].gainDb = db;fxEdited = true;}
        }
        if (eqDragBand_ >= 0 && !g().down(0)) {
            captureEqAutomation(target(EqParameter::Frequency), PluginEditKind::End);
            captureEqAutomation(target(EqParameter::GainDb), PluginEditKind::End);
            eqDragBand_ = -1;
        }
    }
    std::optional<EqAutomationTarget> selectEq;
    std::optional<std::size_t> removeBand;
    for (int band = 0; band < int(fx.eqBandCount); ++band) {
        gui::Gui::Scope scope(g(), std::uint64_t(band) + 7000);
        const Rect row = f.row(46);
        g().label({row.x, row.y, 40, 14}, "EQ " + std::to_string(band + 1), t.clipColors[std::size_t(band)], t.smallFont);
        if (g().iconButton("delete-eq-band", gui::Icon::Trash, {row.right() - 18, row.y - 1, 18, 17}, false,
                           L("Delete EQ band"), editable && !pluginTake_ && fx.eqBandCount > minEqBands))
            removeBand = std::size_t(band);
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
            bool automate = false;
            const auto defaults = MixerStrip{}.eq[std::size_t(band)];
            const double defaultValue = control.parameter == EqParameter::Frequency ? defaults.hz :
                control.parameter == EqParameter::GainDb ? defaults.gainDb : defaults.q;
            const bool edited = g().number(control.key, box, value, control.lo, control.hi, control.step, control.format,
                editable || recordingEq, {}, {recordingEq ? std::nullopt : std::optional<double>{defaultValue}, editable && !recordingEq ? &automate : nullptr});
            if (g().activated(control.key)) captureEqAutomation(eqTarget, PluginEditKind::Begin);
            if (edited) {
                if (recordingEq) captureEqAutomation(eqTarget, PluginEditKind::Value, value);
                else {manual = value;fxEdited = true;}
            }
            if (g().deactivated(control.key)) captureEqAutomation(eqTarget, PluginEditKind::End);
            const std::string automateKey = std::string("automate-") + control.key;
            if (g().iconButton(automateKey, gui::Icon::Automation, {box.right() + 1, box.y + 1, 20, 20}, false, L("Automate"), editable) || automate) selectEq = eqTarget;
        }
    }
    if (removeBand) {
        const auto band = *removeBand;
        auto before = mixBefore_ ? std::move(*mixBefore_) : document_;
        mixBefore_.reset();
        mixEdited_ = false;
        std::shift_left(fx.eq.begin() + band, fx.eq.begin() + fx.eqBandCount, 1);
        --fx.eqBandCount;
        fx.eq[fx.eqBandCount] = MixerStrip{}.eq[fx.eqBandCount];
        auto &strip = document_.mixer[bus];
        strip.eq = fx.eq;
        strip.eqBandCount = fx.eqBandCount;
        strip.eqEnabled = fx.eqEnabled;
        std::erase_if(document_.automation, [&](const AutomationLane &lane) {
            const auto target = eqAutomationTarget(lane.parameter);
            if (!target || target->bus != bus || target->band != band) return false;
            std::erase(document_.automationClipOrder, lane.id);
            if (playlistAutomationSelection_ == lane.id) playlistAutomationSelection_.reset();
            if (automationLaneId_ == lane.id) {
                automationLaneId_.clear();
                automationPoint_.clear();
                automationAll_ = false;
                automationClipDrag_.reset();
            }
            if (automationValueDraft_ && !automationValueDraft_->noteCurveAt &&
                automationValueDraft_->lane == lane.id) automationValueDraft_.reset();
            if (automationClipDraft_ && automationClipDraft_->id == lane.id) automationClipDraft_.reset();
            return true;
        });
        for (auto &lane : document_.automation)
            if (auto target = eqAutomationTarget(lane.parameter); target && target->bus == bus && target->band > band) {
                --target->band;
                lane.parameter = eqAutomationKey(*target);
            }
        if (automationParameter_ == 5 && automationEq_.bus == bus) {
            if (automationEq_.band > band) --automationEq_.band;
            else if (automationEq_.band == band) automationParameter_ = 0;
        }
        if (eqDragBus_ == int(bus)) eqDragBand_ = -1;
        changed(before);
        g().requestRedraw();
        return;
    }
    if(fxEdited) {
        if(!mixBefore_)mixBefore_ = document_;
        document_.mixer[bus].eq = fx.eq;
        document_.mixer[bus].eqBandCount = fx.eqBandCount;
        document_.mixer[bus].eqEnabled = fx.eqEnabled;
        mixEdited_ = true;
    }
    if (finishEqTake) finishPluginAutomationTake(*finishEqTake,true);
    if (selectEq) {try {selectEqAutomation(*selectEq);} catch (const std::exception &e) {status_ = e.what();}}
}
} // namespace cw
