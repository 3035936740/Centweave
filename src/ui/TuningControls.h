// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Localization.h"
#include "core/MarkerScales.h"
#include "core/TuningPresets.h"
#include "ui/Form.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace cw {
inline bool sameScaleForm(const TuningScale &scale, const TuningScale &form) {
    return scale.mode == form.mode && scale.name == form.name && scale.intervals == form.intervals;
}

inline void useTuningScale(TuningScale &target, TuningScale scale) {
    scale.rootCents = target.rootCents;
    target = std::move(scale);
}

inline std::string tuningScaleLabel(const TuningScale &scale, int edo, Language language) {
    if(scale.mode == "edo")return std::to_string(edo) + " EDO";
    return bilingualLabel(scale.name, localized(scale.name.c_str(), language));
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
    const auto &theme = g.theme();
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
            const auto row = g.menuRow(22).cutLeft(12);
            g.dl().fill(row, theme.panelInset);
            g.dl().vline(row.x + 3, row.y, row.bottom(), theme.borderLight);
            const auto label = bilingualLabel(mode.name, markerScaleName(mode, language == Language::Chinese));
            const bool current = &mode == selected;
            if(g.selectable(label, row.cutLeft(13), current, form.enabled(),
                            current ? gui::Icon::Check : gui::Icon::None)) {
                choice = &mode;
                g.closePopup();
            }
        }
    }
    return choice;
}

// Used inside either scale combo. The caller owns the grid being edited.
inline bool tuningPresetOptions(Form &form, TuningScale &tuning, Language language, bool highlight = true) {
    auto &g = form.gui();
    const auto label = [language](const char *name) {return bilingualLabel(name, localized(name, language));};
    bool changed = false;
    if(form.option(label("Equal temperament"), highlight && tuning.mode == "edo")) {
        tuning.mode = "edo";
        tuning.keyboardMapping.reset();
        changed = true;
    }
    if(form.option(label("Just intonation (5-limit)"), highlight && tuning.mode == "just")) {
        useTuningScale(tuning, justScale());
        changed = true;
    }
    for(const char *family : {"Historical temperaments", "Arabic Jins", "Arabic Maqam", "Indian Thaat", "Turkish Makam"}) {
        g.menuSeparator();
        g.menuLabel(localized(family, language));
        for(const auto &preset : tuningPresets()) {
            if(preset.family != family)continue;
            gui::Gui::Scope scope(g, preset.name);
            const auto row = g.menuRow(22);
            if(g.selectable(label(preset.name.c_str()), row, highlight && sameScaleForm(tuning, preset.scale))) {
                useTuningScale(tuning, preset.scale);
                g.closePopup();
                changed = true;
            }
            if(g.hoverable(row))g.tooltip(localized(preset.description.c_str(), language));
        }
    }
    return changed;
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

inline void tuningDegreeTable(Form &form, const TuningScale &tuning, int edo, double referenceHz,
                              float &scroll, float height, Language language) {
    using gui::Rect;
    auto &g = form.gui();
    const auto &t = g.theme();
    const bool equal = tuning.mode == "edo";
    const auto degrees = equal ? std::vector<double>{} : scaleCents(tuning);
    const auto count = equal ? std::size_t(edo) + 1 : degrees.size();
    const double root = referenceHz * std::exp2(tuning.rootCents / 1200.);
    constexpr float rowH = 20;
    const Rect box = form.row(std::min(height, rowH * float(count + 1) + 4));
    g.inset(box);
    const Rect head{box.x + 1, box.y + 1, box.w - 2, rowH};
    const Rect list{box.x + 1, head.bottom(), box.w - 2, box.h - rowH - 2};
    const float width = list.w - (float(count) * rowH > list.h + .5f ? 10.f : 0.f);
    constexpr float columns[] = {0, .14f, .47f, .72f, 1};
    const auto cellRect = [&](int column, float y) {
        return Rect{list.x + columns[column] * width + 6, y,
            (columns[column + 1] - columns[column]) * width - 10, rowH};
    };
    const char *headers[] = {"Degree", "Ratio / cents", "Cents", "Hz"};
    g.dl().fill(head, t.panelDark);
    for(int c = 0; c < 4; ++c)g.label(cellRect(c, head.y), localized(headers[c], language), t.textDim, t.smallFont);
    const auto origin = g.beginScroll("degrees", list, float(count) * rowH, scroll);
    for(std::size_t i = std::size_t(scroll / rowH); i < count; ++i) {
        const float y = origin.y + float(i) * rowH;
        if(y >= list.bottom())break;
        if(i % 2)g.dl().fill({list.x, y, width, rowH}, t.hover);
        const double cents = equal ? 1200. * double(i) / edo : degrees[i];
        char cell[64];
        std::snprintf(cell, sizeof(cell), "%zu", i);
        g.label(cellRect(0, y), cell, t.text, t.smallFont);
        if(i == 0 || !equal)g.label(cellRect(1, y), i == 0 ? "1/1" : tuning.intervals[i - 1].c_str(), t.text, t.smallFont);
        else g.label(cellRect(1, y), "—", t.textDim, t.smallFont);
        std::snprintf(cell, sizeof(cell), "%.4f", cents);
        g.label(cellRect(2, y), cell, t.text, t.smallFont);
        if(tuning.keyboardMapping)std::snprintf(cell, sizeof(cell), "-");
        else std::snprintf(cell, sizeof(cell), "%.4f", root * std::exp2(cents / 1200.));
        g.label(cellRect(3, y), cell, t.lcdText, t.smallFont);
    }
    g.endScroll();
}
} // namespace cw
