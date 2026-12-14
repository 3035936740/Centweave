// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/RollMarkerTimeline.h"
#include "project/InstrumentKeyLabelIO.h"
namespace cw {
namespace {
constexpr const char *patterns[]{"Natural notes","Layered keyboard","5n + 7m layout","Uniform keyboard","Custom keyboard"};
constexpr gui::Rgba grey(int level) {return gui::rgba(level,level,level);}
gui::Rgba greyKey(const gui::Theme &theme) {return gui::mix(theme.keyWhite,theme.keyBlack,.48f);}
}
gui::Rgba AppShell::keyboardGridColor(const PitchRowDescriptor &row) {
    const auto &theme=g().theme();
    const auto base=gui::mix(theme.gridRowBlack,theme.gridRowWhite,row.brightness);
    if(row.groupShade<0)return base;
    const auto background=theme.gridBg;
    const int neutral=(299*gui::red(background)+587*gui::green(background)+114*gui::blue(background))/1000;
    const auto shade=grey(row.groupShade);
    const auto lift=int(std::lround((row.brightness-.5f)*4));
    return gui::mix(grey(std::clamp(neutral+lift,0,255)),shade,theme.dark?.22f:.20f);
}
gui::Rgba AppShell::keyboardFaceColor(const PitchRowDescriptor &row,bool shoulder) {
    const auto &theme=g().theme();
    if(row.groupShade>=0) {
        const auto shade=grey(row.groupShade);
        return shoulder?gui::mix(grey(236),shade,.28f):shade;
    }
    if(!shoulder && row.faceColor)return 0xff000000u|*row.faceColor;
    const auto base=shoulder || row.face==KeyFace::White?theme.keyWhite:
        row.face==KeyFace::Black?theme.keyBlack:greyKey(theme);
    return base;
}
void AppShell::drawKeyboardGreyShoulder(const PitchRowDescriptor &row,gui::Rect key,bool vertical) {
    if(!row.greyShoulder)return;
    const auto &shoulder=*row.greyShoulder;
    const auto color=shoulder.color?0xff000000u|*shoulder.color:greyKey(g().theme());
    g().dl().fill(vertical?key.takeTop(key.h*shoulder.width):key.takeLeft(key.w*shoulder.width),color);
}
void AppShell::storeKeyboardConfig() {
    rollRows_.clear();
    try {writeKeyboardLayout(user_/"roll-keyboard.json",rollKeyboard_);}
    catch(const std::exception &e) {status_=e.what();}
    g().requestRedraw();
}
KeyboardRows &AppShell::keyboardRowsFor(const PatternPitchGrid *base,const Marker *marker) {
    const auto *active=marker?&*marker->scaleGrid:base;
    PatternPitchGrid project;
    if(!active){project={document_.tuning,document_.edo};active=&project;}
    static const ScaleAppearance empty;
    const auto &pattern=document_.patterns[patternIndex_];
    const auto &appearance=marker?marker->appearance:!base?document_.appearance.get():
        pattern.pitchGrid && base==&*pattern.pitchGrid?pattern.appearance.get():empty;
    const PatternPitchGrid *marked=nullptr;
    if(marker) {
        const auto source=std::ranges::find(document_.markers,marker->id,&Marker::id);
        if(source!=document_.markers.end() && source->scaleGrid)marked=&*source->scaleGrid;
    }
    const auto tonic=marker?std::optional{int(std::lround(69.+(active->scale.rootCents-marker->scaleRootOffsetCents)/100.))}:std::nullopt;
    const bool custom=marker && marker->keyboardMode==MarkerKeyboardMode::Custom && marker->keyboardLayout;
    const auto &layout=custom?*marker->keyboardLayout:rollKeyboard_;
    const auto notation=custom?marker->keyboardNotation:rollNotation_;
    const int referenceEdo=custom?marker->keyboardReferenceEdo:0;
    auto &model=rollRows_[marker?marker->id:std::string{}];
    if(!model || !model->matches(*active,appearance,layout,document_.referenceHz,notation,flatNames_,tonic,marked,referenceEdo))
        model=std::make_unique<KeyboardRows>(document_,*active,appearance,layout,notation,flatNames_,tonic,marked,nullptr,referenceEdo);
    return *model;
}
const PatternPitchGrid *AppShell::rollKeyboardBase(const Pattern &pattern) const {
    if(rollKeyboard_.tuning && pattern.keyboardFallback)return &*pattern.keyboardFallback;
    const auto *grid=patternTuningGrid(document_,pattern);
    // The stored fallback can still supply pitch snapping after switching back to reference keys.
    if(pattern.keyboardFallback && grid==&*pattern.keyboardFallback)return nullptr;
    return grid;
}

std::vector<Marker> AppShell::rollKeyboardMarkers(const Pattern &pattern,std::string_view channel) {
    return rollMarkers(document_,pattern.id,channel,clipSelection_,playbackBeat(),true,
        [&](const Marker &marker){return tuningKeyboardFor(nullptr,&marker);});
}

bool AppShell::tuningKeyboardFor(const PatternPitchGrid *base,const Marker *marker) {
    if(marker) {
        if(marker->keyboardMode!=MarkerKeyboardMode::Automatic)
            return marker->keyboardMode==MarkerKeyboardMode::Custom;
        const auto &grid=*marker->scaleGrid;
        if(!grid.scale.periodic())return rollKeyboard_.tuning;
        if(!grid.scale.keyboardMapping && std::abs(scalePeriod(grid.scale).cents-1200.)>1e-7)return true;
        if(grid.scale.mode=="edo")return grid.edo>=1 && grid.edo<=72 && !grid.scale.keyboardMapping;
        return grid.scale.intervals.size()<=72 && keyboardRowsFor(base,marker).automaticKeyboardEdo()!=0;
    }
    if(rollNotation_!=RollNotation::Automatic)return rollKeyboard_.tuning;
    if(usesDefaultPitchSnapTuning(document_,base))return false;
    const auto &scale=base?base->scale:document_.tuning;
    if(!scale.periodic())return rollKeyboard_.tuning;
    if(!scale.keyboardMapping && std::abs(scalePeriod(scale).cents-1200.)>1e-7)return true;
    const int edo=keyboardRowsFor(base,nullptr).automaticKeyboardEdo();
    return edo!=0 && edo!=12;
}

bool AppShell::tunedNoteNotation(bool tuningKeyboard) const {
    if(frequencyView())return false;
    if(rollNotation_==RollNotation::Automatic)return tuningKeyboard;
    return rollNotation_!=RollNotation::TwelveTone || tuningKeyboard;
}

void AppShell::noteLabelMenuItems() {
    if(g().menuItem(L("Black key note labels"), {}, showBlackNoteLabels_))setShowNoteLabels(true,!showBlackNoteLabels_);
    if(g().menuItem(L("White key note labels"), {}, showWhiteNoteLabels_))setShowNoteLabels(false,!showWhiteNoteLabels_);
    if(g().menuItem(L("Show degree numbers"), {}, rollDegreeNumbers_)) {
        rollDegreeNumbers_=!rollDegreeNumbers_;
        savePreferences();
        g().requestRedraw();
    }
}

void AppShell::keyboardConfigMenu() {
    if(g().beginMenu(L("Enharmonic preference"))) {
        const char *options[]{"Prefer sharps","Prefer flats","Show enharmonic names"};
        for(int i=0;i<3;++i)
            if(g().menuItem(L(options[i]),{},i==(rollKeyboard_.bothNames?2:int(flatNames_)))) {
                setEnharmonicPreference(i);
            }
        g().endMenu();
    }
    if(g().menuItem(L("Keyboard configuration...")))showPanel("roll-keyboard-config",keyboardConfigOpen_);
}
void AppShell::keyboardConfigPanel() {
    auto *draft=markerDraft_ && markerDraft_->keyboardEditorOpen?&*markerDraft_:nullptr;
    auto &layoutSettings=draft?*draft->value.keyboardLayout:rollKeyboard_;
    auto f=[&]() -> std::optional<Form> {
        if(!draft)return dialog("roll-keyboard-config",L("Keyboard configuration..."),keyboardConfigOpen_,548);
        if(!g().beginModal("marker-keyboard-config",L("Marker keyboard configuration"),548,
                          std::min(620.f,g().height()-32),&draft->keyboardEditorOpen))return std::nullopt;
        const auto content=g().windowContent().shrink(12);
        const auto body=content.cutBottom(34);
        const auto origin=g().beginScroll("marker-keyboard-body",body,draft->keyboardEditorContent,draft->keyboardEditorScroll);
        return std::optional<Form>{std::in_place,g(),
            gui::Rect{origin.x,origin.y,body.w-(draft->keyboardEditorContent>body.h?12:0),100000}};
    }();
    if(f) {
        if(!draft) {
            const std::array<std::string_view,2> tabs{L("Keyboard and notation"),L("Instrument key label")};
            const int tab=g().segmented("keyboard-config-tab",f->row(27),tabs,keyboardConfigPage_==2?1:0);
            f->spacing(8);
            if(tab==1) {
                keyboardConfigPage_=2;
                const auto &channel=document_.channels[channelIndex_];
                f->valueRow(L("Instrument"),channel.name);
                f->dim(L("Right-click a key to edit its instrument label."));
                f->spacing(8);
                if(f->button(L("Load key labels...")))requestFile(FileDialogKind::InstrumentKeyLabelsOpen,
                    [this,channelId=channel.id](const auto &path) {
                        auto labels=loadInstrumentKeyLabels(path);
                        const auto target=std::ranges::find(document_.channels,channelId,&Channel::id);
                        if(target==document_.channels.end() ||
                           (labels.midi==target->keyLabels && labels.tuned==target->tunedKeyLabels))return;
                        const auto before=document_;
                        target->keyLabels=std::move(labels.midi);
                        target->tunedKeyLabels=std::move(labels.tuned);
                        changed(before);
                        g().requestRedraw();
                    });
                f->sameLine();
                f->pushDisabled(channel.keyLabels.empty() && channel.tunedKeyLabels.empty());
                if(f->button(L("Save key labels..."),gui::ButtonStyle::Accent))requestFile(FileDialogKind::InstrumentKeyLabelsSave,
                    [this,labels=InstrumentKeyLabels{channel.keyLabels,channel.tunedKeyLabels}](const auto &path) {
                        saveInstrumentKeyLabels(labels,path);
                        status_="Key labels saved.";
                    });
                f->popDisabled();
                endDialog("roll-keyboard-config",f);
                return;
            }
            if(keyboardConfigPage_==2)keyboardConfigPage_=0;
            int layout=rollKeyboard_.tuning?1:0;
            if(f->combo(L("Keyboard layout"),layout,{L("12-EDO reference keyboard"),L("Tuning keyboard")},0)) {
                rollKeyboard_.tuning=layout==1;
                storeKeyboardConfig();
            }
        }
        bool edited=false;
        std::vector<std::string> notationOptions;
        int notation=0,defaultNotation=0;
        for(const auto &option:rollNotationOptions_) {
            if(option.mode==(draft?draft->value.keyboardNotation:rollNotation_))notation=int(notationOptions.size());
            if(option.mode==RollNotation::Automatic)defaultNotation=int(notationOptions.size());
            notationOptions.emplace_back(L(option.label));
        }
        if(f->combo(L("Note notation"),notation,notationOptions,defaultNotation)) {
            if(draft)draft->value.keyboardNotation=rollNotationOptions_[notation].mode;
            else setRollNotation(rollNotationOptions_[notation].mode);
        }
        auto &patternData=document_.patterns[patternIndex_];
        const auto markers=rollKeyboardMarkers(patternData,document_.channels[channelIndex_].id);
        const auto *base=rollKeyboardBase(patternData);
        const auto *marker=rollPitchSnapMarkerAt(markers,keyboardEditBeat_);
        std::optional<Marker> previewMarker;
        if(draft) {
            previewMarker=draft->value;
            previewMarker->scaleGrid=markerPitchSnapGrid(draft->value);
            marker=previewMarker->scaleGrid?&*previewMarker:nullptr;
            auto &model=keyboardRowsFor(base,marker);
            const auto *grid=marker?&*marker->scaleGrid:base;
            const auto &scale=grid?grid->scale:document_.tuning;
            const auto tuningName=scale.mode=="edo"?equalDivisionName(scale,model.count()):L(scale.name.c_str());
            f->valueRow(L(marker?"Marker tuning":"Current tuning"),tuningName);
            const int available=marker?model.compatibleReferenceEdo():0;
            if(available) {
                int pick=model.activeReferenceEdo()?1:0;
                if(f->combo(L("Keyboard reference"),pick,{L("Follow marker tuning"),std::to_string(available)+" EDO"},0)) {
                    draft->value.keyboardReferenceEdo=previewMarker->keyboardReferenceEdo=pick?available:0;
                    edited=true;
                }
            }
        }
        if(!draft) {
            int edo=patternData.keyboardFallback?patternData.keyboardFallback->edo:12;
            const auto edoField=f->row(24);
            g().label(edoField.takeLeft(f->labelWidth()-8),L("Keyboard fallback EDO"));
            if(g().integer("keyboard-pattern-edo",edoField.cutLeft(f->labelWidth()),edo,1,maxTuningDegrees,true,"EDO",{12.})) {
                const auto before=document_;
                if(edo==12)patternData.keyboardFallback.reset();
                else patternData.keyboardFallback=PatternPitchGrid{TuningScale{},edo};
                changed(before);
                rollKeyboard_.tuning=true;
                storeKeyboardConfig();
                base=rollKeyboardBase(patternData);
            }
        }
        std::vector<std::string> options;
        for(auto label:patterns)options.emplace_back(L(label));
        int pattern=int(layoutSettings.pattern);
        if(f->combo(L("Key pattern"),pattern,options)) {
            layoutSettings.pattern=KeyPattern(pattern);
            edited=true;
        }
        const bool custom=layoutSettings.pattern==KeyPattern::Custom;
        if(edited)rollRows_.clear();
        const bool tuningKeyboard=draft || tuningKeyboardFor(base,marker);
        const PatternPitchGrid referenceGrid;
        const auto referenceNotation=frequencyView()?PitchNotation::Frequency:PitchNotation::Reference;
        KeyboardLayout referenceLayout;
        referenceLayout.bothNames=layoutSettings.bothNames;
        std::optional<KeyboardRows> referenceRows;
        if(!tuningKeyboard)referenceRows.emplace(document_,referenceGrid,ScaleAppearance{},referenceLayout,referenceNotation,flatNames_);
        auto &rows=referenceRows?*referenceRows:keyboardRowsFor(base,marker);
        const bool groupedKeys=rows.row(0).layer>=0;
        const auto &theme=g().theme();
        f->spacing(8);
        if(tuningKeyboard && !draft) {
            // The active marker can override the layout selected above.
            const auto &scale=marker?marker->scaleGrid->scale:base?base->scale:document_.tuning;
            const auto name=scale.mode=="edo"?equalDivisionName(scale,rows.count()):L(scale.name.c_str());
            f->valueRow(L("Keyboard preview"),std::string(L("Tuning keyboard"))+" · "+name);
        } else f->heading(L("Keyboard preview"));
        const auto tray=f->row(68);
        g().inset(tray);
        const auto strip=tray.shrink(5,5);
        const int shown=std::min(rows.count(),16);
        const int first=std::clamp(keyboardDegree_-shown/2,0,rows.count()-shown);
        for(int i=0;i<shown;++i) {
            const int degree=i+first;
            const auto &row=rows.row(degree);
            const float keyWidth=strip.w/shown;
            const gui::Rect key{strip.x+i*keyWidth,strip.y,keyWidth-2,strip.h};
            g().dl().fill(key,keyboardGridColor(row));
            const auto face=keyboardFaceColor(row);
            const float bodyHeight=row.layer>=0?key.h-17:key.h;
            drawKeyboardGreyShoulder(row,key.takeTop(bodyHeight),true);
            const auto body=key.takeTop(bodyHeight*row.width);
            g().dl().fill(body,0xff000000u|face);
            const auto ink=299*gui::red(face)+587*gui::green(face)+114*gui::blue(face)>=128000?
                0xff171922u:0xfff7f7f7u;
            const auto text=std::string_view(row.name);
            const auto offset=text.find_last_of("+-");
            if(rows.resolved()==PitchNotation::Reference && body.h>=34 && text.ends_with(" cent") &&
               offset!=text.npos && offset>0 && text[offset-1]==' ' && g().font().measure(text,theme.smallFont)>body.w-4) {
                const auto box=body.shrink(2,(body.h-34)*.5f);
                g().label(box.takeTop(17),text.substr(0,offset-1),ink,theme.smallFont,gui::Align::Center);
                g().label(box.takeBottom(17),text.substr(offset),ink,theme.smallFont,gui::Align::Center);
            } else if(body.h>=15)
                g().label(body.shrink(2,0),text,ink,theme.smallFont,gui::Align::Center);
            if(row.layer>=0)
                g().label(key.takeBottom(17),std::string(1,char('A'+row.layer)),theme.textBright,
                          theme.smallFont,gui::Align::Center);
            if(custom && degree==keyboardDegree_)g().dl().stroke(key,theme.accent,2);
            if(g().hoverable(key))g().tooltip(row.name+"  ·  "+L("Scale degree")+" "+std::to_string(degree));
            if(custom && degree<int(layoutSettings.keys.size()) &&
               g().behavior(g().id("layout-preview-"+std::to_string(degree)),key).clicked) {
                keyboardDegree_=degree;
                keyboardConfigPage_=1;
            }
        }
        if(rows.layoutWarning())f->warning(L(rows.layoutWarning()));
        else if(groupedKeys)
            f->dim(L("Background colors show key groups. Choose just-intonation Color Notation under Note notation."));
        f->spacing(10);
        if(custom) {
            const std::array<std::string_view,2> pages{L("Key layer"),L("Individual key")};
            keyboardConfigPage_=g().segmented("keyboard-edit-page",f->row(27),pages,keyboardConfigPage_);
            f->spacing(6);
        } else f->heading(L("Key layer"));
        const std::array<std::string_view,3> faces{L("White key"),L("Grey key"),L("Black key")};
        if(custom && keyboardConfigPage_==1) {
            int count=int(layoutSettings.keys.size());
            if(f->integer(L("Keys per period"),count,1,maxTuningDegrees)) {
                layoutSettings.keys.resize(count);
                edited=true;
            }
            keyboardDegree_=std::clamp(keyboardDegree_,0,count-1);
            f->integer(L("Scale degree"),keyboardDegree_,0,count-1);
            auto &key=layoutSettings.keys[keyboardDegree_];
            int face=int(key.face);
            if(f->combo(L("Key style"),face,{L("White key"),L("Grey key"),L("Black key")})) {
                key.face=KeyFace(face);
                edited=true;
            }
            edited|=f->slider(L("Key width"),key.width,.1f,1.f);
            edited|=f->textField(L("Note name override"),key.name);
            edited|=f->textField(L("Degree background"),key.background,"#RRGGBB");
            edited|=f->checkbox(L("Group boundary"),key.group);
            f->sameLine();edited|=f->checkbox(L("Period boundary"),key.period);
        } else {
            keyboardLayer_=g().segmented("keyboard-layer",f->row(27),faces,keyboardLayer_);
            f->spacing(6);
            auto &layer=layoutSettings.layers[keyboardLayer_];
            const auto [minWidth,maxWidth]=keyboardLayerWidthRange(layoutSettings.pattern,KeyFace(keyboardLayer_));
            float width=std::clamp(layer.width,minWidth,maxWidth);
            if(f->slider(L("Layer width"),width,minWidth,maxWidth)) {
                layer.width=width;
                edited=true;
            }
            edited|=f->slider(L("Grid brightness"),layer.brightness,0.f,1.f);
            if(!groupedKeys && layoutSettings.pattern!=KeyPattern::Groups)
                edited|=f->textField(L("Key face color"),layer.color,"#RRGGBB");
        }
        layoutSettings.tuning=layoutSettings.tuning || edited || draft;
        const auto valid=[](const auto &color){return color.empty() || appearanceColor(color).has_value();};
        const bool validColors=std::ranges::all_of(layoutSettings.layers,[&](const auto &l){return valid(l.color);}) &&
            std::ranges::all_of(layoutSettings.keys,[&](const auto &k){return valid(k.background);});
        if(edited) {
            rollRows_.clear();
            g().requestRedraw();
            if(validColors && !draft)storeKeyboardConfig();
        }
        if(!validColors)f->warning(L("Enter a color as #RRGGBB."));
        if(draft) {
            const auto used=f->used()+10;
            if(std::abs(draft->keyboardEditorContent-used)>.5f) {
                draft->keyboardEditorContent=used;
                g().requestRedraw();
            }
            g().endScroll(true);
            const auto done=g().windowContent().shrink(12).takeBottom(25).takeRight(94);
            if(g().button(L("Done"),done,gui::ButtonStyle::Accent,validColors))draft->keyboardEditorOpen=false;
            g().endModal();
            return;
        }
        f->spacing(7);
        f->separator();
        const auto reset=L("Restore defaults"), load=L("Load keyboard layout..."), save=L("Save keyboard layout...");
        const auto buttonWidth=[&](std::string_view label){return std::max(76.f,g().font().measure(label,g().fontSize())+24);};
        const auto resetWidth=buttonWidth(reset),loadWidth=buttonWidth(load),saveWidth=buttonWidth(save);
        const auto footer=f->row(26);
        const auto files=footer.w>=resetWidth+loadWidth+saveWidth+16?footer:f->row(26);
        if(g().button(reset,footer.takeLeft(resetWidth))) {
            rollKeyboard_=KeyboardLayout{};
            setRollNotation(RollNotation::Automatic);
            keyboardDegree_=keyboardLayer_=keyboardConfigPage_=0;
            storeKeyboardConfig();
        }
        if(g().button(load,files.cutRight(saveWidth+6).takeRight(loadWidth)))requestFile(FileDialogKind::KeyboardLayoutOpen,[this](const auto &p){
            try {rollKeyboard_=readKeyboardLayout(p);storeKeyboardConfig();}
            catch(const std::exception &e){status_=e.what();}
        });
        if(g().button(save,files.takeRight(saveWidth),gui::ButtonStyle::Accent))requestFile(FileDialogKind::KeyboardLayoutSave,[this](const auto &p){
            try {writeKeyboardLayout(p,rollKeyboard_);}
            catch(const std::exception &e){status_=e.what();}
        });
    }
    if(draft)g().endModal();
    else endDialog("roll-keyboard-config",f);
}
} // namespace cw
