// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Tuning dialog: equal divisions, presets, Scala scale/mapping exchange, scale
// root and the degree table; plus the custom Scala text editor.
#include "core/ScalaExport.h"
#include "core/PitchLinkSnap.h"
#include "core/CustomMarkerScale.h"
#include "core/MarkerScales.h"
#include "ui/AppShell.h"
#include "ui/TuningControls.h"
#include "ui/IntervalControls.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
namespace cw {
using gui::Rect;
// Offset drafts are local to a widget and its GUI scope. In particular a
// sampler edit must not supply a spelling to another channel or dialog.
AppShell::RootOffsetInput &AppShell::offsetWidget(std::string_view key) {
    auto &ui=g();
    const auto frame=ui.frameIndex();
    std::erase_if(offsetWidgets_,[&](const auto &entry){return entry.second.frame+1<frame;});
    auto &widget=offsetWidgets_[ui.id(key)];
    widget.frame=frame;
    return widget.input;
}

bool AppShell::pitchOffsetBox(RootOffsetInput &input,std::string_view key,Rect entry,Rect modes,
                               double &cents,double lo,double hi,double step,const char *format,
                               bool enabled,std::string_view suffix,std::optional<double> reset,std::string_view compactLabel) {
    auto &ui=g();
    if(std::abs(input.appliedCents-cents)>1.e-8)input={};
    input.appliedCents=cents;
    bool changed=false;
    std::optional<TuningRatio> typed;
    bool commit=false;
    if(!input.mode){
        changed=ui.number(key,entry,cents,lo,hi,step,format,enabled,suffix,{reset});
        if(changed){input={};input.appliedCents=cents;}
    }else{
        commit=ui.textField(key,entry,input.text,input.mode==1?"3/2":"-1, 1, 0",enabled,true);
        typed=offsetRatio(input.mode,input.text);
    }
    const IntervalControls units(ui,L("Cents"),L("Frequency ratio"));
    const auto &names=units.names;
    int mode=input.mode;
    if(modes.h<20.f){
        if(ui.beginCombo("interval-notation",modes,{},165.f,enabled,key)){
            for(int i=0;i<3;++i)if(ui.menuItem(names[i],{},i==mode))mode=i;
            ui.endCombo();
        }
        const auto caption=compactLabel.empty()?std::string(names[mode]):mode==0?std::string(key):
            std::string(compactLabel)+"  "+(mode==1?L("ratio"):"Monzo");
        const auto title=modes.cutRight(14);
        int size=ui.theme().smallFont;
        while(size>9 && ui.font().measure(caption,size)>title.w-2)--size;
        ui.label(title,caption,enabled?ui.theme().text:ui.theme().textDisabled,size,gui::Align::Center);
    }else mode=units.select(ui,"interval-notation",modes,input.mode,enabled);
    if(input.mode){
        const auto delta=typed?pitchLinkCents({{*typed}}):0.;
        input.invalid=!typed || !(delta>=lo-1e-9 && delta<=hi+1e-9);
        if(input.invalid){
            ui.dl().stroke(entry,ui.theme().red);
            if(ui.hoverable(entry))ui.tooltip(typed?L("Out of range"):input.text.empty()?
                L("No exact conversion. Enter a new interval or switch back."):L("Enter cents, a positive ratio or a Monzo."));
        }else{
            if(ui.hoverable(entry)){
                char message[80];
                std::snprintf(message,sizeof(message),"%+.8f ¢",delta);
                ui.tooltip(message);
            }
            if(enabled && (commit || mode!=input.mode)){
                input.exact=typed;
                input.appliedCents=std::clamp(delta,lo,hi);
                changed=cents!=input.appliedCents;
                cents=input.appliedCents;
            }
        }
    }
    if(mode!=input.mode){
        input.mode=mode;
        if(!input.exact && cents==0.)input.exact=TuningRatio{1,1};
        input.text=mode && input.exact?offsetSpelling(mode,*input.exact):std::string{};
        input.invalid=mode && input.text.empty();
    }
    return changed;
}

bool AppShell::pitchOffsetField(Form &form,const char *label,double &cents,double lo,double hi,double step,
                                 const char *format,std::string_view suffix,std::optional<double> reset,bool *invalid) {
    auto &ui=form.gui();
    gui::Gui::Scope scope(ui,label);
    auto &draft=offsetWidget("interval");
    const IntervalControls units(ui,L("Cents"),L("Frequency ratio"));
    const auto [entry,modes]=units.besideNumber(form.numberRow(L(label)),form.area().right());
    const bool changed=pitchOffsetBox(draft,label,entry,modes,cents,lo,hi,step,format,form.enabled(),suffix,reset);
    if(invalid && form.enabled() && draft.invalid)*invalid=true;
    return changed;
}

// Retain the input's original reference while editing. The file format stores
// a note, octave and fine offset, so carry large intervals into the note only
// when committing, never incrementally as individual digits are typed.
bool AppShell::rootOffsetField(Form &form,RootOffsetInput &input,int &note,int &octave,
                               double &cents,bool marker,bool keyChanged,gui::Rect *tutorialTarget) {
    auto &ui=form.gui();
    const auto &theme=ui.theme();
    const bool enabled=form.enabled();
    const int key=octave*12+note;
    const auto current=key*100.+cents;
    if(!enabled || keyChanged || std::abs(input.appliedCents-current)>1e-8) {
        const int mode=enabled?input.mode:0;
        input={};
        input.mode=mode;
        input.baseKey=key;
        input.appliedCents=current;
    }
    const IntervalControls units(ui,L("Cents"),L("Frequency ratio"));
    const auto row=form.row(23);
    const auto [entry,modes]=units.split(row.cutLeft(form.labelWidth()));
    const auto kind=units.select(ui,"offset-kind",modes,input.mode,enabled);
    if(kind!=input.mode) {
        input.mode=kind;
        input.invalid=false;
        if(!input.exact) {
            input.baseKey=key;
            input.appliedCents=current;
            if(cents==0.)input.exact=TuningRatio{1,1};
        }
        input.text=!input.exact || !kind?std::string{}:offsetSpelling(kind,*input.exact);
    }
    if(tutorialTarget)
        *tutorialTarget=!kind?entry:modes.w>=units.tabsWidth?modes.takeLeft(modes.w/3):modes;
    const auto label=L(marker?"Root offset":"Tonic offset");
    ui.label(row.takeLeft(form.labelWidth()-6),label,
             enabled?theme.text:theme.textDisabled);
    if(!input.mode) {
        const bool changed=ui.number(label,entry,cents,marker?-100.:-50.,marker?100.:49.9999,
                                     .1,"%+.4f",enabled,{},{0.});
        if(changed)input={};
        return changed;
    }
    const bool ratioMode=input.mode==1;
    const bool commit=ui.textField("offset-value",entry,input.text,ratioMode?"81/80":"-4, 4, -1",enabled,true);
    const auto ratio=offsetRatio(input.mode,input.text);
    const auto preview=form.controlRow(19);
    const double delta=ratio?pitchLinkCents({{*ratio}}):0.;
    const int shift=marker && std::abs(delta)<=100.?0:int(std::floor(delta/100.+.5));
    const int target=input.baseKey+shift;
    const bool inRange=target>=0 && target<132;
    input.invalid=(!ratio && (input.exact || !input.text.empty())) || !inRange;
    if(!ratio || !inRange) {
        ui.label(preview,!inRange?L("Out of range"):input.invalid?L("Enter cents, a positive ratio or a Monzo."):
                 L("No exact conversion. Enter a new interval or switch back."),
                 input.invalid?theme.red:theme.textDim,theme.smallFont);
        return false;
    }
    const auto hz=document_.referenceHz*std::exp2(((input.baseKey-57)*100.+delta)/1200.);
    char text[160];
    std::snprintf(text,sizeof(text),"%s%d × %s    ·    %+.5f ¢    ·    %.6f Hz",
                  pitchClassName(input.baseKey%12,flatNames_),input.baseKey/12,
                  linkInput({{*ratio}}).c_str(),delta,hz);
    ui.label(preview,text,theme.accent,theme.smallFont);
    if(!commit)return false;
    input.exact=ratio;
    input.appliedCents=input.baseKey*100.+delta;
    note=target%12;
    octave=target/12;
    cents=delta-100.*shift;
    return true;
}
void AppShell::tuningPanel() {
    // The editable appearance table shares the marker dialog's seven columns.
    // Leave the ordinary panel at its original width.
    if (tuningOpen_) {
        auto &bounds=dialogRect("tuning",520,160);
        const auto width=std::min(tuningBuilder_.open && tuningBuilder_.advanced?680.f:520.f,g().width());
        if (bounds.w!=width) {
            bounds.x=std::clamp(bounds.cx()-width*.5f,0.f,g().width()-width);
            bounds.w=width;
        }
    }
    auto f = dialog("tuning", L("Tuning"), tuningOpen_, 520);
    if(!tuningOpen_) {
        if(tuningBuilder_.open)tuningBuilder_={};
        tuningRootInput_={};
        scaleRootInput_={};
    }
    const bool guided=guide_.open && guide_.lesson=="project-tuning" && !guide_.observed;
    bool editingPattern = false;
    if(f) {
        auto &pattern = document_.patterns[patternIndex_];
        const auto projectScope = L("Project pitch grid");
        const auto patternScope = L("Pattern pitch grid");
        const auto wasPattern=tuningPatternScope_;
        if(f->beginCombo(L("Pitch grid scope"), tuningPatternScope_ ? patternScope : projectScope)) {
            auto projectRow=g().popupContent().takeTop(22);
            projectRow.y=g().menuCursor();
            if(f->option(projectScope, !tuningPatternScope_))tuningPatternScope_ = false;
            if(guided && tuningPatternScope_)guidePopupCue(projectRow,"Choose Project pitch grid. This only changes what the window shows.");
            if(f->option(patternScope, tuningPatternScope_))tuningPatternScope_ = true;
            f->endCombo();
        }
        if(wasPattern!=tuningPatternScope_){tuningBuilder_={};tuningRootInput_={};scaleRootInput_={};}
        if(guided){
            const auto &bounds=dialogRects_.at("tuning");
            guide_.avoid=bounds;
            if(guide_.wanted=="tuning-close") {
                guideCloseButton(bounds);
                guide_.prompt="Close Tuning with its X. You can add markers without changing the entire project.";
            }else if(tuningPatternScope_ && !guide_.popupCue){
                guideMark("tuning-details",f->lastRect().cutLeft(f->labelWidth()));
                guide_.prompt="Click Pitch grid scope. Switch from the pattern to the project.";
            }
        }
        if(tuningPatternScope_) {
            f->text(pattern.name);
            if(pattern.pitchGrid) {
                if(f->button(L("Use project grid for this pattern"))) {
                    clearGridSettings(pattern.id);
                    pattern.pitchGrid.reset();
                    pattern.midiTuning.reset();
                }
            } else {
                const auto *detected=patternTuningGrid(document_,pattern);
                if (usesMidiTuning(document_,pattern)) {
                    f->dim(std::string(L("Detected MIDI tuning"))+"  "+
                        (detected ? chordTuningName(detected->scale,detected->edo) : L("Measured pitches (unresolved tuning)")));
                } else if(detected && pattern.keyboardFallback)f->dim(L("This pattern uses the keyboard fallback tuning."));
                else f->dim(L("This pattern uses the project pitch grid."));
                if(f->button(L("Create pattern pitch grid"))) {
                    auto scale = document_.tuning;
                    if (!detected && !scale.keyboardMapping) {
                        pattern.appearance=document_.appearance;
                        pattern.scaleBuildSource=document_.scaleBuildSource;
                    }
                    scale.keyboardMapping.reset();
                    pattern.pitchGrid = detected ? *detected : PatternPitchGrid{std::move(scale), document_.edo};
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
        auto &appearance=editingPattern?pattern.appearance:document_.appearance;
        auto &source=editingPattern?pattern.scaleBuildSource:document_.scaleBuildSource;
        const auto replacePreset=[&] {
            appearance={};
            source.reset();
            tuningBuilder_={};
        };
        const auto markerModeLabel = [&](const MarkerScale &mode) {
            return bilingualLabel(mode.name,markerScaleName(mode,language_==Language::Chinese));
        };
        const auto openScaleEditor = [&] {
            try {
                scaleEditorText_ = serializeScala(tuning, edo);
                scaleEditorError_.clear();
                scaleEditorPatternId_ = patternId;
                scaleEditorOpen_ = true;
            } catch(const std::exception &e) {status_ = L(e.what());}
        };
        const float scalePopupWidth = language_ == Language::Chinese ? 460.f : 0.f;
        f->stretchNumericFields();
        tuningHeading(*f,language_);
        const bool defaultTuning = usesDefaultPitchSnapTuning(document_, editingPattern ? &*pattern.pitchGrid : nullptr);
        const std::string defaultLabel = L("Default");
        const bool building = tuningBuilder_.open && !source;
        const auto current = building ? std::string(L("Scale builder")) :
            defaultTuning ? defaultLabel : tuningScaleLabel(tuning, edo, language_);
        if(f->beginCombo(L("Preset scales"), current, scalePopupWidth)) {
            if(f->option(defaultLabel, !building && defaultTuning)) {
                if(editingPattern) {
                    f->endCombo();
                    endDialog("tuning", f);
                    clearGridSettings(pattern.id);
                    pattern.pitchGrid.reset();
                    return;
                }
                const bool equalRows=tuning.equalRows;
                replacePreset();
                tuning = TuningScale{};
                tuning.equalRows=equalRows;
                edo = 12;
                document_.explicitPitchSnapTuning = false;
            }
            if(tuningPresetOptions(*f, tuning, language_, tuningPresetNoticeShown_,
                                   tuningExpandedHistoricalGroup_, tuningBuilder_, !defaultTuning)) {
                replacePreset();
                if(editingPattern)pattern.pitchGrid->allowMarkerSnap = false;
                else document_.explicitPitchSnapTuning = true;
            }
            f->endCombo();
        } else tuningPresetNoticeShown_ = false;
        const auto presetField=f->lastRect();
        PatternPitchGrid currentGrid;
        if(tuningBuilder_.open)currentGrid={tuning,edo};
        ScaleAppearance edited;
        if(tuningBuilder_.open && !tuningBuilder_.appearanceGrid)edited=appearance.get();
        const bool editCurrent=tuningBuilder_.method==0 && tuningBuilder_.useCurrent;
        if(auto built=tuningBuildControls(*f,tuningBuilder_,currentGrid,edited,source,false)){
            built->scale.equalRows=tuning.equalRows;
            // A visual edit must not displace detected MIDI tuning or marker snapping.
            const bool keepGrid=*built==currentGrid && (editCurrent || edited!=appearance.get());
            appearance.set(std::move(edited));
            if (!keepGrid) {
                edo=built->edo;
                tuning=std::move(built->scale);
                if(editingPattern)pattern.pitchGrid->allowMarkerSnap=false;
                else document_.explicitPitchSnapTuning=true;
            }
            tuningScroll_=0;
        }
        if(!tuningBuilder_.open && tuning.mode=="edo" && edoDivisionsField(*f,edo,language_))replacePreset();
        if(guided && guide_.wanted=="tuning-details" && !tuningPatternScope_ && !guide_.popupCue){
            const auto field=(!tuningBuilder_.open && tuning.mode=="edo"?f->lastRect():presetField).cutLeft(f->labelWidth());
            guideMark("tuning-details",field);
            guide_.prompt=(!tuningBuilder_.open && tuning.mode=="edo")?
                "Move the pointer over Divisions per period to read the value. Leave it as it is.":
                "Move the pointer over the current scale to inspect it. Leave the values as they are.";
            if(g().hoverable(field) && !g().down())guide_.wanted="tuning-close";
        }
        if(tuningPrimeLimitField(*f,tuning,language_)){
            replacePreset();
            if(editingPattern)pattern.pitchGrid->allowMarkerSnap=false;
            else document_.explicitPitchSnapTuning=true;
            tuningScroll_=0;
        }
        const auto maqam = tuningMaqamChoice(tuning);
        if(maqam && tuningMaqamField(*f, tuning, *maqam, language_, scalePopupWidth))replacePreset();
        {
            const int semitone = int(std::floor(tuning.rootCents / 100. + .5));
            const int previousClass = ((semitone + 9) % 12 + 12) % 12;
            int rootClass = previousClass;
            const int previousOctave = 4 + (semitone+9-previousClass)/12;
            int octave = previousOctave;
            double offset = tuning.rootCents - semitone * 100.;
            f->pushDisabled(bool(tuning.keyboardMapping));
            const bool rootChanged=f->combo(L("Starting note"),rootClass,pitchClassChoices());
            const bool octaveChanged=f->integer(L("Starting octave"),octave,0,10,0);
            const bool offsetChanged=rootOffsetField(*f,tuningRootInput_,rootClass,octave,offset,false,
                                                     rootChanged || octaveChanged);
            if(rootChanged || octaveChanged || offsetChanged)
                tuning.rootCents=(rootClass-9)*100.+(octave-4)*1200.+offset;
            f->popDisabled();
            const auto &modes=markerScales();
            const auto namedMode=tuning.mode=="scala" ? std::ranges::find_if(modes,[&](const MarkerScale &mode) {
                const bool sameName=tuning.name==mode.name || (tuning.name=="Major" && mode.id=="ionian") ||
                    (tuning.name=="Minor" && mode.id=="aeolian");
                return sameName && tuning.intervals==markerScaleGrid(mode,rootClass).scale.intervals;
            }) : modes.end();
            const auto *selectedMode = namedMode == modes.end() ? nullptr : &*namedMode;
            const auto allDegrees = bilingualLabel("All tuning degrees", L("All tuning degrees"));
            if(f->beginCombo(L("Scale / mode"), selectedMode ? markerModeLabel(*selectedMode) : allDegrees,
                             language_==Language::Chinese?460.f:400.f)) {
                if(f->option(allDegrees, !selectedMode) && selectedMode) {
                    replacePreset();
                    useTuningScale(tuning,TuningScale{});
                }
                if(f->option(bilingualLabel("Custom scale", L("Custom scale")),false))openScaleEditor();
                if(f->option(bilingualLabel("Load custom scale...", L("Load custom scale...")),false))
                    requestFile(FileDialogKind::CustomScaleOpen,[this,patternId](const auto &path) {
                        try {
                            auto grid=customMarkerScaleGrid(loadCustomMarkerScale(path));
                            auto before=document_;
                            auto &target=patternId.empty()?document_.tuning:patternPitchGrid(patternId).scale;
                            grid.scale.equalRows=target.equalRows;
                            clearGridSettings(patternId);
                            target=std::move(grid.scale);
                            changed(before);
                        } catch(const std::exception &e) {status_=L(e.what());}
                    });
                if(const auto *mode=markerScaleFamilyOptions(*f,language_,selectedMode,tuningExpandedScaleFamily_))
                    {replacePreset();useTuningScale(tuning,markerScaleGrid(*mode,rootClass).scale);}
                f->endCombo();
            } else {
                tuningExpandedScaleFamily_ = selectedMode ? std::optional{selectedMode->family} : std::nullopt;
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
        f->heading(L("Tuning files"));
        const auto fileWidth=(f->width()-12.f)/3.f;
        if(f->button(L("Import tuning file..."),gui::ButtonStyle::Normal,fileWidth,".scl / .tun / .swi")) {
            requestFile(FileDialogKind::ScaleFile, [this, patternId](const std::filesystem::path &path) {
                try {importTuningFile(path, patternId);} catch(const std::exception &e) {status_ = L(e.what());}
            });
            endDialog("tuning", f);
            return;
        }
        f->sameLine();
        f->pushDisabled(!tuning.periodic());
        if(f->button(L("Edit custom scale"),gui::ButtonStyle::Normal,fileWidth))openScaleEditor();
        f->popDisabled();
        if(!editingPattern) {
            f->sameLine();
            f->pushDisabled(!tuning.periodic() || (tuning.mode == "edo" && tuning.equalPeriod.empty()));
            if(f->button(L("Import Scala .kbm"),gui::ButtonStyle::Normal,fileWidth))
                requestFile(FileDialogKind::KeyboardMappingFile, [this](const std::filesystem::path &path) {
                    try {importTuningFile(path);} catch(const std::exception &e) {status_ = L(e.what());}
                });
            f->popDisabled();
        }
        f->pushDisabled(!tuning.periodic());
        if(f->button(L("Copy Scala scale"),gui::ButtonStyle::Normal,fileWidth)) {
            try {g().setClipboard(serializeScala(tuning, edo));status_ = L("Scala scale copied.");} catch(const std::exception &e) {status_ = L(e.what());}
        }
        f->sameLine();
        if(f->button(L("Export Scala .scl"),gui::ButtonStyle::Normal,fileWidth))
            requestFile(FileDialogKind::ScaleExport, [this, patternId](const std::filesystem::path &path) {
                try {exportTuningFile(path, patternId);status_ = L("Scala scale exported.");} catch(const std::exception &e) {status_ = L(e.what());}
            });
        f->popDisabled();
        f->sameLine();
        f->checkbox(L("Equal scale rows"),tuning.equalRows,false);
        f->dim(L("SCL contains intervals only; root Hz, KBM and notes remain in the project."));
        if(tuning.keyboardMapping) {
            const auto &m = *tuning.keyboardMapping;
            char text[160];
            std::snprintf(text, sizeof(text), L("KBM: keys %d-%d; reference key %d = %.4f Hz"), m.firstKey, m.lastKey, m.referenceKey, m.referenceHz);
            f->text(text);
            std::snprintf(text, sizeof(text), L("Map size %d; middle %d; formal octave %d steps"), m.size, m.middleKey, m.formalOctave);
            f->text(text);
            f->dim(L("KBM frequency is absolute. Unmapped keys are silent; existing notes keep their Hz."));
            if(f->button(L("Copy Scala mapping"))) {
                try {g().setClipboard(serializeKeyboardMapping(m));status_ = L("Scala mapping copied.");} catch(const std::exception &e) {status_ = L(e.what());}
            }
            f->sameLine();
            if(f->button(L("Export Scala .kbm")))
                requestFile(FileDialogKind::KeyboardMappingExport, [this,patternId](const std::filesystem::path &path) {
                    try {exportTuningFile(path,patternId);status_ = L("Scala mapping exported.");} catch(const std::exception &e) {status_ = L(e.what());}
                });
            f->dim(L("Export the matching SCL too; KBM alone contains no scale intervals."));
            if(f->button(L("Remove keyboard mapping"), gui::ButtonStyle::Danger))tuning.keyboardMapping.reset();
        }
        // ----- scale root and degrees
        if(!tuningBuilder_.open && tuning.mode != "edo") {
            f->heading(tuning.name);
            double root = document_.referenceHz * std::exp2(tuning.rootCents / 1200);
            f->pushDisabled(bool(tuning.keyboardMapping));
            if(f->number(L("Scale root Hz"), root, 1e-3, 999999, .01, "%.4f", "Hz") && std::isfinite(root) && root > 0)
                tuning.rootCents = hzToCents(root, document_.referenceHz);
            if(f->button(L("Choose root note"))) {
                const double midi = 69 + tuning.rootCents / 100;
                const auto key = std::clamp(int(std::round(midi)), 12, 143);
                scaleRootInput_={};
                scaleRootClass_ = key % 12;
                scaleRootOctave_ = key / 12 - 1;
                scaleRootOffset_ = std::clamp((midi - key) * 100, -100., 100.);
                scaleRootOpen_ = !scaleRootOpen_ || scaleRootPatternId_ != patternId;
                scaleRootPatternId_ = patternId;
            }
            f->popDisabled();
            if(scaleRootOpen_ && scaleRootPatternId_ == patternId && !tuning.keyboardMapping) {
                f->indent(16);
                gui::Gui::Scope rootScope(g(),"choose-scale-root");
                const bool keyChanged=f->combo(L("Root note"), scaleRootClass_, pitchClassChoices());
                const bool octaveChanged=f->integer(L("Octave"), scaleRootOctave_, 0, 10);
                rootOffsetField(*f,scaleRootInput_,scaleRootClass_,scaleRootOctave_,scaleRootOffset_,true,
                                keyChanged || octaveChanged);
                const double cents = (12 * (scaleRootOctave_ + 1) + scaleRootClass_ - 69) * 100. + scaleRootOffset_;
                const double frequency = document_.referenceHz * std::exp2(cents / 1200);
                const bool valid = std::isfinite(frequency) && frequency > 0 && frequency < 1000000;
                char text[96];
                std::snprintf(text, sizeof(text), "%s%d %+.4f cent  |  %.6f Hz", pitchClassName(scaleRootClass_,flatNames_), scaleRootOctave_, scaleRootOffset_, frequency);
                f->text(valid ? text : L("Enter a finite offset between -100 and +100 cents."), valid ? t.lcdText : t.red);
                f->dim(L("Changes the grid root; existing notes keep their pitch."));
                f->pushDisabled(!valid || scaleRootInput_.invalid);
                if(f->button(L("Apply root"), gui::ButtonStyle::Accent)) {tuning.rootCents = cents;scaleRootOpen_ = false;}
                f->popDisabled();
                f->sameLine();
                if(f->button(L("Cancel")))scaleRootOpen_ = false;
                f->indent(-16);
            }
            if(!maqam) {
                for(const auto &preset : tuningPresets())
                    if(sameScaleForm(tuning, preset.scale)) {
                        f->dim(L(preset.description.c_str()));
                        break;
                    }
            }
            if(tuning.keyboardMapping)f->dim(L("Cents are relative to the mapped reference key."));
            tuningDegreeTable(*f, tuning, edo, document_.referenceHz, tuningScroll_, 200, language_);
        }
    }
    endDialog("tuning", f);

    auto editor = dialog("scale-editor", L("Edit custom scale"), scaleEditorOpen_, 560);
    if(editor) {
        editor->dim(L("Edit Scala text: name, interval count, then ratios or decimal cents. Last interval is the repeat period."));
        editor->dim(L(scaleEditorPatternId_.empty() ? "Applying preserves notes and root, and removes the old keyboard mapping."
                                                  : "Applying changes the pattern grid and preserves notes and root."));
        const auto editedScale=[&] {
            auto scale=parseScala(scaleEditorText_);
            const auto degrees=scaleCents(scale);
            if(std::ranges::adjacent_find(degrees,std::greater_equal{})!=degrees.end())
                throw std::invalid_argument("Degrees must increase strictly from 0 and stay below the period.");
            return scale;
        };
        if(editor->textArea(scaleEditorText_, 280)) {
            try {editedScale();scaleEditorError_.clear();} catch(const std::exception &e) {scaleEditorError_ = L(e.what());}
        }
        editor->warning(scaleEditorError_);
        editor->pushDisabled(!scaleEditorError_.empty());
        if(editor->button(L("Apply scale"), gui::ButtonStyle::Accent)) {
            try {
                auto scale = editedScale();
                auto &target = scaleEditorPatternId_.empty() ? document_.tuning : patternPitchGrid(scaleEditorPatternId_).scale;
                scale.rootCents = target.rootCents;
                scale.equalRows = target.equalRows;
                clearGridSettings(scaleEditorPatternId_);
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
