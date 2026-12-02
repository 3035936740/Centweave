// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::tempoPanel() {
    auto f = dialog("tempo", L("Tempo map"), tempoOpen_, 560);
    if (f && recordingOwnsTimeline()) {
        f->dim(L("Finish the current recording to edit the tempo map."));
        endDialog("tempo", f);
        return;
    }
    if (f) {
        const auto &t = g().theme();
        f->dim(L("Tempo changes keep notes at their beat positions."));
        char text[96];
        const auto playhead=playbackBeat();
        const auto &timeline=playing_ || paused_?renderedTimeline():document_;
        std::snprintf(text, sizeof(text), "%s: %.3f / %.2f BPM", L("Playhead"), playhead, TempoMap(timeline).bpmAt(playhead));
        f->text(text);
        f->number(L("Beat"), tempoEditBeat_, 0, 1000000, .25);
        f->number("BPM##new-tempo", tempoEdit_, 10, 1000, .1, "%.2f");
        if (f->button(L("Apply tempo point"), gui::ButtonStyle::Accent)) {
            auto before = document_;
            const auto beat=Beat::fromDouble(tempoEditBeat_);
            auto point = std::find_if(document_.tempo.begin(), document_.tempo.end(), [&](const auto &v) {return v.at==beat;});
            if (point != document_.tempo.end())
                point->bpm = tempoEdit_;
            else if (document_.tempo.size() < 128)
                document_.tempo.push_back({newId(), beat, tempoEdit_});
            std::sort(document_.tempo.begin(), document_.tempo.end(), [](auto &x, auto &y) {return x.at.value() < y.at.value();});
            changed(before);
        }
        f->separator();
        {
            const gui::Rect head = f->row(18);
            g().label({head.x, head.y, 110, 18}, L("Beat"), t.textDim, t.smallFont);
            g().label({head.x + 116, head.y, 110, 18}, "BPM", t.textDim, t.smallFont);
            g().label({head.x + 232, head.y, 140, 18}, L("Linear to next"), t.textDim, t.smallFont);
        }
        for (std::size_t i = 0; i < document_.tempo.size(); ++i) {
            auto &point = document_.tempo[i];
            gui::Gui::Scope scope(g(), point.id);
            const gui::Rect row = f->row(22);
            double beat = point.at.value(), bpm = point.bpm;
            const double low = i ? document_.tempo[i - 1].at.value() + .00001 : 0;
            const double high = i + 1 < document_.tempo.size() ? document_.tempo[i + 1].at.value() - .00001 : 1000000;
            if (g().number("beat", {row.x, row.y, 110, 22}, beat, low, std::max(low, high), .25, "%.3f") && high >= low)
                point.at = Beat::fromDouble(std::clamp(beat, low, high));
            if (g().number("bpm", {row.x + 116, row.y, 110, 22}, bpm, 10, 1000, .1, "%.2f"))
                point.bpm = bpm;
            g().checkbox("##linear", {row.x + 232, row.y, 24, 22}, point.linearToNext, i + 1 != document_.tempo.size());
            if (g().button(L("Delete"), {row.right() - 70, row.y, 70, 22})) {
                auto before = document_;
                document_.tempo.erase(document_.tempo.begin() + std::ptrdiff_t(i));
                changed(before);
                break;
            }
        }
    }
    endDialog("tempo", f);
}
} // namespace cw
