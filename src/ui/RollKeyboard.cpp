// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/PitchSymbols.h"
#include "ui/RollMarkerTimeline.h"
#include "project/InstrumentKeyLabelIO.h"
#include "core/WartNotation.h"
#include <SDL3/SDL_misc.h>
#include <cstdio>
#include <numeric>
namespace cw {
namespace {
constexpr const char *patterns[]{"Natural notes","Layered keyboard","5n + 7m layout","Uniform keyboard","Custom keyboard","All white keys (degrees)"};
constexpr gui::Rgba grey(int level) {return gui::rgba(level,level,level);}
gui::Rgba greyKey(const gui::Theme &theme) {return gui::mix(theme.keyWhite,theme.keyBlack,.48f);}

// A read-only illustration of the default C keyboard. Its rows never enter
// the piano-roll cache or the document's pitch grid.
void keyboardGuide(Form &form,int &edo,std::optional<KeyboardRows> &preview,const Document &doc,const Language &language) {
    const auto l=[&](const char *label){return localized(label,language);};
    auto &ui=form.gui();
    static const auto choices=[] {
        std::vector<std::string> items;
        for(int n=5;n<=72;++n)items.push_back(std::to_string(n)+" EDO");
        return items;
    }();
    const auto nav=form.row(26);
    const float width=std::max(94.f,std::max(ui.font().measure(l("Previous EDO"),ui.fontSize()),
                                             ui.font().measure(l("Next EDO"),ui.fontSize()))+24);
    if(ui.button(l("Previous EDO"),nav.takeLeft(width),gui::ButtonStyle::Normal,edo>5))--edo;
    if(ui.button(l("Next EDO"),nav.takeRight(width),gui::ButtonStyle::Normal,edo<72))++edo;
    int index=edo-5;
    if(ui.combo("keyboard-guide-edo",nav.shrink(width+6,0),index,choices))edo=index+5;

    const auto staff=defaultKeyboardStaff(edo);
    const auto wart=defaultKeyboardWart(edo);
    const auto val=edoNotationVal(edo,wart).value();
    const int fifth=val.fifth();
    const int white=3*edo-5*fifth,black=int(val.sharpness());
    if(!preview || preview->count()!=edo)
        preview.emplace(doc,PatternPitchGrid{TuningScale{},edo},ScaleAppearance{},KeyboardLayout{},PitchNotation::Automatic,false,60);
    auto &rows=*preview;
    std::array<int,3> count{};
    std::string names;
    for(int i=0;i<edo;++i) {
        const auto &r=rows.row(i);
        ++count[int(r.face)];
        if(i)names+="  ";
        const auto name=r.name.substr(0,r.name.find_first_of("0123456789-"));
        names+=ui.font().hasPitchSymbols()?pitchSymbols(name):name;
    }
    const auto quantity=[&](KeyFace face,const char *name) {
        return std::string(l(name))+" "+std::to_string(count[int(face)]);
    };
    char cents[32];
    std::snprintf(cents,sizeof(cents),"%.3f ¢",1200./edo);
    form.heading(l("Default keys from C4"));
    std::string keys=quantity(KeyFace::White,"White")+"    "+quantity(KeyFace::Black,"Black");
    if(count[int(KeyFace::Grey)])keys+="    "+quantity(KeyFace::Grey,"Grey");
    form.valueRow(l("Step size"),std::string(cents)+"     ·     "+keys);
    form.wrapped(names,ui.theme().textBright);
    const bool stacked=rows.row(0).layer>=0 && edo!=17;
    const char *description=nullptr;
    switch(staff) {
    case KeyboardStaff::WholeTone:description="Whole tones use every second key of 12 EDO. From C, the first three pitches use white keys and the other three use black keys.";break;
    case KeyboardStaff::QuarterToneSubset:description="The 24 EDO subset takes every third step. A key spans 150 cents. A single arrow changes the spelling by 50 cents.";break;
    case KeyboardStaff::Mosh:description="mosh has three large gaps and four small ones. C–D, E–F and A–B each have room for one black key.";break;
    case KeyboardStaff::Smitonic:description="Smitonic keeps seven white keys. G and A are one step apart, so there is no black key between them.";break;
    case KeyboardStaff::Archaeotonic:description="Archaeotonic has six two-step gaps and one single step from G to A. The last black key is B sharp or C flat in the next octave.";break;
    case KeyboardStaff::Melodic:description="Melodic notation keeps the antidiatonic white keys. Sharps raise and flats lower. The harmonic fifth chain reverses those directions.";break;
    case KeyboardStaff::FifthChain:
        if(!white)description="The cycle of fifths reaches five distinct naturals. E and F coincide, as do B and C. The keyboard uses C, D, E, G and A.";
        else if(!black)description="Seven equally spaced naturals anchor the keyboard. Arrows distinguish the intervening steps when present.";
        else if(stacked)description="Centweave stacks groups of seven white and five black keys. Shades distinguish layers. Layer colors do not change pitch.";
        else if(edo==31)description="One-step inflections are grey. The two black keys in each whole tone distinguish sharps from flats.";
        else if(edo==17 || edo==19)description="Natural notes anchor white keys. Centweave shades adjacent black keys differently to distinguish pitches in the same gap.";
        else description="The fifth chain places F, C, G, D, A, E and B. The natural keyboard uses those letters as white keys and fills the gaps with accidentals.";
        break;
    }
    form.wrapped(l(description));
    if(stacked)form.valueRow(l("Key groups"),"7 × "+std::to_string(white)+"  +  5 × "+std::to_string(black)+"  =  "+std::to_string(edo));

    form.spacing(4);
    form.heading(l("Accidentals"));
    const bool subset=staff==KeyboardStaff::WholeTone || staff==KeyboardStaff::QuarterToneSubset;
    const bool chain=staff==KeyboardStaff::FifthChain || staff==KeyboardStaff::Melodic;
    if(subset)form.wrapped(l("One sharp or flat spans 100 cents on the parent staff. It need not land on another key in this subset."));
    else {
        const int sharp=rows.sharpSteps();
        char signs[72];
        if(sharp)std::snprintf(signs,sizeof(signs),"♯  +%d     ♭  -%d      (+%.3f ¢)",sharp,sharp,1200.*sharp/edo);
        else std::snprintf(signs,sizeof(signs),"♯  0      ♭  0");
        form.valueRow(l("Sharp size"),signs);
        if(!chain)form.dim(l("The sharp raises one step and the flat lowers one. Two spellings between the same white keys name the same pitch."));
    }
    if(edo==14)form.dim(l("B up and C down in the next octave name the same key. Both spellings are one step from a natural."));
    if(edo==17)form.dim(l("A whole tone spans three steps. Each accidental spans two, so D flat comes before C sharp."));
    else if(edo==19)form.dim(l("A whole tone spans three steps. A sharp raises one and a flat lowers one, so C sharp and D flat occupy different keys."));

    form.spacing(4);
    form.heading(l("Fifth-chain notation"));
    // Stepping by g modulo N partitions the pitch classes into gcd(N,g) cycles.
    const int cycles=std::gcd(edo,fifth);
    std::snprintf(cents,sizeof(cents),"%.3f ¢",1200.*fifth/edo);
    form.valueRow(l("Fifth size"),std::to_string(fifth)+"\\"+std::to_string(edo)+"    ·    "+cents);
    form.valueRow(l("One cycle covers"),std::to_string(edo/cycles)+" / "+std::to_string(edo)+"    ·    "+
                  l("Cycles")+"  "+std::to_string(cycles));
    std::string subsets;
    for(int d=2;d<edo;++d)if(edo%d==0) {
        if(!subsets.empty())subsets+=", ";
        subsets+=std::to_string(d);
    }
    if(!subsets.empty())form.valueRow(l("EDO subsets"),subsets+" EDO");
    form.wrapped(l(!black?"Seven fifths close exactly at four octaves. Sharps and flats have no effect in this spelling.":
                          "In fifth-chain notation, a sharp spans seven fifths minus four octaves. A flat moves the other way."));
    std::string formula="7 × "+std::to_string(fifth)+"  −  4 × "+std::to_string(edo)+"  =  "+std::to_string(black);
    if(!wart.empty())formula+="    ("+std::string(wart)+")";
    form.valueRow(l("Fifth chain"),formula);
    if(staff==KeyboardStaff::Melodic)form.dim(l("Melodic notation reverses the sign of this result, so the sharp always raises the pitch."));
    if(edo==52)form.dim(l("From C, the 30-step fifth reaches only even degrees. One arrow reaches the odd degrees. The alternative 31-step fifth (52b) reaches all 52 degrees and gives a nine-step sharp."));
    else if(cycles>1)form.dim(l("One arrow moves one step to a neighboring cycle of fifths."));
    else if(chain && rows.sharpSteps()>1 && edo!=17)form.dim(l("Each arrow moves one step. A sharp can therefore span several arrows."));
    if(!wart.empty())form.dim(l("The default fifth chain uses a narrower fifth. The letter b in the mapping name selects the fifth, not a flat on the key."));
    if(staff!=KeyboardStaff::FifthChain)form.dim(l("Choose Fifth-chain notation under Keyboard and notation for the alternative spelling."));
    form.separator();
    const auto link=[&](const std::string &label,const std::string &url) {
        if(form.button(label,gui::ButtonStyle::Normal,0,url) && !SDL_OpenURL(url.c_str()))ui.setClipboard(url);
    };
    const auto page=std::to_string(edo)+"edo";
    // Some divisions have their article under a hyphenated title.
    constexpr int hyphenated[]{38,39,42,45,47,50,56,61,65,70};
    const auto slug=std::ranges::binary_search(hyphenated,edo)?std::to_string(edo)+"-edo":page;
    link("Xen Wiki · "+page,"https://en.xen.wiki/w/"+slug);
    form.sameLine();
    link("Sharpness","https://en.xen.wiki/w/Sharpness");
    form.sameLine();
    link("Ups and Downs","https://en.xen.wiki/w/Ups_and_downs_notation");
    if(stacked) {
        form.sameLine();
        link("Diatonic range","https://en.xen.wiki/w/Diatonic_range");
    }
    form.dim(l("C4 is the reference here. All examples use the default spelling and do not alter project tuning."));
}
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
    const bool fallback=pattern.keyboardFallback && base==&*pattern.keyboardFallback;
    const auto tonic=marker?std::optional{int(std::lround(69.+(active->scale.rootCents-marker->scaleRootOffsetCents)/100.))}:
        fallback && pattern.keyboardOrigin?std::optional{pattern.keyboardOrigin->tonic()}:std::nullopt;
    const bool custom=marker && marker->keyboardMode==MarkerKeyboardMode::Custom && marker->keyboardLayout;
    static const KeyboardLayout whiteDegrees{.tuning=true,.pattern=KeyPattern::WhiteDegrees};
    const auto &layout=marker && marker->keyboardMode==MarkerKeyboardMode::WhiteDegrees
        ?whiteDegrees:custom?*marker->keyboardLayout:rollKeyboard_;
    const bool numbered=layout.pattern==KeyPattern::WhiteDegrees;
    // Only the implicit keyboard gets a C0 origin. Explicit roots belong to the tuning.
    if(numbered && !marker && usesDefaultPitchSnapTuning(document_,base)) {
        if(base)project=*base;
        project.scale.rootCents=(12-69)*100.;
        active=&project;
    }
    if(numbered && marked && marker->keyboardMode!=MarkerKeyboardMode::Custom)
        active=marked;
    const auto notation=numbered?PitchNotation::Degree:custom?marker->keyboardNotation:rollNotation_;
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
    const auto beat=playbackBeat();
    const auto *clip=rollArrangementClip(document_,pattern.id,channel,clipSelection_,beat,playing_);
    return rollMarkers(document_,pattern.id,channel,clip?clip->id:clipSelection_,beat,true,
        [&](const Marker &marker){return tuningKeyboardFor(nullptr,&marker);});
}

bool AppShell::tuningKeyboardFor(const PatternPitchGrid *base,const Marker *marker) {
    if(marker) {
        if(marker->keyboardMode!=MarkerKeyboardMode::Automatic)
            return marker->keyboardMode!=MarkerKeyboardMode::Off;
        if(rollKeyboard_.pattern==KeyPattern::WhiteDegrees)return true;
        const auto &grid=*marker->scaleGrid;
        if(!grid.scale.periodic())return rollKeyboard_.tuning;
        if(!grid.scale.keyboardMapping && std::abs(scalePeriod(grid.scale).cents-1200.)>1e-7)return true;
        if(grid.scale.mode=="edo")return grid.edo>=1 && !grid.scale.keyboardMapping;
        return keyboardRowsFor(base,marker).automaticKeyboardEdo()!=0;
    }
    if(rollKeyboard_.pattern==KeyPattern::WhiteDegrees)return true;
    if(rollNotation_!=RollNotation::Automatic)return rollKeyboard_.tuning;
    const auto &pattern=document_.patterns[patternIndex_];
    if(rollKeyboard_.tuning && pattern.keyboardOrigin && pattern.keyboardFallback && base==&*pattern.keyboardFallback)
        return true;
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
    if(guide_.open)guideMark("menu/Keyboard configuration...",{});
    if(g().menuItem(L("Keyboard configuration...")))showPanel("roll-keyboard-config",keyboardConfigOpen_);
}
bool AppShell::keyboardOriginFields(Form &form,KeyboardOrigin &origin) {
    const bool note=form.combo(L("Starting note"),origin.note,pitchClassChoices(),0);
    const bool octave=form.integer(L("Starting octave"),origin.octave,0,10,4);
    const bool offset=form.number(L("Root offset (cents)"),origin.offsetCents,-100.,100.,.1,"%+.4f","cent",0.);
    return note || octave || offset;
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
        const bool guided=!draft && guide_.open && guide_.wanted=="keyboard" && !guide_.observed;
        const bool findLayout=guided && guide_.lesson=="roll-menu";
        if(guided)guide_.avoid=dialogRects_.at("roll-keyboard-config");
        if(!draft) {
            const std::array<std::string_view,3> tabs{L("Keyboard and notation"),L("Instrument key label"),L("About")};
            const auto tabArea=f->row(27);
            const int tab=g().segmented("keyboard-config-tab",tabArea,tabs,std::max(0,keyboardConfigPage_-1));
            if(guided && tab!=0) {
                guide_.prompt="Click the Keyboard and notation tab at the top left.";
                guideMark("keyboard",tabArea.takeLeft(tabArea.w/3));
            }
            f->spacing(8);
            if(tab==2) {
                if(keyboardConfigPage_!=3) {
                    const auto &pattern=document_.patterns[patternIndex_];
                    const auto markers=rollKeyboardMarkers(pattern,document_.channels[channelIndex_].id);
                    const auto *marker=rollPitchSnapMarkerAt(markers,keyboardEditBeat_);
                    const int edo=keyboardRowsFor(rollKeyboardBase(pattern),marker).automaticKeyboardEdo();
                    keyboardAboutEdo_=edo>=5 && edo<=72?edo:12;
                    keyboardConfigPage_=3;
                }
                keyboardGuide(*f,keyboardAboutEdo_,keyboardAboutRows_,document_,language_);
                endDialog("roll-keyboard-config",f);
                return;
            }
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
            if(keyboardConfigPage_>=2)keyboardConfigPage_=0;
            int layout=rollKeyboard_.tuning?1:0;
            const auto chooseLayout=[&]{
                if(!findLayout)return f->combo(L("Keyboard layout"),layout,{L("12-EDO reference keyboard"),L("Tuning keyboard")},0);
                const auto reference=L("12-EDO reference keyboard"),tuning=L("Tuning keyboard");
                const auto old=layout;
                if(f->beginCombo(L("Keyboard layout"),layout?tuning:reference)){
                    if(f->option(reference,!layout))layout=0;
                    auto row=g().popupContent().takeTop(22);
                    row.y=g().menuCursor();
                    if(f->option(tuning,layout))layout=1;
                    guidePopupCue(row,"Click Tuning keyboard. The preview will follow the tuning in the piano roll.");
                    f->endCombo();
                }else {
                    guide_.prompt="Click Keyboard layout at the top of the window. Choose Tuning keyboard.";
                    guideMark("keyboard",f->lastRect().cutLeft(f->labelWidth()));
                }
                return layout!=old;
            };
            if(chooseLayout()) {
                rollKeyboard_.tuning=layout==1;
                if(!rollKeyboard_.tuning && rollKeyboard_.pattern==KeyPattern::WhiteDegrees)
                    rollKeyboard_.pattern=KeyPattern::Natural;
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
            f->stretchNumericFields();
            int edo=patternData.keyboardFallback?patternData.keyboardFallback->edo:12;
            const auto edoField=f->row(24);
            g().label(edoField.takeLeft(f->labelWidth()-8),L("Keyboard fallback EDO"));
            const bool divisions=g().integer("keyboard-pattern-edo",edoField.cutLeft(f->labelWidth()),edo,1,maxTuningDegrees,true,"EDO",{12.});
            auto origin=patternData.keyboardOrigin.value_or(KeyboardOrigin{});
            if(!patternData.keyboardOrigin && !base && layoutSettings.pattern==KeyPattern::WhiteDegrees &&
               usesDefaultPitchSnapTuning(document_))origin.octave=0;
            const bool moved=keyboardOriginFields(*f,origin);
            if(divisions || moved) {
                const auto before=document_;
                patternData.setKeyboardFallback(edo,moved?std::optional{origin}:patternData.keyboardOrigin);
                changed(before);
                rollKeyboard_.tuning=true;
                storeKeyboardConfig();
                base=rollKeyboardBase(patternData);
            }
            // Show the keys being edited here even if a local timeline marker
            // has precedence at the current transport position.
            if(patternData.keyboardOrigin && rollKeyboard_.tuning)marker=nullptr;
        }
        // A spelling preference must not force a different pitch grid, or
        // make non-EDO scales request Ups and Downs when switching markers.
        const auto mode=draft?draft->value.keyboardNotation:rollNotation_;
        if((mode==RollNotation::TwelveTone || mode==RollNotation::Automatic || mode==RollNotation::Kud) &&
           (draft || !marker || marker->keyboardMode!=MarkerKeyboardMode::Custom) &&
           (draft || tuningKeyboardFor(base,marker)) && keyboardRowsFor(base,marker).hasSpellingChoice()) {
            const std::array<std::string_view,2> choices{L("Melodic notation"),L("Fifth-chain notation")};
            const auto line=f->row(25);
            g().label(line.takeLeft(f->labelWidth()-8),L("Spelling"));
            const auto area=line.cutLeft(f->labelWidth());
            const int prior=mode==RollNotation::Kud || layoutSettings.fifthChain?1:0;
            const int next=g().segmented("keyboard-spelling",area,choices,prior);
            if(g().hoverable(area))g().tooltip(L("The two systems spell these steps differently. A manually selected wart takes priority."));
            if(next!=prior) {
                layoutSettings.fifthChain=next==1;
                if(draft)previewMarker->keyboardLayout=layoutSettings;
                if(mode==RollNotation::Kud) {
                    if(draft)draft->value.keyboardNotation=previewMarker->keyboardNotation=RollNotation::Automatic;
                    else setRollNotation(RollNotation::Automatic);
                }
                if(!draft)storeKeyboardConfig();
                else g().requestRedraw();
            }
        }
        if((draft || !marker || marker->keyboardMode!=MarkerKeyboardMode::Custom) &&
           (draft || tuningKeyboardFor(base,marker))) {
            const auto &model=keyboardRowsFor(base,marker);
            if(model.resolved()==PitchNotation::Kud &&
               (!model.hasSpellingChoice() || layoutSettings.fifthChain || mode==RollNotation::Kud)) {
                auto &bases=layoutSettings.arrowBases;
                bool enabled=bases.has_value();
                if(f->checkbox(L("Limit arrow bases on the fifth chain"),enabled)) {
                    if(enabled)bases.emplace();
                    else bases.reset();
                    edited=true;
                }
                if(bases) {
                    gui::Gui::Scope scope(g(),"arrow-base-range");
                    const auto line=f->row(25);
                    g().label(line.takeLeft(f->labelWidth()-8),L("Fifth-chain origin"));
                    const auto controls=line.cutLeft(f->labelWidth());
                    const auto resetRange=L("Reset to default");
                    const float resetWidth=std::max(76.f,g().font().measure(resetRange,g().fontSize())+20);
                    if(g().button(resetRange,controls.takeRight(resetWidth))) {
                        *bases=FifthRange{};
                        edited=true;
                    }
                    constexpr std::array<std::string_view,7> letters{"C","D","E","F","G","A","B"};
                    constexpr int fifths[]{0,2,4,-1,1,3,5};
                    const int prior=((bases->origin%7+7)*4)%7;
                    const int choice=g().segmented("base-origin",controls.cutRight(resetWidth+6),letters,prior);
                    if(choice!=prior) {
                        bases->origin=fifths[choice];
                        edited=true;
                    }
                    const auto range=f->row(25);
                    g().label(range.takeLeft(f->labelWidth()-8),L("Fifths down / up"));
                    const auto fields=range.cutLeft(f->labelWidth());
                    const float w=(fields.w-158.f)*.5f;
                    // Translate both ends while keeping the chosen origin inside the range.
                    const auto shift=fields.takeRight(146);
                    if(g().button(L("Down a fifth"),shift.takeLeft(71),gui::ButtonStyle::Normal,
                                  bases->up>0 && bases->down<FifthRange::maxSteps)) {
                        ++bases->down;
                        --bases->up;
                        edited=true;
                    }
                    if(g().button(L("Up a fifth"),shift.takeRight(71),gui::ButtonStyle::Normal,
                                  bases->down>0 && bases->up<FifthRange::maxSteps)) {
                        --bases->down;
                        ++bases->up;
                        edited=true;
                    }
                    edited|=g().integer("base-down",fields.takeLeft(w),bases->down,0,FifthRange::maxSteps,true,{}, {1.});
                    edited|=g().integer("base-up",fields.cutLeft(w+6).takeLeft(w),bases->up,0,FifthRange::maxSteps,true,{}, {5.});
                    if(g().hoverable(shift))g().tooltip(L("Shift both endpoints by one fifth"));
                    std::string chain;
                    for(int k=bases->first();k<=bases->last();++k) {
                        if(k>bases->first()+4 && k<bases->origin-4) {
                            chain+="  …";k=bases->origin-5;continue;
                        }
                        if(k>bases->origin+4 && k<bases->last()-4) {
                            chain+="  …";k=bases->last()-5;continue;
                        }
                        if(!chain.empty())chain+="  ·  ";
                        const auto name=fifthBaseName(k);
                        chain+=k==bases->origin?"["+name+"]":name;
                    }
                    f->wrapped(chain);
                }
                if(edited && draft)previewMarker->keyboardLayout=layoutSettings;
            }
        }
        std::vector<std::string> options;
        for(auto label:patterns)options.emplace_back(L(label));
        int pattern=int(layoutSettings.pattern);
        const auto choosePattern=[&] {
            if(!guided || findLayout)return f->combo(L("Key pattern"),pattern,options);
            const auto wanted=guide_.armed?guide_.previousKeys:KeyPattern::WhiteDegrees;
            bool changed=false;
            if(f->beginCombo(L("Key pattern"),options.at(pattern))) {
                for(int i=0;i<int(options.size());++i) {
                    auto row=g().popupContent().takeTop(22);
                    row.y=g().menuCursor();
                    if(f->option(options[i],pattern==i)){pattern=i;changed=true;}
                    if(i==int(wanted))
                        guidePopupCue(row,guide_.armed?"Choose your previous key pattern to restore the keyboard.":
                            "Click All white keys (degrees). The keyboard preview will change.");
                }
                f->endCombo();
            }
            if(!guide_.popupCue && pattern!=int(wanted)) {
                guide_.prompt=guide_.armed?"Click Key pattern again. Restore the previous layout before trying a marker-specific keyboard.":
                    "Click Key pattern just above the keyboard preview. Choose All white keys (degrees).";
                guideMark("keyboard",f->lastRect().cutLeft(f->labelWidth()));
            }
            return changed;
        };
        if(choosePattern()) {
            layoutSettings.pattern=KeyPattern(pattern);
            if(layoutSettings.pattern==KeyPattern::WhiteDegrees)layoutSettings.tuning=true;
            if(draft)previewMarker->keyboardLayout=layoutSettings;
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
        if(guided && !findLayout && !guide_.popupCue &&
           layoutSettings.pattern==(guide_.armed?guide_.previousKeys:KeyPattern::WhiteDegrees)) {
            if(guide_.armed) {
                guide_.prompt="Click the X on Keyboard configuration to return to the piano roll. The next exercise uses the ruler.";
                guideCloseButton(guide_.avoid);
            }else {
                guide_.prompt="Move the pointer over the preview to check the layout. A marker with its own keyboard can override these keys.";
                guideMark("keyboard",tray);
                if(g().hoverable(tray) && !g().down())guide_.armed=true;
            }
        }
        g().inset(tray);
        const auto strip=tray.shrink(5,5);
        int shown=std::min(rows.count(),16);
        if(rows.resolved()==PitchNotation::Degree) {
            // Leave room for the period suffix even on two- and three-digit degrees.
            const auto label=std::to_string(rows.count()-1)+"@0";
            const float keyWidth=g().font().measure(label,theme.smallFont)+10.f;
            shown=std::clamp(int(strip.w/keyWidth),1,shown);
        }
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
            const auto text=displayPitch(g().font(),row,row.name);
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
            if(g().hoverable(key))g().tooltip(text+"  ·  "+L("Scale degree")+" "+std::to_string(degree));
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
            if(patternData.keyboardOrigin) {
                const auto before=document_;
                patternData.setKeyboardFallback(patternData.keyboardFallback->edo,std::nullopt);
                changed(before);
            }
            rollKeyboard_=KeyboardLayout{};
            setRollNotation(RollNotation::Automatic);
            keyboardDegree_=keyboardLayer_=keyboardConfigPage_=0;
            storeKeyboardConfig();
        }
        if(g().button(load,files.cutRight(saveWidth+6).takeRight(loadWidth)))requestFile(FileDialogKind::KeyboardLayoutOpen,[this](const auto &p){
            try {
                auto before=document_;
                auto &pattern=document_.patterns.at(patternIndex_);
                rollKeyboard_=readKeyboardLayout(p,&pattern);
                if(before.patterns[patternIndex_].keyboardOrigin!=pattern.keyboardOrigin ||
                   before.patterns[patternIndex_].keyboardFallback!=pattern.keyboardFallback)changed(std::move(before));
                storeKeyboardConfig();
            }
            catch(const std::exception &e){status_=e.what();}
        });
        if(g().button(save,files.takeRight(saveWidth),gui::ButtonStyle::Accent))requestFile(FileDialogKind::KeyboardLayoutSave,[this](const auto &p){
            try {writeKeyboardLayout(p,rollKeyboard_,&document_.patterns.at(patternIndex_));}
            catch(const std::exception &e){status_=e.what();}
        });
    }
    if(draft)g().endModal();
    else endDialog("roll-keyboard-config",f);
}
} // namespace cw
