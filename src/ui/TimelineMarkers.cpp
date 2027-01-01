// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/SubgroupFields.h"
#include "core/CustomMarkerScale.h"
#include "core/MarkerScales.h"
#include "core/RankScale.h"
#include "core/ScaleAppearance.h"
#include "core/TuningMonzo.h"
#include "project/ProjectIO.h"
#include "ui/AppShell.h"
#include "ui/NominalControls.h"
#include "ui/BeginnerGuide.h"
#include "ui/RollMarkerTimeline.h"
#include "ui/TuningControls.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace cw {
namespace {
constexpr std::string_view currentTuning = "current";
constexpr std::string_view customScale = "custom";
constexpr std::string_view tuningPreset = "tuning";
constexpr std::string_view scalaScale = "scala";

// Prefer the configured rank even when the generated pitches match an EDO.
std::string markerTuningName(const Marker &marker) {
    const auto &source=marker.scaleBuildSource;
    if(source && (source->method==rankScale::name || source->method==rankScale::legacyName))
        return rankScale::displayName(source->inputs.size());
    return tuningDisplayName(marker.scaleGrid->scale,marker.scaleGrid->edo);
}

double markerRootCents(const Marker &marker) {
    return marker.scaleId != customScale && marker.scaleGrid ? marker.scaleGrid->scale.rootCents :
        (marker.scaleRoot - 9) * 100. + (marker.scaleRootOctave-4)*1200. + marker.scaleRootOffsetCents;
}

const char *addMarkerTitle(std::string_view type) {
    if(type == "meter")return "Add time signature";
    if(type == "scale")return "Scale and tuning";
    return "Add text marker";
}

void copyCurrentTuning(Marker &marker, const Document &document, bool useCurrentRoot = true) {
    marker.scaleId = currentTuning;
    const auto pattern = std::ranges::find(document.patterns, marker.patternId, &Pattern::id);
    const bool local=pattern!=document.patterns.end() && pattern->pitchGrid;
    marker.scaleGrid = local ? *pattern->pitchGrid : PatternPitchGrid{document.tuning, document.edo};
    if (!hasScaleAppearance(marker.appearance))
        marker.appearance=local?pattern->appearance.get():document.appearance.get();
    marker.scaleGrid->allowMarkerSnap = false;
    if (!useCurrentRoot && !marker.scaleGrid->scale.keyboardMapping)
        marker.scaleGrid->scale.rootCents = (12 - 69) * 100.; // C0 relative to A4
    syncMarkerRoot(marker);
}

constexpr std::array meterNumerators{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
constexpr std::array meterDenominators{2, 4, 8, 16};
constexpr float markerLabelWidth = 138.f;

bool isCustomMeterValue(int value, std::span<const int> options) {
    return std::ranges::find(options, value) == options.end();
}

void meterPreset(Form &form, const char *label, const char *customLabel, int &value, bool &custom,
                 std::span<const int> options) {
    custom |= isCustomMeterValue(value, options);
    std::vector<std::string> labels;
    labels.reserve(options.size() + 1);
    for (const auto option : options) labels.push_back(std::to_string(option));
    labels.emplace_back(customLabel);
    const int defaultIndex = int(std::ranges::find(options, 4) - options.begin());
    int index = custom ? int(options.size()) : int(std::ranges::find(options, value) - options.begin());
    if (!form.combo(label, index, labels, defaultIndex)) return;
    custom = std::size_t(index) == options.size();
    if (!custom) value = options[std::size_t(index)];
    form.gui().requestRedraw();
}

CustomMarkerScale customPreset(const Marker &marker, const std::string &name) {
    return {name, marker.scaleSpelling, marker.scaleRoot, marker.scaleRootOffsetCents,marker.scaleRootOctave,
            marker.scaleGrid ? marker.scaleGrid->scale.selectedPrimeLimit : 0,
            marker.scaleGrid && marker.scaleGrid->scale.periodic() ? scalePeriod(marker.scaleGrid->scale).token : std::string{}};
}
} // namespace

void AppShell::markerMeterFields(Form &form, int &numerator, int &denominator, bool &customNumerator,
                                 bool &customDenominator) {
    const bool showNumerator = customNumerator || isCustomMeterValue(numerator, meterNumerators);
    const bool showDenominator = customDenominator || isCustomMeterValue(denominator, meterDenominators);
    meterPreset(form, L("Numerator"), L("Custom"), numerator, customNumerator, meterNumerators);
    meterPreset(form, L("Denominator"), L("Custom"), denominator, customDenominator, meterDenominators);
    if (customNumerator && showNumerator) form.integer(L("Custom numerator"), numerator, 1, Marker::maxMeterNumerator, 4);
    if (customDenominator && showDenominator) form.integer(L("Custom denominator"), denominator, 1, Marker::maxMeterDenominator, 4);
}

void AppShell::cancelMarkerDrag() {
    if(!markerDrag_)return;
    if(g().isActive(markerDrag_->widget))g().clearActive();
    markerDrag_.reset();
    g().requestRedraw();
}

std::pair<std::string, bool> AppShell::rulerMarkers(gui::Rect ruler, std::span<const Marker> markers, bool roll,
                                                   double firstBeat, float beatWidth, const std::function<double(double)> &snap) {
    const bool enabled = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid() &&
        !pendingProjectPopup_ && !g().modalOpen() && !g().popupOpen() && !rangeDragging_ && rollRangeButton_ < 0;
    const auto widget = g().id("drag-timeline-marker");
    const bool owned = markerDrag_ && markerDrag_->widget == widget;
    std::optional<Beat> target;
    if(owned) {
        const auto marker = std::ranges::find(markers, markerDrag_->markerId, &Marker::id);
        if(!enabled || !g().isActive(widget) || marker == markers.end() || marker->at != markerDrag_->original ||
           g().key(gui::Key::Escape, gui::ModNone, false)) {
            cancelMarkerDrag();
        } else {
            g().setActive(widget);
            g().setCursor(gui::Cursor::ResizeH);
            const auto delta = g().mouse().x - markerDrag_->pressX;
            if(std::abs(delta) >= 4.f)markerDrag_->moved = true;
            if(markerDrag_->moved) {
                const auto at = std::clamp(markerDrag_->original.value() + double(delta) / beatWidth, 0., 1000000.);
                const auto snapped = std::clamp(snap(at), 0., 1000000.);
                target = std::abs(snapped - markerDrag_->original.value()) < 1e-8 ? markerDrag_->original : Beat::fromDouble(snapped);
            }
        }
    }
    const auto x = [&](double at) {return ruler.x + float(at - firstBeat) * beatWidth;};
    const bool teaching=guide_.open && roll && guide_.wanted=="roll-ruler" &&
        (guide_.markerLesson==MarkerLesson::Keys || guide_.markerLesson==MarkerLesson::Scala ||
         guide_.markerLesson==MarkerLesson::Disable || guide_.markerLesson==MarkerLesson::Constraints);
    gui::Rect badge{};
    auto hit = drawTimelineMarkers(g(), ruler, markers, x, roll,
                                   target ? std::string_view(markerDrag_->markerId) : std::string_view{}, target, L("Arrangement"),
                                   teaching?&badge:nullptr,guide_.markerLesson==MarkerLesson::Scala);
    if(teaching && !guide_.menuCue) {
        if(!badge.empty()) {
            guide_.target=badge;
            guide_.layer=&g().dl();
        } else guide_.prompt="No local scale marker is visible. Right-click here and choose Scale and tuning to create one.";
    }
    if(owned) {
        if(markerDrag_ && !g().down(0)) {
            auto marker = std::ranges::find(document_.markers, markerDrag_->markerId, &Marker::id);
            if(g().released(0) && target && marker != document_.markers.end() && marker->at != *target) {
                if(marker->type=="scale" && std::ranges::any_of(document_.patterns,hasNominalLinks)) {
                    auto next=document_;
                    next.markers[std::size_t(marker-document_.markers.begin())].at=*target;
                    MarkerDraft draft{*marker,marker->channelId,{},true};
                    if(reviewMappingChange(next,draft,true))markerDraft_=std::move(draft);
                    else {auto before=std::move(document_);document_=std::move(next);changed(before);}
                } else {
                    const auto before = document_;
                    marker->at = *target;
                    changed(before);
                }
            }
            cancelMarkerDrag();
        }
        return {std::move(hit), true};
    }
    if(enabled && !markerDrag_ && !hit.empty() && !g().anyActive() && g().hoverable(ruler)) {
        if(!g().ctrl() && !g().shift())g().setCursor(gui::Cursor::ResizeH);
        if(g().pressed(0) && !g().ctrl() && !g().shift()) {
            const auto marker = std::ranges::find(markers, hit, &Marker::id);
            if(g().down(0)) {
                markerDrag_ = MarkerDrag{widget, hit, marker->at, g().mouse().x, roll};
                g().setActive(widget);
                g().unfocus();
            }
            return {std::move(hit), true};
        }
    }
    return {std::move(hit), false};
}

void AppShell::rulerMarkerMenu(gui::Rect ruler, Beat at, bool patternScope, std::string_view hitMarkerId, bool open) {
    if(open) {
        // A segment of a grouped flag can sit several beats away from its stem.
        // Adding another marker there must use the same exact beat, not the label's x.
        if(!hitMarkerId.empty()) {
            const auto hit=std::ranges::find(document_.markers,hitMarkerId,&Marker::id);
            if(hit!=document_.markers.end())at=hit->at;
        }
        rulerMarkerMenuTarget_ = RulerMarkerTarget{at,
            patternScope ? document_.patterns[patternIndex_].id : std::string{},
            document_.channels.empty() ? std::string{} : document_.channels[channelIndex_].id, std::string(hitMarkerId)};
        g().openPopup("ruler-markers");
    }
    if(!rulerMarkerMenuTarget_ || !g().beginPopup("ruler-markers", ruler, 230, 0, gui::Side::Cursor))return;

    const auto &target = *rulerMarkerMenuTarget_;
    const bool enabled = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
    const auto hit = std::ranges::find(document_.markers, target.hitId, &Marker::id);
    if(hit != document_.markers.end() && hit->patternId == target.patternId &&
       (target.patternId.empty() || hit->channelId.empty() || hit->channelId == target.channelId)) {
        const auto channel = hit->channelId.empty() ? target.channelId : hit->channelId;
        const bool editable = hit->type == "section" || hit->type == "meter" || hit->type == "scale";
        if(guide_.open && hit->type=="scale")guideMark("menu/Edit marker",{});
        if(g().menuItem(L("Edit marker"), {}, false, enabled && editable, gui::Icon::Pencil)) {
            markerDraft_ = MarkerDraft{*hit, channel, {}, true};
            if(hit->scaleGrid && hit->scaleId==tuningPreset)
                restoreScaleBuildControls(markerDraft_->scaleBuilder,*hit->scaleGrid,hit->scaleBuildSource);
            if(hit->scaleId == customScale && hit->scaleGrid)
                markerDraft_->customName = hit->scaleGrid->scale.name;
        }
        if(g().menuItem(L("Delete marker"), {}, false, enabled, gui::Icon::Trash))
            markerDraft_ = MarkerDraft{*hit, channel, {}, true, true};
        g().menuSeparator();
    }
    for(const auto *type : {"section", "meter", "scale"}) {
        if(guide_.open && patternScope==(guide_.wanted=="roll-ruler"))
            guideMark(std::string("menu/")+type,{});
        if(!g().menuItem(L(addMarkerTitle(type)), {}, false, enabled))continue;
        Marker marker;
        marker.type = type;
        marker.at = target.at;
        marker.patternId = target.patternId;
        if(patternScope)marker.channelId = target.channelId;
        if(marker.type == "meter") {
            const auto meter = meterAt(document_, marker.at.value());
            marker.numerator = meter.numerator;
            marker.denominator = meter.denominator;
        }
        if(marker.type == "scale")copyCurrentTuning(marker, document_, false);
        markerDraft_ = MarkerDraft{std::move(marker), target.channelId, {}};
    }
    g().endPopup();
}

void AppShell::markerEditorPanel() {
    if(!markerDraft_)return;
    if(pendingProjectPopup_ || recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid()) {
        markerDraft_.reset();
        return;
    }
    auto &draft = *markerDraft_;
    if(draft.keyboardEditorOpen)return;
    auto &marker = draft.value;
    const auto original = std::ranges::find(document_.markers, marker.id, &Marker::id);
    if(draft.editing && original == document_.markers.end()) {
        markerDraft_.reset();
        return;
    }
    if(draft.review){mappingReview(draft);return;}
    if(draft.mappingPage){mappingPage(draft);return;}
    if(draft.remove) {
        auto next=document_;
        next.markers.erase(next.markers.begin()+(original-document_.markers.begin()));
        if(marker.type=="scale" && reviewMappingChange(next,draft,true))return;
        auto before=std::move(document_);
        document_=std::move(next);
        markerDraft_.reset();
        changed(before);
        g().requestRedraw();
        return;
    }

    const bool section = marker.type == "section";
    const bool meter = marker.type == "meter";
    const bool scaleMarker = marker.type == "scale";
    const bool scopeChoice = marker.patternId.empty() && !draft.scopeChannel.empty();
    const bool useCustomNumerator = draft.customNumerator || isCustomMeterValue(marker.numerator, meterNumerators);
    const bool useCustomDenominator = draft.customDenominator || isCustomMeterValue(marker.denominator, meterDenominators);
    const float scopeHeight = scopeChoice ? 27.f : 0.f;
    const float errorHeight = draft.error.empty() ? 0.f : 34.f;
    const bool reopeningAppearance=scaleMarker && draft.editing && !draft.appearanceGrid && hasScaleAppearance(marker.appearance);
    const float scaleHeight=reopeningAppearance?std::max(draft.scaleFormHeight, g().height()-104.f):draft.scaleFormHeight;
    const bool sectionGuide=section && guide_.open && guide_.lesson=="list-section" && marker.patternId.empty();
    const bool guided=sectionGuide || (scaleMarker && guide_.open && guide_.markerLesson!=MarkerLesson::None);
    const float guideHeight=guided?78.f:0.f;
    const float height = errorHeight + guideHeight + (scaleMarker ? scaleHeight + 88.f : scopeHeight + (section ? 124.f :
        148.f + (useCustomNumerator ? 27.f : 0.f) + (useCustomDenominator ? 27.f : 0.f)));
    bool open = true, apply = false, guideApply=false, previewMapping=false;
    if(g().beginModal("timeline-marker", L(scaleMarker ? "Scale and tuning" : draft.editing ? "Edit marker" : addMarkerTitle(marker.type)),
                     scaleMarker ? 680.f : 450.f, height, &open)) {
        if(g().key(gui::Key::Escape))open = false;
        const auto content = g().windowContent().shrink(12);
        const auto tutorial=content.takeTop(guideHeight);
        if(guided)guideMarkerHeader(tutorial,draft.scaleBuilder.open);
        const auto lesson=guided?guide_.markerLesson:MarkerLesson::None;
        const auto viewport = content.cutTop(guideHeight).cutBottom(42.f + errorHeight);
        auto body = viewport;
        if(scaleMarker) {
            const auto origin = g().beginScroll("scale-form", body, draft.scaleFormHeight, draft.scaleFormScroll,
                                                0, nullptr, false);
            if(draft.scaleFormHeight > body.h + .5f)body.w -= 12.f;
            body.y = origin.y;
        }
        Form form(g(), body, markerLabelWidth);
        form.pushDisabled(!open);
        // Keep the hint on the actual choice as soon as its menu opens.
        const auto markerCombo=[&](std::string_view label,int &value,const std::vector<std::string> &items,
                                   std::optional<int> reset,MarkerLesson exercise,int goal,const char *message) {
            if(lesson!=exercise || !form.enabled() || value==goal)
                return form.combo(label,value,items,reset);
            bool picked=false;
            if(form.beginCombo(label,items.at(value))) {
                for(int i=0;i<int(items.size());++i) {
                    auto row=g().popupContent().takeTop(22);
                    row.y=g().menuCursor();
                    if(form.option(items[i],value==i)){value=i;picked=true;}
                    if(i==goal)guideMarkerCue(row,message,true);
                }
                form.endCombo();
            }
            return picked;
        };
        bool enter = false;
        if(section) {
            constexpr auto field = "marker-text";
            gui::Row row(form.row(24), 6);
            g().label(row.next(markerLabelWidth - 6), L("Marker text"));
            if(open && draft.focusText) {
                g().focus(g().id(field));
                draft.focusText = false;
            }
            const bool enterPressed = g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt();
            const auto nameBox=row.rest();
            const bool finished = g().textField(field, nameBox, marker.label, {}, open, true);
            if(sectionGuide) {
                guideApply=marker.label.find_first_not_of(" \t")!=std::string::npos;
                if(!guideApply)guideMarkerCue(nameBox,"Click the text box and type a short name such as Intro. It will appear above the clips.");
            }
            enter = enterPressed && finished;
        } else if (meter) {
            markerMeterFields(form, marker.numerator, marker.denominator, draft.customNumerator, draft.customDenominator);
        } else {
            if(!marker.scaleGrid && marker.scaleId != customScale)copyCurrentTuning(marker, document_);
            const bool chinese = language_ == Language::Chinese;
            const float popupWidth = std::min(g().width() - 4, chinese ? 480.f : 400.f);
            const auto currentLabel = bilingualLabel("Current Centweave tuning", L("Current Centweave tuning"));
            const auto customLabel = bilingualLabel("Custom scale", L("Custom scale"));
            const auto modeLabel = [&](const MarkerScale &mode) {return bilingualLabel(mode.name, markerScaleName(mode, chinese));};
            const auto *mode = findMarkerScale(marker.scaleId);
            const bool building = draft.scaleBuilder.open && !marker.scaleBuildSource;
            const auto preview = building ? std::string(L("Scale builder")) :
                mode ? modeLabel(*mode) : marker.scaleId == currentTuning ? currentLabel :
                marker.scaleId == customScale ? customLabel :
                [&] {
                    const auto name=markerTuningName(marker);
                    return bilingualLabel(name,L(name.c_str()));
                }();
            const auto resetScaleView = [&](bool clearSource=true) {
                if(clearSource)marker.midiUnisonKey.reset();
                if(clearSource) {
                    marker.disabledDegrees.clear();
                    marker.scaleBuildSource.reset();
                    draft.scaleBuilder={};
                }
                draft.error.clear();
                draft.scaleDegreeScroll = 0;
                g().requestRedraw();
            };
            form.stretchNumericFields();
            const auto &recipe=marker.scaleBuildSource;
            const bool edt=lesson==MarkerLesson::Edt;
            const bool exercise=edt || lesson==MarkerLesson::Meantone || lesson==MarkerLesson::Build;
            if(exercise && !draft.scaleBuilder.open && recipe && marker.scaleGrid) {
                const auto &v=recipe->inputs;
                guideApply=edt ? recipe->method=="Equal temperament" && marker.scaleGrid->edo==12 &&
                    scalePeriod(marker.scaleGrid->scale).token=="3/1" :
                    lesson==MarkerLesson::Meantone && recipe->method=="Historical temperament" &&
                    v.size()>=3 && v[0]=="3/2" && v[1]=="81/80" && v[2]=="-1/4";
            }
            const bool findBuilder=exercise && !draft.scaleBuilder.open && !guideApply;
            tuningHeading(form,language_);
            if(form.beginCombo(L("Preset scales"), preview, popupWidth)) {
                if(form.option(currentLabel, !building && marker.scaleId == currentTuning)) {
                    copyCurrentTuning(marker, document_);
                    resetScaleView();
                }
                if(form.option(customLabel, !building && marker.scaleId == customScale)) {
                    marker.scaleId = customScale;
                    marker.scaleGrid.reset();
                    resetScaleView();
                }
                if(const auto *choice=markerScaleFamilyOptions(form,language_,building ? nullptr : mode,draft.expandedScaleFamily)){
                    marker.scaleId=choice->id;
                    marker.scaleGrid = markerScaleGrid(*choice, marker.scaleRoot, marker.scaleRootOffsetCents,
                                                       findMarkerTemperament(marker.scaleTemperament),marker.scaleRootOctave);
                    resetScaleView();
                }
                g().menuSeparator();
                PatternPitchGrid preset = marker.scaleGrid.value_or(PatternPitchGrid{TuningScale{}, document_.edo});
                preset.scale.rootCents = markerRootCents(marker);
                gui::Rect buildChoice{};
                // The notice normally floats above this list. The guided
                // exercise has its own prompt and needs unobstructed choices.
                if(guided)draft.presetNoticeShown=true;
                if(tuningPresetOptions(form, preset.scale, language_, draft.presetNoticeShown,
                                       draft.expandedHistoricalGroup, draft.scaleBuilder, marker.scaleId == tuningPreset,&buildChoice)) {
                    marker.scaleId = tuningPreset;
                    marker.scaleGrid = std::move(preset);
                    resetScaleView();
                }
                if(findBuilder && !buildChoice.empty())
                    guideMarkerCue(buildChoice,"Click Build scale at the bottom of the list.",true);
                form.endCombo();
            } else {
                draft.presetNoticeShown = false;
                draft.expandedScaleFamily = mode ? std::optional{mode->family} : std::nullopt;
            }
            if(findBuilder)guideMarkerCue(form.lastRect().cutLeft(form.labelWidth()),
                "Click Preset scales, then scroll down the list to Build scale.");
            if (const auto *selected = findMarkerScale(marker.scaleId)) {
                const auto *temperament = findMarkerTemperament(marker.scaleTemperament);
                const auto preview = L(temperament ? temperament->name.c_str() : "12-EDO");
                if (form.beginCombo(L("Scale temperament"), preview, popupWidth)) {
                    const auto apply=[&](const TuningPreset &choice) {
                        const bool defaultChoice=choice.name=="12-EDO";
                        marker.scaleTemperament=defaultChoice?std::string{}:choice.name;
                        marker.scaleGrid=markerScaleGrid(*selected,marker.scaleRoot,marker.scaleRootOffsetCents,
                                                         defaultChoice?nullptr:&choice,marker.scaleRootOctave);
                        resetScaleView();
                    };
                    if(const auto *choice=historicalTuningPresetOptions(form,language_,draft.expandedHistoricalGroup,
                            temperament?temperament:findHistoricalTemperament("12-EDO")))apply(*choice);
                    const auto &just=markerJustTemperament();
                    if(form.option(bilingualLabel(just.name,L(just.name.c_str())),temperament==&just))apply(just);
                    form.endCombo();
                }
            } else {
                marker.scaleTemperament.clear();
            }
            const double previousRoot = markerRootCents(marker);
            PatternPitchGrid current;
            if (draft.scaleBuilder.open) {
                if (marker.scaleGrid) current=*marker.scaleGrid;
                if (marker.scaleId==customScale && !marker.scaleSpelling.empty()) {
                    try {current=customMarkerScaleGrid(customPreset(marker,draft.customName));}
                    catch(const std::exception &) { /* unfinished spelling */ }
                }
                current.scale.rootCents=previousRoot;
            }
            if(auto built=tuningBuildControls(form,draft.scaleBuilder,current,marker.appearance,
                                              marker.scaleBuildSource,true)){
                draft.appearanceGrid=*built;
                marker.scaleId=tuningPreset;
                marker.scaleTemperament.clear();
                marker.scaleGrid=std::move(*built);
                if(std::abs(marker.scaleGrid->scale.rootCents - previousRoot) > 1e-9)
                    syncMarkerRoot(marker);
                resetScaleView(false);
            }
            const bool custom = marker.scaleId == customScale;
            bool limitChanged=false;
            if(custom) {
                form.textField(L("Scale name"), draft.customName, L("Custom scale"));
                if (form.textField(L("Scale notes"),marker.scaleSpelling,"C D E   /   1/1 5/4 3/2") && marker.scaleGrid)
                    marker.scaleGrid->scale.selectedPrimeLimit=0;
                form.dim(L("Enter note names with optional cent offsets, or a set of ratios such as 1/1 5/4 3/2."));
                if (marker.scaleSpelling.find('/')!=std::string::npos) try {
                    auto grid=customMarkerScaleGrid(customPreset(marker,draft.customName));
                    if (tuningPrimeLimitField(form,grid.scale,language_)) {
                        marker.scaleGrid=std::move(grid);
                        limitChanged=true;
                        resetScaleView(false);
                    }
                } catch (const std::invalid_argument &) {
                    // The ratio list can be incomplete while typing. Apply reports the error.
                }
            } else {
                auto &grid = *marker.scaleGrid;
                if(!draft.scaleBuilder.open && grid.scale.mode == "edo" && edoDivisionsField(form,grid.edo,language_)) {
                    marker.scaleId = tuningPreset;
                    resetScaleView();
                }
                if(tuningPrimeLimitField(form,grid.scale,language_)){
                    if (marker.scaleId!=scalaScale) marker.scaleId=tuningPreset;
                    limitChanged=true;
                    resetScaleView(false);
                }
                const auto maqam = tuningMaqamChoice(grid.scale);
                if(maqam && tuningMaqamField(form, grid.scale, *maqam, language_, popupWidth)) {
                    marker.scaleId = tuningPreset;
                    resetScaleView();
                }
            }
            const int oldRoot = marker.scaleRoot, oldOctave=marker.scaleRootOctave;
            const double oldOffset = marker.scaleRootOffsetCents;
            form.pushDisabled(!custom && bool(marker.scaleGrid->scale.keyboardMapping));
            const bool teachOrigin = lesson==MarkerLesson::Origin && !draft.scaleBuilder.open && form.enabled();
            const auto *keyboard=marker.keyboardMode==MarkerKeyboardMode::Custom && marker.keyboardLayout?
                                  &*marker.keyboardLayout:&rollKeyboard_;
            const bool rootChanged = markerCombo(L("Starting note"),marker.scaleRoot,
                                                 pitchClassChoices(keyboard->preferFlats.value_or(flatNames_)),{},
                                                 MarkerLesson::Origin,0,"Select C at the top of the list.");
            const auto rootRow=form.lastRect();
            const bool octaveChanged = form.integer(L("Starting octave"),marker.scaleRootOctave,0,10,0);
            const auto octaveRow=form.lastRect();
            gui::Rect offsetTarget{};
            const bool offsetChanged=rootOffsetField(form,draft.rootInput,marker.scaleRoot,marker.scaleRootOctave,
                                                     marker.scaleRootOffsetCents,true,rootChanged || octaveChanged,
                                                     teachOrigin?&offsetTarget:nullptr);
            if(teachOrigin) {
                const auto target=marker.scaleRoot!=0 ? rootRow.cutLeft(form.labelWidth()) :
                                  marker.scaleRootOctave!=4 ? octaveRow.cutLeft(form.labelWidth()) : offsetTarget;
                guideApply=marker.scaleRoot==0 && marker.scaleRootOctave==4 && std::abs(marker.scaleRootOffsetCents-50.)<.0001;
                if(!guideApply)guideMarkerCue(target,marker.scaleRoot!=0 ?
                    "Click Starting note and choose C." : marker.scaleRootOctave!=4 ?
                    "Double-click Starting octave, type 4 and press Enter." : draft.rootInput.mode ?
                    "Select Cents for the root offset." :
                    "Double-click Root offset, type 50 and press Enter.");
            }
            form.popDisabled();
            if(!custom && (rootChanged || octaveChanged || offsetChanged)) {
                if(const auto *selected = findMarkerScale(marker.scaleId))
                    marker.scaleGrid = markerScaleGrid(*selected, marker.scaleRoot, marker.scaleRootOffsetCents,
                                                       findMarkerTemperament(marker.scaleTemperament),marker.scaleRootOctave);
                else marker.scaleGrid->scale.rootCents += 100 * (marker.scaleRoot - oldRoot) +
                    1200 * (marker.scaleRootOctave-oldOctave) + marker.scaleRootOffsetCents - oldOffset;
                draft.scaleBuilder.usePresetRoot = false;
                if(marker.scaleBuildSource) marker.scaleBuildSource->usePresetRoot = false;
            }
            if(custom) {
                gui::Row files(form.row(24).cutLeft(markerLabelWidth), 6);
                const float width = (files.area.w - 6) * .5f;
                if(g().button(L("Load custom scale..."), files.next(width), gui::ButtonStyle::Normal, open))
                    requestFile(FileDialogKind::CustomScaleOpen, [this](const auto &path) {
                        if(!markerDraft_ || markerDraft_->value.scaleId != customScale)return;
                        auto &draft = *markerDraft_;
                        try {
                            auto preset = loadCustomMarkerScale(path);
                            auto grid=customMarkerScaleGrid(preset);
                            if(!draft.appearanceGrid || !sameAppearanceLayout(AppearancePitchGrid(*draft.appearanceGrid,document_.referenceHz),
                                                                            AppearancePitchGrid(grid,document_.referenceHz))) {
                                auto labels=std::move(draft.value.appearance.octaveLabels);
                                draft.value.appearance={};
                                draft.value.appearance.octaveLabels=std::move(labels);
                                draft.appearanceDegree=0;
                            }
                            draft.appearanceGrid=grid;
                            draft.value.scaleGrid=std::move(grid);
                            draft.value.disabledDegrees=std::move(preset.disabledDegrees);
                            draft.scaleBuilder={};
                            draft.value.scaleRoot = preset.rootClass;
                            draft.value.scaleRootOctave = preset.rootOctave;
                            draft.value.scaleRootOffsetCents = preset.rootOffsetCents;
                            draft.value.scaleSpelling = std::move(preset.notes);
                            draft.customName = std::move(preset.name);
                            draft.error.clear();
                        } catch(const std::exception &e) {draft.error = L(e.what());}
                        g().requestRedraw();
                    });
                if(g().button(L("Save custom scale..."), files.rest(), gui::ButtonStyle::Normal, open)) {
                    try {
                        auto preset = customPreset(marker, draft.customName);
                        preset.disabledDegrees=marker.disabledDegrees;
                        customMarkerScaleGrid(preset);
                        requestFile(FileDialogKind::CustomScaleSave, [this, preset=std::move(preset)](const auto &path) {
                            try {
                                saveCustomMarkerScale(path, preset);
                                if(markerDraft_)markerDraft_->error.clear();
                                status_ = L("Custom scale saved.");
                            } catch(const std::exception &e) {
                                if(markerDraft_)markerDraft_->error = L(e.what());
                            }
                            g().requestRedraw();
                        });
                    } catch(const std::exception &e) {draft.error = L(e.what());}
                }
            }
            form.heading(L("Tuning files"));
            if(form.button(L("Import tuning file..."),gui::ButtonStyle::Normal,0,".scl / .tun / .swi")) {
                requestFile(FileDialogKind::ScaleFile, [this](const auto &path) {
                    if(!markerDraft_ || markerDraft_->value.type != "scale")return;
                    auto &draft = *markerDraft_;
                    try {
                        auto scale = readTuningScale(path);
                        const bool mapped = bool(scale.keyboardMapping);
                        if(!mapped)scale.rootCents=markerRootCents(draft.value);
                        draft.value.scaleId = scalaScale;
                        if(guide_.open && guide_.markerLesson==MarkerLesson::Scala)guide_.armed=true;
                        draft.value.scaleTemperament.clear();
                        draft.value.scaleGrid = importedScaleGrid(std::move(scale), document_.edo);
                        draft.value.midiUnisonKey.reset();
                        draft.value.scaleBuildSource.reset();
                        draft.scaleBuilder={};
                        syncMarkerRoot(draft.value);
                        draft.error.clear();
                        draft.scaleDegreeScroll = 0;
                    } catch(const std::exception &e) {draft.error = L(e.what());}
                    g().requestRedraw();
                });
            }
            const auto scalaText = [&] {
                const auto grid = custom ? customMarkerScaleGrid(customPreset(marker, draft.customName)) : *marker.scaleGrid;
                return serializeScala(grid.scale, grid.edo);
            };
            if(lesson==MarkerLesson::Scala && (!guide_.armed || marker.scaleId!=scalaScale))
                guideMarkerCue(form.lastRect(),"Click Import tuning file. Choose Practice scale in the file window to try Practice.scl.");
            form.sameLine();
            form.pushDisabled(!custom && !marker.scaleGrid->scale.periodic());
            if(form.button(L("Copy Scala scale"))) {
                try {
                    g().setClipboard(scalaText());
                    draft.error.clear();
                    status_ = L("Scala scale copied.");
                } catch(const std::exception &e) {draft.error = L(e.what());}
                g().requestRedraw();
            }
            form.sameLine();
            if(form.button(L("Export Scala .scl"))) {
                try {
                    requestFile(FileDialogKind::ScaleExport, [this, text=scalaText()](const auto &path) {
                        try {
                            writeScalaFile(path, text);
                            if(markerDraft_)markerDraft_->error.clear();
                            status_ = L("Scala scale exported.");
                        } catch(const std::exception &e) {
                            if(markerDraft_)markerDraft_->error = L(e.what());
                        }
                        g().requestRedraw();
                    });
                } catch(const std::exception &e) {draft.error = L(e.what());g().requestRedraw();}
            }
            form.popDisabled();
            form.sameLine();
            form.checkbox(L("Equal scale rows"),marker.equalRows,false);
            // A preset follows the actual pitches and their order, rather than a tuning name.
            if (!custom || !marker.scaleSpelling.empty()) try {
                const auto grid = custom ? customMarkerScaleGrid(customPreset(marker,draft.customName)) : *marker.scaleGrid;
                const AppearancePitchGrid layout(grid,document_.referenceHz);
                if (draft.appearanceGrid != grid) {
                    if (!draft.appearanceGrid && draft.editing && hasScaleAppearance(marker.appearance)) {
                        if (!marker.appearance.degrees.empty()) {
                            const int id=marker.appearance.degrees.begin()->first;
                            draft.appearanceDegree=layout.mapped()
                                ? int(std::ranges::find(layout.keys(),id)-layout.keys().begin()) : id;
                        }
                    }
                    if (limitChanged && draft.appearanceGrid) {
                        const AppearancePitchGrid previous(*draft.appearanceGrid,document_.referenceHz);
                        if(!sameAppearanceLayout(layout,previous))marker.disabledDegrees.clear();
                        auto overrides=std::move(marker.appearance.degrees);
                        marker.appearance.degrees.clear();
                        for (auto &[index,style] : overrides) {
                            if (!previous.contains(index)) continue;
                            const auto match=layout.match(previous.hz(index));
                            if (match && std::abs(match->offset)<1e-7)
                                marker.appearance.degrees.emplace(match->id,std::move(style));
                        }
                        draft.appearanceDegree=0;
                    } else if (draft.appearanceGrid && !sameAppearanceLayout(layout,AppearancePitchGrid(*draft.appearanceGrid,document_.referenceHz))) {
                        marker.disabledDegrees.clear();
                        auto octaveLabels = std::move(marker.appearance.octaveLabels);
                        marker.appearance = {};
                        marker.appearance.octaveLabels = std::move(octaveLabels);
                        draft.appearanceDegree=0;
                    }
                    draft.appearanceGrid=grid;
                }
                if (reopeningAppearance)
                    draft.scaleDegreeScroll=editableDegreeRowHeight*draft.appearanceDegree;
                if (!draft.scaleBuilder.open)
                    scaleAppearanceFields(form,grid,marker.appearance,draft.scaleDegreeScroll,
                                          draft.octaveLabelsOpen,AppearanceTarget::Marker,marker.scaleRootOffsetCents);
            } catch (const std::exception &) {
                // Custom scale text may be incomplete while it is being edited.
            }
            form.dim(L("This marker guides the piano roll grid from here."));
            if (isFullTemperamentMarker(marker))
                form.dim(L("Default: snap to all pitches in this tuning."));
            else
                form.checkbox(L("Snap to scale"), marker.scaleSnap, false);
            form.checkbox(L("Fold to scale"), marker.scaleFold, false);
            const auto &mapping=marker.mapping.get();
            const auto *scheme=draft.proposedMapping?&*draft.proposedMapping:findMapping(document_,mapping.scheme);
            std::string summary=L(mapping.use==MappingUse::Inherit?"Inherit":mapping.use==MappingUse::Links?
                                  "Use for nominal links":mapping.use==MappingUse::Labels?"Labels only":"Off");
            if(scheme)summary+="   ·   "+std::string(L(scheme->name.c_str()));
            const auto mappingBox=form.numberRow(L("Interval mapping"));
            if(lesson==MarkerLesson::Constraints && !guide_.armed)
                guideMarkerCue(mappingBox,"Click the value beside Interval mapping. Scroll down past Fold to scale if needed.");
            if(g().button(summary+"   …",mappingBox,gui::ButtonStyle::Normal,form.enabled()))
                try {
                    openMappingPage(draft,custom?customMarkerScaleGrid(customPreset(marker,draft.customName)):intervalPitchGrid(marker));
                } catch(const std::exception &e){draft.error=L(e.what());}
        }
        if(scopeChoice) {
            bool trackOnly = !marker.channelId.empty();
            if(form.checkbox(L("Current instrument track only"), trackOnly, false))
                marker.channelId = trackOnly ? draft.scopeChannel : std::string{};
        }
        if(scaleMarker) {
            int keyboard=int(marker.keyboardMode);
            const bool picked=markerCombo(L("Microtonal keyboard"),keyboard,
                {L("Automatic"),L("Off"),L("Custom"),L("All white keys (degrees)")},0,
                MarkerLesson::Keys,3,"Click All white keys (degrees) at the bottom of the list.");
            if(picked)marker.keyboardMode=MarkerKeyboardMode(keyboard);
            if(lesson==MarkerLesson::Keys && keyboard!=3)
                guideMarkerCue(form.lastRect().cutLeft(form.labelWidth()),"Open Microtonal keyboard and select All white keys (degrees).");
            if(marker.keyboardMode==MarkerKeyboardMode::Custom) {
                if(!marker.keyboardLayout) {
                    marker.keyboardLayout=rollKeyboard_;
                    marker.keyboardLayout->tuning=true;
                    marker.keyboardNotation=rollNotation_;
                }
                if(form.button(L("Keyboard configuration...")) || picked) {
                    draft.keyboardEditorOpen=true;
                    keyboardConfigPage_=keyboardDegree_=0;
                    g().requestRedraw();
                }
            }
        }
        form.popDisabled();
        if(scaleMarker) {
            g().endScroll(true);
            const float used = form.used();
            if(std::abs(draft.scaleFormHeight - used) > .5f) {
                draft.scaleFormHeight = used;
                g().requestRedraw(0);
            }
        }

        const auto footer = content.takeBottom(37);
        g().dl().hline(footer.x, footer.right(), footer.y, g().theme().separator);
        if (!draft.error.empty())
            g().textWrapped(content.takeBottom(70).takeTop(28), draft.error, g().theme().red, g().theme().smallFont);
        gui::Row buttons(footer.takeBottom(24), 8);
        const auto cancelBox=buttons.fromRight(86);
        if(lesson==MarkerLesson::Constraints && guide_.armed)
            guideMarkerCue(cancelBox,"Click Cancel to close the marker and keep the original tuning.");
        if(lesson==MarkerLesson::Disable && !guide_.markerPrompt)
            guideMarkerCue(cancelBox,guide_.armed?
                "Apply hides this degree in every period and skips it when snapping. Click Cancel to leave the marker unchanged.":
                "No enabled degree is visible. Scroll the table or cancel and try a repeating scale without a keyboard map.");
        if(g().button(L("Cancel"), cancelBox, gui::ButtonStyle::Normal, open))open = false;
        const auto applyBox=buttons.fromRight(96);
        const bool validOffset=!draft.rootInput.invalid;
        if(scaleMarker && !guided && (marker.mapping.get().active() || !document_.intervalMappings.empty()))
            previewMapping=g().button(L("Review affected links"),buttons.next(188),gui::ButtonStyle::Normal,validOffset);
        apply = open && (g().button(L("Apply"), applyBox, gui::ButtonStyle::Accent,validOffset) ||
                         (enter && validOffset) || previewMapping);
        if(guided) {
            if(!guide_.markerPrompt)guideMarkerCue(applyBox,
                guideApply && lesson==MarkerLesson::Edt?"12 EDT is ready. Keep the origin unchanged and click Apply.":
                guideApply && lesson==MarkerLesson::Meantone?"The meantone scale is ready. Click Apply to place the marker.":
                lesson==MarkerLesson::Scala && guide_.armed?"Check the imported rows. Edit pitch names or colors if you like. Click Apply to keep this marker.":
                "Click Apply to save this marker on the ruler.");
            const auto spot=guide_.cue;
            const bool atFooter=spot==applyBox || spot==cancelBox;
            if(!atFooter && !guide_.popupCue && !g().down() && !g().popupOpen() &&
               guide_.lastMarkerPrompt!=guide_.markerPrompt &&
               (spot.y<viewport.y || spot.bottom()>viewport.bottom())) {
                draft.scaleFormScroll=std::clamp(draft.scaleFormScroll+spot.cy()-viewport.cy(),0.f,
                                                std::max(0.f,draft.scaleFormHeight-viewport.h));
                g().requestRedraw();
            } else if(!g().down())guide_.lastMarkerPrompt=guide_.markerPrompt;
            if(!guide_.popupCue && (atFooter || viewport.contains(spot.cx(),spot.cy())))markerGuideArrow(g(),spot);
            g().textWrapped(tutorial.cutTop(27).cutBottom(5),L(guide_.markerPrompt),g().theme().text,g().theme().smallFont);
        }
    }
    g().endModal();
    if(apply) {
        try {
            auto next = document_;
            auto replacement = marker;
            if(replacement.type == "scale") {
                if(replacement.scaleId == customScale)
                    replacement.scaleGrid = customMarkerScaleGrid(customPreset(replacement, draft.customName));
                else replacement.scaleSpelling.clear();
                finishMarkerMapping(next,replacement,draft);
                const auto *mode = findMarkerScale(replacement.scaleId);
                if (!mode) replacement.scaleTemperament.clear();
                replacement.label = mode ? markerScaleName(*mode, language_ == Language::Chinese) :
                    L(markerTuningName(replacement).c_str());
                if(!replacement.scaleGrid->scale.keyboardMapping) {
                    const bool flats=replacement.keyboardMode==MarkerKeyboardMode::Custom && replacement.keyboardLayout?
                        replacement.keyboardLayout->preferFlats.value_or(flatNames_):flatNames_;
                    replacement.label += " · " + pitchClassChoices(flats)[std::size_t(replacement.scaleRoot)];
                    replacement.label += std::to_string(replacement.scaleRootOctave);
                    if(replacement.scaleRootOffsetCents != 0) {
                        char offset[48];
                        std::snprintf(offset, sizeof(offset), " %+.6g¢", replacement.scaleRootOffsetCents);
                        replacement.label += offset;
                    }
                }
            }
            if(!scaleMarker)replacement.disabledDegrees.clear();
            if(draft.editing) {
                if(replacement.numerator != original->numerator || replacement.denominator != original->denominator)
                    replacement.grouping.clear();
                next.markers[std::size_t(original - document_.markers.begin())] = std::move(replacement);
            } else {
                replacement.id = newId();
                next.markers.push_back(std::move(replacement));
            }
            if(scaleMarker && reviewMappingChange(next,draft,false,previewMapping))return;
            validate(next);
            if(next.markers != document_.markers || next.intervalMappings!=document_.intervalMappings) {
                auto before = std::move(document_);
                document_ = std::move(next);
                changed(before);
            }
            if(guided)guide_.observed=guideApply || guide_.markerLesson==MarkerLesson::Across ||
                (guide_.markerLesson==MarkerLesson::Keys && int(marker.keyboardMode)==3) ||
                (guide_.markerLesson==MarkerLesson::Scala && guide_.armed && marker.scaleId==scalaScale);
            open = false;
        } catch(const std::exception &e) {
            draft.error = L(e.what());
            g().requestRedraw();
        }
    }
    if(!open) {
        if(guided)guide_.lastMarkerPrompt=nullptr;
        if(guided && guide_.markerLesson==MarkerLesson::Constraints && guide_.armed && !apply)guide_.observed=true;
        if(guided && guide_.markerLesson==MarkerLesson::Disable) {
            guide_.observed=guide_.armed;
            guide_.armed=false;
        }
        if(guided && guide_.markerLesson==MarkerLesson::Scala)guide_.armed=false;
        markerDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::scaleAppearanceFields(Form &form,const PatternPitchGrid &grid,ScaleAppearance &appearance,
                                     float &scroll,bool &octaves,AppearanceTarget target,double rootOffset) {
    const bool open=form.enabled();
    const auto octaveLabel = L(octaves ? "Hide octave labels" : "Octave labels...");
    const auto buttonWidth = [&](const char *label) {
        return std::max(64.f, g().font().measure(label, g().theme().fontSize) + 16.f);
    };
    const auto octaveButtonWidth = std::max(buttonWidth(L("Octave labels...")),
                                             buttonWidth(L("Hide octave labels")));
    gui::Rect octaveButton{};
    const auto notationGrid=frameworkAppearanceGrid(grid);
    const bool supported=notationGrid.has_value();
    if (!supported)
        appearance.frameworkBackground=appearance.frameworkDegrees=appearance.frameworkNotes=false;
    std::optional<FrameworkNotation> degreeNotation;
    const bool edoNotation=supported && notationGrid->scale.mode=="edo";
    const char *notationName=edoNotation?"Ups and Downs":"Color Notation";
    const bool active=appearance.frameworkDegrees || appearance.frameworkNotes || appearance.frameworkBackground;
    bool validMapping=true;
    if (edoNotation && active) {
        subgroupField(form,L("Subgroup"),appearance.wartBasis,appearanceBound_,notationGrid->edo,&appearance.basisWarts);
        form.textField(L("Wart notation"),appearance.wart,std::to_string(notationGrid->edo));
        std::optional<WartVal> val;
        try {
            wartFields(form,appearance.wartBasis,appearance.basisWarts);
            val=edoNotationVal(notationGrid->edo,keyboardWart(notationGrid->edo,appearance));
            if(val && !trimBasis(appearance.wartBasis).empty()) {
                const auto b=RationalBasis::parse(appearance.wartBasis);
                val->steps=b->val(notationGrid->edo,appearance.wart,appearance.basisWarts);
                valErrors(form,*b,notationGrid->edo,val->steps);
            }
        } catch(const std::invalid_argument &error) {form.warning(L(error.what()));val.reset();}
        validMapping=val.has_value();
        if (val) {
            std::string row;
            for (int step:val->steps) {
                if (!row.empty()) row+=" ";
                row+=std::to_string(step);
            }
            const auto keyboard=edoNotationVal(notationGrid->edo,keyboardWart(notationGrid->edo,appearance));
            form.wrapped("Val  <"+row+"]    3/2 = "+std::to_string(keyboard->fifth())+" "+L("steps")+
                         "    ♯ = "+std::to_string(keyboard->sharpness())+" "+L("steps"));
            if (target!=AppearanceTarget::Marker && val->steps.size()>=3) {
                // Show how the active val treats the syntonic comma, including
                // nonzero images in temperaments which keep these pitches distinct.
                static const auto syntonic=monzoCoordinates(*tuningMonzo({81,80}),std::array{2,3,5});
                auto image=mapMonzo(*syntonic,std::span(val->steps).first(3));
                if(!trimBasis(appearance.wartBasis).empty()){
                    const auto x=RationalBasis::parse(appearance.wartBasis)->coordinates(*tuningMonzo({81,80}));
                    image=x?mapMonzo(*x,val->steps):std::nullopt;
                }
                if (image)form.dim("81/80   [−4  4  −1⟩   →   "+std::to_string(*image)+" "+L("steps"));
            }
        } else form.warning(L("Enter a wart for this EDO with the same octave mapping."));
    }
    if (supported && active && validMapping) {
        const auto &layout=target==AppearanceTarget::Marker && markerDraft_ &&
            markerDraft_->value.keyboardMode==MarkerKeyboardMode::Custom && markerDraft_->value.keyboardLayout?
            *markerDraft_->value.keyboardLayout:rollKeyboard_;
        degreeNotation.emplace(notationGrid->scale,notationGrid->scale.mode=="edo"?notationGrid->edo:0,
                               document_.referenceHz,layout.preferFlats.value_or(flatNames_),69+int(std::lround(
                                   (grid.scale.rootCents-rootOffset)/100.)),keyboardWart(notationGrid->edo,appearance));
        if(edoNotation && notationGrid->edo>=8 && notationGrid->edo<=72 && layout.arrowBases)
            degreeNotation->setArrowBases(*layout.arrowBases);
    }
    form.spacing(4);
    std::vector<int> *disabled=nullptr;
    if(markerDraft_ && grid.scale.periodic() && !grid.scale.keyboardMapping) {
        if(target==AppearanceTarget::Marker)disabled=&markerDraft_->value.disabledDegrees;
        if(target==AppearanceTarget::MarkerBuilder)disabled=&markerDraft_->scaleBuilder.disabledDegrees;
    }
    const bool teachDisable=disabled && target==AppearanceTarget::Marker && guide_.open &&
        guide_.markerLesson==MarkerLesson::Disable && !guide_.armed;
    const auto before=teachDisable?disabled->size():0;
    gui::Rect toggle;
    tuningDegreeTable(form,grid.scale,grid.edo,document_.referenceHz,scroll,148,language_,
                      &appearance,degreeNotation?&*degreeNotation:nullptr,disabled,teachDisable?&toggle:nullptr);
    if(teachDisable) {
        if(disabled->size()>before)guide_.armed=true;
        else if(!toggle.empty())guideMarkerCue(toggle,"Tick Disable on this row. The root and period stay available.");
    }
    const auto strip=form.row(24);
    const bool compact=strip.w<590;
    gui::Row buttons(strip,6);
    octaveButton=buttons.next(octaveButtonWidth);
    const auto importLabel=L("Import preset...");
    const auto exportLabel=L("Export preset...");
    const auto clearLabel=L("Clear scale markings");
    const auto exportButton=buttons.fromRight(buttonWidth(exportLabel));
    const auto importButton=buttons.fromRight(buttonWidth(importLabel));
    const auto clearButton=buttons.fromRight(buttonWidth(clearLabel));
    if (g().button(clearLabel,clearButton,gui::ButtonStyle::Normal,open && (hasScaleAppearance(appearance) || (disabled && !disabled->empty())))) {
        appearance={};
        if(disabled)disabled->clear();
    }
    if (g().button(importLabel,importButton,gui::ButtonStyle::Normal,open,L("Import appearance preset...")))
        requestFile(FileDialogKind::ScaleAppearanceOpen,[this,grid,target](const auto &path) {
            if (target!=AppearanceTarget::TuningBuilder && !markerDraft_) return;
            try {
                std::vector<int> degrees;
                auto preset=loadScaleAppearancePreset(path,grid,&degrees);
                if (target==AppearanceTarget::Marker) {
                    if(markerDraft_->appearanceGrid!=grid)return;
                    markerDraft_->value.appearance=std::move(preset);
                    markerDraft_->value.disabledDegrees=std::move(degrees);
                    markerDraft_->scaleBuilder.appearanceGrid.reset();
                }
                else {
                    auto &builder=target==AppearanceTarget::TuningBuilder?tuningBuilder_:markerDraft_->scaleBuilder;
                    if (builder.open && builder.appearanceGrid==grid) {
                        builder.appearance=std::move(preset);
                        if(target==AppearanceTarget::MarkerBuilder)builder.disabledDegrees=std::move(degrees);
                    }
                }
                if (markerDraft_) markerDraft_->error.clear();
            } catch(const std::exception &e) {
                if (markerDraft_) markerDraft_->error=L(e.what());
                else status_=L(e.what());
            }
        });
    if (g().button(exportLabel,exportButton,gui::ButtonStyle::Normal,open,L("Export appearance preset...")))
        requestFile(FileDialogKind::ScaleAppearanceSave,[this,grid,appearance,degrees=disabled?*disabled:std::vector<int>{}](const auto &path) {
            try {
                saveScaleAppearancePreset(path,grid,appearance,degrees);
                if (markerDraft_) markerDraft_->error.clear();
                status_=L("Scale appearance preset saved.");
            } catch(const std::exception &e) {
                if (markerDraft_) markerDraft_->error=L(e.what());
                else status_=L(e.what());
            }
        });
    const bool uniform=edoNotation || (appearance.frameworkBackground==appearance.frameworkDegrees &&
        appearance.frameworkDegrees==appearance.frameworkNotes);
    const bool presetActive=edoNotation?(appearance.frameworkDegrees || appearance.frameworkNotes):appearance.frameworkNotes;
    const auto presetLabel=uniform?L(presetActive?notationName:"None"):
        L("Mixed settings");
    const auto available=buttons.remaining();
    const auto presetButton=compact?form.row(24):buttons.fromRight(std::min(220.f,available));
    const auto presetTitle=language_==Language::English ? L("Preset") : L("Appearance preset");
    const auto preview=std::string(presetTitle)+" · "+presetLabel;
    if (g().beginCombo("appearance-preset",presetButton,preview,270,open && supported,L("Appearance preset"))) {
        const auto applyPreset=[&](bool enabled) {
            appearance.frameworkDegrees=enabled;
            appearance.frameworkBackground=appearance.frameworkNotes=enabled && !edoNotation;
            if (!enabled) {appearance.wart.clear();appearance.wartBasis.clear();appearance.basisWarts.clear();}
        };
        if (form.option(L("None"),uniform && !presetActive))applyPreset(false);
        if (form.option(L(notationName),uniform && presetActive))applyPreset(true);
        form.endCombo();
    }
    if (!supported)form.dim(L("The notation preset is unavailable for this tuning."));
    if (g().button(octaveLabel, octaveButton, gui::ButtonStyle::Normal, open))
        octaves = !octaves;
    if (octaves) {
        auto &labels = appearance.octaveLabels;
        constexpr int columns = 3;
        for (int first = ScaleAppearance::firstOctave; first <= ScaleAppearance::lastOctave; first += columns) {
            gui::Row fields(form.row(24), 8);
            const float width = (fields.remaining() - 8 * (columns - 1)) / columns;
            for (int octave = first; octave < first + columns && octave <= ScaleAppearance::lastOctave; ++octave) {
                const auto cell = fields.next(width);
                const auto number = std::to_string(octave);
                const auto found = labels.find(octave);
                std::string value = found == labels.end() ? std::string{} : found->second;
                gui::Gui::Scope scope(g(), std::uint64_t(octave));
                g().label(cell.takeLeft(24), number, g().theme().textDim);
                if (g().textField("octave-label", cell.cutLeft(24), value, number, open)) {
                    if (value.empty()) labels.erase(octave);
                    else labels[octave] = std::move(value);
                }
            }
        }
    }
}
} // namespace cw
