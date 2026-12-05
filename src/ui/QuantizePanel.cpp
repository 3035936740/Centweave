// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Note operation dialogs: quantize, transpose, velocity, time transform, repeat.
#include "core/NoteQuantize.h"
#include "core/NoteTranspose.h"
#include "core/NoteVelocity.h"
#include "core/NoteDuplicate.h"
#include "core/NoteTimeTransform.h"
#include "ui/AppShell.h"
#include <cstdio>
namespace cw {
void AppShell::duplicateSelectedNotes() {
    auto selection=effectiveNoteSelection();
    try {
        auto next=document_;
        auto ids=duplicateNotes(next.patterns[patternIndex_],selection,document_.channels[channelIndex_].id);
        if(ids.empty()) return;
        validate(next);
        auto before=document_;document_.patterns[patternIndex_]=std::move(next.patterns[patternIndex_]);
        changed(before);
        noteSelection_.clear();noteSelection_.insert(ids.begin(),ids.end());selected_=ids.front();
    } catch(const std::exception &e) {status_=e.what();}
}
void AppShell::openQuantize() {
    quantizeDivision_ = snapDivision_;
    quantizeNumerator_ = snapNumerator_;
    showPanel("quantize",quantizePopupOpen_);
}
namespace {
// Up to five before/after rows so the user sees what Apply will change.
template<class Describe>
void previewRows(Form &f, const Pattern &before, const Pattern &after, Describe describe) {
    int rows = 0;
    for(std::size_t i = 0; i < after.notes.size() && i < before.notes.size() && rows < 5; ++i) {
        if(before.notes[i] == after.notes[i])continue;
        f.text(describe(before.notes[i], after.notes[i]), f.gui().theme().textDim);
        ++rows;
    }
}
} // namespace
void AppShell::noteTimeTransformPanel() {
    const auto selection=effectiveNoteSelection();
    if(noteTimeOpen_ && !noteTimeShown_) {
        try {
            noteTimeOrigin_=selectedNoteTimeOrigin(document_.patterns[patternIndex_],selection,document_.channels[channelIndex_].id).value_or(Beat{});
        } catch(const std::exception &e) {status_=e.what();noteTimeOrigin_={};}
        noteTimeStart_=noteTimeOrigin_.value();noteTimeNumerator_=noteTimeDenominator_=1;noteTimeScaleGlide_=true;
    }
    noteTimeShown_=noteTimeOpen_;
    auto f=dialog("note-time",L("Transform selected time"),noteTimeOpen_,480);
    if(f) {
        f->dim(L("Moves the first selected note and scales note spacing and duration. Current track only; pitch, velocity and IDs stay unchanged."));
        f->number(L("Selection start beat"),noteTimeStart_,0,1000000,.25,"%.6f");
        f->integer(L("Time scale numerator"),noteTimeNumerator_,1,1024);
        f->integer(L("Time scale denominator"),noteTimeDenominator_,1,1024);
        f->dim(L("Time ratio: 2/1 doubles duration; 1/2 halves it. Both integers must be 1-1024."));
        f->checkbox(L("Scale active glide time"),noteTimeScaleGlide_);
        std::optional<Document> next;std::size_t changes=0;
        try {
            const auto start=noteTimeStart_==noteTimeOrigin_.value() ? noteTimeOrigin_ : Beat::fromDouble(noteTimeStart_);
            next=document_;
            changes=transformNoteTimes(next->patterns[patternIndex_],selection,document_.channels[channelIndex_].id,start,Beat(noteTimeNumerator_,noteTimeDenominator_),noteTimeScaleGlide_);
            validate(*next);
            f->valueRow(L("Notes changed"),std::to_string(changes));
            previewRows(*f,document_.patterns[patternIndex_],next->patterns[patternIndex_],[&](const Note &a,const Note &b){
                char text[160];
                std::snprintf(text,sizeof(text),"%s %.6f -> %.6f | %s %.6f -> %.6f",L("Start / beats"),a.start.value(),b.start.value(),L("Length / beats"),a.duration.value(),b.duration.value());
                return std::string(text);
            });
        } catch(const std::exception &e) {next.reset();f->warning(L(e.what()));}
        f->pushDisabled(!next || !changes);
        if(f->button(L("Apply note time"),gui::ButtonStyle::Accent)) {auto before=document_;document_=std::move(*next);changed(before);noteTimeOpen_=false;}
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Cancel")))noteTimeOpen_=false;
    }
    endDialog("note-time",f);
}
void AppShell::quantizePanel() {
    auto f = dialog("quantize", L("Quantize selected"), quantizePopupOpen_, 460);
    if (f) {
        f->dim(L("Current track selection only; pitch, velocity and glide are preserved"));
        f->integer(L("Numerator"), quantizeNumerator_, 1, 1024, 1);
        f->integer(L("Grid denominator"), quantizeDivision_, 1, 1024);
        char grid[48];
        std::snprintf(grid, sizeof(grid), "%d/%d", quantizeNumerator_, quantizeDivision_);
        f->valueRow(L("Time grid"), grid);
        f->checkbox(L("Quantize starts"), quantizeStarts_);
        f->sameLine();
        f->checkbox(L("Quantize lengths"), quantizeLengths_);
        f->slider(L("Strength / percent"), quantizeStrength_, 0, 100, "%.0f");
        f->slider(L("Swing / percent"), quantizeSwing_, 0, 49, "%.0f");
        auto preview = document_.patterns[patternIndex_];
        try {
            const QuantizeSettings settings{quantizeDivision_, quantizeStrength_ / 100., quantizeSwing_ / 100., quantizeStarts_, quantizeLengths_, quantizeNumerator_};
            const auto changes = quantizeNotes(preview, effectiveNoteSelection(), document_.channels[channelIndex_].id, settings);
            f->valueRow(L("Notes changed"), std::to_string(changes));
            previewRows(*f, document_.patterns[patternIndex_], preview, [&](const Note &a, const Note &b) {
                char text[160];
                std::snprintf(text, sizeof(text), "%s %.4f -> %.4f | %s %.4f -> %.4f", L("Start / beats"), a.start.value(), b.start.value(), L("Length / beats"), a.duration.value(), b.duration.value());
                return std::string(text);
            });
            f->pushDisabled(!changes);
            if (f->button(L("Apply quantize"), gui::ButtonStyle::Accent)) {
                auto before = document_, next = document_;
                next.patterns[patternIndex_] = std::move(preview);
                validate(next);
                document_ = std::move(next);
                changed(before);
                status_ = "Selected notes quantized; Undo restores timing";
                quantizePopupOpen_ = false;
            }
            f->popDisabled();
        } catch (const std::exception &e) {
            f->warning(L(e.what()));
        }
        f->sameLine();
        if (f->button(L("Cancel")))
            quantizePopupOpen_ = false;
    }
    endDialog("quantize", f);
}
void AppShell::transposePanel() {
    auto f=dialog("transpose",L("Transpose selected"),transposeOpen_,480);
    if(f) {
        f->dim(L("Current track selection only. Transposition preserves timing, velocity, glide and pitch binding; no scale snapping."));
        f->dim(L("Nonzero transposition clears the old exact-ratio annotation."));
        f->integer(L("Semitones"),transposeSemitones_,-120,120);
        f->number(L("Fine offset cents"),transposeCents_,-100,100,.1,"%.4f");
        bool ready=false;
        std::optional<Document> next;
        try {
            const double cents=transposeSemitones_*100.+transposeCents_;
            next=document_;
            const auto changes=transposeNotes(next->patterns[patternIndex_],effectiveNoteSelection(),document_.channels[channelIndex_].id,cents,document_.referenceHz);
            validate(*next);
            char text[96];
            std::snprintf(text,sizeof(text),"%zu | %+.4f cent",changes,cents);
            f->valueRow(L("Notes changed"),text);
            previewRows(*f,document_.patterns[patternIndex_],next->patterns[patternIndex_],[&](const Note &a,const Note &b){
                const auto from=describePitch(a.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_);
                const auto to=describePitch(b.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_);
                return from.name+" -> "+to.name+" | "+from.frequency+" -> "+to.frequency;
            });
            ready=changes>0;
        } catch(const std::exception &e) {f->warning(L(e.what()));}
        f->pushDisabled(!ready);
        if(f->button(L("Apply transpose"),gui::ButtonStyle::Accent)) {auto before=document_;document_=std::move(*next);changed(before);transposeOpen_=false;}
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Cancel")))transposeOpen_=false;
        f->dim(L("Roll shortcuts: Up/Down semitone, Shift octave, Ctrl 1 cent. Nonzero transposition clears ratio annotations."));
    }
    endDialog("transpose",f);
}
void AppShell::velocityAdjustPanel() {
    auto f=dialog("velocity",L("Adjust selected velocity"),velocityAdjustOpen_,460);
    if(f) {
        f->dim(L("Current track selection only; pitch, timing and glide stay unchanged. Scaled velocity is capped at 100%."));
        if(f->combo(L("Adjustment mode"),velocityAdjustMode_,{L("Set velocity"),L("Scale velocity")}))velocityAdjustPercent_=velocityAdjustMode_==0 ? 75 : 100;
        f->number(L("Amount percent"),velocityAdjustPercent_,0,velocityAdjustMode_==0?100:1000,1,"%.2f","%");
        bool ready=false;
        std::optional<Document> next;
        try {
            next=document_;
            const auto changes=adjustNoteVelocities(next->patterns[patternIndex_],effectiveNoteSelection(),document_.channels[channelIndex_].id,velocityAdjustMode_==1,velocityAdjustPercent_);
            validate(*next);
            f->valueRow(L("Notes changed"),std::to_string(changes));
            previewRows(*f,document_.patterns[patternIndex_],next->patterns[patternIndex_],[&](const Note &a,const Note &b){
                char text[128];
                std::snprintf(text,sizeof(text),"%s | %.2f%% -> %.2f%%",describePitch(a.pitch.hz(document_.referenceHz),document_.referenceHz,flatNames_).name.c_str(),a.velocity*100,b.velocity*100);
                return std::string(text);
            });
            ready=changes>0;
        } catch(const std::exception &e) {f->warning(L(e.what()));}
        f->pushDisabled(!ready);
        if(f->button(L("Apply velocity"),gui::ButtonStyle::Accent)) {auto before=document_;document_=std::move(*next);changed(before);velocityAdjustOpen_=false;}
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Cancel")))velocityAdjustOpen_=false;
    }
    endDialog("velocity",f);
}
} // namespace cw
