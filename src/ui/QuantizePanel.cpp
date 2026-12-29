// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Note operation dialogs: quantize, transpose, velocity, time transform, repeat.
#include "core/NoteQuantize.h"
#include "core/NoteTranspose.h"
#include "core/NoteVelocity.h"
#include "core/NoteDuplicate.h"
#include "core/NoteTimeTransform.h"
#include "ui/AppShell.h"
#include "ui/RollMarkerTimeline.h"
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
    if(quantizePreset_==0){
        quantizeDivision_=snapDivision_;
        quantizeNumerator_=snapNumerator_;
    }
    showPanel("quantize",quantizePopupOpen_);
}
void AppShell::quickQuantize(bool startsOnly){
    auto next=document_;
    auto &pattern=next.patterns[patternIndex_];
    if(pattern.audioClip)return;
    const auto &channel=next.channels[channelIndex_].id;
    const auto targets=pianoToolTargets(pattern,effectiveNoteSelection(),channel);
    try{
        if(!quantizeNotes(pattern,targets,channel,{.division=snapDivision_,.lengths=!startsOnly,.numerator=snapNumerator_}))
            return;
        validate(next);
        auto before=document_;
        document_=std::move(next);
        changed(before);
    }catch(const std::exception &error){status_=L(error.what());}
}
namespace {
struct GroovePreset {
    const char *name;
    int numerator=1,division=16,tuplet=0;
    float swing=0;
    std::array<double,4> groove{};
};
constexpr GroovePreset presets[]={
    {"Current snap"}, {"Custom"}, {"Bar"}, {"Quarter note",1,4}, {"Eighth note",1,8},
    {"Sixteenth note"}, {"Thirty-second note",1,32},
    {"Quarter-note triplet",1,4,1}, {"Eighth-note triplet",1,8,1}, {"Sixteenth-note triplet",1,16,1},
    {"Dotted quarters",3,8}, {"Dotted eighths",3,16}, {"Dotted sixteenths",3,32},
    {"Dotted halves",3,4}, {"Five against four",1,4,2}, {"Seven against four",1,4,3},
    {"Eighth-note shuffle",1,8,0,33}, {"Sixteenth-note shuffle",1,16,0,33},
    {"Alternating shuffle",1,16,0,20,{0.,.11,-.11,-.09}},
    {"Hip-hop eighths",1,8,0,12,{0.,.08,.04,.17}},
    {"Laid-back eighths",1,8,0,6,{0.,.09,.12,.02}}, {"Surf eighths",1,8,0,0,{0.,-.04,.02,.08}},
    {"Drummer swing",1,16,0,22,{0.,-.05,.02,.08}}, {"Machine swing",1,16,0,19},
    {"Funk sixteenths",1,16,0,7,{0.,-.04,.13,-.08}},
    {"Loose sixteenths",1,16,0,8,{0.,.14,-.11,.07}}, {"Pushed groove",1,16,0,0,{0.,-.12,-.05,-.18}},
    {"Hip-hop sixteenths",1,16,0,15,{0.,.17,.06,.09}},
    {"Tight sixteenths",1,16,0,0,{0.,.02,-.015,.025}}, {"Broken beat",1,16,0,6,{0.,.06,-.16,.18}},
    {"MPC swing light",1,16,0,14}, {"MPC swing deep",1,16,0,30},
    {"Drummer triplets",1,8,1,0,{0.,-.025,.04,.01}},
    {"Hi-hat push",1,16,0,13,{0.,-.08,.04,-.11}},
    {"Ragged sixteenths",1,16,0,11,{0.,.14,-.16,.18}},
};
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
    if(const int pending=std::exchange(quickQuantizePending_,0))quickQuantize(pending==2);
    auto f = dialog("quantize", L("Quantizer"), quantizePopupOpen_, 510);
    if (f) {
        const auto &pattern=document_.patterns[patternIndex_];
        const auto &channel=document_.channels[channelIndex_].id;
        const auto markers=rollMarkers(document_,pattern.id,channel,clipSelection_,playbackBeat());
        const auto meter=meterAt(markers,0.);
        std::vector<std::string> names;
        for(const auto &preset:presets)names.emplace_back(L(preset.name));
        if(f->combo(L("Preset"),quantizePreset_,names)){
            if(quantizePreset_!=1){
                const auto &preset=presets[quantizePreset_];
                quantizeNumerator_=quantizePreset_==0?snapNumerator_:quantizePreset_==2?meter.numerator:preset.numerator;
                quantizeDivision_=quantizePreset_==0?snapDivision_:quantizePreset_==2?meter.denominator:preset.division;
                quantizeTuplet_=preset.tuplet;
                quantizeSwing_=preset.swing;
                quantizeGroove_=preset.groove;
            }
        }
        f->heading(L("Time grid"));
        bool custom=f->integer(L("Numerator"),quantizeNumerator_,1,64,1);
        custom|=f->integer(L("Grid denominator"),quantizeDivision_,1,128,16);
        custom|=f->combo(L("Tuplet"),quantizeTuplet_,{L("Off"),L("Triplet"),L("Quintuplet"),L("Septuplet")});
        custom|=f->slider(L("Swing / percent"),quantizeSwing_,0,49,"%.0f%%");
        if(custom)quantizePreset_=1;
        f->heading(L("Quantize options"));
        f->checkbox(L("Quantize starts"), quantizeStarts_);
        f->combo(L("Note ends"),quantizeEndMode_,{L("Keep length"),L("Quantize lengths"),L("Quantize end position")});
        if(f->checkbox(L("Soft quantize"),quantizeSoft_) && quantizeSoft_ && quantizeStrength_==100)quantizeStrength_=60;
        if(quantizeSoft_)f->slider(L("Strength / percent"),quantizeStrength_,0,100,"%.0f%%");
        f->integer(L("Catch range / ticks"),quantizeCatch_,0,1920,0);
        f->integer(L("Safe range / ticks"),quantizeSafe_,0,1920,0);
        f->integer(L("Rough quantize / ticks"),quantizeRough_,0,1920,0);
        f->checkbox(L("Move MIDI controllers at note starts"),quantizeMoveCc_);
        const int tuplets[]={1,3,5,7};
        const QuantizeSettings settings{
            .division=quantizeDivision_*tuplets[quantizeTuplet_],
            .strength=quantizeSoft_?quantizeStrength_/100.:1.,
            .swing=quantizeSwing_/100.,
            .starts=quantizeStarts_,.lengths=quantizeEndMode_==1,
            .numerator=quantizeNumerator_*(quantizeTuplet_==0?1:quantizeTuplet_==1?2:4),
            .ends=quantizeEndMode_==2,.moveControllers=quantizeMoveCc_,
            .catchTicks=quantizeCatch_,.safeTicks=quantizeSafe_,.roughTicks=quantizeRough_,.groove=quantizeGroove_};
        const auto grid=f->row(50);
        const auto &theme=g().theme();
        auto &list=g().dl();
        list.fill(grid,theme.desktop);
        const auto bar=meter.numerator*4./meter.denominator;
        for(int beat=0;beat<meter.numerator;++beat){
            const auto x=grid.x+grid.w*beat/meter.numerator;
            list.vline(x,grid.y,grid.bottom(),theme.border);
            g().label({x+4,grid.y+3,22,16},std::to_string(beat+1),theme.textDim,theme.smallFont);
        }
        for(std::int64_t i=0;i<512;++i){
            const auto at=quantizeGridBeat(settings,i);
            if(at>=bar)break;
            const auto x=grid.x+float(at/bar)*grid.w;
            list.vline(x,grid.y+24,grid.bottom()-4,theme.accent);
        }
        auto preview=pattern;
        const bool teaching=guide_.open && guide_.wanted=="roll-quantize" && !guide_.observed;
        if(teaching)guide_.avoid=g().windowContent();
        bool noChanges=false;
        const bool selected=teaching && std::ranges::any_of(pattern.notes,[&](const Note &note){
            return note.channelId==channel && (noteSelection_.empty()?selected_==note.id:noteSelection_.contains(note.id));
        });
        try {
            const auto targets=pianoToolTargets(pattern,effectiveNoteSelection(),channel);
            const auto changes=pattern.audioClip?0:quantizeNotes(preview,targets,channel,settings);
            noChanges=!changes;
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
                status_ = L("Notes quantized. Undo restores timing.");
                quantizePopupOpen_ = false;
                if(teaching && selected)guide_.observed=true;
            }
            if(teaching && changes && selected)guideRollCue(RollCue::Apply,f->lastRect());
            f->popDisabled();
        } catch (const std::exception &e) {
            f->warning(L(e.what()));
        }
        f->sameLine();
        if(f->button(L("Reset"))){
            quantizePreset_=quantizeTuplet_=quantizeCatch_=quantizeSafe_=quantizeRough_=quantizeEndMode_=0;
            quantizeStrength_=100;quantizeSwing_=0;quantizeGroove_={};
            quantizeStarts_=true;quantizeSoft_=quantizeMoveCc_=false;
            quantizeDivision_=snapDivision_;quantizeNumerator_=snapNumerator_;
        }
        f->sameLine();
        if (f->button(L("Cancel"))) {
            quantizePopupOpen_ = false;
            if(teaching && selected && noChanges)guide_.unchanged=guide_.observed=true;
        }
        if(teaching && (!selected || noChanges))
            guideRollCue(selected?RollCue::NoChanges:RollCue::CancelEmpty,f->lastRect());
    }
    endDialog("quantize", f);
}
void AppShell::transposePanel() {
    auto f=dialog("transpose",L("Transpose selected"),transposeOpen_,480);
    if(f) {
        f->dim(L("Current track selection only. Transposition preserves timing, velocity, glide and pitch binding; no scale snapping."));
        f->dim(L("Nonzero transposition clears the old exact-ratio annotation."));
        f->stretchNumericFields();
        f->integer(L("Semitones"),transposeSemitones_,-120,120);
        bool invalid=false;
        pitchOffsetField(*f,"Fine offset",transposeCents_,-12100.-100.*transposeSemitones_,
                         12100.-100.*transposeSemitones_,.1,"%.4f","¢",0.,&invalid);
        bool ready=false;
        std::optional<Document> next;
        try {
            const double cents=transposeSemitones_*100.+transposeCents_;
            if(std::abs(cents)>12100.)throw std::invalid_argument("Out of range");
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
        f->pushDisabled(!ready || invalid);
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
