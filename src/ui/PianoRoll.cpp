// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Piano roll window: FL-style tool strip, keyboard, microtonal note grid with
// ghost notes and glides, velocity lane, and the note inspector dialog.
#include "core/NotePaste.h"
#include "core/NoteTranspose.h"
#include "ui/AppShell.h"
#include "ui/PunchRangeView.h"
#include "ui/PitchLabelCache.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>
namespace cw {
using gui::Icon;
using gui::Key;
using gui::Rect;
using gui::Rgba;
using gui::withAlpha;
namespace {
bool blackKey(int key) {
    const int pc = ((key % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}
} // namespace

void AppShell::finishRollNoteDrag() {
    if(!dragging_)return;
    dragging_=painting_=resizing_=false;
    keyboardOff();
    if(auto *note=selectedNote())lastNoteLength_=note->duration.value();
    changed(std::move(dragBefore_));
}

void AppShell::finishRollVelocityDrag() {
    if(!velocityDragging_)return;
    velocityDragging_=false;
    changed(std::move(velocityBefore_));
}

void AppShell::finishRollErase() {
    if(!erasing_)return;
    erasing_=false;
    changed(std::move(eraseBefore_));
}

void AppShell::roll() {
    if(!rollWin_.open || !g().down(2) || g().released(2) || g().modalOpen())rollPanning_ = false;
    if(!rollWin_.open)return;
    rollWin_.rect.w=std::max(380.f,rollWin_.rect.w);
    rollWin_.rect.h=std::max(240.f,rollWin_.rect.h);
    const auto &channel = document_.channels[channelIndex_];
    const auto title = std::string(L(frequency_ ? "Frequency roll" : "Piano roll")) + " - " + document_.patterns[patternIndex_].name + " - " + channel.name;
    if(!g().beginWindow("roll", title, rollWin_.rect, &rollWin_.open, gui::WindowCanMaximize, Icon::PianoRoll,{380,240})) {
        rollPanning_ = false;
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    const Rect content = g().windowContent();
    const bool compact=content.w<930;
    const float toolbarHeight=compact?64.f:32.f;
    const Rect strip = content.takeTop(toolbarHeight);
    g().dl().gradient(strip, t.panelLight, t.panel);
    g().dl().hline(strip.x, strip.right(), strip.bottom() - 1, t.border);
    float x = strip.x + 6;
    float y = strip.y + 4;
    const float h = 24;
    auto room = [&](float w) {return x + w <= strip.right() - 6;};
    // ----- tools
    struct Tool {Icon icon;const char *hint;};
    const Tool tools[] = {{Icon::Pencil, "Draw: click adds, drag moves, right edge resizes, right click deletes"},
                          {Icon::Brush, "Paint: drag to paint a run of notes"},
                          {Icon::Eraser, "Delete: click or drag over notes"},
                          {Icon::Select, "Select: drag a box (Ctrl in any tool)"}};
    for(int i = 0; i < 4; ++i) {
        gui::Gui::Scope scope(g(), std::uint64_t(i));
        if(g().iconButton("tool", tools[i].icon, {x, y, h, h}, rollTool_ == i, L(tools[i].hint)))rollTool_ = i;
        x += h + 1;
    }
    x += 6;
    g().separator({x, y, 1, h}, true);
    x += 7;
    // ----- snap
    if(g().iconButton("time-snap", Icon::Magnet, {x, y, h, h}, document_.timeSnap, L("Time snap (Alt bypasses)")))document_.timeSnap = !document_.timeSnap;
    x += h + 2;
    {
        static const int divisions[] = {4, 8, 12, 16, 24, 32, 48, 64};
        static const std::string labels[] = {"1/4", "1/8", "1/12", "1/16", "1/24", "1/32", "1/48", "1/64"};
        int index = int(std::find(std::begin(divisions), std::end(divisions), snapDivision_) - std::begin(divisions));
        if(index >= 8)index = 3;
        if(g().combo("grid", {x, y, 64, h}, index, std::span<const std::string>(labels), true, L("Time grid")))snapDivision_ = divisions[index];
        x += 68;
    }
    {
        bool pitchSnap = document_.pitchSnap;
        if(g().toggle(L("Pitch snap"), {x, y, 92, h}, pitchSnap, true, L("Snap pitch to the tuning grid (Alt bypasses)")))document_.pitchSnap = pitchSnap;
        x += 98;
    }
    g().separator({x, y, 1, h}, true);
    x += 7;
    // ----- pattern and channel
    if(compact){x=strip.x+6;y+=32;}
    if(room(130)) {
        if(g().beginCombo("pattern", {x, y, 124, h}, document_.patterns[patternIndex_].name, 200, true, L("Pattern"))) {
            for(std::size_t i = 0; i < document_.patterns.size(); ++i) {
                const bool used = std::any_of(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {
                    return c.patternId == document_.patterns[i].id && (c.channelId.empty() || c.channelId == channel.id);
                });
                if(!used && i != patternIndex_)continue;
                gui::Gui::Scope scope(g(), std::uint64_t(i));
                if(g().selectable(document_.patterns[i].name, g().menuRow(22), i == patternIndex_, true, Icon::PianoRoll)) {
                    patternIndex_ = i;selected_.clear();noteSelection_.clear();
                    g().closePopup();
                }
            }
            g().endCombo();
        }
        x += 128;
    }
    if(room(150)) {
        const Rect box{x, y, 146, h};
        if(g().beginCombo("channel", box, channel.name, 220, true, L("Instrument track"))) {
            for(std::size_t i = 0; i < document_.channels.size(); ++i) {
                gui::Gui::Scope scope(g(), std::uint64_t(i));
                if(g().selectable(document_.channels[i].name, g().menuRow(22), i == channelIndex_)) {
                    selectChannel(i);
                    g().closePopup();
                }
            }
            g().endCombo();
        }
        rollInstrumentDropRect_ = box.intersect(content);
        if(assetDropTarget(box,channelIndex_)){g().endWindow();return;}
        x += 152;
    }
    // ----- note operations
    struct Action {const char *key;Icon icon;const char *hint;int id;bool enabled;};
    const Action actions[] = {
        {"quantize", Icon::Quantize, "Quantize selected (Ctrl+Q)", 0, true},
        {"transpose", Icon::Transpose, "Transpose selected", 1, true},
        {"velocity", Icon::Velocity, "Adjust selected velocity", 2, true},
        {"time", Icon::TimeStretch, "Transform selected time", 3, true},
        {"repeat", Icon::Duplicate, "Ctrl+D: repeat current-track selection after its end; exact timing and pitch are preserved.", 4, true},
        {"expression", Icon::Expression, "Note expression curves", 5, selectedNote() != nullptr},
        {"midi-events", Icon::Midi, "MIDI event editor", 9, true},
        {"inspector", Icon::Info, "Note properties", 6, true},
        {"tuning", Icon::Tuning, "Tuning scale", 7, true},
        {"frequency", Icon::Frequency, "Frequency view", 8, true},
    };
    const auto invokeAction=[&](int action){
        switch(action){
        case 0: openQuantize();break;
        case 1: transposeSemitones_=0;transposeCents_=0;transposeOpen_=true;break;
        case 2: velocityAdjustMode_=0;velocityAdjustPercent_=75;velocityAdjustOpen_=true;break;
        case 3: noteTimeOpen_=true;break;
        case 4: duplicateSelectedNotes();break;
        case 5: expressionEditorOpen_=true;break;
        case 6: noteInspectorOpen_=!noteInspectorOpen_;break;
        case 7: tuningOpen_=!tuningOpen_;break;
        case 9: midiEventsOpen_=!midiEventsOpen_;break;
        default: frequency_=!frequency_;break;
        }
    };
    if(room(12)) {g().separator({x, y, 1, h}, true);x += 7;}
    for(const auto &action : actions) {
        if(!room(h + 34))break;
        const bool on = (action.id == 6 && noteInspectorOpen_) || (action.id == 7 && tuningOpen_) || (action.id == 8 && frequency_) || (action.id == 9 && midiEventsOpen_);
        if(g().iconButton(action.key, action.icon, {x, y, h, h}, on, L(action.hint), action.enabled)) {
            invokeAction(action.id);
        }
        x += h + 1;
    }
    // ----- view menu (always at the right edge)
    const Rect menuButton{strip.right() - 6 - h, strip.y+4, h, h};
    if(g().iconButton("view", Icon::Menu, menuButton, g().isPopupOpen("roll-view"), L("View and selection")))g().togglePopup("roll-view");
    if(g().beginPopup("roll-view", menuButton, 290, 0, gui::Side::Below)) {
        if(g().beginMenu(L("Note operations"),true,340)){
            for(const auto &action:actions)if(g().menuItem(L(action.id==4?"Repeat selection":action.hint),{},false,action.enabled,action.icon))invokeAction(action.id);
            g().endMenu();
        }
        g().menuSeparator();
        auto &notes = document_.patterns[patternIndex_].notes;
        auto selectWhere = [&](auto predicate) {
            noteSelection_.clear();
            for(const auto &note : notes)
                if(note.channelId == channel.id && predicate(note))noteSelection_.insert(note.id);
            selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        };
        g().menuLabel(L("Selection"));
        if(g().menuItem(L("Select current track"), "Ctrl+A"))selectWhere([](const Note &) {return true;});
        if(g().menuItem(L("Invert current track"), "Ctrl+I")) {
            const auto old = effectiveNoteSelection();
            selectWhere([&](const Note &note) {return !old.contains(note.id);});
        }
        if(g().menuItem(L("Clear selection"), "Esc")) {noteSelection_.clear();selected_.clear();}
        g().menuSeparator();
        g().menuLabel(L("View"));
        if(g().menuItem(L("Note labels"), {}, showNoteLabels_))showNoteLabels_ = !showNoteLabels_;
        if(g().menuItem(L("Use flats"), {}, flatNames_))flatNames_ = !flatNames_;
        if(g().menuItem(L("Harmonics"), {}, harmonics_))harmonics_ = !harmonics_;
        {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Root Hz"), t.menuText);
            g().number("harmonic-root", {row.x + 150, row.y + 2, row.w - 158, 22}, harmonicRoot_, .01, 20000, .1, "%.2f", harmonics_);
        }
        {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Beat width"), t.menuText);
            g().slider("beat-width", {row.x + 150, row.y + 4, row.w - 158, 18}, beatWidth_, 30.f, 260.f, "%.0f");
        }
        const auto editedClip = std::find_if(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {return c.patternId == document_.patterns[patternIndex_].id;});
        if(editedClip != document_.clips.end()) {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Clip beats"), t.menuText);
            double length = editedClip->length.value();
            if(g().number("clip-beats", {row.x + 150, row.y + 2, row.w - 158, 22}, length, .25, 100000, .25, "%.2f"))editedClip->length = Beat::fromDouble(length);
        }
        g().menuSeparator();
        g().menuLabel(L("Roll edit shortcuts"));
        g().menuLabel(L("Ctrl+C copy | Ctrl+X cut | Ctrl+V paste | Ctrl+D repeat"));
        g().menuLabel(L("Ctrl+Shift+V paste at playback cursor"));
        g().menuLabel(L("Home: return cursor and view to start"));
        g().menuLabel(L("End: stop and locate arrangement end"));
        g().menuLabel(L("Up/Down semitone | Shift octave | Ctrl 1 cent"));
        g().menuLabel(L("Wheel scroll | Ctrl zoom | Alt key zoom | Shift pan"));
        g().endPopup();
    }
    if(!compact && menuButton.x - 120 > x) {
        const auto meter = meterAt(document_, seekBeat_);
        char info[64];
        std::snprintf(info, sizeof(info), "%d/%d  |  %.2f", meter.numerator, meter.denominator, seekBeat_);
        g().label({menuButton.x - 124, y, 118, h}, info, t.textDim, t.smallFont, gui::Align::Right);
    }
    rollEditor(content.cutTop(toolbarHeight));
    g().endWindow();
}

void AppShell::rollEditor(Rect area) {
    const auto &t = g().theme();
    auto &pattern = document_.patterns[patternIndex_];
    auto &notes = pattern.notes;
    const auto *pitchGrid = pattern.pitchGrid ? &*pattern.pitchGrid : nullptr;
    const auto &scale = pitchGrid ? pitchGrid->scale : document_.tuning;
    const auto edo = pitchGrid ? pitchGrid->edo : document_.edo;
    const auto channelId = document_.channels[channelIndex_].id;
    const float keyboard = 70, ruler = 22, laneH = std::clamp(area.h * .2f, 48.f, 90.f);
    const Rect rulerRect{area.x + keyboard, area.y, area.w - keyboard, ruler};
    const Rect keys{area.x, area.y + ruler, keyboard, std::max(16.f, area.h - ruler - laneH - 4)};
    const Rect grid{area.x + keyboard, keys.y, area.w - keyboard, keys.h};
    const Rect laneLabel{area.x, grid.bottom() + 4, keyboard, laneH};
    const Rect lane{grid.x, grid.bottom() + 4, grid.w, laneH};
    const bool overEditor = g().hoverable(Rect{area.x, grid.y, area.w, grid.h + 4 + laneH}) || g().hoverable(rulerRect);
    rollDropRect_ = area;
    if(assetDropTarget(grid,channelIndex_))return;
    auto &dl = g().dl();
    if(highMidi_ < lowMidi_ + 6)highMidi_ = lowMidi_ + 6;
    const float height = grid.h, width = grid.w;
    // Keep the gesture until release, even when the pointer leaves the roll.
    if(rollPanning_) {
        const auto delta = g().mouseDelta();
        firstBeat_ = std::max(0.f, firstBeat_ - delta.x / beatWidth_);
        const float span = highMidi_ - lowMidi_;
        lowMidi_ = std::clamp(lowMidi_ + delta.y / height * span, 12.f, 143.f - span);
        highMidi_ = lowMidi_ + span;
    } else if(overEditor && g().pressed(2) && g().down(2) && !g().anyActive()) {
        rollPanning_ = true;
    }
    auto yOf = [&](double hz) {
        const double midi = 69 + 12 * std::log2(hz / document_.referenceHz);
        return grid.y + float((highMidi_ - midi) / (highMidi_ - lowMidi_)) * height;
    };
    auto xOf = [&](double beat) {return grid.x + float(beat - firstBeat_) * beatWidth_;};
    auto freqAt = [&](float py) {
        const double midi = highMidi_ - (py - grid.y) / height * (highMidi_ - lowMidi_);
        return document_.referenceHz * std::exp2((midi - 69) / 12);
    };
    auto keyForHz = [&](double hz) {return int(std::round(69 + 12 * std::log2(hz / document_.referenceHz)));};
    auto keyAt = [&](float py) {return keyForHz(freqAt(py));};
    auto auditionNote = [&](double hz) {
        if (keyboardId_ && keyboardHz_ == hz) return;
        keyboardOn(hz);
        activeKey_ = keyboardId_ ? keyForHz(hz) : -1;
    };
    auto snapBeat = [&](double b) {
        b = std::max(0.0, b);
        return document_.timeSnap && !g().alt() ? std::round(b * snapDivision_ / 4) * 4 / snapDivision_ : b;
    };
    auto snapHz = [&](double hz) {return document_.pitchSnap && !g().alt() ? tuningSnap(hz, document_, pitchGrid) : hz;};
    const auto mouse = g().mouse();

    // ----- background rows and keyboard
    dl.fill(area, t.gridBg);
    static const char *sharpNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char *flatNames[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    const auto names = flatNames_ ? flatNames : sharpNames;
    dl.pushClip({area.x, grid.y, area.w, grid.h});
    for(int key = int(std::floor(lowMidi_)); key <= int(std::ceil(highMidi_)); ++key) {
        const float bottom = yOf(document_.referenceHz * std::exp2((key - 69 - .5) / 12.0));
        const float top = yOf(document_.referenceHz * std::exp2((key - 69 + .5) / 12.0));
        const bool black = blackKey(key);
        const int pc = ((key % 12) + 12) % 12;
        dl.fill({grid.x, top, width, bottom - top}, black ? t.gridRowBlack : t.gridRowWhite);
        dl.hline(grid.x, grid.right(), std::floor(bottom), pc == 0 ? t.gridOctave : t.gridStep);
        // Keyboard: white keys full width, black keys shortened, FL style.
        const bool down = key == activeKey_;
        if(black) {
            dl.fill({keys.x, top, keys.w, bottom - top}, t.keyWhite);
            dl.roundFill({keys.x, top, keys.w * .62f, bottom - top}, 1.5f, down ? t.keyBlackDown : t.keyBlack);
        } else {
            dl.fill({keys.x, top, keys.w, bottom - top}, down ? t.keyWhiteDown : t.keyWhite);
        }
        dl.hline(keys.x, keys.right(), std::floor(bottom), pc == 0 || pc == 5 ? t.keyEdge : withAlpha(t.keyEdge, .45f));
        if(bottom - top > 8 && (!black || frequency_)) {
            char label[32];
            if(frequency_)std::snprintf(label, sizeof(label), "%.1f", document_.referenceHz * std::exp2((key - 69) / 12.0));
            else std::snprintf(label, sizeof(label), "%s%d", names[pc], key / 12 - 1);
            const int size = int(std::clamp(bottom - top - 2, 8.f, float(t.smallFont)));
            dl.textIn(g().font(), {keys.x + 4, top, keys.w - 8, bottom - top}, label, pc == 0 ? t.textOnAccent : t.keyLabel, size, gui::Align::Right);
        }
    }
    dl.vline(keys.right() - 1, keys.y, keys.bottom(), t.border);
    dl.popClip();
    dl.pushClip(grid);
    if(document_.pitchSnap && !(scale.mode == "edo" && edo == 12 &&
                               std::remainder(scale.rootCents, 100.) == 0.))
        for(const auto hz : tuningGrid(document_, document_.referenceHz * std::exp2((lowMidi_ - 69) / 12),
                                       document_.referenceHz * std::exp2((highMidi_ - 69) / 12), pitchGrid))
            dl.hline(grid.x, grid.right(), std::floor(yOf(hz)), t.gridTuning);
    // ----- time grid
    const double endBeat = firstBeat_ + width / beatWidth_;
    double step = 4. / snapDivision_;
    if(step * beatWidth_ < 6)step = std::max(step, 1.);
    for(double at = std::floor(firstBeat_ / step) * step; at <= endBeat; at += step)dl.vline(std::floor(xOf(at)), grid.y, grid.bottom(), t.gridStep);
    struct BarLabel {float x;int bar;};
    std::vector<BarLabel> bars;
    {
        double bar = meterAt(document_, firstBeat_).barStart;
        for(int n = 0; n < 2000 && bar <= endBeat; ++n) {
            const auto meter = meterAt(document_, bar + 1e-8);
            double next = bar + meter.numerator * 4. / meter.denominator;
            for(const auto &mark : document_.markers)
                if(mark.type == "meter" && mark.at.value() > bar + 1e-7 && mark.at.value() < next)next = mark.at.value();
            for(int beat = 0; beat < meter.numerator; ++beat) {
                const double at = bar + beat * 4. / meter.denominator;
                if(at >= next)break;
                dl.vline(std::floor(xOf(at)), grid.y, grid.bottom(), beat == 0 ? t.gridBar : t.gridBeat);
            }
            bars.push_back({xOf(bar), meter.bar});
            bar = next;
        }
    }
    if(harmonics_ && std::isfinite(harmonicRoot_) && harmonicRoot_ > 0) {
        const int count = int(std::min(512.0, std::floor(freqAt(grid.y) / harmonicRoot_)));
        for(int k = 1; k <= count; ++k) {
            const float py = yOf(k * harmonicRoot_);
            if(py < grid.y || py > grid.bottom())continue;
            dl.hline(grid.x, grid.right(), py, withAlpha(t.yellow, .6f));
            char label[48];
            std::snprintf(label, sizeof(label), "H%d %.2f Hz", k, k * harmonicRoot_);
            dl.text(g().font(), grid.x + 6, py - 13, label, withAlpha(t.yellow, .85f), t.smallFont);
        }
    }
    // ----- notes
    rollTimeIndex_.sync(notes);
    const auto visibleNotes=rollTimeIndex_.query(double(firstBeat_)-6./beatWidth_,double(firstBeat_)+(grid.w+6)/beatWidth_);
    const float noteHalf = std::clamp(height / (highMidi_ - lowMidi_) * .45f, 4.f, 10.f);
    int hit = -1;
    float nearest = 9;
    static thread_local PitchLabelCache labels;
    for(const auto i : visibleNotes) {
        const auto &n = notes[i];
        const float left = xOf(n.start.value()), right = xOf(n.start.value() + n.duration.value());
        if(right < grid.x || left > grid.right())continue;
        const double noteHz = n.pitch.hz(document_.referenceHz);
        const float py = yOf(noteHz);
        if(py < grid.y - noteHalf || py > grid.bottom() + noteHalf)continue;
        const bool ghost = n.channelId != channelId;
        const bool selected = !ghost && (n.id == selected_ || noteSelection_.contains(n.id));
        const Rect r{left, std::round(py - noteHalf), std::max(3.f, right - left - 1), std::round(noteHalf * 2)};
        if(ghost) {
            dl.roundFill(r, 2, t.noteGhost);
        } else {
            const float v = float(std::clamp(n.velocity, 0., 1.));
            const Rgba body = selected ? t.noteSelected : gui::mix(gui::darken(t.note, .35f), t.note, .35f + .65f * v);
            dl.roundGradient(r, 2, selected ? t.noteSelectedTop : gui::lighten(body, .15f), body);
            dl.roundStroke(r, 2, selected ? t.noteSelectedBorder : t.noteBorder);
        }
        if(n.glideCents != 0) {
            const float tx = xOf(n.start.value() + std::min(n.glideBeats, n.duration.value()));
            const float ty = yOf(noteHz * std::exp2(n.glideCents / 1200));
            dl.line({left, py}, {tx, ty}, withAlpha(t.accent, ghost ? .4f : .95f), 2);
            dl.circle({tx, ty}, 3, withAlpha(t.accent, ghost ? .4f : .95f));
        }
        if(showNoteLabels_ && r.w > 14 && r.h >= 9) {
            const auto &label=labels.get(noteHz,document_.referenceHz,flatNames_);
            const auto &text = frequency_ ? label.frequency : label.name;
            const int size = int(std::clamp(r.h - 2, 8.f, float(t.smallFont)));
            dl.pushClip(r.shrink(2, 0));
            dl.text(g().font(), r.x + 3, r.y + std::floor((r.h - float(g().font().lineHeight(size))) * .5f), text, ghost ? withAlpha(t.text, .5f) : t.noteText, size);
            dl.popClip();
        }
        if(!ghost && mouse.x >= left && mouse.x <= right && std::abs(mouse.y - py) <= nearest) {
            hit = int(i);
            nearest = std::abs(mouse.y - py);
        }
    }
    // ----- playhead and selection box
    const double cursorBeat = playbackBeat();
    const float cursorX = xOf(cursorBeat);
    const float anchorX = xOf(playbackAnchor_.value_or(cursorBeat));
    if(std::abs(anchorX-cursorX)>1)
        dl.vline(anchorX, grid.y, grid.bottom(), withAlpha(t.playhead, .55f));
    dl.vline(cursorX, grid.y, grid.bottom(), playing_ ? t.playhead : withAlpha(t.playhead, .55f), playing_ ? 2.f : 1.f);
    if(selecting_) {
        const Rect box{std::min(selectX_, mouse.x), std::min(selectY_, mouse.y), std::abs(mouse.x - selectX_), std::abs(mouse.y - selectY_)};
        dl.fill(box, t.selection);
        dl.stroke(box, t.selectionBorder);
    }
    dl.popClip();
    if(recordingPunchEnabled_)drawPunchRange(dl, {grid.x, area.y}, width, ruler + height, ruler, firstBeat_, beatWidth_, punchInBeat_, punchOutBeat_);

    // ----- ruler
    dl.gradient(rulerRect, t.rulerTop, t.rulerBottom);
    dl.fill({area.x, area.y, keyboard, ruler}, t.panelDark);
    dl.hline(area.x, area.right(), rulerRect.bottom() - 1, t.border);
    dl.pushClip(rulerRect);
    for(const auto &bar : bars) {
        char label[16];
        std::snprintf(label, sizeof(label), "%d", bar.bar);
        dl.vline(std::floor(bar.x), rulerRect.y + 12, rulerRect.bottom(), t.rulerText);
        dl.text(g().font(), bar.x + 4, rulerRect.y + 3, label, t.rulerText, t.smallFont);
    }
    dl.triangle({anchorX - 6, rulerRect.bottom() - 10}, {anchorX + 6, rulerRect.bottom() - 10}, {anchorX, rulerRect.bottom() - 2}, t.playhead);
    dl.popClip();
    {
        const auto press = g().behavior(g().id("roll-ruler"), rulerRect);
        if(press.hovered)g().hint(L("Click or drag to move the playback cursor"));
        if(press.held && (press.pressed || g().mouseDelta().x != 0))
            try {setPlaybackCursor(std::max(0.0, snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_)));} catch(const std::exception &e) {status_ = e.what();}
    }

    // ----- velocity lane
    dl.fill(lane, t.panelInset);
    dl.fill(laneLabel, t.panelDark);
    dl.hline(area.x, area.right(), lane.y - 2, t.border, 2);
    g().label({laneLabel.x + 6, laneLabel.y + 4, laneLabel.w - 8, 16}, L("Velocity"), t.textDim, t.smallFont);
    dl.pushClip(lane);
    for(int q = 1; q < 4; ++q)dl.hline(lane.x, lane.right(), std::floor(lane.bottom() - 4 - (lane.h - 10) * q / 4.f), t.gridStep);
    for(const auto index : visibleNotes) {
        const auto &note=notes[index];
        const float px = xOf(note.start.value());
        if(px < lane.x - 6 || px > lane.right())continue;
        const bool mine = note.channelId == channelId;
        const bool selected = mine && (note.id == selected_ || noteSelection_.contains(note.id));
        const float bottom = lane.bottom() - 4, top = bottom - float(std::clamp(note.velocity, 0., 1.)) * (lane.h - 10);
        const Rgba color = !mine ? t.noteGhost : selected ? t.noteSelected : t.note;
        dl.fill({px, top, 2, bottom - top}, color);
        dl.circle({px + 1, top}, 3.5f, color);
    }
    dl.popClip();

    // ================================================================ input
    const auto laneButton = g().behavior(g().id("roll-velocity"), lane);
    if(laneButton.pressed) {
        velocityBefore_ = document_;
        velocityDragging_ = true;
    }
    if(velocityDragging_) {
        if(g().down(0)) {
            // Conservative float-coordinate margin; keep the exact original
            // pixel predicate below as the final authority at the boundaries.
            const double pointerBeat=firstBeat_+(double(mouse.x)-grid.x)/beatWidth_;
            const double margin=(9+std::abs(double(mouse.x)-grid.x)*1e-5)/beatWidth_;
            for(const auto index : rollTimeIndex_.queryStarts(pointerBeat-margin,pointerBeat+margin)) {
                auto &note=notes[index];
                if(note.channelId == channelId && std::abs(xOf(note.start.value()) - mouse.x) < 8)
                    note.velocity = std::clamp(double(lane.bottom() - 4 - mouse.y) / (lane.h - 10), .01, 1.);
            }
        } else finishRollVelocityDrag();
    }
    if(laneButton.hovered)g().hint(L("Drag to set the velocity of notes under the pointer"));

    // Keyboard audition.
    const auto keyButton = g().behavior(g().id("roll-keys"), keys);
    if(keyButton.pressed)auditionKey(keyAt(mouse.y));
    else if(keyButton.held && activeKey_ >= 0 && keyAt(mouse.y) != activeKey_)auditionKey(keyAt(mouse.y));
    if(keyboardId_ && !keyButton.held && !g().down(0))keyboardOff();
    if(keyButton.hovered)g().hint(L("Click keys to audition the current instrument"));

    const auto press = g().behavior(g().id("roll-grid"), grid);
    const bool inside = press.hovered;
    const bool tool = !g().ctrl();
    if(inside && hit >= 0) {
        const auto &n = notes[std::size_t(hit)];
        const bool edge = mouse.x >= xOf(n.start.value() + n.duration.value()) - 8;
        g().setCursor(rollTool_ == 2 ? gui::Cursor::NotAllowed : edge ? gui::Cursor::ResizeH : gui::Cursor::Move);
        const auto text = describePitch(n.pitch.hz(document_.referenceHz), document_.referenceHz, flatNames_);
        char detail[96];
        std::snprintf(detail, sizeof(detail), "%s  |  %.6f Hz  |  %.0f%%", text.name.c_str(), n.pitch.hz(document_.referenceHz), n.velocity * 100);
        g().hint(detail);
    } else if(inside)g().setCursor(rollTool_ == 3 || g().ctrl() ? gui::Cursor::Crosshair : gui::Cursor::Arrow);

    // Deleting: right button in any tool, left button with the delete tool.
    const bool eraseButton = (press.held && rollTool_ == 2 && tool) || (inside && g().down(1));
    if(!erasing_ && eraseButton && (press.pressed || g().pressed(1))) {
        eraseBefore_ = document_;
        erasing_ = true;
    }
    if(erasing_) {
        if(hit >= 0 && (g().down(0) || g().down(1))) {
            if(notes[std::size_t(hit)].id == selected_)selected_.clear();
            noteSelection_.erase(notes[std::size_t(hit)].id);
            notes.erase(notes.begin() + hit);
            hit = -1;
        }
        if(!g().down(0) && !g().down(1))finishRollErase();
    }
    // Box selection.
    if(press.pressed && !erasing_ && (rollTool_ == 3 || (g().ctrl() && hit < 0))) {
        selecting_ = true;
        selectX_ = mouse.x;
        selectY_ = mouse.y;
        if(!g().shift()) {noteSelection_.clear();selected_.clear();}
    }
    if(selecting_) {
        const float left = std::min(selectX_, mouse.x), right = std::max(selectX_, mouse.x), top = std::min(selectY_, mouse.y), bottom = std::max(selectY_, mouse.y);
        if(!g().shift())noteSelection_.clear();
        for(const auto &note : notes) {
            if(note.channelId != channelId)continue;
            const float py = yOf(note.pitch.hz(document_.referenceHz));
            if(xOf(note.start.value()) <= right && xOf(note.start.value() + note.duration.value()) >= left && py >= top && py <= bottom)noteSelection_.insert(note.id);
        }
        if(!g().down(0)) {
            selecting_ = false;
            if(!noteSelection_.empty())selected_ = *noteSelection_.begin();
        }
    }
    // Drawing, moving and resizing.
    if(press.pressed && !erasing_ && !selecting_ && (rollTool_ == 0 || rollTool_ == 1 || (g().ctrl() && hit >= 0))) {
        dragBefore_ = document_;
        if(hit < 0) {
            Note n{newId(), Beat::fromDouble(snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_)), Beat::fromDouble(lastNoteLength_),
                   Pitch{PitchBinding::AbsoluteHz, snapHz(freqAt(mouse.y)), {}}, .75, channelId};
            notes.push_back(n);
            hit = int(notes.size() - 1);
            painting_ = rollTool_ == 1;
            paintNext_ = n.start.value() + lastNoteLength_;
        } else if(g().ctrl()) {
            auto copy = notes[std::size_t(hit)];
            copy.id = newId();
            notes.push_back(copy);
            hit = int(notes.size() - 1);
        }
        auto &n = notes[std::size_t(hit)];
        if(!noteSelection_.contains(n.id))noteSelection_.clear();
        noteSelection_.insert(n.id);
        selected_ = n.id;
        dragStart_ = n.start;
        dragDuration_ = n.duration;
        dragHz_ = n.pitch.hz(document_.referenceHz);
        dragX_ = mouse.x;
        dragY_ = mouse.y;
        resizing_ = !painting_ && mouse.x >= xOf(n.start.value() + n.duration.value()) - 8;
        dragging_ = true;
        auditionNote(dragHz_);
    }
    if(press.doubleClicked && hit >= 0 && rollTool_ == 0)noteInspectorOpen_ = true;
    if(dragging_ && painting_ && g().down(0)) {
        // Paint a run: each time the pointer passes the next slot, add a note there.
        const double at = snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_);
        while(paintNext_ <= at + 1e-9 && notes.size() < 100000) {
            Note n{newId(), Beat::fromDouble(paintNext_), Beat::fromDouble(lastNoteLength_), Pitch{PitchBinding::AbsoluteHz, snapHz(freqAt(mouse.y)), {}}, .75, channelId};
            notes.push_back(n);
            noteSelection_.insert(n.id);
            paintNext_ += lastNoteLength_;
        }
    } else if(dragging_ && g().down(0) && (std::abs(mouse.x - dragX_) >= 2 || std::abs(mouse.y - dragY_) >= 2)) {
        if(selectedNote()) {
            const double delta = (mouse.x - dragX_) / beatWidth_;
            double moved = snapBeat(dragStart_.value() + delta) - dragStart_.value();
            double minStart = dragStart_.value();
            std::unordered_map<std::string, const Note *> sources;
            sources.reserve(noteSelection_.size());
            for(const auto &original : dragBefore_.patterns[patternIndex_].notes)
                if(original.channelId == channelId && noteSelection_.contains(original.id)) {
                    minStart = std::min(minStart, original.start.value());
                    sources.emplace(original.id, &original);
                }
            moved = std::max(-minStart, moved);
            const bool pitchMoved = std::abs(mouse.y - dragY_) >= 2.f;
            const double target = pitchMoved ? snapHz(dragHz_ * std::exp2(-(mouse.y - dragY_) / height * (highMidi_ - lowMidi_) / 12)) : dragHz_;
            const double ratio = target / dragHz_;
            for(auto &note : notes) {
                if(note.channelId != channelId || !noteSelection_.contains(note.id))continue;
                const auto found = sources.find(note.id);
                const Note *source = found == sources.end() ? nullptr : found->second;
                if(!source && note.id != selected_)continue;
                const double start = source ? source->start.value() : dragStart_.value();
                const double duration = source ? source->duration.value() : dragDuration_.value();
                const double hz = source ? source->pitch.hz(document_.referenceHz) : dragHz_;
                if(resizing_)note.duration = Beat::fromDouble(std::max(.0625, snapBeat(duration + delta)));
                else {
                    note.start = Beat::fromDouble(std::max(0., start + moved));
                    if(pitchMoved) {
                        note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? hz * ratio : std::log2(hz * ratio / document_.referenceHz);
                        note.pitch.exactRatio.reset();
                    } else if(source)note.pitch = source->pitch;
                    else note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? hz : std::log2(hz / document_.referenceHz);
                }
            }
            if(!resizing_)auditionNote(target);
        }
    }
    if(dragging_ && !g().down(0))finishRollNoteDrag();

    // ----- wheel: scroll pitch, Ctrl zoom time, Alt zoom pitch, Shift pan time
    if(overEditor && g().wheel().y != 0) {
        const float wheel = g().wheel().y;
        if(g().alt()) {
            double span = highMidi_ - lowMidi_;
            const double ratio = std::clamp(double(mouse.y - grid.y) / height, 0.0, 1.0);
            const double anchor = highMidi_ - ratio * span;
            span = std::clamp(span * std::pow(1.15, -wheel), 2.0, 131.0);
            double high = anchor + ratio * span, low = high - span;
            if(low < 12) {high += 12 - low;low = 12;}
            if(high > 143) {low -= high - 143;high = 143;}
            lowMidi_ = float(low);
            highMidi_ = float(high);
        } else if(g().ctrl()) {
            const double anchor = firstBeat_ + (mouse.x - grid.x) / beatWidth_;
            beatWidth_ = std::clamp(beatWidth_ * float(std::pow(1.12, wheel)), 12.f, 400.f);
            firstBeat_ = float(std::max(0.0, anchor - (mouse.x - grid.x) / beatWidth_));
        } else if(g().shift()) {
            firstBeat_ = std::max(0.f, firstBeat_ - wheel * 40 / beatWidth_ * 4);
        } else {
            const float span = highMidi_ - lowMidi_;
            lowMidi_ = std::clamp(lowMidi_ + wheel * 3, 12.f, 143.f - span);
            highMidi_ = lowMidi_ + span;
        }
        g().consumeWheel();
    }
    if(overEditor && g().wheel().x != 0) {
        firstBeat_ = std::max(0.f, firstBeat_ + g().wheel().x * 40 / beatWidth_ * 4);
        g().consumeWheel();
    }

    // ----- keyboard shortcuts while the pointer is over the roll
    if(!overEditor || g().keyboardCaptured() || g().modalOpen() || dragging_ || selecting_ || velocityDragging_ || rangeDragging_)return;
    if(g().key(Key::D, gui::ModCtrl, false))duplicateSelectedNotes();
    int direction = 0;
    double cents = 100;
    if(g().key(Key::Up))direction = 1;
    else if(g().key(Key::Down))direction = -1;
    else if(g().key(Key::Up, gui::ModShift)) {direction = 1;cents = 1200;}
    else if(g().key(Key::Down, gui::ModShift)) {direction = -1;cents = 1200;}
    else if(g().key(Key::Up, gui::ModCtrl)) {direction = 1;cents = 1;}
    else if(g().key(Key::Down, gui::ModCtrl)) {direction = -1;cents = 1;}
    if(direction) {
        try {
            auto next = document_;
            const auto count = transposeNotes(next.patterns[patternIndex_], effectiveNoteSelection(), channelId, direction * cents, document_.referenceHz);
            validate(next);
            if(count)document_.patterns[patternIndex_] = std::move(next.patterns[patternIndex_]);
        } catch(const std::exception &e) {status_ = e.what();}
    }
    if(g().key(Key::Home, gui::ModNone, false)) {
        try {setPlaybackCursor(0);firstBeat_ = 0;} catch(const std::exception &e) {status_ = e.what();}
    }
    if(g().key(Key::End, gui::ModNone, false)) {
        double end = 8;
        for(const auto &clip : document_.clips)end = std::max(end, clip.start.value() + clip.length.value());
        stop();
        setPlaybackCursor(end);
        firstBeat_ = float(std::max(0., end - width / beatWidth_ * .8));
    }
    if(g().key(Key::Q, gui::ModCtrl, false))openQuantize();
    if(g().key(Key::A, gui::ModCtrl, false)) {
        noteSelection_.clear();
        for(const auto &note : notes)
            if(note.channelId == channelId)noteSelection_.insert(note.id);
        selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
    }
    if(g().key(Key::I, gui::ModCtrl, false)) {
        const auto old = effectiveNoteSelection();
        noteSelection_.clear();
        for(const auto &note : notes)
            if(note.channelId == channelId && !old.contains(note.id))noteSelection_.insert(note.id);
        selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
    }
    if(g().key(Key::Escape, gui::ModNone, false)) {noteSelection_.clear();selected_.clear();}
    const bool copy = g().key(Key::C, gui::ModCtrl, false), cut = !copy && g().key(Key::X, gui::ModCtrl, false);
    if(copy || cut) {
        const auto selection = effectiveNoteSelection();
        std::vector<Note> copied;
        for(const auto &note : notes)
            if(note.channelId == channelId && selection.contains(note.id))copied.push_back(note);
        if(!cut || !copied.empty())noteClipboard_ = std::move(copied);
        if(cut && !noteClipboard_.empty()) {
            std::unordered_set<std::string> ids;
            for(const auto &note : noteClipboard_)ids.insert(note.id);
            std::erase_if(notes, [&](const auto &note) {return note.channelId == channelId && ids.contains(note.id);});
            noteSelection_.clear();
            selected_.clear();
        }
    }
    const bool paste = g().key(Key::V, gui::ModCtrl), pasteAtCursor = !paste && g().key(Key::V, gui::ModCtrl | gui::ModShift);
    if((paste || pasteAtCursor) && !noteClipboard_.empty()) {
        try {
            auto next = document_;
            const auto at = pasteAtCursor ? playbackBeat() : snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_);
            const auto ids = pasteNotes(next.patterns[patternIndex_], noteClipboard_, channelId, Beat::fromDouble(at));
            validate(next);
            if(!ids.empty()) {
                document_.patterns[patternIndex_] = std::move(next.patterns[patternIndex_]);
                noteSelection_.clear();
                noteSelection_.insert(ids.begin(), ids.end());
                selected_ = ids.front();
            }
        } catch(const std::exception &e) {status_ = e.what();}
    }
    if(g().key(Key::Delete) || g().key(Key::Backspace)) {
        const auto selection = effectiveNoteSelection();
        std::erase_if(notes, [&](const auto &note) {return note.channelId == channelId && selection.contains(note.id);});
        noteSelection_.clear();
        selected_.clear();
    }
}

// ---------------------------------------------------------------- note inspector
void AppShell::noteInspectorPanel() {
    auto f = dialog("note-inspector", L("Note properties"), noteInspectorOpen_, 420);
    if(f)inspector(*f);
    endDialog("note-inspector", f);
}
void AppShell::inspector(Form &f) {
    const auto &t = g().theme();
    auto *n = selectedNote();
    if(!n) {
        f.dim(L("Select a note. Left click draws, right click deletes, drag moves, drag the right edge resizes. Alt bypasses both snaps."));
        return;
    }
    double hz = n->pitch.hz(document_.referenceHz), start = n->start.value(), length = n->duration.value(), velocity = n->velocity;
    bool edited = false;
    {
        const auto pitch = describePitch(hz, document_.referenceHz, flatNames_);
        const Rect lcd = f.row(40);
        char cents[48];
        std::snprintf(cents, sizeof(cents), L("%.3f cents from A4"), hzToCents(hz, document_.referenceHz));
        g().lcd({lcd.x, lcd.y, lcd.w * .45f, lcd.h}, pitch.name, t.accent, L("Pitch"));
        g().label({lcd.x + lcd.w * .45f + 10, lcd.y + 2, lcd.w * .55f - 10, 18}, cents, t.text);
        g().label({lcd.x + lcd.w * .45f + 10, lcd.y + 20, lcd.w * .55f - 10, 18}, pitch.frequency, t.textDim);
    }
    if(f.number(L("Frequency / Hz"), hz, 1e-6, 1e9, .01, "%.9f") && std::isfinite(hz) && hz > 0) {
        n->pitch.value = n->pitch.binding == PitchBinding::AbsoluteHz ? hz : std::log2(hz / document_.referenceHz);
        n->pitch.exactRatio.reset();
        edited = true;
    }
    if(f.number(L("Start / beats"), start, 0, 99999, .25, "%.6f")) {n->start = Beat::fromDouble(start);edited = true;}
    if(f.number(L("Length / beats"), length, 1e-6, 99999, .25, "%.6f")) {n->duration = Beat::fromDouble(length);edited = true;}
    if(f.slider(L("Velocity"), velocity, 0, 1, "%.2f")) {n->velocity = velocity;edited = true;}
    edited |= f.number(L("Glide cents"), n->glideCents, -9600, 9600, 1, "%.2f");
    edited |= f.number(L("Glide beats"), n->glideBeats, .001, 100000, .125, "%.3f");
    bool relative = n->pitch.binding == PitchBinding::RelativeToReference;
    if(f.checkbox(L("Follow project tuning"), relative)) {
        n->pitch.binding = relative ? PitchBinding::RelativeToReference : PitchBinding::AbsoluteHz;
        n->pitch.value = relative ? std::log2(hz / document_.referenceHz) : hz;
        edited = true;
    }
    if(edited)stop();
    if(hz >= 24000)f.warning(L("Above Nyquist at 48 kHz: stored, but not played."));
    f.spacing(4);
    if(f.button(L("Note expression curves")))expressionEditorOpen_ = true;
    f.sameLine();
    if(f.button(L("Delete note"), gui::ButtonStyle::Danger)) {
        auto &notes = document_.patterns[patternIndex_].notes;
        std::erase_if(notes, [&](const auto &x) {return x.id == selected_;});
        noteSelection_.erase(selected_);
        selected_.clear();
    }
}
} // namespace cw
