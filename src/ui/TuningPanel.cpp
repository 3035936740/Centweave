// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Tuning dialog: equal divisions, presets, Scala scale/mapping exchange, scale
// root and the degree table; plus the custom Scala text editor.
#include "core/ScalaExport.h"
#include "core/TuningPresets.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
namespace cw {
using gui::Rect;
static bool sameScaleForm(const TuningScale &scale, const TuningScale &form) {
    return scale.mode == form.mode && scale.name == form.name && scale.intervals == form.intervals;
}

void AppShell::tuningPanel() {
    auto f = dialog("tuning", L("Tuning scale"), tuningOpen_, 520);
    bool editingPattern = false;
    if(f) {
        auto &pattern = document_.patterns[patternIndex_];
        const auto projectScope = L("Project pitch grid");
        const auto patternScope = L("Pattern pitch grid");
        if(f->beginCombo(L("Pitch grid scope"), tuningPatternScope_ ? patternScope : projectScope)) {
            if(f->option(projectScope, !tuningPatternScope_))tuningPatternScope_ = false;
            if(f->option(patternScope, tuningPatternScope_))tuningPatternScope_ = true;
            f->endCombo();
        }
        if(tuningPatternScope_) {
            f->text(pattern.name);
            if(pattern.pitchGrid) {
                if(f->button(L("Use project grid for this pattern")))pattern.pitchGrid.reset();
            } else {
                f->dim(L("This pattern uses the project pitch grid."));
                if(f->button(L("Create pattern pitch grid"))) {
                    auto scale = document_.tuning.mode == "edo" ? TuningScale{} : document_.tuning;
                    scale.rootCents = document_.tuning.rootCents;
                    scale.keyboardMapping.reset();
                    pattern.pitchGrid = PatternPitchGrid{std::move(scale), document_.edo};
                }
            }
        }
        editingPattern = tuningPatternScope_ && pattern.pitchGrid.has_value();
    }
    if(f && (!tuningPatternScope_ || editingPattern)) {
        const auto &t = g().theme();
        auto &pattern = document_.patterns[patternIndex_];
        const std::string patternId = editingPattern ? pattern.id : std::string{};
        auto &tuning = editingPattern ? pattern.pitchGrid->scale : document_.tuning;
        auto &edo = editingPattern ? pattern.pitchGrid->edo : document_.edo;
        auto useScale = [&](TuningScale scale) {
            scale.rootCents = tuning.rootCents;
            tuning = std::move(scale);
        };
        f->heading(L("Tuning system"));
        const std::string current = tuning.mode == "edo" ? std::to_string(edo) + " EDO" : L(tuning.name.c_str());
        if(f->beginCombo(L("Scale"), current)) {
            if(f->option(L("Equal temperament"), tuning.mode == "edo")) {tuning.mode = "edo";tuning.keyboardMapping.reset();}
            if(f->option(L("Just intonation (5-limit)"), tuning.mode == "just"))useScale(justScale());
            for(const char *family : {"Historical temperaments", "Arabic Jins", "Arabic Maqam", "Indian Thaat", "Turkish Makam"}) {
                g().menuSeparator();
                g().menuLabel(L(family));
                for(const auto &preset : tuningPresets()) {
                    if(preset.family != family)continue;
                    gui::Gui::Scope scope(g(), preset.name);
                    const Rect row = g().menuRow(22);
                    if(g().selectable(L(preset.name.c_str()), row, sameScaleForm(tuning, preset.scale))) {
                        useScale(preset.scale);
                        g().closePopup();
                    }
                    if(g().hoverable(row))g().tooltip(L(preset.description.c_str()));
                }
            }
            f->endCombo();
        }
        if(tuning.mode == "edo")f->integer(L("Divisions per octave"), edo, 1, 4096);
        bool maqamForm = false;
        for(const auto &forms : maqamForms()) {
            if(tuning.name != forms.baseName && tuning.name != forms.alternate.name)continue;
            const auto base = std::ranges::find(tuningPresets(), forms.baseName, &TuningPreset::name);
            const bool alternate = sameScaleForm(tuning, forms.alternate);
            if(!alternate && (base == tuningPresets().end() || !sameScaleForm(tuning, base->scale)))continue;
            maqamForm = true;
            const auto first = L(forms.baseLabel.c_str());
            const auto second = L(forms.alternateLabel.c_str());
            if(f->beginCombo(L("Maqam form"), alternate ? second : first)) {
                if(f->option(first, !alternate) && alternate && base != tuningPresets().end())useScale(base->scale);
                if(f->option(second, alternate) && !alternate)useScale(forms.alternate);
                f->endCombo();
            }
            f->dim(L("24-EDO notation-based pitch grid."));
            break;
        }
        {
            static const std::vector<std::string> roots = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
            constexpr std::array modes{"Major", "Minor", "Dorian", "Phrygian", "Lydian", "Mixolydian", "Locrian"};
            const int semitone = int(std::floor(tuning.rootCents / 100. + .5));
            const int previousClass = ((semitone + 9) % 12 + 12) % 12;
            int rootClass = previousClass;
            double offset = tuning.rootCents - semitone * 100.;
            f->pushDisabled(bool(tuning.keyboardMapping));
            if(f->combo(L("Root note"), rootClass, roots))tuning.rootCents += (rootClass - previousClass) * 100.;
            if(f->number(L("Root offset cents"), offset, -50., 49.9999, .1, "%+.4f", "cent"))
                tuning.rootCents = (semitone + rootClass - previousClass) * 100. + offset;
            f->popDisabled();
            const bool namedMode = std::ranges::find(modes, tuning.name) != modes.end() && tuning.mode == "scala";
            if(f->beginCombo(L("Scale / mode"), namedMode ? L(tuning.name.c_str()) : L("All tuning degrees"))) {
                if(f->option(L("All tuning degrees"), !namedMode) && namedMode) {
                    tuning.mode = "edo";
                    tuning.keyboardMapping.reset();
                }
                for(const char *name : modes)
                    if(f->option(L(name), namedMode && tuning.name == name))useScale(modeScale(name, rootClass));
                f->endCombo();
            }
            const auto snapLabel = L(editingPattern ? "Pitch snap (project-wide)" : "Pitch snap");
            if(f->beginCombo(snapLabel, document_.pitchSnap ? L("Pitch snap") : L("No pitch snap"))) {
                if(f->option(L("No pitch snap"), !document_.pitchSnap))document_.pitchSnap = false;
                if(f->option(L("Snap pitch to the tuning grid (Alt bypasses)"), document_.pitchSnap))document_.pitchSnap = true;
                f->endCombo();
            }
        }
        f->dim(L(editingPattern ? "This grid guides note editing in the selected pattern."
                               : "Preset changes affect the grid only; existing notes keep their pitch."));
        // ----- Scala exchange
        f->heading("Scala");
        if(f->button(L("Import Scala .scl"))) {
            requestFile(FileDialogKind::ScaleFile, [this, patternId](const std::filesystem::path &path) {
                try {importTuningFile(path, patternId);} catch(const std::exception &e) {status_ = L(e.what());}
            });
            endDialog("tuning", f);
            return;
        }
        f->sameLine();
        if(f->button(L("Edit custom scale"))) {
            try {
                scaleEditorText_ = serializeScala(tuning, edo);
                scaleEditorError_.clear();
                scaleEditorPatternId_ = patternId;
                scaleEditorOpen_ = true;
            } catch(const std::exception &e) {status_ = L(e.what());}
        }
        if(f->button(L("Copy Scala scale"))) {
            try {g().setClipboard(serializeScala(tuning, edo));status_ = L("Scala scale copied.");} catch(const std::exception &e) {status_ = L(e.what());}
        }
        f->sameLine();
        if(f->button(L("Export Scala .scl")))
            requestFile(FileDialogKind::ScaleExport, [this, patternId](const std::filesystem::path &path) {
                try {exportTuningFile(path, patternId);status_ = L("Scala scale exported.");} catch(const std::exception &e) {status_ = L(e.what());}
            });
        f->dim(L("SCL contains intervals only; root Hz, KBM and notes remain in the project."));
        if(!editingPattern) {
            f->pushDisabled(tuning.mode == "edo");
            if(f->button(L("Import Scala .kbm")))
                requestFile(FileDialogKind::KeyboardMappingFile, [this](const std::filesystem::path &path) {
                    try {importTuningFile(path);} catch(const std::exception &e) {status_ = L(e.what());}
                });
            f->popDisabled();
        }
        if(tuning.keyboardMapping) {
            const auto &m = *tuning.keyboardMapping;
            char text[160];
            std::snprintf(text, sizeof(text), L("KBM: keys %d-%d; reference key %d = %.4f Hz"), m.firstKey, m.lastKey, m.referenceKey, m.referenceHz);
            f->text(text);
            std::snprintf(text, sizeof(text), L("Map size %d; middle %d; formal period %d"), m.size, m.middleKey, m.formalOctave);
            f->text(text);
            f->dim(L("KBM frequency is absolute. Unmapped keys are silent; existing notes keep their Hz."));
            if(f->button(L("Copy Scala mapping"))) {
                try {g().setClipboard(serializeKeyboardMapping(m));status_ = L("Scala mapping copied.");} catch(const std::exception &e) {status_ = L(e.what());}
            }
            f->sameLine();
            if(f->button(L("Export Scala .kbm")))
                requestFile(FileDialogKind::KeyboardMappingExport, [this](const std::filesystem::path &path) {
                    try {exportTuningFile(path);status_ = L("Scala mapping exported.");} catch(const std::exception &e) {status_ = L(e.what());}
                });
            f->dim(L("Export the matching SCL too; KBM alone contains no scale intervals."));
            if(f->button(L("Remove keyboard mapping"), gui::ButtonStyle::Danger))tuning.keyboardMapping.reset();
        }
        // ----- scale root and degrees
        if(tuning.mode != "edo") {
            f->heading(tuning.name);
            double root = document_.referenceHz * std::exp2(tuning.rootCents / 1200);
            f->pushDisabled(bool(tuning.keyboardMapping));
            if(f->number(L("Scale root Hz"), root, 1e-3, 999999, .01, "%.4f", "Hz") && std::isfinite(root) && root > 0)
                tuning.rootCents = hzToCents(root, document_.referenceHz);
            if(f->button(L("Choose root note"))) {
                const double midi = 69 + tuning.rootCents / 100;
                const auto key = std::clamp(int(std::round(midi)), 12, 143);
                scaleRootClass_ = key % 12;
                scaleRootOctave_ = key / 12 - 1;
                scaleRootOffset_ = std::clamp((midi - key) * 100, -100., 100.);
                scaleRootOpen_ = !scaleRootOpen_ || scaleRootPatternId_ != patternId;
                scaleRootPatternId_ = patternId;
            }
            f->popDisabled();
            if(scaleRootOpen_ && scaleRootPatternId_ == patternId && !tuning.keyboardMapping) {
                const char *names[] = {"C", flatNames_ ? "Db" : "C#", "D", flatNames_ ? "Eb" : "D#", "E", "F", flatNames_ ? "Gb" : "F#", "G", flatNames_ ? "Ab" : "G#", "A", flatNames_ ? "Bb" : "A#", "B"};
                const std::vector<std::string> classes = {"C", "C# / Db", "D", "D# / Eb", "E", "F", "F# / Gb", "G", "G# / Ab", "A", "A# / Bb", "B"};
                f->indent(16);
                f->combo(L("Root note"), scaleRootClass_, classes);
                f->integer(L("Octave"), scaleRootOctave_, 0, 10);
                f->number(L("Root offset cents"), scaleRootOffset_, -100, 100, .1, "%.4f");
                const double cents = (12 * (scaleRootOctave_ + 1) + scaleRootClass_ - 69) * 100. + scaleRootOffset_;
                const double frequency = document_.referenceHz * std::exp2(cents / 1200);
                const bool valid = std::isfinite(frequency) && frequency > 0 && frequency < 1000000;
                char text[96];
                std::snprintf(text, sizeof(text), "%s%d %+.4f cent  |  %.6f Hz", names[scaleRootClass_], scaleRootOctave_, scaleRootOffset_, frequency);
                f->text(valid ? text : L("Enter a finite offset between -100 and +100 cents."), valid ? t.lcdText : t.red);
                f->dim(L("Changes the grid root; existing notes keep their pitch."));
                f->pushDisabled(!valid);
                if(f->button(L("Apply root"), gui::ButtonStyle::Accent)) {tuning.rootCents = cents;root = frequency;scaleRootOpen_ = false;}
                f->popDisabled();
                f->sameLine();
                if(f->button(L("Cancel")))scaleRootOpen_ = false;
                f->indent(-16);
            }
            if(!maqamForm) {
                for(const auto &preset : tuningPresets())
                    if(sameScaleForm(tuning, preset.scale)) {
                        f->dim(L(preset.description.c_str()));
                        break;
                    }
            }
            if(tuning.keyboardMapping)f->dim(L("Hz depends on KBM mapping; this table shows relative intervals."));
            // Degree table.
            const auto degrees = scaleCents(tuning);
            const float rowH = 20;
            const Rect box = f->row(std::min(200.f, rowH * float(degrees.size() + 1) + 4));
            g().inset(box);
            const float columns[] = {0, .14f, .48f, .72f};
            const char *headers[] = {L("Degree"), L("Ratio / cents"), L("Cents"), "Hz"};
            const Rect head{box.x + 1, box.y + 1, box.w - 2, rowH};
            g().dl().fill(head, t.panelDark);
            for(int c = 0; c < 4; ++c)g().label({head.x + 6 + columns[c] * head.w, head.y, head.w * .3f, rowH}, headers[c], t.textDim, t.smallFont);
            const Rect list{box.x + 1, box.y + rowH + 1, box.w - 2, box.h - rowH - 2};
            const auto origin = g().beginScroll("degrees", list, float(degrees.size()) * rowH, tuningScroll_);
            for(std::size_t i = 0; i < degrees.size(); ++i) {
                const float y = origin.y + float(i) * rowH;
                if(y + rowH < list.y || y > list.bottom())continue;
                if(i % 2)g().dl().fill({list.x, y, list.w, rowH}, t.hover);
                char cell[64];
                const float w = list.w - 10;
                std::snprintf(cell, sizeof(cell), "%zu", i);
                g().label({list.x + 6, y, w * .14f, rowH}, cell, t.text, t.smallFont);
                g().label({list.x + 6 + columns[1] * w, y, w * .33f, rowH}, i == 0 ? std::string("1/1") : tuning.intervals[i - 1], t.text, t.smallFont);
                std::snprintf(cell, sizeof(cell), "%.4f", degrees[i]);
                g().label({list.x + 6 + columns[2] * w, y, w * .24f, rowH}, cell, t.text, t.smallFont);
                if(tuning.keyboardMapping)std::snprintf(cell, sizeof(cell), "-");
                else std::snprintf(cell, sizeof(cell), "%.4f", root * std::exp2(degrees[i] / 1200));
                g().label({list.x + 6 + columns[3] * w, y, w * .28f, rowH}, cell, t.lcdText, t.smallFont);
            }
            g().endScroll();
        }
    }
    endDialog("tuning", f);

    auto editor = dialog("scale-editor", L("Edit custom scale"), scaleEditorOpen_, 560);
    if(editor) {
        editor->dim(L("Edit Scala text: name, interval count, then ratios or decimal cents. Last interval is the repeat period."));
        editor->dim(L(scaleEditorPatternId_.empty() ? "Applying preserves notes and root, and removes the old keyboard mapping."
                                                  : "Applying changes the pattern grid and preserves notes and root."));
        if(editor->textArea(scaleEditorText_, 280)) {
            try {parseScala(scaleEditorText_);scaleEditorError_.clear();} catch(const std::exception &e) {scaleEditorError_ = L(e.what());}
        }
        editor->warning(scaleEditorError_);
        editor->pushDisabled(!scaleEditorError_.empty());
        if(editor->button(L("Apply scale"), gui::ButtonStyle::Accent)) {
            try {
                auto scale = parseScala(scaleEditorText_);
                auto &target = scaleEditorPatternId_.empty() ? document_.tuning : patternPitchGrid(scaleEditorPatternId_).scale;
                scale.rootCents = target.rootCents;
                target = std::move(scale);
                scaleEditorOpen_ = false;
            } catch(const std::exception &e) {scaleEditorError_ = L(e.what());}
        }
        editor->popDisabled();
        editor->sameLine();
        if(editor->button(L("Cancel")))scaleEditorOpen_ = false;
    }
    endDialog("scale-editor", editor);
}
} // namespace cw
