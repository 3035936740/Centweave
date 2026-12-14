// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Localization.h"
#include "core/ScaleAppearance.h"
#include "core/MarkerScales.h"
#include "core/TuningPresets.h"
#include "gui/MenuAppearance.h"
#include "ui/Form.h"
#include "ui/TuningBuildControls.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>

namespace cw {
inline bool edoDivisionsField(Form &form,int &edo,Language language) {
    return form.integer(localized("Divisions per period",language),edo,1,maxTuningDegrees,12);
}

inline void useTuningScale(TuningScale &target, TuningScale scale) {
    scale.rootCents = target.rootCents;
    scale.equalRows = target.equalRows;
    target = std::move(scale);
}

inline bool tuningPrimeLimitField(Form &form,TuningScale &scale,Language language) {
    const auto preset=editableRatioLimit(scale);
    if(!preset)return false;
    int limit=preset->selected;
    const int minimum=tuningRatioLimit(*parseTuningPeriod(preset->base.intervals.back()));
    const auto &primes=tuningPrimes();
    const std::span<const int> allowed(std::ranges::lower_bound(primes,minimum),primes.end());
    if (!form.integer(localized("Prime limit",language),limit,minimum,maxRatioPresetPrime,preset->original,allowed) ||
        limit==preset->selected) return false;
    try {useTuningScale(scale,ratioPresetAtLimit(*preset,limit));}
    catch (const std::invalid_argument &error) {
        form.warning(localized(error.what(),language));
        return false;
    }
    return true;
}

inline std::string tuningScaleLabel(const TuningScale &scale, int edo, Language language) {
    if(scale.mode == "edo")return equalDivisionName(scale,edo);
    return bilingualLabel(scale.name, localized(scale.name.c_str(), language));
}

inline gui::Rect tuningMenuRow(gui::Gui &g, float height, int depth) {
    auto row = g.menuRow(height);
    if (!depth) return row;
    row = row.cutLeft(12.f * depth);
    g.dl().fill(row, g.theme().panelInset);
    g.dl().vline(row.x + 3, row.y, row.bottom(), g.theme().borderLight);
    return row.cutLeft(13);
}

inline const MarkerScale *markerScaleFamilyOptions(Form &form, Language language, const MarkerScale *selected,
                                                  std::optional<MarkerScaleFamily> &expandedFamily) {
    using Family=MarkerScaleFamily;
    constexpr std::pair<Family,const char *> families[] {
        {Family::Diatonic,"Major / diatonic family"},
        {Family::MelodicMinor,"Melodic minor family"},
        {Family::HarmonicMinor,"Harmonic minor family"},
        {Family::Neapolitan,"Neapolitan family"},
        {Family::OtherHarmonic,"Other harmonic scales"},
        {Family::Extended,"Symmetric / extended scales"}
    };
    auto &g = form.gui();
    const auto visibleFamily = expandedFamily;
    g.menuSeparator();
    g.menuLabel(localized("Scale families", language));
    const MarkerScale *choice = nullptr;
    for(const auto &[family, name] : families) {
        const bool expanded = visibleFamily == family;
        const auto header = g.menuRow(24);
        if(g.selectable(localized(name, language), header, expanded, form.enabled(),
                        expanded ? gui::Icon::ChevronDown : gui::Icon::ChevronRight)) {
            if(expanded)expandedFamily.reset();
            else expandedFamily = family;
            g.requestRedraw();
        }
        if(!expanded)continue;
        for(const auto &mode : markerScales()) {
            if(mode.family != family)continue;
            const auto row = tuningMenuRow(g, 22, 1);
            const auto label = bilingualLabel(mode.name, markerScaleName(mode, language == Language::Chinese));
            const bool current = &mode == selected;
            if(g.selectable(label, row, current, form.enabled(),
                            current ? gui::Icon::Check : gui::Icon::None)) {
                choice = &mode;
                g.closePopup();
            }
        }
    }
    return choice;
}

inline const TuningPreset *historicalTuningPresetOptions(Form &form, Language language,
        std::optional<HistoricalTuningGroup> &expandedGroup, const TuningPreset *selected, int depth = 0) {
    using Group=HistoricalTuningGroup;
    const auto &presets=tuningPresets();
    constexpr std::pair<Group,const char *> groups[]{
        {Group::Well,"Well Temperament"},
        {Group::Meantone,"Meantone Temperaments"}
    };
    const auto inGroup=[](const TuningPreset &preset, Group group) {
        return preset.family=="Historical temperaments" && preset.historicalGroup==group;
    };
    const auto isGrouped=[&](Group group) {
        return std::ranges::any_of(groups,[&](const auto &entry) {return entry.first==group;}) &&
                std::ranges::count_if(presets,[&](const auto &preset) {return inGroup(preset,group);})>1;
    };
    auto &g=form.gui();
    const TuningPreset *choice=nullptr;
    const auto render=[&](const TuningPreset &preset, bool nested) {
        const auto label=bilingualLabel(preset.name,localized(preset.name.c_str(),language));
        const auto row=tuningMenuRow(g,22,depth+(nested?1:0));
        const bool current=selected==&preset;
        if(g.selectable(label,row,current,form.enabled(),current ? gui::Icon::Check : gui::Icon::None)) {
            choice=&preset;
            g.closePopup();
        }
        if(g.hoverable(row))g.tooltip(localized(preset.description.c_str(),language));
    };
    for(const auto &preset:presets) {
        if(preset.family=="Historical temperaments" && !isGrouped(preset.historicalGroup))render(preset,false);
    }
    const auto visibleGroup=expandedGroup;
    for(const auto &[group,name]:groups) {
        if(!isGrouped(group))continue;
        const bool expanded=visibleGroup==group;
        if(g.selectable(localized(name,language),tuningMenuRow(g,24,depth),expanded,form.enabled(),
                        expanded ? gui::Icon::ChevronDown : gui::Icon::ChevronRight)) {
            if(expanded)expandedGroup.reset();
            else expandedGroup=group;
            g.requestRedraw();
        }
        if(expanded) {
            for(const auto &preset:presets)
                if(inGroup(preset,group))render(preset,true);
        }
    }
    return choice;
}

// Used inside either scale combo. The caller owns the grid being edited.
inline bool tuningPresetOptions(Form &form, TuningScale &tuning, Language language,
                                bool &noticeShown, std::optional<HistoricalTuningGroup> &expandedGroup,
                                ScaleBuildDraft &builder, bool highlight) {
    auto &g = form.gui();
    highlight = highlight && !builder.open;
    const auto label = [language](const char *name) {return bilingualLabel(name, localized(name, language));};
    if(!noticeShown) {
        g.openPopup("fixed-octave-scale-notice");
        noticeShown=true;
    }
    auto anchor=g.popupContent();
    anchor.x-=gui::menuPadding+2;
    anchor.w+=2*(gui::menuPadding+2);
    fixedOctaveScaleNotice(g,anchor,language);
    if(g.selectable(label("Equal temperament"),g.menuRow(22),highlight && tuning.mode=="edo",form.enabled())) {
        useTuningScale(tuning,TuningScale{});
        g.closePopup();
        return true;
    }
    const auto heading = [&](const char *name) {
        gui::drawMenuLabel(g.dl(),g.font(),g.theme(),g.menuRow(gui::menuLabelHeight),localized(name,language));
    };
    heading("Just intonation");
    if(g.selectable(label("Just intonation (5-limit)"),g.menuRow(22),
                    highlight && sameScaleForm(tuning,justScale()),form.enabled())) {
        useTuningScale(tuning,justScale());
        g.closePopup();
        return true;
    }
    for(const auto &preset:tuningPresets()) {
        if(preset.family!="Just intonation")continue;
        const auto row=g.menuRow(22);
        if(g.selectable(label(preset.name.c_str()),row,highlight && sameScaleForm(tuning,preset.scale),form.enabled())) {
            useTuningScale(tuning,preset.scale);
            g.closePopup();
            return true;
        }
        if(g.hoverable(row))g.tooltip(localized(preset.description.c_str(),language));
    }
    heading("Historical temperaments");
    const auto &presets=tuningPresets();
    const auto selected=std::ranges::find_if(presets,[&](const TuningPreset &preset) {
        return highlight && preset.family=="Historical temperaments" && sameScaleForm(tuning,preset.scale);
    });
    if(const auto *preset=historicalTuningPresetOptions(form,language,expandedGroup,selected==presets.end()?nullptr:&*selected,0)) {
        useTuningScale(tuning,preset->scale);
        return true;
    }
    g.menuSeparator();
    if(g.selectable(localized(builder.open ? "Hide scale builder" : "Build scale...",language),
                    g.menuRow(22),builder.open,form.enabled())) {
        builder.open=!builder.open;
        builder.initialize=builder.open;
        builder.advanced=false;
        builder.octaveLabelsOpen=false;
        builder.appearanceGrid.reset();
        builder.fixedPeriod.clear();
        g.closePopup();
        g.requestRedraw();
    }
    return false;
}

struct MaqamChoice {
    const MaqamForms *forms;
    const TuningPreset *base;
    bool alternate;
};

inline std::optional<MaqamChoice> tuningMaqamChoice(const TuningScale &tuning) {
    for(const auto &forms : maqamForms()) {
        if(tuning.name != forms.baseName && tuning.name != forms.alternate.name)continue;
        const auto base = std::ranges::find(tuningPresets(), forms.baseName, &TuningPreset::name);
        if(base == tuningPresets().end())continue;
        const bool alternate = sameScaleForm(tuning, forms.alternate);
        if(alternate || sameScaleForm(tuning, base->scale))return MaqamChoice{&forms, &*base, alternate};
    }
    return {};
}

inline bool tuningMaqamField(Form &form, TuningScale &tuning, const MaqamChoice &choice, Language language, float popupWidth) {
    const auto label = [language](const std::string &name) {return bilingualLabel(name, localized(name.c_str(), language));};
    const auto first = label(choice.forms->baseLabel);
    const auto second = label(choice.forms->alternateLabel);
    bool changed = false;
    if(form.beginCombo(localized("Maqam form", language), choice.alternate ? second : first, popupWidth)) {
        if(form.option(first, !choice.alternate) && choice.alternate) {
            useTuningScale(tuning, choice.base->scale);
            changed = true;
        }
        if(form.option(second, choice.alternate) && !choice.alternate) {
            useTuningScale(tuning, choice.forms->alternate);
            changed = true;
        }
        form.endCombo();
    }
    form.dim(localized(choice.base->description.c_str(), language));
    return changed;
}

inline constexpr float editableDegreeRowHeight=24;
inline void tuningDegreeTable(Form &form, const TuningScale &tuning, int edo, double referenceHz,
                              float &scroll, float height, Language language,
                              ScaleAppearance *appearance=nullptr, const FrameworkNotation *notation=nullptr) {
    using gui::Rect;
    auto &g = form.gui();
    const auto &t = g.theme();
    const bool equal = tuning.mode == "edo";
    const auto mapping=tuning.keyboardMapping?mappedKeyFrequencies(tuning):std::vector<std::pair<int,double>>{};
    const auto degrees = scaleCents(tuning,edo);
    const auto count = tuning.keyboardMapping?mapping.size():degrees.size();
    const double root = referenceHz * std::exp2(tuning.rootCents / 1200.);
    const float rowH = appearance?editableDegreeRowHeight:20.f;
    const Rect box = form.row(std::min(height, rowH * float(count + 1) + 4));
    g.inset(box);
    const Rect head{box.x + 1, box.y + 1, box.w - 2, rowH};
    const Rect list{box.x + 1, head.bottom(), box.w - 2, box.h - rowH - 2};
    const float width = list.w - (float(count) * rowH > list.h + .5f ? 10.f : 0.f);
    constexpr float plainColumns[] = {0, .14f, .47f, .72f, 1};
    constexpr float namedColumns[] = {0,.075f,.22f,.42f,.58f,.74f,.87f,1};
    constexpr float boundedColumns[] = {0,.15f,.28f,.46f,.60f,.74f,.87f,1};
    const auto *columns=appearance?(tuning.periodic()?namedColumns:boundedColumns):plainColumns;
    const auto cellRect = [&](int column, float y) {
        return Rect{list.x + columns[column] * width + 6, y,
            (columns[column + 1] - columns[column]) * width - 10, rowH};
    };
    const char *headers[] = {tuning.keyboardMapping?"MIDI key":tuning.periodic()?"Degree":tuning.partialIds?"Partial ID":"Pitch ID",
                             tuning.keyboardMapping?"Pitch":"Ratio / cents", "Cents", "Hz"};
    g.dl().fill(head, t.panelDark);
    for(int c = 0; c < 4; ++c) {
        const int column=c>=2 && appearance?c+3:c;
        g.label(cellRect(column, head.y), localized(headers[c], language), t.textDim, t.smallFont);
    }
    if (appearance) {
        const auto columnToggle=[&](int column,const char *label,const char *hint,bool &value) {
            g.checkbox(localized(label,language),cellRect(column,head.y),value,form.enabled(),localized(hint,language));
        };
        columnToggle(2,"Pitch name","Enable pitch names",appearance->degreesEnabled);
        columnToggle(3,"Note color","Enable scale note colors",appearance->noteColorsEnabled);
        columnToggle(4,"Background","Enable scale backgrounds",appearance->backgroundEnabled);
    }
    const auto origin = g.beginScroll("degrees", list, float(count) * rowH, scroll);
    for(std::size_t i = std::size_t(scroll / rowH); i < count; ++i) {
        const float y = origin.y + float(i) * rowH;
        if(y >= list.bottom())break;
        if(i % 2)g.dl().fill({list.x, y, width, rowH}, t.hover);
        const bool boundary=tuning.periodic() && !tuning.keyboardMapping && i+1==count;
        const int degree=tuning.periodic()?int(i):tuning.pitchIds.at(i);
        const auto *mapped=tuning.keyboardMapping?&mapping[i]:nullptr;
        const double cents=mapped?hzToCents(mapped->second,tuning.keyboardMapping->referenceHz):
            degrees[i];
        char cell[64];
        std::snprintf(cell, sizeof(cell), "%d", mapped?mapped->first:degree);
        g.label(cellRect(0, y),boundary?localized("Period",language):cell,t.text,t.smallFont);
        if (!tuning.periodic() && g.hoverable(cellRect(0,y)))g.tooltip(cell);
        const auto intervalCell = cellRect(1,y);
        if (mapped) {
            g.label(intervalCell,describePitch(mapped->second,referenceHz).name,t.text,t.smallFont);
        } else if (i == 0 || !equal || i+1==count) {
            std::string_view interval = i == 0 ? "1/1" : !equal ? tuning.intervals[i - 1].c_str() :
                tuning.equalPeriod.empty() ? "2/1" : tuning.equalPeriod.c_str();
            if (interval.find('.') != interval.npos && interval.find('/') == interval.npos) {
                std::snprintf(cell,sizeof(cell),"%.2f",cents);
                interval = cell;
            }
            g.label(intervalCell,interval,t.text,t.smallFont);
            if (g.hoverable(intervalCell) && g.font().measure(interval,t.smallFont) > intervalCell.w)
                g.tooltip(interval);
        } else {
            g.label(intervalCell,"—",t.textDim,t.smallFont);
        }
        const double hz=mapped?mapped->second:root*std::exp2(cents/1200.);
        if (appearance && !boundary) {
            const gui::Gui::Scope scope(g,std::uint64_t(i));
            const auto id=mapped?mapped->first:degree;
            auto &style=appearance->degrees[id];
            const auto preset=notation?notation->label(hz):FrameworkPitchLabel{};
            // Preserve the other label when an imported preset contains both.
            auto &name=style.noteName.empty() && !style.degreeName.empty()?style.degreeName:style.noteName;
            g.textField("pitch-name",cellRect(2,y).shrink(0,2),name,
                        appearance->frameworkNotes || appearance->frameworkDegrees?preset.name:
                        !tuning.periodic()?describePitch(hz,referenceHz).name:"",form.enabled());
            const auto color=[&](int column,const char *id,std::string &value,bool usePreset) {
                const auto rgb=value.empty() && usePreset?preset.rgb:appearanceColor(value);
                char hint[8]="#RRGGBB";
                if (usePreset && preset.rgb)std::snprintf(hint,sizeof(hint),"#%06X",unsigned(*preset.rgb));
                const auto cell=cellRect(column,y).shrink(0,2);
                const auto swatch=cell.takeRight(14);
                const auto popup=std::string(id)+"-palette";
                const auto trigger=g.behavior(g.id(popup),swatch,form.enabled());
                if (trigger.hovered) {
                    g.setCursor(gui::Cursor::Hand);
                    g.tooltip(localized("Color palette",language));
                }
                if (trigger.clicked)g.togglePopup(popup);
                const auto chip=swatch.shrink(1,3);
                g.dl().roundFill(chip,2,rgb?gui::Rgba{0xff000000u|*rgb}:t.panelInset);
                g.dl().roundStroke(chip,2,trigger.hovered?t.accent:t.border);
                g.textField(id,cell.cutRight(16),value,hint,form.enabled());
                if (g.beginPopup(popup,swatch,224)) {
                    g.menuLabel(localized("Color palette",language));
                    for (int row=0;row<5;++row) {
                        const auto palette=g.menuRow(24).shrink(4,2);
                        const float w=palette.w/8;
                        for (int col=0;col<8;++col) {
                            const gui::Gui::Scope sampleScope(g,std::uint64_t(row*8+col));
                            const Rect sample{palette.x+col*w,palette.y,w-3,palette.h};
                            const auto color=row==4?gui::hsv(0.f,0.f,float(col)/7.f):
                                gui::hsv(float(col)/8.f, row<2?.78f:.42f, row%2==0?.95f:.62f);
                            const auto input=g.behavior(g.id("palette-sample"),sample);
                            g.dl().roundFill(sample,2,color);
                            g.dl().roundStroke(sample,2,input.hovered?t.textBright:t.border);
                            if (input.clicked) {
                                char hex[8];
                                std::snprintf(hex,sizeof(hex),"#%06X",unsigned(color&0xffffffu));
                                value=hex;
                                g.closePopup();
                            }
                        }
                    }
                    if (g.menuItem(localized("Reset color",language),{},false,!value.empty()))value.clear();
                    g.endPopup();
                }
            };
            color(3,"note-color",style.noteColor,appearance->frameworkNotes);
            color(4,"background-color",style.background,appearance->frameworkBackground);
            if (style==ScaleDegreeAppearance{})appearance->degrees.erase(id);
        }
        std::snprintf(cell, sizeof(cell), "%.2f", cents);
        g.label(cellRect(appearance?5:2, y), cell, t.text, t.smallFont);
        std::snprintf(cell,sizeof(cell),hz>1e7?"%.5g":"%.4f",hz);
        g.label(cellRect(appearance?6:3, y), cell, t.lcdText, t.smallFont);
    }
    g.endScroll();
}
} // namespace cw
