// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AutomationEdit.h"
#include "ui/AppShell.h"
#include "ui/TimelineRuler.h"
#include "ui/IntervalControls.h"
#include "gui/MenuAppearance.h"
#include "ui/AutomationCurveDrawing.h"
#include "ui/DragEdgeScroll.h"
#include "core/AutomationEdit.h"
#include "core/NoteCurveEdit.h"
#include "core/ArrangementRows.h"
#include "core/Paths.h"
#include <functional>
#include <unordered_map>
#include "core/EffectAutomationTarget.h"
#include "core/PluginAutomationTarget.h"
#include "core/PedalAutomation.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
namespace cw {
namespace {
constexpr const char *shapeLabels[]{
    "Lane default", "Hold", "Linear", "Smooth", "Ease in", "Ease out", "Strong ease in",
    "Strong ease out", "S curve", "Reverse S curve", "Half sine", "Stairs", "Smooth stairs", "Pulse", "Wave"
};
static_assert(std::size(shapeLabels) == unsigned(AutomationShape::Wave) + 1);

// Recording guards can be a single tick apart. Preserve their existing
// positions even when there is no room for the normal edit margin.
auto automationPointLimits(const AutomationLane &lane, std::vector<AutomationPoint>::const_iterator point) {
    const double at = point->at.value();
    const double low = point == lane.points.begin() ? 0. : std::min(at, std::prev(point)->at.value() + .00001);
    const double high = std::next(point) == lane.points.end() ? 1000000. : std::max(at, std::next(point)->at.value() - .00001);
    return std::pair{low, high};
}

}

std::optional<AppShell::AutomationPointAction> AppShell::automationPointMenu(
    gui::Rect plot, AutomationShape shape, bool tempo, bool editable, bool allowDelete, bool allowSlideLink) {
    if (!g().beginPopup("automation-point-menu", plot, 190, 0, gui::Side::Cursor)) return {};
    using Kind = AutomationPointAction::Kind;
    std::optional<AutomationPointAction> result;
    if (allowSlideLink && g().menuItem(L("Create slide curve"), {}, false, editable, gui::Icon::Link))
        result = AutomationPointAction{Kind::Link, shape};
    if (g().menuItem(L("Delete"), {}, false, editable && allowDelete, gui::Icon::Trash))
        result = AutomationPointAction{Kind::Delete, shape};
    g().menuLabel(L("Shape to next point"));
    for (unsigned i = tempo ? 1 : 0; i < std::size(shapeLabels); ++i) {
        if(!tempo && guide_.open && guide_.lesson=="auto-shape" && guide_.curvePoint &&
           i==unsigned(shape==AutomationShape::Smooth?AutomationShape::Linear:AutomationShape::Smooth)) {
            guideMenuChoice("Click the highlighted shape. It changes the segment after this point.");
        }
        if (g().menuItem(L(shapeLabels[i]), {}, i == unsigned(shape), editable))
            result = AutomationPointAction{Kind::SetShape, static_cast<AutomationShape>(i)};
    }
    g().endPopup();
    return result;
}

std::vector<const AutomationLane *> AppShell::orderedAutomationClips() const {
    std::vector<const AutomationLane *> clips;
    if(!document_.tempo.empty())clips.push_back(nullptr);
    for(const auto &lane : document_.automation)
        if(!lane.points.empty())clips.push_back(&lane);
    if(document_.automationClipOrder.empty())return clips;

    std::unordered_map<std::string_view, std::size_t> order;
    for(std::size_t i = 0; i < document_.automationClipOrder.size(); ++i)
        order.emplace(document_.automationClipOrder[i], i);
    std::ranges::stable_sort(clips, {}, [&](const AutomationLane *lane) {
        const auto found = order.find(lane ? std::string_view(lane->id) : std::string_view{});
        return found == order.end() ? order.size() : found->second;
    });
    return clips;
}

std::string AppShell::automationLabel(const AutomationLane &lane) const {
    if(!lane.name.empty())return lane.name;
    const auto busName = [&](std::size_t bus) {
        return bus ? std::string(L("Insert")) + " " + std::to_string(bus) : std::string(L("Master"));
    };
    if(lane.parameter == Document::referenceAutomationKey)return L("A4 reference automation");
    if(const auto builtin = builtinEffectTarget(lane.parameter)) {
        const auto effect = builtinEffectName(builtin->parameter);
        const auto &control = builtinEffectControl(builtin->parameter);
        return busName(builtin->bus) + " / " + L(effect) + " / " + L(control.toggle ? "Enabled" : control.label);
    }
    if(const auto fader = mixerFaderTarget(lane.parameter))
        return busName(fader->bus) + " / " + L(fader->pan ? "Pan" : "Volume dB");
    if(const auto eq = eqAutomationTarget(lane.parameter)) {
        const char *unit = eq->parameter == EqParameter::Frequency ? "Hz" : eq->parameter == EqParameter::GainDb ? "dB" : "Q";
        return busName(eq->bus) + " / EQ " + std::to_string(eq->band + 1) + " / " + unit;
    }
    if(const auto effect = effectLocation(document_, lane.channelId))
        return busName(effect->bus) + " / " + L("Effect automation") + " " + std::to_string(effect->slot + 1) + " / " + lane.parameter;
    const auto channel = std::ranges::find(document_.channels, lane.channelId, &Channel::id);
    const auto owner = channel == document_.channels.end() ? std::string(L("Master")) : channel->name;
    if(const auto *pedal=pedalAutomationTarget(lane.parameter))return owner+" / "+L(pedal->label);
    const auto parameter = pluginAutomationId(lane.parameter) ? lane.parameter : L(lane.parameter == "pan" ? "Pan" : "Volume dB");
    return owner + " / " + parameter;
}

gui::Rgba AppShell::automationClipColor(const AutomationLane *lane) const {
    const auto color = lane ? lane->clipColor : document_.tempoAutomationColor;
    if(color)return 0xff000000u | *color;
    const auto &palette = g_->theme().clipColors;
    const std::size_t index = lane ? 1 + std::size_t(lane - document_.automation.data()) : 0;
    return palette[index % palette.size()];
}

void AppShell::automationClipMenu(gui::Rect row, const AutomationLane *lane, std::string_view name, bool editable) {
    if(!g().beginPopup("automation-asset-menu", row, 246, 0, gui::Side::Cursor))return;
    const std::string id = lane ? lane->id : std::string{};
    const auto &t = g().theme();
    g().menuLabel(name);
    const bool placed = lane ? !lane->outsideArrangement : !document_.tempoOutsideArrangement;
    if(g().menuItem(L("Select in arrangement"), {}, false, placed, gui::Icon::Automation)) {
        const auto rows = arrangementAutomationRows(document_);
        const auto target = lane ? rows.lanes[lane - document_.automation.data()] : rows.tempo;
        clipSelection_.clear();
        playlistClipSelection_.clear();
        openAutomationClip(lane);
        if(target)revealPlaylistPosition(*target,
            lane ? lane->points.front().at.value() : document_.tempo.front().at.value(),
            lane ? lane->points.back().at.value() : document_.tempo.back().at.value());
    }
    if(g().menuItem(L("Edit automation"), {}, false, true, gui::Icon::Pencil))openAutomationClip(lane);
    g().menuSeparator();
    if(g().menuItem(L("Rename automation clip"), {}, false, editable, gui::Icon::Pencil))
        automationClipDraft_ = AutomationClipDraft{id, std::string(name)};
    const auto color = automationClipColor(lane);
    const ArrangementColorTarget target{-1, {}, id};
    arrangementColorMenu(target, color, lane ? lane->clipColor : document_.tempoAutomationColor, editable);
    if(g().menuItem(L("Random automation color"), {}, false, editable)) {
        auto choice = std::hash<std::string>{}(newId()) % t.clipColors.size();
        if(t.clipColors[choice] == color)choice = (choice + 1) % t.clipColors.size();
        setArrangementColor(target, t.clipColors[choice] & 0xffffffu);
    }
    if(g().menuItem(L("Read automation"), {}, lane ? lane->enabled : document_.tempoAutomationEnabled, editable)) {
        auto before = document_;
        if(lane)document_.automation[lane - document_.automation.data()].enabled = !lane->enabled;
        else document_.tempoAutomationEnabled = !document_.tempoAutomationEnabled;
        changed(std::move(before));
    }
    g().menuSeparator();
    if(lane && g().menuItem(L("Copy curve"), {}, false, true, gui::Icon::Duplicate)) {
        automationClipboard_ = *lane;
        status_ = L("Curve copied.");
    }
    if(g().menuItem(L("Delete automation clip"), {}, false, editable, gui::Icon::Trash))
        automationClipDraft_ = AutomationClipDraft{id, std::string(name), true};
    g().endPopup();
}

void AppShell::deleteAutomationClip(std::string_view id) {
    auto before = document_;
    eraseAutomationClipContent(document_, id);
    if (id.empty()) {
        tempoPoint_.clear();
        tempoAll_ = false;
    }
    if(playlistAutomationSelection_ && *playlistAutomationSelection_ == id)playlistAutomationSelection_.reset();
    if(automationLaneId_ == id) {
        automationLaneId_.clear();
        automationClipDrag_.reset();
        automationAll_ = false;
        automationPoint_.clear();
    }
    changed(std::move(before));
    g().requestRedraw();
}

void AppShell::beginAutomationValueEdit(std::string lane, std::string point, double value, double low, double high, const char *unit) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    automationValueDraft_ = AutomationValueDraft{std::move(lane), std::move(point),
        std::string(buffer, result.ptr), unit, low, high};
}

void AppShell::automationValueEditPanel() {
    if(!automationValueDraft_)return;
    auto &draft = *automationValueDraft_;
    double *target = nullptr;
    AutomationLane *targetLane = nullptr;
    std::vector<AutomationPoint>::iterator targetPoint{};
    if(draft.noteCurveAt) {
        const auto pattern = std::ranges::find(document_.patterns, draft.lane, &Pattern::id);
        if(pattern != document_.patterns.end()) {
            const auto note = std::ranges::find(pattern->notes, draft.point, &Note::id);
            if(note != pattern->notes.end())
                visitNoteCurve(*note, draft.noteCurveVolume ? NoteCurveType::Volume : NoteCurveType::Pitch, [&](auto &curve) {
                    const auto point = std::ranges::find_if(curve, [&](const auto &entry) {return entry.at == *draft.noteCurveAt;});
                    if(point == curve.end())return false;
                    if constexpr(requires {point->cents;})target = &point->cents;
                    else target = &point->value;
                    return true;
                });
        }
    } else if(draft.lane.empty()) {
        const auto point = std::ranges::find(document_.tempo, draft.point, &TempoPoint::id);
        if(point != document_.tempo.end())target = &point->bpm;
    } else {
        const auto lane = std::ranges::find(document_.automation, draft.lane, &AutomationLane::id);
        if(lane != document_.automation.end()) {
            const auto point = std::ranges::find(lane->points, draft.point, &AutomationPoint::id);
            if(point != lane->points.end()) {
                target = &point->value;
                targetLane = &*lane;
                targetPoint = point;
            }
        }
    }
    if(!target || pendingProjectPopup_ || recordingOwnsTimeline() || exportFuture_.valid()) {
        automationValueDraft_.reset();
        return;
    }
    bool open = true, applied = false;
    double value = 0;
    const bool bend=draft.noteCurveAt && !draft.noteCurveVolume;
    if(g().beginModal("automation-point-value", L("Edit automation point value"), 370, 138, &open)) {
        const auto area = g().windowContent().shrink(12);
        gui::Row field(area.takeTop(24));
        g().label(field.next(bend?78.f:100.f),bend?L("Pitch bend"):draft.unit.c_str());
        if(bend){
            const IntervalControls units(g(),L("Cents"),L("Frequency ratio"));
            const auto mode=units.select(g(),"bend-notation",field.fromRight(units.menuWidth),draft.notation);
            if(mode!=draft.notation){
                draft.offsetText.switchTo(draft.notation,draft.text,mode);
                draft.focus=true;
            }
        }
        if(draft.focus) {g().focusSelectAll(g().id("value"));draft.focus = false;}
        const bool enter = g().keyDownAny(gui::Key::Enter);
        g().textField("value",field.rest(),draft.text,draft.notation==1?"3/2":draft.notation==2?"-1, 1, 0":"",open,true);
        if(g().keyDownAny(gui::Key::Escape))open = false;
        bool valid=false;
        if(draft.notation){
            if(const auto ratio=offsetRatio(draft.notation,draft.text)){
                value=pitchLinkCents({{*ratio}});
                valid=true;
            }
        }else{
            const auto end = draft.text.data() + draft.text.size();
            const auto first = draft.text.starts_with('+') ? draft.text.data() + 1 : draft.text.data();
            const auto result = std::from_chars(first, end, value);
            valid=result.ec==std::errc{} && result.ptr==end;
        }
        valid=valid && std::isfinite(value) && value>=draft.low && value<=draft.high;
        char range[96];
        if(valid && draft.notation)std::snprintf(range,sizeof(range),"%+.8f ¢",value);
        else std::snprintf(range,sizeof(range),"%.8g - %.8g%s",draft.low,draft.high,bend?" ¢":"");
        const auto hint=area.cutTop(28).takeTop(20);
        g().label(bend?hint.cutLeft(field.rest().x-hint.x):hint,range,
                  valid ? g().theme().textDim : g().theme().red);
        gui::Row buttons(area.takeBottom(24));
        if(g().button(L("Cancel"), buttons.fromRight(84)))open = false;
        const bool confirmed = g().button(L("Apply"), buttons.fromRight(100), gui::ButtonStyle::Accent, valid);
        applied = open && valid && (confirmed || (enter && !draft.focus));
    }
    g().endModal();
    if(draft.noteCurveVolume)value /= 100.;
    if(applied && *target != value) {
        auto before = document_;
        if(targetLane) setAutomationPointValue(*targetLane, targetPoint, value);
        else *target = value;
        changed(std::move(before));
    }
    if(applied || !open) {
        automationValueDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::automationClipEditPanel() {
    if(!automationClipDraft_)return;
    auto &draft = *automationClipDraft_;
    const auto lane = std::ranges::find(document_.automation, draft.id, &AutomationLane::id);
    if(pendingProjectPopup_ || recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid() ||
       (draft.id.empty() ? document_.tempo.empty() : lane == document_.automation.end() || lane->points.empty())) {
        automationClipDraft_.reset();
        return;
    }
    const char *title = L(draft.remove ? "Delete automation clip" : "Rename automation clip");
    bool open = true, applied = false;
    if(g().beginModal("edit-automation-clip", title, 410, 120, &open)) {
        const auto content = g().windowContent().shrink(12);
        bool enter = false;
        if(draft.remove)g().label(content.takeTop(28), draft.name);
        else {
            gui::Row field(content.takeTop(25));
            g().label(field.next(64), L("Name"));
            if(draft.focus) {
                g().focus(g().id("name"));
                draft.focus = false;
            }
            enter = g().keyDownAny(gui::Key::Enter);
            enter = g().textField("name", field.rest(), draft.name, {}, open, true) && enter;
        }
        if(g().keyDownAny(gui::Key::Escape))open = false;
        gui::Row buttons(content.takeBottom(25));
        if(g().button(L("Cancel"), buttons.fromRight(84), gui::ButtonStyle::Normal, open))open = false;
        const bool valid = open && (draft.remove || draft.name.size() <= 256);
        const bool clicked = g().button(L(draft.remove ? "Delete" : "Rename"), buttons.fromRight(100),
                                        draft.remove ? gui::ButtonStyle::Danger : gui::ButtonStyle::Accent, valid);
        applied = valid && (clicked || enter);
    }
    g().endModal();
    if(applied) {
        if(draft.remove)deleteAutomationClip(draft.id);
        else {
            auto before = document_;
            (draft.id.empty() ? document_.tempoAutomationName : lane->name) = std::move(draft.name);
            changed(std::move(before));
        }
    }
    if(applied || !open) {
        automationClipDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::openAutomationClip(const AutomationLane *lane) {
    openAutomationEditor(lane ? 0 : 6);
    if(lane)automationLaneId_ = lane->id;
}

void AppShell::openAutomationEditor(int target) {
    automationParameter_ = target;
    automationGraphView_ = {};
    automationClipDrag_.reset();
    automationVisible_ = true;
    automationPoint_.clear();
    automationLaneId_.clear();
    automationAll_ = false;
    automationKeyboardFocus_ = true;
    playlistVisible_ = playlistWin_.open = true;
    g().bringToFront("playlist");
}

std::pair<Beat, Beat> AppShell::automationRange() const {
    if (document_.loopRange && document_.loopStart.value() < document_.loopEnd.value())
        return {document_.loopStart, document_.loopEnd};
    double end = 8;
    for (const auto &clip : document_.clips)
        end = std::max(end, clip.start.value() + clip.length.value());
    return {Beat{}, Beat::fromDouble(std::min(end, 1000000.))};
}

void AppShell::linkAutomationToPattern(AutomationLane &lane) {
    const auto track=std::ranges::find(document_.channels,lane.channelId,&Channel::id);
    if(track==document_.channels.end() || patternIndex_>=document_.patterns.size())return;
    lane.anchorPatternId=document_.patterns[patternIndex_].id;
    const auto matches=[&](const Clip &clip){
        return clip.channelId==lane.channelId || (clip.channelId.empty() && clip.patternId==lane.anchorPatternId);
    };
    const auto selected=std::ranges::find(document_.clips,clipSelection_,&Clip::id);
    if(selected!=document_.clips.end() && matches(*selected)){
        lane.anchorPatternId=selected->patternId;
        lane.anchorClipId=selected->id;
        return;
    }
    const Clip *anchor=nullptr;
    const double cursor=playbackBeat();
    for(const auto &clip:document_.clips){
        if(clip.patternId!=lane.anchorPatternId || !matches(clip))continue;
        if(!anchor || clip.start.value()<anchor->start.value())anchor=&clip;
        if(cursor>=clip.start.value() && cursor<clip.start.value()+clip.length.value()){
            anchor=&clip;
            break;
        }
    }
    lane.anchorClipId=anchor?anchor->id:std::string{};
}

void AppShell::ensureAutomation(std::string owner, std::string key, double value, std::string name) {
    auto lane = std::find_if(document_.automation.begin(), document_.automation.end(),
        [&](const auto &entry) { return entry.channelId == owner && entry.parameter == key; });
    if (lane != document_.automation.end() && !lane->points.empty()) return;
    auto before = document_;
    if(lane==document_.automation.end()){
        const auto builtin = builtinEffectTarget(key);
        const auto *pedal=pedalAutomationTarget(key);
        const bool step = pedal?pedal->controller!=64:builtin && builtinEffectControl(builtin->parameter).toggle;
        document_.automation.push_back({newId(),std::move(owner),std::move(key),true,step,{}});
        lane=std::prev(document_.automation.end());
        lane->name=std::move(name);
        if(!pedal)linkAutomationToPattern(*lane);
    }
    auto [start,end]=automationRange();
    if(!lane->anchorPatternId.empty()){
        const auto clip=std::ranges::find(document_.clips,lane->anchorClipId,&Clip::id);
        if(clip!=document_.clips.end()){
            start=clip->start;
            end=Beat::fromDouble(std::min(1000000.,start.value()+clip->length.value()));
        }else{
            start={};
            end=Beat(4);
        }
    }
    lane->points={{newId(),start,value},{newId(),end,value}};
    try { validate(document_); }
    catch (...) { document_.automation = std::move(before.automation); throw; }
    changed(before);
}

void AppShell::selectMixAutomation(std::size_t index, bool pan, bool mixerBus) {
    try {
        const double linear = mixerBus ? (index == 0 ? document_.masterGain : document_.mixer.at(index).gain) : document_.channels.at(index).gain;
        const double value = pan ? (mixerBus ? document_.mixer.at(index).pan : document_.channels.at(index).pan)
            : std::clamp(20 * std::log10(std::max(.001, linear)), -60., mixerBus?MixerStrip::maxGainDb:12.);
        const auto key = mixerBus ? mixerFaderKey({index,pan}) : pan ? "pan" : "gainDb";
        const auto owner = mixerBus ? std::string{} : document_.channels.at(index).id;
        ensureAutomation(owner, key, value);
        if (!mixerBus) {
            channelIndex_ = index;
            openAutomationEditor(pan ? 1 : 0);
        } else if (!index && !pan) {
            openAutomationEditor(2);
        } else {
            const auto lane = std::find_if(document_.automation.begin(), document_.automation.end(),
                [&](const auto &entry) { return entry.channelId.empty() && entry.parameter == key; });
            mixerAutomationLane_ = lane->id;
            openAutomationEditor(7);
        }
    } catch (const std::exception &error) {
        status_ = L(error.what());
    }
}

void AppShell::selectTempoAutomation() {
    if (recordingOwnsTimeline() || exportFuture_.valid()) return;
    const auto [start, end] = automationRange();
    const auto before = document_;
    const TempoMap map(document_);
    auto add = [&](const Beat &beat) {
        auto &points = document_.tempo;
        if (points.size() >= Document::maxTempoPoints) return;
        auto next = std::ranges::lower_bound(points, beat.value(), {}, [](const TempoPoint &p) { return p.at.value(); });
        if (next != points.end() && next->at == beat) return;
        const bool linear = next == points.end() || (next != points.begin() && (next - 1)->linearToNext);
        points.insert(next, {newId(), beat, map.bpmAt(beat.value()), linear});
    };
    add(start);
    add(end);
    changed(before);
    openAutomationEditor(6);
}

void AppShell::selectEffectAutomation(const std::string &id,std::uint32_t parameter,double value,
                                      std::string_view parameterName) {
    if(recordingOwnsTimeline() || exportFuture_.valid())return;
    const auto effect=effectLocation(document_,id);
    if(!effect)throw std::runtime_error("Effect automation target missing");
    const auto &slot=document_.mixer[effect->bus].effects[effect->slot];
    std::string name;
    if(!parameterName.empty())
        name=pathToUtf8(pathFromUtf8(slot.asset).stem())+" / "+std::string(parameterName);
    ensureAutomation(id, "plugin:" + std::to_string(parameter), value, std::move(name));
    automationEffectId_ = id;
    automationPluginId_ = parameter;
    openAutomationEditor(4);
}
void AppShell::selectEqAutomation(EqAutomationTarget target){
    if(recordingOwnsTimeline() || exportFuture_.valid())return;
    if(target.bus>=document_.mixer.size() || target.band>=document_.mixer[target.bus].eqBandCount)throw std::runtime_error("EQ automation target missing");
    const auto &band=document_.mixer[target.bus].eq[target.band];
    const double value=target.parameter==EqParameter::Frequency?band.hz:target.parameter==EqParameter::GainDb?band.gainDb:band.q;
    ensureAutomation({}, eqAutomationKey(target), value);
    automationEq_ = target;
    openAutomationEditor(5);
}
void AppShell::finishAutomationDrag() {
    if (!automationDragging_)
        return;
    automationDragging_ = false;
    automationDragWidget_ = 0;
    automationEdgeVelocity_ = {};
    if(guide_.open && guide_.lesson=="auto-fade" && guide_.wanted=="list-curve") {
        const auto lane=std::ranges::find(document_.automation,guide_.laneId,&AutomationLane::id);
        const auto old=std::ranges::find(automationBefore_.automation,guide_.laneId,&AutomationLane::id);
        if(lane!=document_.automation.end() && old!=automationBefore_.automation.end() && lane->points!=old->points) {
            const auto p=std::ranges::find(lane->points,automationPoint_,&AutomationPoint::id);
            const auto from=std::ranges::find(old->points,automationPoint_,&AutomationPoint::id);
            if(from!=old->points.end() && p!=lane->points.end() && std::next(p)!=lane->points.end() &&
               p->value<from->value && p->value<std::next(p)->value)
                guide_.observed=true;
        }
    }
    changed(std::move(automationBefore_));
}
std::optional<Beat> AppShell::automationEditBeat(double beat, double minimum, double maximum) const {
    if (minimum > maximum) return {};
    const double position = std::clamp(beat, minimum, maximum);
    if (!document_.timeSnap || g_->alt()) return Beat::fromDouble(position);

    // If the nearest grid line is beyond a neighboring point, use the other
    // grid line when it fits. Preserve the point's time if neither fits.
    const auto [lower, upper] = playlistSnapNeighbors(position);
    const bool lowerFits = lower >= minimum && lower <= maximum;
    const bool upperFits = upper >= minimum && upper <= maximum;
    if (lowerFits && (!upperFits || position - lower < upper - position)) return Beat::fromDouble(lower);
    if (upperFits) return Beat::fromDouble(upper);
    return {};
}
void AppShell::drawAutomationTimeGrid(gui::Rect plot, double firstBeat, float beatWidth, bool barLabels) {
    const auto &theme = g().theme();
    auto &draw = g().dl();
    const double endBeat = std::min(1000000., firstBeat + plot.w / beatWidth);
    const auto x = [&](double beat) { return plot.x + float(beat - firstBeat) * beatWidth; };
    const auto beatColor = gui::mix(theme.lcdGhost, theme.lcdText, .08f);
    const auto barColor = gui::mix(theme.lcdGhost, theme.lcdText, .20f);
    const auto line = [&](double beat, gui::Rgba color) {
        if (beat >= firstBeat && beat <= endBeat)
            draw.vline(std::floor(x(beat)), plot.y, plot.bottom(), color);
    };
    float lastLabel = plot.x - 45;
    forEachTimelineBar(document_, firstBeat, endBeat, beatWidth, [&](const MeterPosition &meter, double next, bool) {
        const double bar = meter.barStart;
        const double step = timeGridStep(meter);
        const double beatStep = 4. / meter.denominator;
        if (timeGridMode_ == TimeGridMode::Fraction && step * beatWidth >= 6)
            for (int division = std::max(1, int(std::ceil((firstBeat - bar) / step)));
                 bar + division * step < next - 1e-8 && bar + division * step <= endBeat; ++division)
                line(bar + division * step, theme.lcdGhost);
        if (beatStep * beatWidth >= 4)
            for (int beat = 1; beat < meter.numerator && bar + beat * beatStep < next - 1e-8; ++beat)
                line(bar + beat * beatStep, beatColor);
        line(bar, barColor);
        const float px = x(bar);
        if (barLabels && px >= plot.x && px >= lastLabel + 45 && px < plot.right() - 24) {
            g().label({px + 2, plot.bottom() + 3, 41, 15}, std::to_string(meter.bar), theme.textDim, theme.smallFont);
            lastLabel = px;
        }
    });
}
void AppShell::updateAutomationGraphView(AutomationGraphView &view, gui::Id widget, gui::Rect plot,
                                         float &firstBeat, float &beatWidth, double &low, double &high,
                                         double minValue, double maxValue, bool editable) {
    if (view.values) {
        low = view.values->first;
        high = view.values->second;
    }
    auto &ui = g();
    const auto mouse = ui.mouse();
    const auto wheel = ui.wheel();
    const bool wheelMoved = wheel.x != 0.f || wheel.y != 0.f;
    const bool available = !ui.focusLost() && !ui.popupOpen() && !ui.modalOpen();
    const double panElapsed = ui.time() - view.panTime;
    view.panTime = ui.time();
    const float panDt = std::clamp(float(panElapsed), 0.f, .05f);
    if (!available || ui.pressed(0) || ui.pressed(1) || ui.pressed(2) || wheelMoved || panElapsed > .15)
        view.panSpeed = {};
    if (!available || (!ui.down(2) && !ui.released(2)) || ui.down(0)) automationPanWidget_ = 0;
    const bool startPan = available && !ui.anyActive() && !automationDragging_ &&
        ui.pressed(2) && ui.down(2) && ui.hoverable(plot);
    if (startPan)
        automationPanWidget_ = widget;
    const bool panning = automationPanWidget_ == widget;
    const bool movingPoint = editable && available && automationDragWidget_ == widget &&
        ui.isActive(widget) && ui.down(0) &&
        (std::abs(mouse.x - automationPointPress_.x) > 2 || std::abs(mouse.y - automationPointPress_.y) > 2);
    const bool wheeling = available && !ui.anyActive() && !automationDragging_ && ui.hoverable(plot) && wheelMoved;
    const auto arrow = editorArrowPan(ui, view.arrowSpeed, panDt,
                                      available && !panning && !movingPoint && !wheeling && ui.hoverable(plot));
    const bool arrowMoving = arrow.x || arrow.y;
    if (arrowMoving) view.panSpeed = {};
    const bool coasting = !panning && (view.panSpeed.x != 0.f || view.panSpeed.y != 0.f);
    if (!panning && !movingPoint && !wheeling && !coasting && !arrowMoving) return;

    gui::Vec2 delta;
    if (arrowMoving) {
        delta = arrow;
        if (arrow.y && high - low >= maxValue - minValue) {
            // Leave room to move when the entire value range is visible.
            const double span = (high - low) * .85;
            low = arrow.y < 0 ? minValue : maxValue - span;
            high = low + span;
            view.values = std::pair{low, high};
        }
    } else if (panning) {
        const auto movement = startPan ? gui::Vec2{} : ui.mouseDelta();
        delta = {-movement.x, -movement.y};
        const bool releasing = !ui.down(2);
        view.panSpeed.x = editorPanSpeed(view.panSpeed.x, delta.x, panDt, releasing);
        view.panSpeed.y = editorPanSpeed(view.panSpeed.y, delta.y, panDt, releasing);
        if (releasing) automationPanWidget_ = 0;
        ui.setCursor(gui::Cursor::Move);
        if (wheeling) ui.consumeWheel();
    } else if (movingPoint) {
        const auto elapsed = ui.time() - automationViewTime_;
        const float dt = elapsed > .15 ? 1.f / 60 : std::clamp(float(elapsed), 0.f, .05f);
        automationViewTime_ = ui.time();
        automationEdgeVelocity_.x = dragEdgeScrollVelocity(mouse.x, plot.x, plot.right(), automationEdgeVelocity_.x, dt, true);
        automationEdgeVelocity_.y = dragEdgeScrollVelocity(mouse.y, plot.y, plot.bottom(), automationEdgeVelocity_.y, dt, true);
        delta = {automationEdgeVelocity_.x * dt, automationEdgeVelocity_.y * dt};
    } else if (coasting) {
        delta = {editorCoast(view.panSpeed.x, panDt), editorCoast(view.panSpeed.y, panDt)};
    } else {
        delta.x = wheel.x * 80.f;
        if (wheel.y != 0.f && ui.ctrl()) {
            const double offset = mouse.x - plot.x;
            const double anchor = firstBeat + offset / beatWidth;
            beatWidth = std::clamp(beatWidth * float(std::pow(1.15, wheel.y)), playlistMinBeatWidth, playlistMaxBeatWidth);
            firstBeat = float(std::max(0., anchor - offset / beatWidth));
        } else if (wheel.y != 0.f && ui.alt()) {
            const double fraction = (mouse.y - plot.y) / plot.h;
            const double anchor = std::lerp(high, low, fraction);
            const double range = maxValue - minValue;
            const double span = std::clamp((high - low) * std::pow(1.15, -wheel.y), range / 1000., range);
            low = std::clamp(anchor - (1. - fraction) * span, minValue, maxValue - span);
            high = low + span;
            view.values = std::pair{low, high};
        } else if (ui.shift()) {
            delta.x -= wheel.y * 160.f;
        } else {
            delta.y = -wheel.y * 32.f;
        }
        ui.consumeWheel();
        ui.requestRedraw();
    }
    const auto oldStart = firstBeat;
    const auto oldLow = low;
    const double lastStart = std::max(0., 1000000. - plot.w / beatWidth);
    const double nextStart = double(firstBeat) + delta.x / beatWidth;
    const double boundedStart = std::clamp(nextStart, 0., lastStart);
    firstBeat = float(boundedStart);
    if (nextStart != boundedStart) view.panSpeed.x = 0.f;
    const double span = high - low;
    if (span >= maxValue - minValue) {
        view.panSpeed.y = 0.f;
    } else if (delta.y != 0.f) {
        const double nextLow = low - delta.y * span / plot.h;
        low = std::clamp(nextLow, minValue, maxValue - span);
        if (low != nextLow) view.panSpeed.y = 0.f;
        high = low + span;
        if (low != oldLow) view.values = std::pair{low, high};
    }
    if (firstBeat != oldStart || low != oldLow || view.panSpeed.x != 0.f || view.panSpeed.y != 0.f)
        ui.requestRedraw(1. / 60);
}

bool AppShell::automationDeleteKey(bool focused, bool hasPoints, bool &all, std::string &point) {
    if (!focused || g().keyboardCaptured() || g().popupOpen() || g().modalOpen() ||
        g().anyActive() || automationDragging_ || recordingOwnsTimeline() || exportFuture_.valid()) return false;
    if (g().key(gui::Key::A, gui::ModCtrl, false)) all = hasPoints;
    if (g().key(gui::Key::Escape, gui::ModNone, false)) { all = false; point.clear(); }
    return hasPoints && g().key(gui::Key::Delete, gui::ModNone, false);
}
void AppShell::automationPanel(gui::Rect area) {
    using gui::Rect;
    using gui::Vec2;
    const auto &t = g().theme();
    auto &dl = g().dl();
    dl.fill(area, t.panelDark);
    dl.hline(area.x, area.right(), area.y, t.border, 2);
    if (g().layerHovered() && (g().pressed(0) || g().pressed(1)))
        automationKeyboardFocus_ = g().hoverable(area);
    const Rect close{area.right() - 27, area.y + 5, 22, 22};
    if (g().iconButton("close-automation", gui::Icon::Close, close, false, L("Close automation panel"))) {
        automationVisible_ = false;
        automationKeyboardFocus_ = false;
        automationClipDrag_.reset();
        finishAutomationDrag();
        return;
    }
    std::vector<std::string> labels;
    std::vector<const AutomationLane *> choices;
    const auto eqUnit = [](EqParameter parameter) {
        return parameter == EqParameter::Frequency ? "Hz" : parameter == EqParameter::GainDb ? "dB" : "Q";
    };
    auto wanted = [&](const AutomationLane &lane) {
        if (!automationLaneId_.empty()) return lane.id == automationLaneId_;
        switch (automationParameter_) {
        case 2: return lane.channelId.empty() && lane.parameter == "gainDb";
        case 3: case 4:
            return (automationParameter_ == 4 || !document_.channels.empty()) &&
                lane.channelId == (automationParameter_ == 4 ? automationEffectId_ : document_.channels[channelIndex_].id) &&
                pluginAutomationId(lane.parameter) == automationPluginId_;
        case 5: return lane.channelId.empty() && lane.parameter == eqAutomationKey(automationEq_);
        case 6: return false;
        case 7: return lane.id == mixerAutomationLane_;
        case 8: return lane.parameter == Document::referenceAutomationKey;
        default: return !document_.channels.empty() && lane.channelId == document_.channels[channelIndex_].id && lane.parameter == (automationParameter_ == 1 ? "pan" : "gainDb");
        }
    };
    int choice = -1;
    if (!document_.tempo.empty()) {
        choices.push_back(nullptr);
        labels.emplace_back(document_.tempoAutomationName.empty()?L("Tempo automation"):document_.tempoAutomationName);
        if (automationParameter_ == 6 && automationLaneId_.empty()) choice = 0;
    }
    for (const auto &entry : document_.automation) {
        if (entry.points.empty()) continue;
        if (wanted(entry)) choice = int(choices.size());
        choices.push_back(&entry);
        labels.push_back(automationLabel(entry));
    }
    gui::Row bar({area.x + 7, area.y + 5, area.w - 39, 22}, 5);
    g().icon(bar.next(18).centered(14, 14), gui::Icon::Automation, t.accent);
    if (choices.empty()) {
        automationPoint_.clear();
        automationAll_ = false;
        g().label(bar.rest(), L("No automation yet"), t.textBright, t.smallFont);
        g().label({area.x + 12, area.y + 35, area.w - 24, 22}, L("Right-click a parameter to create automation."), t.textDim, t.smallFont);
        return;
    }
    if (choice < 0) {
        choice = 0;
        automationLaneId_ = choices.front() ? choices.front()->id : std::string{};
        automationParameter_ = choices.front() ? 0 : 6;
        automationAll_ = false;
        automationPoint_.clear();
    }
    const bool canEdit=!recordingOwnsTimeline() && !exportFuture_.valid() && !automationDragging_;
    const auto removeBox=bar.fromRight(24);
    const auto renameBox=bar.fromRight(24);
    if (g().combo("automation-param", bar.next(std::min(270.f, bar.remaining())), choice,
                  std::span<const std::string>(labels), !automationDragging_)) {
        automationPoint_.clear();
        automationAll_ = false;
        automationKeyboardFocus_ = true;
        automationLaneId_ = choices[choice] ? choices[choice]->id : std::string{};
        automationParameter_ = choices[choice] ? 0 : 6;
    }
    if(g().iconButton("rename-automation",gui::Icon::Pencil,renameBox,false,L("Rename automation clip"),canEdit))
        automationClipDraft_ = AutomationClipDraft{choices[choice] ? choices[choice]->id : std::string{}, labels[choice]};
    if(g().iconButton("delete-automation",gui::Icon::Trash,removeBox,false,L("Delete automation clip"),canEdit,t.red))
        automationClipDraft_ = AutomationClipDraft{choices[choice] ? choices[choice]->id : std::string{}, labels[choice], true};
    if (!choices[choice]) { tempoAutomationCanvas(area); return; }
    auto lane = document_.automation.begin() + (choices[choice] - document_.automation.data());
    const std::string &channelId = lane->channelId;
    const std::string &parameter = lane->parameter;
    const auto fader = mixerFaderTarget(parameter);
    const auto eq = eqAutomationTarget(parameter);
    const auto builtin = builtinEffectTarget(parameter);
    const bool plugin = pluginAutomationId(parameter).has_value();
    const auto *pedal=pedalAutomationTarget(parameter);
    const bool reference = parameter == Document::referenceAutomationKey;
    const bool panCurve = fader ? fader->pan : parameter == "pan";
    const bool mixerGain=(fader && !fader->pan) || (channelId.empty() && parameter=="gainDb");
    const auto channel = std::ranges::find(document_.channels, channelId, &Channel::id);
    const auto setPosition=[&](bool relative){
        auto before=document_;
        if(relative)linkAutomationToPattern(*lane);
        else {
            lane->anchorPatternId.clear();
            lane->anchorClipId.clear();
        }
        changed(before);
        g().requestRedraw();
    };
    const bool relative=!lane->anchorPatternId.empty();
    const auto positionMode=[&](Rect box){
        bool change=false, next=relative;
        if(g().beginCombo("automation-position",box,L(relative?"Follow clip":"Arrangement position"),185,
                          !recordingOwnsTimeline() && !exportFuture_.valid(),L("Automation position"))){
            if(g().menuItem(L("Follow clip"),{},relative)){change=!relative;next=true;}
            if(g().menuItem(L("Arrangement position"),{},!relative)){change=relative;next=false;}
            g().endCombo();
        }
        if(change)setPosition(next);
        return change;
    };
    if(channel!=document_.channels.end() && bar.remaining()>=145 && positionMode(bar.next(145)))return;
    const Rect info{area.x + 6, area.y + 30, area.w - 12, 22};
    if (bar.remaining() >= 80 && g().button(L("Copy curve"), bar.next(80))) {automationClipboard_=*lane;status_=L("Curve copied.");}
    const bool compatible=automationClipboard_ && automationClipboard_->parameter==parameter;
    const bool paste=bar.remaining() >= 96 && g().button(L("Replace curve"), bar.next(96), gui::ButtonStyle::Normal, compatible);
    const bool pasteAtCursor=bar.remaining() >= 116 && g().button(L("Replace at cursor"), bar.next(116), gui::ButtonStyle::Normal,
                                                   compatible && !automationClipboard_->points.empty());
    if(paste || pasteAtCursor) {
        auto before=document_;
        try {
            pasteAutomation(document_, *automationClipboard_, channelId, parameter,
                            pasteAtCursor ? std::optional<Beat>{Beat::fromDouble(playbackBeat())} : std::nullopt);
            automationPoint_.clear();
            automationAll_ = false;
            changed(before);
        } catch(const std::exception &e) {status_=L(e.what());}
        return;
    }
    gui::Row tools(info, 4);
    bool enabled = lane->enabled, step = lane->step;
    const bool readChanged = g().checkbox(L("Read automation"), tools.next(130), enabled);
    const bool stepChanged = g().checkbox(L("Step curve"), tools.next(100), step);
    if (readChanged || stepChanged) {
        auto before = document_;
        lane->enabled = enabled;
        lane->step = step;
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
        if(channel!=document_.channels.end() && positionMode(f.row(24).cutLeft(170))){
            g().endPopup();
            return;
        }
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
    double staticValue = .5, minimum = 0, maximum = 1;
    const char *unit = L("Normalized value");
    if (pedal) {
        staticValue=0;
    } else if (reference) {
        staticValue = document_.referenceHz;
        minimum = Document::minAutomatedReferenceHz;
        maximum = Document::maxAutomatedReferenceHz;
        unit = "Hz";
    } else if (eq) {
        const auto &band = document_.mixer[eq->bus].eq[eq->band];
        unit = eqUnit(eq->parameter);
        switch (eq->parameter) {
        case EqParameter::Frequency: staticValue = band.hz; minimum = 20; maximum = 20000; break;
        case EqParameter::GainDb: staticValue = band.gainDb; minimum = -24; maximum = 24; break;
        case EqParameter::Q: staticValue = band.q; minimum = .1; maximum = 10; break;
        }
    } else if (builtin) {
        const auto &control = builtinEffectControl(builtin->parameter);
        staticValue = control.value(document_.mixer[builtin->bus]);
        minimum = control.minimum;
        maximum = control.maximum;
        unit = control.unit;
    } else if (panCurve) {
        unit = L("Pan");
        staticValue = fader ? document_.mixer[fader->bus].pan : channel->pan;
        minimum = -1;
    } else if (!plugin) {
        const double gain = fader && fader->bus ? document_.mixer[fader->bus].gain :
            channelId.empty() ? document_.masterGain : channel->gain;
        staticValue = 20 * std::log10(std::max(1e-30, gain));
        unit = "dB";
        minimum = -60;
        maximum = mixerGain?MixerStrip::maxGainDb:12.;
    }
    const double editMinimum = minimum, editMaximum = maximum;
    automationPreview_ = automationValueAtBeat(*lane, playbackBeat(), staticValue);
    const bool deletePoints = automationDeleteKey(automationKeyboardFocus_ && g().isWindowFront("playlist"),
                                                  !lane->points.empty(), automationAll_, automationPoint_);
    auto selected = std::ranges::find(lane->points, automationPoint_, &AutomationPoint::id);
    if (deletePoints) {
        auto before = document_;
        if (automationAll_ || selected == lane->points.end()) lane->points.clear();
        else eraseAutomationPoint(*lane, selected);
        automationAll_ = false;
        automationPoint_.clear();
        changed(before);
        return;
    }
    if (selected != lane->points.end() && tools.remaining() > 200) {
        double at = selected->at.value(), value = selected->value;
        const auto [low, high] = automationPointLimits(*lane, selected);
        g().label(tools.next(34), L("Beat"), t.textDim, t.smallFont);
        if (g().number("point-beat", tools.next(84), at, low, high, .25, "%.3f", low < high) && low < high)
            selected->at = Beat::fromDouble(std::clamp(at, low, high));
        if (g().number("point-value", tools.next(84), value, minimum, maximum, reference ? .1 : (maximum - minimum) / 200, "%.2f", true, unit))
            setAutomationPointValue(*lane, selected, value);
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
    if (reference) {
        const auto *plotLane = automationDragging_ ? referenceAutomation(automationBefore_) : &*lane;
        if (plotLane && !plotLane->points.empty()) {
            const auto [low, high] = std::ranges::minmax_element(plotLane->points, {}, &AutomationPoint::value);
            minimum = std::max(minimum, std::floor((low->value - 25) / 5.) * 5);
            maximum = std::min(maximum, std::ceil((high->value + 25) / 5.) * 5);
        }
    }
    if(mixerGain)for(const auto &point:lane->points)maximum=std::max(maximum,point.value);
    // ----- curve canvas aligned with the playlist grid
    const float header = 126;
    const Rect canvas{area.x, area.y + 81, area.w, std::max(12.f, area.h - 85)};
    const Rect plot{canvas.x + header, canvas.y + 4, canvas.w - header, canvas.h - 8};
    if (plot.w <= 0 || plot.h <= 0) return;
    const bool editable = !recordingOwnsTimeline() && !exportFuture_.valid();
    const auto widget = g().id("automation-canvas");
    if (automationGraphView_.laneId != lane->id) automationGraphView_ = {lane->id};
    updateAutomationGraphView(automationGraphView_, widget, plot, playlistFirstBeat_, playlistBeatWidth_,
                              minimum, maximum, editMinimum, editMaximum, editable);
    dl.fill(plot, t.lcd);
    drawAutomationTimeGrid(plot, playlistFirstBeat_, playlistBeatWidth_);
    auto x = [&](double beat) { return plot.x + float(beat - playlistFirstBeat_) * playlistBeatWidth_; };
    auto y = [&](double value) { return plot.y + float((maximum - value) / (maximum - minimum)) * plot.h; };
    if (automationClipDrag_ && automationClipDrag_->laneId != lane->id) automationClipDrag_.reset();
    std::optional<float> clipSnapGuide;
    if (lane->points.size() >= 2) {
        const Rect strip{plot.x, area.y + 58, plot.w, 20};
        const auto first = lane->points.front().at.value();
        const auto duration = lane->points.back().at.value() - first;
        double start = first;
        const bool clipMoved = automationClipDrag_ && std::abs(g().mouse().x - automationClipDrag_->pointerX) > 2;
        if (clipMoved) {
            const double candidate = automationClipDrag_->start + (g().mouse().x - automationClipDrag_->pointerX) / playlistBeatWidth_;
            if (const auto snapped = automationEditBeat(candidate, 0., 1000000. - duration)) {
                start = snapped->value();
                if (document_.timeSnap && !g().alt()) clipSnapGuide = x(start);
            }
        }
        const Rect clip = Rect{x(start), strip.y, std::max(4.f, x(start + duration) - x(start)), strip.h}.intersect(strip);
        dl.fill(strip, t.panelInset);
        dl.roundFill(clip, 3, t.accentDim);
        dl.roundStroke(clip, 3, t.accent);
        g().label(clip.shrink(5, 0), labels[choice], t.textBright, t.smallFont);
        const bool editable = !recordingOwnsTimeline() && !exportFuture_.valid() && !automationDragging_;
        const auto grip = g().behavior(g().id("automation-clip"), clip, editable);
        if (grip.hovered || automationClipDrag_) {
            g().setCursor(gui::Cursor::Move);
            g().hint(L("Drag to move the automation clip."));
        }
        if (grip.pressed) automationClipDrag_ = AutomationClipDrag{lane->id, g().mouse().x, first};
        if (automationClipDrag_ && !g().down(0) && !grip.pressed) {
            const auto laneId = std::move(automationClipDrag_->laneId);
            automationClipDrag_.reset();
            if (editable && clipMoved && start != first) {
                auto before = document_;
                try { transformAutomation(document_, laneId, Beat::fromDouble(start), Beat(1)); changed(before); }
                catch (const std::exception &error) { status_ = L(error.what()); }
                return;
            }
        }
    }
    g().label({canvas.x + 6, plot.y, header - 50, 16}, labels[choice], t.textDim, t.smallFont);
    for (int i = 0; i <= 4; ++i) {
        const float yy = plot.y + plot.h * float(i) / 4;
        char label[32];
        const double tickValue=maximum-(maximum-minimum)*i/4;
        if(pedal)std::snprintf(label,sizeof(label),"%.0f%%",tickValue*100);
        else std::snprintf(label,sizeof(label),(plugin || panCurve || (eq && eq->parameter==EqParameter::Q))?"%.2f":"%.0f",tickValue);
        dl.textIn(g().font(), {canvas.x + header - 46, yy - 7, 40, 14}, label, t.textDim, t.smallFont, gui::Align::Right);
        dl.hline(plot.x, plot.right(), std::floor(yy), t.lcdGhost);
    }
    dl.pushClip(plot.grow(4));
    if (clipSnapGuide && *clipSnapGuide >= plot.x && *clipSnapGuide <= plot.right())
        dl.vline(std::floor(*clipSnapGuide), plot.y, plot.bottom(), t.selectionBorder);
    int hit = -1;
    const auto mouse = g().mouse();
    if (!lane->points.empty()) {
        const auto &firstPoint = lane->points.front();
        auto previous = Vec2{x(firstPoint.at.value()), y(firstPoint.value)};
        if (previous.x > plot.x) dl.hline(plot.x, previous.x, previous.y, t.lcdText, 2);
        for (std::size_t i = 0; i < lane->points.size(); ++i) {
            const auto &p = lane->points[i];
            const Vec2 here{x(p.at.value()), y(p.value)};
            if (i) {
                auto shape = lane->points[i - 1].shape;
                if (shape == AutomationShape::Inherit) shape = lane->step ? AutomationShape::Hold : AutomationShape::Linear;
                if(here.x>=plot.x && previous.x<=plot.right())
                    visitAutomationPointSegment(previous,here,lane->points[i-1],p,shape,y,
                        [&](Vec2 a,Vec2 b){dl.line(a,b,t.lcdText,2);});
            }
            const bool on = automationAll_ || p.id == automationPoint_;
            dl.circle(here, on ? 5.f : 4.f, on ? t.accent : t.lcdText);
            if (std::abs(mouse.x - here.x) < 9 && std::abs(mouse.y - here.y) < 9) hit = int(i);
            previous = here;
        }
        if (previous.x < plot.right()) dl.hline(previous.x, plot.right(), previous.y, t.lcdText, 2);
    }
    drawPlayheadLine(dl, plot, timelinePlayheadX(x(playheadBeat()), playing_), t.playhead);
    dl.popClip();
    if(guide_.open && !guide_.observed && guide_.wanted=="list-curve" && guide_.laneId==lane->id &&
       editable && plot.w>=20 && plot.h>=20) {
        // Never suggest a tempo point or the last point (it has no segment to its right).
        const bool shape=guide_.lesson=="auto-shape";
        for(std::size_t i=0;i+1<lane->points.size();++i) {
            const auto &point=lane->points[i];
            const float px=x(point.at.value()),py=y(point.value);
            if(!plot.contains(px,py))continue;
            if(!shape) {
                // The following point can be off screen. Show a level that
                // makes this segment rise without chasing the user's drag.
                const auto &next=lane->points[i+1];
                const float bottom=std::min(plot.bottom(),y(editMinimum))-5.f;
                const bool held=automationDragWidget_==widget && automationPoint_==point.id;
                const float from=held?automationPointPress_.y:py;
                if(!held && std::max(from,y(next.value))+8>bottom)continue;
                const float goal=std::min(bottom,std::max(from+30.f,y(next.value)+14.f));
                const float stem=std::clamp(px,plot.x+5,plot.right()-5);
                const auto ink=t.accent;
                dl.pushClip(plot);
                dl.hline(stem-12,stem+12,goal,ink,2);
                for(float v=from+10;v<goal-5;v+=6)dl.vline(stem,v,v+3,ink);
                dl.triangle({stem-4,goal-6},{stem+4,goal-6},{stem,goal},ink);
                dl.popClip();
                guide_.prompt=held && point.value<next.value && py>from+2?
                    "Release the left button. The curve should now rise to the right.":
                    "Hold the highlighted volume point and drag straight down to the short line below it. Release the left button.";
            } else guide_.prompt="Right-click this volume point. Choose a shape for the segment to its right.";
            guide_.curvePoint=true;
            guideMark("list-curve",{std::max(px-5,plot.x),std::max(py-5,plot.y),10,10});
            break;
        }
        if(!guide_.curvePoint) {
            // Use the same grid as the editor. Repeating a click on an
            // occupied beat would only select the point we just inserted.
            for(const float portion:{.22f,.65f,.44f,.83f,.12f}) {
                const auto beat=automationEditBeat(playlistFirstBeat_+plot.w*portion/playlistBeatWidth_);
                if(!beat)continue;
                const float px=x(beat->value());
                if(px<plot.x+10 || px>plot.right()-10 || std::ranges::any_of(lane->points,[&](const auto &p){
                    return std::abs(x(p.at.value())-px)<12.f;
                }))continue;
                guide_.prompt="Click this empty spot to add another volume point. The two points form a segment.";
                guideMark("list-curve",{px-6,plot.y+plot.h*.32f-6,12,12});
                break;
            }
        }
    }
    const auto press = g().behavior(widget, plot, editable);
    auto beatAt = [&] {
        const float px = std::clamp(mouse.x, plot.x, plot.right());
        return double(playlistFirstBeat_) + double(px - plot.x) / playlistBeatWidth_;
    };
    auto valueAt = [&] {
        const float py = std::clamp(mouse.y, plot.y, plot.bottom());
        return std::clamp(maximum - (py - plot.y) / plot.h * (maximum - minimum), editMinimum, editMaximum);
    };
    if (press.hovered && automationPanWidget_ != widget) {
        g().setCursor(hit >= 0 ? gui::Cursor::Move : gui::Cursor::Crosshair);
        g().hint(L("Click to add points, drag to edit, right-click for curve styles."));
    }
    if (press.rightClicked && hit >= 0 && !automationDragging_) {
        selected = lane->points.begin() + hit;
        automationPoint_ = selected->id;
        automationAll_ = false;
        g().openPopup("automation-point-menu");
    }
    if (const auto action = automationPointMenu(plot, selected != lane->points.end() ? selected->shape : AutomationShape::Inherit,
                                                false, editable && selected != lane->points.end())) {
        auto before = document_;
        if (action->kind == AutomationPointAction::Kind::Delete) { eraseAutomationPoint(*lane, selected); automationPoint_.clear(); }
        else {
            if(guide_.open && guide_.lesson=="auto-shape" && guide_.laneId==lane->id &&
               std::next(selected)!=lane->points.end() && selected->shape!=action->shape)guide_.observed=true;
            if (selected->shape != action->shape) selected->section.reset();
            selected->shape = action->shape;
        }
        changed(before);
        return;
    }
    if (press.doubleClicked && hit >= 0) {
        const auto &point = lane->points[std::size_t(hit)];
        automationPoint_ = point.id;
        automationAll_ = false;
        beginAutomationValueEdit(lane->id, point.id, point.value, editMinimum, editMaximum, unit);
        return;
    }
    if (press.pressed) {
        automationBefore_ = document_;
        automationPointPress_ = mouse;
        automationViewTime_ = g().time();
        automationPoint_.clear();
        automationAll_ = false;
        if (hit < 0 && lane->points.size() < 10000) {
            const auto beat = automationEditBeat(beatAt());
            if (!beat) return;
            auto existing = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) { return std::abs(p.at.value() - beat->value()) < 1e-6; });
            if (existing != lane->points.end())
                automationPoint_ = existing->id;
            else automationPoint_ = insertAutomationPoint(*lane, *beat, valueAt())->id;
        } else if (hit >= 0)
            automationPoint_ = lane->points[std::size_t(hit)].id;
        automationDragging_ = !automationPoint_.empty();
        automationDragWidget_ = automationDragging_ ? widget : 0;
        selected = std::find_if(lane->points.begin(), lane->points.end(), [&](auto &p) { return p.id == automationPoint_; });
    }
    const bool finalMove=press.released && g().released(0) &&
        (g().mouseDelta().x!=0 || g().mouseDelta().y!=0);
    if (editable && automationDragWidget_ == widget && (press.held || finalMove) && selected != lane->points.end() &&
        (std::abs(mouse.x - automationPointPress_.x) > 2 || std::abs(mouse.y - automationPointPress_.y) > 2)) {
        const auto [low, high] = automationPointLimits(*lane, selected);
        if (const auto beat = automationEditBeat(beatAt(), low, high)) {
            selected->at = *beat;
            const float px = x(beat->value());
            if (document_.timeSnap && !g().alt() && px >= plot.x && px <= plot.right())
                dl.vline(std::floor(px), plot.y, plot.bottom(), t.selectionBorder);
        }
        setAutomationPointValue(*lane, selected, valueAt());
    }
}
void AppShell::tempoAutomationCanvas(gui::Rect area, bool floating) {
    using gui::Rect;
    const auto &theme = g().theme();
    auto &draw = g().dl();
    auto &points = document_.tempo;
    const bool editable = !recordingOwnsTimeline() && !exportFuture_.valid();
    const Rect plot = floating ? Rect{area.x + 56, area.y + 48, area.w - 67, area.h - 146}
        : Rect{area.x + 126, area.y + 61, area.w - 126, area.h - 66};
    if (plot.w <= 0 || plot.h <= 0) return;
    const bool keyFocus = floating ? g().isWindowFront("tempo") : automationKeyboardFocus_ && g().isWindowFront("playlist");
    const bool deletePoints = automationDeleteKey(keyFocus, !points.empty(), tempoAll_, tempoPoint_);
    auto selected = std::ranges::find(points, tempoPoint_, &TempoPoint::id);
    auto removeSelected = [&] {
        const auto before = document_;
        if (tempoAll_ || selected == points.end()) points.clear();
        else points.erase(selected);
        tempoAll_ = false;
        tempoPoint_.clear();
        changed(before);
    };
    if (deletePoints) {
        removeSelected();
        return;
    }
    const double playhead = playbackBeat();
    if (floating) {
        const Rect summary{area.x, area.y, area.w, 34};
        draw.roundFill(summary, 4, theme.panelInset);
        char text[56];
        const auto &timeline = playing_ || paused_ ? renderedTimeline() : document_;
        std::snprintf(text, sizeof(text), "%.2f BPM", TempoMap(timeline).bpmAt(playhead));
        g().icon({summary.x + 9, summary.y + 9, 16, 16}, gui::Icon::Tempo, theme.accent);
        g().label({summary.x + 32, summary.y, 122, summary.h}, text, theme.textBright, theme.titleFont);
        std::snprintf(text, sizeof(text), "%s %.3f", L("Beat"), playhead);
        g().label({summary.x + 161, summary.y, 148, summary.h}, text, theme.textDim, theme.smallFont);
        const auto count = std::to_string(points.size()) + " / " + std::to_string(Document::maxTempoPoints);
        g().label({summary.right() - 88, summary.y, 76, summary.h}, count, theme.textDim, theme.smallFont, gui::Align::Right);
        gui::Row entry({area.x + 7, area.bottom() - 72, area.w - 14, 25}, 5);
        g().label(entry.next(34), L("Beat"), theme.textDim, theme.smallFont);
        const auto beatBox=entry.next(87);
        g().number("tempo-new-beat", beatBox, tempoEditBeat_, 0, 1000000, .25, "%.3f", editable);
        g().label(entry.next(30), "BPM", theme.textDim, theme.smallFont);
        const auto bpmBox=entry.next(83);
        g().number("tempo-new-bpm", bpmBox, tempoEdit_, Document::minBpm, Document::maxBpm, .1, "%.2f", editable);
        const auto applyBox=entry.next(142);
        const bool lesson=guide_.open && guide_.wanted=="tempo-edit" && editable;
        if(lesson) {
            guide_.armed=tempoEditBeat_==4 && tempoEdit_==96;
            guide_.prompt=tempoEditBeat_!=4?"Double-click Beat in the lower row, type 4 and press Enter.":
                tempoEdit_!=96?"Double-click BPM next to Beat, type 96 and press Enter.":
                "Click Apply tempo point. This sets the tempo at beat 4 to 96 BPM.";
            guideMark("tempo-edit",tempoEditBeat_!=4?beatBox:tempoEdit_!=96?bpmBox:applyBox);
        }
        if (g().button(L("Apply tempo point"), applyBox, gui::ButtonStyle::Accent, editable)) {
            const auto beat = Beat::fromDouble(tempoEditBeat_);
            auto point = std::ranges::lower_bound(points, beat.value(), {}, [](const TempoPoint &p) { return p.at.value(); });
            const bool exists = point != points.end() && point->at == beat;
            if (exists || points.size() < Document::maxTempoPoints) {
                const auto before = document_;
                if (exists) point->bpm = tempoEdit_;
                else point = points.insert(point, {newId(), beat, tempoEdit_});
                tempoPoint_ = point->id;
                tempoAll_ = false;
                changed(before);
                if(lesson)guide_.observed=true;
                return;
            }
        }
        const Rect options{area.x, area.bottom() - 36, area.w, 36};
        draw.roundFill(options, 4, theme.panelInset);
        gui::Row row(options.shrink(7, 6), 5);
        if (!tempoAll_ && selected != points.end()) {
            const auto low = selected == points.begin() ? 0. : (selected - 1)->at.value() + .00001;
            const auto high = selected + 1 == points.end() ? 1000000. : (selected + 1)->at.value() - .00001;
            double beat = selected->at.value();
            g().label(row.next(34), L("Beat"), theme.textDim, theme.smallFont);
            if (g().number("tempo-selected-beat", row.next(87), beat, low, std::max(low, high), .25, "%.3f", editable && high >= low))
                selected->at = Beat::fromDouble(beat);
            g().label(row.next(30), "BPM", theme.textDim, theme.smallFont);
            g().number("tempo-selected-bpm", row.next(83), selected->bpm, Document::minBpm, Document::maxBpm, .1, "%.2f", editable);
            int shapeIndex = int(tempoPointShape(*selected)) - 1;
            std::array<std::string_view, std::size(shapeLabels) - 1> shapes;
            for (std::size_t i = 0; i < shapes.size(); ++i) shapes[i] = L(shapeLabels[i + 1]);
            if (g().combo("tempo-selected-shape", row.next(std::min(158.f, row.remaining() - 72)), shapeIndex, shapes,
                          editable && selected + 1 != points.end())) {
                const auto before = document_;
                selected->shape = static_cast<AutomationShape>(shapeIndex + 1);
                changed(before);
            }
        } else {
            g().label(row.next(std::max(0.f, row.remaining() - 72)),
                      L(tempoAll_ ? "All automation points selected" : "Select a point to edit its beat, BPM and shape."),
                      theme.textDim, theme.smallFont);
        }
        if (g().button(L("Delete"), row.next(66), gui::ButtonStyle::Danger, editable && (tempoAll_ || selected != points.end()))) {
            removeSelected();
            return;
        }
    } else {
        gui::Row controls({area.x + 6, area.y + 32, area.w - 12, 22}, 6);
        if (g().button(L("Tempo map"), controls.next(104), gui::ButtonStyle::Normal, !automationDragging_)) {
            tempoEditBeat_ = playhead;
            tempoEdit_ = TempoMap(document_).bpmAt(playhead);
            showPanel("tempo", tempoOpen_);
        }
        if (selected != points.end() && !tempoAll_)
            g().label(controls.next(108), L(shapeLabels[unsigned(tempoPointShape(*selected))]), theme.accent, theme.smallFont);
        g().label(controls.rest(), L(tempoAll_ ? "All automation points selected" : "Delete clears the curve when no points are selected."),
                  theme.textDim, theme.smallFont);
    }

    const auto &scalePoints = automationDragging_ ? automationBefore_.tempo : points;
    double low = document_.bpm, high = low;
    for (const auto &p : scalePoints) { low = std::min(low, p.bpm); high = std::max(high, p.bpm); }
    low = std::max(Document::minBpm, std::floor((low - 24) / 10) * 10);
    high = std::min(Document::maxBpm, std::ceil((high + 24) / 10) * 10);
    auto &view = floating ? floatingTempoGraphView_ : automationGraphView_;
    if (!floating && !view.laneId.empty()) view = {};
    auto &start = floating ? view.firstBeat : playlistFirstBeat_;
    double end = automationRange().second.value();
    if (!scalePoints.empty()) end = std::max(end, scalePoints.back().at.value());
    end = std::max(8., std::ceil(end / 4) * 4);
    float width = floating ? std::clamp(view.beatWidth.value_or(float(plot.w / end)),
                                       playlistMinBeatWidth, playlistMaxBeatWidth) : playlistBeatWidth_;
    const float beforeWidth = width;
    const auto widget = g().id("tempo-automation-canvas");
    updateAutomationGraphView(view, widget, plot, start, width, low, high,
                              Document::minBpm, Document::maxBpm, editable);
    if (floating) {
        if (width != beforeWidth) view.beatWidth = width;
    } else {
        playlistBeatWidth_ = width;
    }
    const auto x = [&](double beat) { return plot.x + float((beat - start) * width); };
    const auto y = [&](double value) { return plot.bottom() - float((value - low) / (high - low)) * plot.h; };
    draw.roundFill(plot, floating ? 4.f : 0.f, theme.lcd);
    drawAutomationTimeGrid(plot, start, width, floating);
    const int horizontalLines = floating ? 5 : 4;
    for (int i = 0; i <= horizontalLines; ++i) {
        const double value = low + (high - low) * i / horizontalLines;
        char text[24];
        std::snprintf(text, sizeof(text), "%.0f BPM", value);
        draw.hline(plot.x, plot.right(), y(value), theme.lcdGhost);
        g().label({area.x, y(value) - 7, plot.x - area.x - 6, 14}, text, theme.textDim, theme.smallFont, gui::Align::Right);
    }
    const auto mouse = g().mouse();
    auto hit = points.end();
    float hitDistance = 81.f;
    draw.pushClip(plot.grow(4));
    gui::Vec2 previous{x(0), y(document_.bpm)};
    auto shape = AutomationShape::Hold;
    for (auto it = points.begin(); it != points.end(); ++it) {
        const gui::Vec2 point{x(it->at.value()), y(it->bpm)};
        drawAutomationSegment(draw, plot, previous, point, shape, theme.lcdText);
        const bool highlighted = tempoAll_ || it == selected;
        if (highlighted) draw.circle(point, 7.f, theme.lcd);
        draw.circle(point, highlighted ? 5.f : 4.f, highlighted ? theme.accent : theme.lcdText);
        const float dx = mouse.x - point.x, dy = mouse.y - point.y, distance = dx * dx + dy * dy;
        if (distance < hitDistance) { hit = it; hitDistance = distance; }
        previous = point;
        shape = tempoPointShape(*it);
    }
    if (previous.x < plot.right()) draw.hline(std::max(plot.x, previous.x), plot.right(), previous.y, theme.lcdText, 2);
    drawPlayheadLine(draw, plot, timelinePlayheadX(x(playheadBeat()), playing_), theme.playhead);
    draw.popClip();
    const auto press = g().behavior(widget, plot.grow(4), editable);
    if (press.hovered && automationPanWidget_ != widget) {
        g().setCursor(hit == points.end() ? gui::Cursor::Crosshair : gui::Cursor::Move);
        g().hint(L("Click to add points, drag to edit, right-click for curve styles."));
    }
    const auto beatAt = [&] {
        const float px = std::clamp(mouse.x, plot.x, plot.right());
        return double(start) + double(px - plot.x) / width;
    };
    const auto valueAt = [&] {
        const double fraction = std::clamp(double(plot.bottom() - mouse.y) / plot.h, 0., 1.);
        return std::round((low + fraction * (high - low)) * 1000) / 1000;
    };
    if (press.rightClicked && hit != points.end() && !automationDragging_) {
        selected = hit;
        tempoPoint_ = hit->id;
        tempoAll_ = false;
        g().openPopup("automation-point-menu");
    }
    if (const auto action = automationPointMenu(plot, selected != points.end() ? tempoPointShape(*selected) : AutomationShape::Hold,
                                                true, editable && selected != points.end())) {
        if (action->kind == AutomationPointAction::Kind::Delete) removeSelected();
        else {
            const auto before = document_;
            selected->shape = action->shape;
            changed(before);
        }
        return;
    }
    if (press.doubleClicked && hit != points.end()) {
        tempoPoint_ = hit->id;
        tempoAll_ = false;
        beginAutomationValueEdit({}, hit->id, hit->bpm, Document::minBpm, Document::maxBpm, "BPM");
        return;
    }
    if (press.pressed) {
        automationBefore_ = document_;
        automationPointPress_ = mouse;
        automationViewTime_ = g().time();
        tempoAll_ = false;
        if (hit == points.end()) {
            const auto beat = automationEditBeat(beatAt());
            if (!beat) return;
            hit = std::ranges::lower_bound(points, beat->value(), {}, [](const TempoPoint &p) { return p.at.value(); });
            if (hit != points.begin() && beat->value() - (hit - 1)->at.value() < 1e-6)
                --hit;
            else if (hit == points.end() || hit->at.value() - beat->value() >= 1e-6) {
                if (points.size() >= Document::maxTempoPoints) return;
                hit = points.insert(hit, {newId(), *beat, valueAt(), true});
            }
        }
        selected = hit;
        tempoPoint_ = hit->id;
        automationDragging_ = true;
        automationDragWidget_ = widget;
    }
    const bool finalMove=press.released && g().released(0) &&
        (g().mouseDelta().x!=0 || g().mouseDelta().y!=0);
    if (editable && automationDragWidget_ == widget && (press.held || finalMove) && selected != points.end() &&
        (std::abs(mouse.x - automationPointPress_.x) > 2 || std::abs(mouse.y - automationPointPress_.y) > 2)) {
        const double left = selected == points.begin() ? 0 : (selected - 1)->at.value() + .00001;
        const double right = selected + 1 == points.end() ? 1000000 : (selected + 1)->at.value() - .00001;
        if (const auto beat = automationEditBeat(beatAt(), left, right)) {
            selected->at = *beat;
            const float px = x(beat->value());
            if (document_.timeSnap && !g().alt() && px >= plot.x && px <= plot.right())
                draw.vline(std::floor(px), plot.y, plot.bottom(), theme.selectionBorder);
        }
        selected->bpm = valueAt();
    }
}
} // namespace cw
