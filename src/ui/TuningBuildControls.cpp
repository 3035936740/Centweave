// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/SubgroupFields.h"
#include "core/ScaleAppearance.h"
#include "ui/AppShell.h"
#include "ui/TuningControls.h"
#include "core/ScaleBuilder.h"
#include "core/RankScale.h"
#include "core/JustScaleGenerator.h"
#include "core/TuningRatio.h"
#include "core/WorkshopPresets.h"
#include "gui/MenuAppearance.h"
#include <array>
#include <bit>
#include <charconv>
#include <cstdio>
#include <sstream>
#include <SDL3/SDL_misc.h>
#include <algorithm>

namespace cw {
namespace {
bool rankFields(Form &form,std::vector<std::string> &values,Language language) {
    const auto l=[&](const char *key){return localized(key,language);};
    auto &g=form.gui();
    const gui::Gui::Scope scope(g,"rank-generators");
    const auto count=rankScale::generators(values.size());
    const auto title=form.row(24);
    const float addWidth=g.font().measure(l("Add scale generator"),g.fontSize())+24;
    const auto add=title.takeRight(addWidth);
    const bool append=g.button(l("Add scale generator"),add,gui::ButtonStyle::Normal,
                               form.enabled() && count<rankScale::maxGenerators);
    const auto rankLabel=title.takeLeft(76);
    g.label(rankLabel,rankScale::displayName(values.size()),g.theme().accent);
    if(g.hoverable(rankLabel))g.tooltip(l("Rank counts independent generators, including the period. The displayed rank counts the configured axes. Coincident pitches merge."));
    g.label(title.cutLeft(76).cutRight(addWidth+6),R"(3/2   ·   700c   ·   18\31   ·   [-1 1 0⟩)",g.theme().textDim);
    const auto &t=g.theme();
    const float width=std::clamp(std::floor((form.width()-68.f)*.15f),60.f,94.f);
    const auto cells=[&](gui::Rect row) {
        gui::Row controls(row.cutLeft(36).cutRight(29),6);
        const auto down=controls.fromRight(width),up=controls.fromRight(width);
        const auto actual=controls.fromRight(88);
        const auto input=controls.next(std::min(154.f,controls.remaining()*.42f));
        return std::array{input,controls.rest(),actual,up,down};
    };
    const auto head=form.row(21);
    g.dl().fill(head,t.panelDark);
    const auto header=cells(head);
    const char *titles[]{"Generator interval","Cent offsets","Actual cents","Generators up","Generators down"};
    for(int j=0;j<5;++j)g.label(header[j],l(titles[j]),t.textDim,t.smallFont,gui::Align::Center);
    bool changed=false;
    for(std::size_t row=0;row<count;++row) {
        const gui::Gui::Scope rowScope(g,std::uint64_t(row));
        const auto band=form.row(29);
        g.dl().fill(band,row%2?t.panelAlt:t.panelInset);
        const auto rect=band.shrink(0,3);
        const auto fields=cells(rect);
        const auto i=rankScale::offset(row);
        g.label(rect.takeLeft(36),"G"+std::to_string(row+1),t.accent,0,gui::Align::Center);
        auto interval=values[i].substr(0,values[i].find('~'));
        if(g.textField("interval",fields[0],interval,"3/2",form.enabled())) {
            values[i]=interval;changed=true;
        }
        try {
            auto axis=rankScale::generatorSetting(values[i]);
            if(g.slider("trim",fields[1],axis.trim,-50.,50.,"%+.6f",form.enabled(),false,
                        {.defaultValue=0.,.sampleDragEnd=true,.bipolarTrack=true})) {
                char digits[48];
                const auto end=std::to_chars(digits,digits+sizeof digits,axis.trim).ptr;
                values[i]=axis.base;
                if(axis.trim!=0.)values[i]+="~"+std::string(digits,end);
                changed=true;
            }
            char value[48];
            std::snprintf(value,sizeof value,"%.5f¢",axis.baseCents+axis.trim);
            g.label(fields[2],value,axis.trim==0.?t.textBright:t.accent,t.smallFont,gui::Align::Center);
            if(g.hoverable(fields[1])) {
                std::snprintf(value,sizeof value,"%+.6f¢",axis.trim);
                g.tooltip(value);
            }
        } catch(const std::invalid_argument &) {
            g.label(fields[2],"—",t.textDim,0,gui::Align::Center);
        }
        if(g.textField("up",fields[3],values[i+1],"0",form.enabled()))changed=true;
        if(g.textField("down",fields[4],values[i+2],"0",form.enabled()))changed=true;
        if(g.iconButton("remove",gui::Icon::Trash,rect.takeRight(24),false,l("Remove generator"),
                        form.enabled() && count>1)) {
            // G1 precedes the saved period fields. Promote G2 when removing G1.
            const auto start=values.begin()+rankScale::offset(std::max<std::size_t>(1,row));
            if(!row)std::copy_n(start,rankScale::stride,values.begin());
            values.erase(start,start+rankScale::stride);
            return true;
        }
    }
    if(append) {
        std::string next;
        for(int prime:tuningPrimes()) {
            if(prime<5)continue;
            const auto candidate=std::to_string(prime)+"/"+std::to_string(std::bit_floor(unsigned(prime)));
            if(std::ranges::find(values,candidate)==values.end()){next=candidate;break;}
        }
        const auto up=values[rankScale::repeats];
        values.insert(values.end(),{next,up,"0"});
        changed=true;
    }
    return changed;
}

bool regularFields(Form &form,std::vector<std::string> &values,
                   std::span<const ScaleBuilderField> fields,Language language,bool advanced) {
    const auto l=[&](const char *label){return localized(label,language);};
    auto &g=form.gui();
    const auto *preset=regular::findPreset(values[regular::PresetId]);
    bool changed=false;
    if(!advanced && form.beginCombo(l(fields[regular::PresetId].label.data()),
                       preset?l(preset->name.data()):l("Unknown regular temperament preset."))) {
        int rank=0;
        for(const auto &choice:regular::presets()) {
            if(rank!=choice.rank) {
                rank=choice.rank;
                g.menuLabel(l(rank==2?"Rank 2":"Rank 3"));
            }
            if(form.option(l(choice.name.data()),preset==&choice)) {
                if(preset!=&choice) {
                    values=regular::defaultInputs(choice);
                    preset=&choice;
                    changed=true;
                }
            }
        }
        form.endCombo();
    }
    if(!preset)return changed;
    const auto defaults=regular::tuning(*preset,regular::defaultInputs(*preset));
    const auto field=[&](regular::Field index,std::string_view placeholder={}) {
        if(form.textField(l(fields[index].label.data()),values[index],placeholder))changed=true;
    };
    if(advanced) {
        char hint[32];
        std::snprintf(hint,sizeof(hint),"%.6f",defaults.fifthCents);
        field(regular::Fifth,hint);
        if(preset->rank==3) {
            std::snprintf(hint,sizeof(hint),"%.6f",defaults.thirdCents);
            field(regular::Third,hint);
        }
    } else {
        field(regular::FifthsUp);
        field(regular::FifthsDown);
        if(preset->rank==3) {
            field(regular::ThirdsUp);
            field(regular::ThirdsDown);
        }
    }
    return changed;
}

void regularSummary(Form &form,std::span<const std::string> values,Language language) {
    const auto *preset=regular::findPreset(values[regular::PresetId]);
    if(!preset)return;
    const auto tuning=regular::tuning(*preset,values);
    form.valueRow(localized("Tempered commas",language),preset->commas);
    char mapping[128];
    if(tuning.seventhCents)
        std::snprintf(mapping,sizeof(mapping),"3/2 = %.4f c   5/4 = %.4f c   7/4 = %.4f c",
                      tuning.fifthCents,tuning.thirdCents,*tuning.seventhCents);
    else
        std::snprintf(mapping,sizeof(mapping),"3/2 = %.4f c   5/4 = %.4f c",
                      tuning.fifthCents,tuning.thirdCents);
    form.dim(mapping);
}

bool justGeneratorFields(Form &form,std::vector<std::string> &v,Language language,double rootHz,bool advanced,std::string &jiBound) {
    const auto l=[&](const char *s){return localized(s,language);};
    const auto label=[&](ji::Field field){return l(ji::fields[field].label.data());};
    bool changed=false;
    const auto value=[&](ji::Field field,double fallback){
        double parsed=0;
        const auto &s=v[field];
        auto [end,err]=std::from_chars(s.data(),s.data()+s.size(),parsed);
        return err==std::errc{} && end==s.data()+s.size() && std::isfinite(parsed)?parsed:fallback;
    };
    const auto integer=[&](ji::Field field,int low,int high,const char *caption=nullptr) {
        int n=int(std::clamp(value(field,low),double(low),double(high)));
        if(form.integer(caption?l(caption):label(field),n,low,high)){v[field]=std::to_string(n);changed=true;}
    };
    const auto slider=[&](ji::Field field,double high){
        double n=value(field,0.);
        if(form.slider(label(field),n,0.,high,field==ji::Deviation?"%.2f cent":"%.2f")){
            v[field]=std::to_string(n);changed=true;
        }
    };
    const auto field=[&](ji::Field f,std::string_view hint={}){
        if(form.textField(label(f),v[f],hint))changed=true;
    };
    std::vector<std::string> modes;
    for(auto name:jiModes)modes.emplace_back(l(name.data()));
    auto found=std::ranges::find(jiModes,v[ji::Mode]);
    int index=found==jiModes.end()?int(JiMode::Neji):int(found-jiModes.begin());
    if(!advanced && form.combo(label(ji::Mode),index,modes)) {
        v[ji::Mode]=jiModes[index];changed=true;
    }
    const auto mode=JiMode(index);
    const bool grid=mode==JiMode::Neji || mode==JiMode::Detemper || mode==JiMode::Optimized;
    if (!advanced) {
        if(mode!=JiMode::Free)
            integer(ji::Size,1,grid || mode==JiMode::Ringer?256:mode==JiMode::Harmonics?1000:maxTuningDegrees);
        if(mode!=JiMode::Harmonics && mode!=JiMode::Fifths && mode!=JiMode::Subgroup) {
            auto &g=form.gui();
            const auto row=form.row(22);
            g.label(row.takeLeft(form.labelWidth()),label(ji::Limit),g.theme().text);
            const auto area=row.cutLeft(form.labelWidth());
            bool automatic=v[ji::Limit]=="Auto";
            if(g.checkbox(l("Auto"),area.takeLeft(72),automatic,form.enabled())) {
                v[ji::Limit]=automatic?"Auto":"5";changed=true;
            }
            if(!automatic) {
                int limit=int(std::clamp(value(ji::Limit,5),2.,double(maxRatioPresetPrime)));
                if(g.integer("ji-prime",area.cutLeft(76),limit,2,maxRatioPresetPrime,form.enabled(),{},
                             {5,nullptr,false,tuningPrimes()})) {
                    v[ji::Limit]=std::to_string(limit);changed=true;
                }
            }
        }
        if(mode==JiMode::Free)field(ji::Ratios);
        if(mode==JiMode::Subgroup)field(ji::Subgroup,"2.3.25.7.13/11");
        if(mode==JiMode::Fifths)integer(ji::Down,0,int(std::clamp(value(ji::Size,13),1.,double(maxTuningDegrees)))-1);
        if(mode==JiMode::Harmonics)integer(ji::Partial,1,1000000);
        return changed;
    }
    char hz[40];std::snprintf(hz,sizeof(hz),"%.4f Hz",rootHz);
    field(ji::Frequency,hz);
    if(mode==JiMode::Ringer || mode==JiMode::Detemper) {
        std::vector<int> counts;
        try {
            if(!v[ji::ValWarts].empty())counts=parseMappingNumbers(v[ji::ValWarts]);
            const bool explicitVal=v[ji::Val].starts_with('<');
            if(subgroupField(form,label(ji::ValBasis),v[ji::ValBasis],jiBound,int(std::clamp(value(ji::Size,12),1.,256.)),
                             &counts,explicitVal?&v[ji::Val]:nullptr)) {
                changed=true;
                if(explicitVal && !v[ji::Val].starts_with('<'))v[ji::Val]="<"+v[ji::Val]+"]";
            }
            field(ji::Val,l("Patent val"));
            if(!v[ji::Val].starts_with('<') && wartFields(form,v[ji::ValBasis],counts))changed=true;
            v[ji::ValWarts]=mappingNumbers(counts);
        } catch(const std::invalid_argument &error) {form.warning(l(error.what()));}
    }
    if(mode==JiMode::Neji)integer(ji::Denominator,0,1000000);
    const bool fixed=mode==JiMode::Neji && value(ji::Denominator,0)>0;
    if(mode==JiMode::Prime || mode==JiMode::Subgroup || mode==JiMode::Ringer || (grid && !fixed))
        integer(ji::Bound,2,mode==JiMode::Ringer?8191:512,mode==JiMode::Ringer?"Highest odd harmonic":nullptr);
    if(grid) {
        if(!fixed)slider(ji::Complexity,100.);
        slider(ji::Deviation,1200.);
        if(mode==JiMode::Optimized)slider(ji::PairWeight,100.);
        field(ji::Required);
        auto text=v[ji::Required];
        for(char &c:text)if(c==',' || c==';')c=' ';
        std::istringstream input(text);
        std::vector<std::string> intervals;
        for(std::string s;input>>s;)intervals.push_back(std::move(s));
        for(auto name:{"3/2","4/3","5/4"}) {
            const auto matches=[&](const auto &s){return parseTuningRatio(s)==parseTuningRatio(name);};
            bool selected=std::ranges::any_of(intervals,matches);
            if(name!=std::string_view("3/2"))form.sameLine();
            if(form.checkbox(name,selected)) {
                if(selected)intervals.emplace_back(name);else std::erase_if(intervals,matches);
                v[ji::Required].clear();
                for(const auto &s:intervals){if(!v[ji::Required].empty())v[ji::Required]+=' ';v[ji::Required]+=s;}
                changed=true;
            }
        }
    }
    return changed;
}

void fixedOctaveScaleAbout(gui::Gui &g,Language language) {
    const auto l=[&](const char *label){return localized(label,language);};
    const auto paragraph=[&](const char *copy){
        const auto text=l(copy);
        const auto row=g.menuRow(g.wrappedHeight(g.popupContent().w-20,text)+6).shrink(5,2);
        g.textWrapped(row,text,g.theme().textDim);
    };
    const auto link=[&](const char *name,const char *url){
        if(g.menuItem(l(name),{},false,true,gui::Icon::Link) && !SDL_OpenURL(url))g.setClipboard(url);
    };
    g.menuLabel(l("About the tuning system"));
    paragraph("The default period is one octave (2/1). Presets and imported scales keep their own periods.");
    paragraph("To set a custom period, open Preset scales → Build scale → Advanced. If the method supports it, enter a ratio such as 3/1 or a value in cents under Period / Equave.");
    paragraph("In just intonation and other unequal tunings, each degree uses the frequency ratio chosen by the preset. The same note name can have other pitches in different harmonic contexts.");
    paragraph("In 5-limit just intonation, stacking four perfect fifths gives 81/16 (path A). Two octaves and a just major third give 5/1 (path B).");
    paragraph("The paths differ by 81/80, or about 21.506 cents. This interval is the syntonic comma.");
    paragraph("Centweave uses fixed scale degrees and does not retune pitches based on harmony. Whether a fifth or a major third realizes 3/2 or 5/4 depends on the degrees chosen.");
    paragraph("All presets are available for music creation.");
    g.menuSeparator();
    g.menuLabel(l("Theory references · Xenharmonic Wiki"));
    gui::Row terms(g.menuRow(gui::menuItemHeight),0);
    const float width=terms.area.w*.25f;
    const auto term=[&](const char *name,const char *url) {
        if(g.button(l(name),terms.next(width),gui::ButtonStyle::Flat) && !SDL_OpenURL(url))g.setClipboard(url);
    };
    term("Period","https://en.xen.wiki/w/Period");
    term("Equave","https://en.xen.wiki/w/Equave");
    term("Octave","https://en.xen.wiki/w/Octave");
    term("Equal division","https://en.xen.wiki/w/Equal_division");
    link("Just intonation","https://en.xen.wiki/w/Just_intonation");
    link("Adaptive just intonation","https://en.xen.wiki/w/Adaptive_just_intonation");
    link("Gallery of 12-tone just intonation scales","https://en.xen.wiki/w/Gallery_of_12-tone_just_intonation_scales");
}

void tuningAbout(gui::Gui &g,gui::Rect anchor,Language language) {
    if(!g.beginPopup("about-tuning-tools",anchor,std::min(520.f,g.width()-4)))return;
    const auto l=[&](const char *label){return localized(label,language);};
    const auto paragraph=[&](const char *copy){
        const auto text=l(copy);
        const auto row=g.menuRow(g.wrappedHeight(g.popupContent().w-20,text)+9).shrink(5,3);
        g.textWrapped(row,text,g.theme().textDim);
    };
    const auto link=[&](const char *name,const char *url){
        if(g.menuItem(l(name),{},false,true,gui::Icon::Link) && !SDL_OpenURL(url))g.setClipboard(url);
    };
    fixedOctaveScaleAbout(g,language);
    g.menuSeparator();
    if(!g.beginMenu(l("Tuning tools and references"),true,350)) {
        g.endPopup();
        return;
    }
    g.menuLabel(l("Centweave tuning tools"));
    paragraph("Build and import pitch grids for note editing. Supported input files are Scala SCL, AnaMark TUN and SonicWeave SWI.");
    paragraph("Scale Workshop presets provide fixed pitch collections. Maqam, jins and makam practice can use pitches and phrases that vary by context.");
    if(g.beginMenu("Rank-N",true,350)) {
        paragraph("Rank counts independent generators, including the period. The displayed rank counts the configured axes. Coincident pitches merge.");
        paragraph("Try 3/2 and 5/4 with the default period of 2/1. Set each range independently. Change the period in Advanced.");
        link("Rank and codimension","https://en.xen.wiki/w/Rank");
        link("Rank-3 scale","https://en.xen.wiki/w/Rank-3_scale");
        g.endMenu();
    }
    g.menuSeparator();
    if (g.beginMenu(l("Custom note names"), true, 350)) {
        paragraph("Expand Octave labels to replace the number. For example, setting 5 to ⑤ displays C⑤.");
        paragraph("Use {oct} to place the octave anywhere. At C5, a{oct}b becomes a5b and ab becomes ab5.");
        paragraph(R"(At C5: a\{oct}b becomes a\{oct}b5, a\\{oct}b becomes a\b5, and a\\\{oct}b becomes a\5b.)");
        g.endMenu();
    }
    g.menuSeparator();
    g.menuLabel(l("Supported equal temperament presets"));
    if (g.beginMenu(l("Wart notation"),true,350)) {
        paragraph("For 5–72 EDO, Ups and Downs uses the wart's fifth. A bare EDO number selects the patent val. In prime order (2, 3, 5, ...), 17c maps to <17 27 40]. Subtract the first column from the second for the fifth.");
        paragraph("Use 13b or 18b for the narrower fifth in Part V. Each ^ raises the pitch by one EDO step and each v lowers it by one step.");
        link("Wart notation","https://en.xen.wiki/w/Val#Wart_notation");
        link("Monzo","https://en.xen.wiki/w/Monzo");
        link("Val","https://en.xen.wiki/w/Val");
        link("Comma","https://en.xen.wiki/w/Comma");
        link("Ups and Downs","https://en.xen.wiki/w/Ups_and_downs_notation");
        g.endMenu();
    }
    if (g.beginMenu(l("Supported just intonation presets"),true,350)) {
        paragraph("Part V includes the Wagogo example in 5.1, 19- and 22-tone JI in figures 5.4.6 and 5.5.8, and JI rows in tables 5.10.3 and 5.11.1 for 17 and 31 tones.");
        paragraph("Centweave derives the 41- and 53-tone fifth chains by stacking 20 or 26 pure fifths in each direction. The 31- and 53-tone presets use Centweave palettes.");
        paragraph("Enter exact ratios in Custom scale to use Color Notation. The prime limit filters the original ratios. Raising it above the original limit adds each new prime's octave-reduced ratio and its octave complement.");
        paragraph("Color prefixes follow the prime factors. Centweave blends component colors and uses gray for higher primes without a dedicated swatch.");
        g.endMenu();
    }
    link("alt-tuner Manual and Primer · Part V","https://www.tallkite.com/misc_files/alt-tuner_manual_and_primer.pdf#page=163");
    if(g.beginMenu(l("Custom JI generator"),true,350)){
        paragraph("Scale size counts the tonic once per period. An empty base frequency follows the selected tonic. Free JI takes exact ratios directly.");
        paragraph("Prime Limit and Subgroup choose the simplest reduced ratios by Tenney height within the search bound. Auto uses 5 for Prime Limit JI.");
        paragraph("The fifth chain stacks 3/2 around the tonic. The harmonic series starts at the chosen partial; the last partial divided by the first determines its period.");
        paragraph("NEJI balances grid error in cents with weighted log2(numerator x denominator). Set a harmonic denominator to round each target to the nearest partial instead. Required intervals must fit exactly.");
        paragraph("Detempering requires val times monzo to equal the degree, with the period mapped to the scale size. A blank val uses nearest prime mappings. Enter a wart or an explicit row such as <12 19 28].");
        paragraph("Ringer pins consecutive low odd harmonics compatible with the chosen val and pitch order, then fills missing degrees. Optimized JI refines the grid solution using pairwise Tenney heights.");
        link("Scale Workshop generators","https://github.com/xenharmonic-devs/scale-workshop/tree/3e92d4f1df388279a5859978f083e50f02ce4a6c/src/components/modals");
        link("Monzos and interval space","https://en.xen.wiki/w/Monzos_and_interval_space");
        link("Detempering","https://en.xen.wiki/w/Detempering");
        link("Ringer Scale","https://en.xen.wiki/w/Ringer_scale");
        g.endMenu();
    }
    if(g.beginMenu(l("Regular temperament sources"),true,380)) {
        link("Regular temperament","https://en.xen.wiki/w/Regular_temperament");
        paragraph("Stack fifths above and below 1/1, or use two generators for Marvel. The scale repeats at 2/1. Septimal meantone and Marvel use 7-limit POTE sizes generated by the temperaments library.");
        link("Scale Workshop scale design","https://github.com/xenharmonic-devs/scale-workshop/wiki/Scale-design");
        link("Temperaments library","https://github.com/xenharmonic-devs/temperaments");
        link("Quarter-comma meantone","https://en.xen.wiki/w/Quarter-comma_meantone");
        link("1/3-comma Meantone","https://en.xen.wiki/w/1/3-comma_meantone");
        link("2/7-comma Meantone","https://en.xen.wiki/w/2/7-comma_meantone");
        link("Septimal meantone","https://en.xen.wiki/w/5L_2s/Temperaments#Septimal_meantone");
        link("Marvel","https://en.xen.wiki/w/Marvel#Norm-based_tunings");
        g.endMenu();
    }
    if(g.beginMenu(l("Historical tuning sources"),true,405)){
        link("Historical temperaments - Xen Wiki","https://en.xen.wiki/w/Historical_temperaments");
        link("Well temperament - Xen Wiki","https://en.xen.wiki/w/Well_temperament");
        link("Vallotti and Young keyboard mappings - Xen Wiki","https://en.xen.wiki/w/Vallotti");
        link("Meantone - Xen Wiki","https://en.xen.wiki/w/Meantone_temperament");
        link("Young temperament - Wikipedia","https://en.wikipedia.org/wiki/Young_temperament");
        link("Werckmeister temperament - Wikipedia","https://en.wikipedia.org/wiki/Werckmeister_temperament");
        g.menuSeparator();
        g.menuLabel(l("Original publications"));
        link("Werckmeister - Musicalische Temperatur (1691)",
             "https://imslp.org/wiki/Musicalische_Temperatur_(Werckmeister%2C_Andreas)");
        link("Kirnberger - Letter to Forkel (1871 printing)","https://harpsichords.pbworks.com/f/Kirn_1871.html");
        link("Vallotti - Trattato, Book II (1950 edition)","https://books.google.com/books?id=7lFbAAAAcAAJ");
        link("Young - Royal Society paper (1800), pp. 143-147","https://archive.org/details/philtrans09850747/09850747");
        link("Salinas - De musica libri septem (1577)","https://gredos.usal.es/handle/10366/19525");
        link("Kellner - Was Bach a Mathematician? (1978)","https://www.harpsichord.org.uk/wp-content/uploads/2015/04/bachmath.pdf");
        g.endMenu();
    }
    link("Scale Workshop","https://scaleworkshop.plainsound.org/");
    link("Source and MIT license","https://github.com/xenharmonic-devs/scale-workshop/blob/3e92d4f1df388279a5859978f083e50f02ce4a6c/LICENSE");
    link("MaqamWorld","https://www.maqamworld.com/en/maqam.php");
    link("Alsiadi maqam examples","https://www.alsiadi.com/maqamat.html");
    g.endMenu();
    g.endPopup();
}
}

void fixedOctaveScaleNotice(gui::Gui &g,gui::Rect anchor,Language language) {
    if(!g.beginPopup("fixed-octave-scale-notice",anchor,std::min(520.f,g.width()-4),0,gui::Side::Right))return;
    fixedOctaveScaleAbout(g,language);
    if(g.selectable(localized("OK",language),g.menuRow(gui::menuItemHeight),false))g.closePopup();
    g.endPopup();
}

namespace {
bool advancedField(std::string_view name) {
    return name=="Rotation" || name=="Generator direction" || name=="Structure" || name=="Number of periods" || name=="Degree indices (blank for all)" ||
        name=="Subdivisions per step" || name=="Reverse intervals (0 or 1)" ||
        name=="Keep original unison (0 or 1)" || name=="Brightness (generators up)" ||
        name=="Comma fractions for well temperament (optional)" || name=="Tolerance in cents" ||
        name=="Output exact harmonics (0 or 1)" || name=="Free alignment result (0 for rooted)" ||
        name=="Exact L, M, s intervals (optional)";
}
void periodSummary(Form &form,const PatternPitchGrid &grid,Language language) {
    if (!grid.scale.periodic()) {
        form.valueRow(localized("Pitch count",language),std::to_string(grid.scale.pitchIds.size()));
        return;
    }
    const auto period=scalePeriod(grid.scale);
    char value[160];
    if (period.token.find('/')!=std::string::npos)
        std::snprintf(value,sizeof(value),"%s  =  %.6f ¢",period.token.c_str(),period.cents);
    else
        std::snprintf(value,sizeof(value),"%.10g ¢  ≈  %.12g / 1",period.cents,std::exp2(period.cents/1200.));
    form.valueRow(localized("Repeat interval",language),value);
    if (grid.scale.mode=="edo") {
        std::snprintf(value,sizeof(value),"%.6f ¢",period.cents/grid.edo);
        form.valueRow(localized("Step size",language),value);
    }
}
}
void tuningHeading(Form &form,Language language) {
    auto &ui=form.gui();
    const auto row=form.row(24);
    const auto label=localized("About tuning tools",language);
    const auto about=row.takeRight(std::max(64.f,ui.font().measure(label,ui.fontSize())+20.f));
    ui.label(row.cutRight(about.w+6),localized("Tuning system",language),ui.theme().accent);
    ui.dl().hline(row.x,row.right(),row.bottom()-1,ui.theme().separator);
    if(ui.button(label,about,gui::ButtonStyle::Flat))ui.togglePopup("about-tuning-tools");
    tuningAbout(ui,about,language);
}
std::optional<PatternPitchGrid> AppShell::tuningBuildControls(Form &form,ScaleBuildDraft &draft,
    const PatternPitchGrid &current,ScaleAppearance &appearance,std::optional<ScaleBuildSource> &source,bool forMarker) {
    const auto language=language_;
    const auto referenceHz=document_.referenceHz;
    const auto rootCents=current.scale.rootCents;
    const auto l=[&](const char *label){return localized(label,language);};
    auto &g=form.gui();
    const auto buttonWidth=[&](std::string_view label){
        return std::max(64.f,g.font().measure(label,g.fontSize())+24.f);
    };
    if(!draft.open)return {};
    form.heading(l("Scale builder"));

    const auto methods=scaleBuilderSpecs();
    const auto &presets=workshopPresets();
    if (draft.initialize) {
        const bool restoredMarker=forMarker && (draft.method!=0 || draft.preset!=0);
        draft={};
        draft.open=true;
        if (source || restoredMarker || (current.scale.mode=="edo" &&
            (!current.scale.equalPeriod.empty() || (forMarker && current.edo!=12))))
            restoreScaleBuildControls(draft,current,source);
        if (source && !source->method.empty() && draft.inputs.empty()) draft.useCurrent=true;
        if (!source && (hasScaleAppearance(appearance) || !current.scale.periodic() ||
            (forMarker && !markerDraft_->value.disabledDegrees.empty())) && !draft.method)draft.useCurrent=true;
        if (draft.method==0 && source && !source->preset.empty() && current.scale.periodic())
            draft.fixedPeriod=scalePeriod(current.scale).token;
    }
    const gui::Gui::Scope builderScope(g,"scale-builder");
    std::vector<std::string> choices{l("Load preset scale")};
    for(const auto &method:methods)choices.emplace_back(l(method.name.data()));
    bool needsBuild=false;
    const bool edt=guide_.markerLesson==MarkerLesson::Edt;
    const bool teaching=forMarker && guide_.embedded && (edt || guide_.markerLesson==MarkerLesson::Meantone);
    const auto expected=edt?"Equal temperament":"Historical temperament";
    const auto sourcePicker=[&] {
        if(!teaching)return form.combo(l("Scale source"),draft.method,choices);
        bool changed=false;
        if(form.beginCombo(l("Scale source"),choices[draft.method])) {
            for(int i=0;i<int(choices.size());++i) {
                auto choice=g.popupContent().takeTop(22);
                choice.y=g.menuCursor();
                if(form.option(choices[i],draft.method==i)){draft.method=i;changed=true;}
                if(i>0 && methods[i-1].name==expected)
                    guideMarkerCue(choice,edt?"Click Equal temperament.":"Click Historical temperament.",true);
            }
            form.endCombo();
        }
        return changed;
    };
    if(sourcePicker()){
        draft.useCurrent=false;
        draft.inputs.clear();
        draft.intervalProbe.clear();
        draft.fixedPeriod.clear();
        draft.preview.reset();
        draft.error.clear();
        draft.advanced=false;
    }
    const auto *method=draft.method>0?&methods[draft.method-1]:nullptr;
    if(teaching && (!method || method->name!=expected))
        guideMarkerCue(form.lastRect().cutLeft(form.labelWidth()),
            edt?"Open Scale source and choose Equal temperament.":"Open Scale source and choose Historical temperament.");
    const bool just=method && method->name=="Custom JI generator";
    const bool regular=method && method->name=="Regular temperament";
    if(draft.method==0) {
        if(form.beginCombo(l("Scale preset"),draft.useCurrent?l("Current Centweave tuning"):presets[draft.preset].title,335)){
            std::string_view group;
            for(std::size_t i=0;i<presets.size();++i){
                const auto &preset=presets[i];
                if(preset.group!=group){
                    group=preset.group;
                    g.menuLabel(l(std::string(group).c_str()));
                }
                const gui::Gui::Scope scope(g,std::uint64_t(i));
                if(form.option(preset.title,!draft.useCurrent && i==draft.preset)) {
                    draft.preset=i;
                    draft.useCurrent=false;
                    draft.preview.reset();draft.error.clear();
                    draft.fixedPeriod.clear();
                    needsBuild=true;
                }
            }
            form.endCombo();
        }
        const auto &preset=presets[draft.preset];
        if(!draft.useCurrent && !preset.description.empty())form.dim(preset.description);
    }
    if (method && draft.inputs.empty()) {
        for(const auto &field:method->fields)draft.inputs.emplace_back(field.initial);
        needsBuild=true;
    }
    // Keep the original field order on disk, independent of the order on screen.
    std::optional<std::size_t> periodIndex;
    bool integerEquave=false;
    if(method) for(std::size_t i=0;i<method->fields.size();++i) {
        const auto label=method->fields[i].label;
        if(label=="Period" || label=="Equave" || label=="Integer equave") {
            periodIndex=i;
            integerEquave=label=="Integer equave";
        }
    }
    const auto choice=[&](const char *label,std::string &value,std::initializer_list<const char *> options) {
        std::vector<std::string> names;
        int selected=0;
        for (auto option:options) {
            if (value==option) selected=int(names.size());
            names.emplace_back(l(option));
        }
        if (form.combo(l(label),selected,names)) {
            value=options.begin()[selected];
            needsBuild=true;
        }
    };
    const auto fields=[&](bool advanced) {
        if(!method)return;
        if(just) {
            if(justGeneratorFields(form,draft.inputs,language,referenceHz*std::exp2(rootCents/1200.),advanced,jiBound_))
                needsBuild=true;
        } else if(regular) {
            if(regularFields(form,draft.inputs,method->fields,language,advanced))needsBuild=true;
        } else if(method->name==rankScale::name && !advanced) {
            if(rankFields(form,draft.inputs,language))needsBuild=true;
        } else for(std::size_t i=0;i<method->fields.size();++i) {
            const auto name=method->fields[i].label;
            if(periodIndex==i || name=="Structure" || advancedField(name)!=advanced)continue;
            if(name=="Generator direction") {
                choice(name.data(),draft.inputs[i],{"ascending","descending"});
                continue;
            }
            const gui::Gui::Scope scope(g,std::uint64_t(i));
            if(form.textField(l(name.data()),draft.inputs[i])) needsBuild=true;
            if(teaching && method->name==expected) {
                const auto field=form.lastRect().cutLeft(form.labelWidth());
                const auto &value=draft.inputs[i];
                if(name=="Divisions" && value!="12")guideMarkerCue(field,"Click Divisions. Press Ctrl+A, type 12 and press Enter.");
                if(name=="Pure generator" && value!="3/2")guideMarkerCue(field,"Replace Pure generator with 3/2 and press Enter.");
                if(name=="Comma" && value!="81/80")guideMarkerCue(field,"Replace Comma with 81/80 and press Enter.");
                if(name=="Comma fraction per generator" && value!="-1/4")
                    guideMarkerCue(field,"Set Comma fraction per generator to -1/4, including the minus sign.");
                if(name=="Degree indices (blank for all)" && !value.empty())
                    guideMarkerCue(field,"Clear Degree indices to include all twelve steps.");
            }
        }
    };
    fields(false);
    if(just && (draft.inputs[ji::Mode]==jiModes[int(JiMode::Ringer)] ||
                draft.inputs[ji::Mode]==jiModes[int(JiMode::Harmonics)])) periodIndex.reset();
    if(method && method->name=="Strict Variety 3" && !draft.inputs.back().empty())periodIndex.reset();
    bool analyze=false;
    if(form.selectable(l("Advanced"),false,draft.advanced?gui::Icon::ChevronDown:gui::Icon::ChevronRight)) {
        draft.advanced=!draft.advanced;
        analyze=draft.advanced;
        g.requestRedraw();
    }
    if(teaching && edt && !draft.advanced)
        guideMarkerCue(form.lastRect().takeLeft(114),"Divisions is 12. Click the triangle next to Advanced to show Period / Equave.");
    if(draft.advanced) {
        if (!method && form.checkbox(l("Edit current scale"),draft.useCurrent)) {
            draft.fixedPeriod.clear();
            draft.preview.reset();
            draft.error.clear();
            needsBuild=true;
        }
        const bool structureField=method && (just || method->fields.back().label=="Structure") &&
            (!just || draft.inputs[ji::Mode]==jiModes[int(JiMode::Harmonics)]) &&
            (method->name!="Concordance shell" || draft.inputs[5]=="1");
        const bool currentSet=!method && draft.useCurrent && !current.scale.periodic();
        if (structureField) {
            if (just || method->name=="Harmonic series segment" || method->name=="Subharmonic series segment")
                choice("Structure",just?draft.inputs[ji::Structure]:draft.inputs.back(),{"aperiodic","periodic"});
            else choice("Structure",draft.inputs.back(),{"finite","periodic"});
        } else form.valueRow(l("Structure"),l(currentSet?
            (current.scale.structure==ScaleStructure::Finite?"finite":"aperiodic"):"periodic"));
        if(periodIndex || (!method && !currentSet)) {
            auto &input=periodIndex?draft.inputs[*periodIndex]:draft.fixedPeriod;
            if(!method && input.empty() && !draft.preview && draft.error.empty())
                input=scalePeriod(draft.useCurrent?current.scale:presets[draft.preset].scale).token;
            if(form.textField(l(integerEquave?"Integer equave":"Period / Equave"),input,
                               integerEquave?"2":just?"2/1":"2/1, 11/9, 347.408 cents"))needsBuild=true;
            if(teaching && edt && input!="3/1")
                guideMarkerCue(form.lastRect().cutLeft(form.labelWidth()),"Click Period / Equave. Press Ctrl+A, type 3/1 and press Enter.");
            if (structureField && (just?draft.inputs[ji::Structure]:draft.inputs.back())!="periodic")
                form.dim(l("The last pitch is playable. Pitches do not repeat."));
            else form.wrapped(l("The scale period also defines pitch class equivalence here. An octave is always 2/1 (1200 cents)."),
                         g.theme().textDim);
        } else if (currentSet || (structureField && (just?draft.inputs[ji::Structure]:draft.inputs.back())!="periodic"))
            form.dim(l("The last pitch is playable. Pitches do not repeat."));
        else form.dim(l("The construction determines the repeat interval."));
        fields(true);
        if (regular && form.textField(l("Analyze ratio"),draft.intervalProbe,"81/80")) analyze=true;
    }
    if(!draft.preview && draft.error.empty())needsBuild=true;
    if(needsBuild && just && g.down()) {
        draft.preview.reset();
        draft.error.clear();
        needsBuild=false;
    }
    if(needsBuild) {
        try {
            PatternPitchGrid grid;
            if(method) {
                auto inputs=draft.inputs;
                if(periodIndex && !integerEquave && inputs[*periodIndex].find('\\')==std::string::npos) {
                    auto &input=inputs[*periodIndex];
                    const auto period=parseScalePeriod(input);
                    if(just && !parseTuningRatio(period.token))
                        throw std::invalid_argument("This generator requires an exact period ratio.");
                    input=period.token;
                }
                grid=buildScale(std::size_t(draft.method-1),inputs,referenceHz);
            } else {
                grid=draft.useCurrent ? current : PatternPitchGrid{presets[draft.preset].scale,12};
                if (grid.scale.periodic()) {
                    const auto original=scalePeriod(grid.scale).token;
                    if(!draft.advanced && draft.fixedPeriod.empty() && draft.error.empty())draft.fixedPeriod=original;
                    if(draft.fixedPeriod!=original)grid.scale=withScalePeriod(grid.scale,draft.fixedPeriod);
                }
            }
            if(!just || draft.inputs[ji::Frequency].empty())grid.scale.rootCents=rootCents;
            if (!grid.scale.periodic()) {
                const auto last=scaleCents(grid.scale).back();
                if (!std::isfinite(referenceHz*std::exp2((grid.scale.rootCents+last)/1200.)))
                    throw std::invalid_argument("Scale interval out of range");
            } else if(!grid.scale.keyboardMapping && !std::isfinite(referenceHz*std::exp2(
                    (grid.scale.rootCents+scalePeriod(grid.scale).cents)/1200.)))
                throw std::invalid_argument("Period exceeds the numeric range.");
            draft.preview=std::move(grid);
            draft.error.clear();
        } catch(const std::exception &e) {draft.preview.reset();draft.error=e.what();}
    }
    if (!draft.error.empty())form.warning(l(draft.error.c_str()));
    bool valid=draft.preview.has_value();
    if(draft.preview) {
        auto &grid=*draft.preview;
        if(!just || draft.inputs[ji::Frequency].empty())grid.scale.rootCents=rootCents;
        if(draft.method==0 && !draft.useCurrent && draft.usePresetRoot)
            grid.scale.rootCents=hzToCents(presets[draft.preset].baseFrequency,referenceHz);
        if (!draft.appearanceGrid || *draft.appearanceGrid!=grid) {
            const auto &previous=draft.appearanceGrid?*draft.appearanceGrid:current;
            if(!draft.appearanceGrid) {
                draft.appearance=appearance;
                if(forMarker)draft.disabledDegrees=markerDraft_->value.disabledDegrees;
            }
            if(!sameAppearanceLayout(AppearancePitchGrid(previous,referenceHz),AppearancePitchGrid(grid,referenceHz))) {
                draft.disabledDegrees.clear();
                if (previous.scale.keyboardMapping || grid.scale.keyboardMapping ||
                    previous.scale.periodic()!=grid.scale.periodic() || previous.scale.partialIds!=grid.scale.partialIds)
                    draft.appearance.degrees.clear();
                else {
                    const AppearancePitchGrid next(grid,referenceHz);
                    std::erase_if(draft.appearance.degrees,[&](const auto &entry){return !next.contains(entry.first);});
                }
                const auto naming=frameworkAppearanceGrid(grid);
                if(!naming)draft.appearance.frameworkBackground=draft.appearance.frameworkNotes=draft.appearance.frameworkDegrees=false;
                bool valid=false;
                try {valid=naming && naming->scale.mode=="edo" && edoNotationVal(naming->edo,keyboardWart(naming->edo,draft.appearance));}
                catch(const std::invalid_argument &) {}
                if(!valid) {
                    draft.appearance.wart.clear();draft.appearance.wartBasis.clear();draft.appearance.basisWarts.clear();
                }
            }
            draft.appearanceGrid=grid;
        }
        if(draft.advanced) {
            periodSummary(form,grid,language);
            if(regular)regularSummary(form,draft.inputs,language);
            if (method) {
                if (needsBuild || analyze || draft.analysis.empty()) {
                    try {
                        draft.analysis=scaleBuildAnalysis(std::size_t(draft.method-1),draft.inputs,grid,draft.intervalProbe);
                    } catch (const std::exception &e) {
                        draft.analysis.clear();
                        form.warning(l(e.what()));
                    }
                }
                for (const auto &[label,value]:draft.analysis) form.valueRow(l(label.c_str()),value);
            }
            form.heading(l("Scale appearance and labels"));
            scaleAppearanceFields(form,grid,draft.appearance,draft.degreeScroll,draft.octaveLabelsOpen,
                forMarker?AppearanceTarget::MarkerBuilder:AppearanceTarget::TuningBuilder,0.);
        }
        try {validateScaleAppearance(draft.appearance,grid);}
        catch(const std::exception &e){valid=false;form.warning(l(e.what()));}
    }
    const auto actions=form.row(24);
    const auto useLabel=l("Use scale");
    const auto resetLabel=l("Reset to 12-EDO");
    const auto apply=actions.takeRight(buttonWidth(useLabel));
    const auto reset=actions.takeRight(apply.w+6+buttonWidth(resetLabel)).takeLeft(buttonWidth(resetLabel));
    const auto left=actions.cutRight(apply.w+6+reset.w+8);
    if(draft.method==0 && !draft.useCurrent){
        if(left.w>0.f)g.checkbox(l("Use the preset's reference pitch"),left.shrink(0,1),draft.usePresetRoot,form.enabled());
    } else if(draft.preview){
        const auto &grid=*draft.preview;
        const auto count=grid.scale.mode=="edo"?std::size_t(grid.edo):grid.scale.intervals.size()+!grid.scale.periodic();
        const auto name=method && method->name==rankScale::name?
            rankScale::displayName(draft.inputs.size()):
            grid.scale.mode=="edo"?equalDivisionName(grid.scale,grid.edo):grid.scale.name;
        const auto summary=std::string(l(name.c_str()))+" · "+std::to_string(count)+" "+l(grid.scale.periodic()?"Scale steps":"Pitches");
        if(left.w>0.f){
            const auto caption=l("Scale preview");
            const float captionMin=g.font().measure(caption,g.fontSize())+12.f;
            const float summaryWidth=g.font().measure(summary,g.fontSize());
            const float captionW=left.w-form.labelWidth()>=summaryWidth ? form.labelWidth() : std::min(left.w,captionMin);
            g.label(left.takeLeft(captionW),caption,g.theme().textDim);
            const auto valueRect=left.cutLeft(captionW);
            if(valueRect.w>0.f){
                g.label(valueRect,summary,g.theme().text);
                if(summaryWidth>valueRect.w && g.hoverable(valueRect))g.tooltip(summary);
            }
        }
    }
    const bool use=g.button(useLabel,apply,gui::ButtonStyle::Normal,form.enabled() && valid);
    if(teaching)guideMarkerCue(apply,edt?"Check 12 divisions and 3/1. Click Use scale before Apply.":
        "Check 3/2, 81/80 and -1/4. Click Use scale before Apply.");
    const bool restore=g.button(resetLabel,reset,gui::ButtonStyle::Flat);
    form.separator();
    if(restore){
        draft={};
        if(forMarker)markerDraft_->value.disabledDegrees.clear();
        source.reset();appearance={};
        return PatternPitchGrid{TuningScale{.rootCents=rootCents},12};
    }
    if(!use)return {};
    if(method && periodIndex && !integerEquave && draft.inputs[*periodIndex].find('\\')==std::string::npos) {
        // A legacy source may be restored with a valid output and stale inputs.
        // Validate before moving any of the draft or committing its appearance.
        try {draft.inputs[*periodIndex]=parseScalePeriod(draft.inputs[*periodIndex]).token;}
        catch(const std::invalid_argument &e) {
            draft.error=e.what();
            draft.preview.reset();
            return {};
        }
    }
    PatternPitchGrid result=std::move(*draft.preview);
    if(forMarker)markerDraft_->value.disabledDegrees=draft.disabledDegrees;
    appearance=std::move(draft.appearance);
    // Editing the current grid's labels must preserve its recipe and marker identity.
    if (!method && draft.useCurrent && result==current) {
        draft={};
        if (forMarker) return {};
        return result;
    }
    source.reset();
    if(draft.method==0 && !draft.useCurrent) {
        const auto &preset=presets[draft.preset];
        if(draft.usePresetRoot)result.scale.rootCents=hzToCents(preset.baseFrequency,referenceHz);
        source=ScaleBuildSource{"",std::string(preset.title),{},draft.usePresetRoot};
    } else if(method) {
        source=ScaleBuildSource{std::string(method->name),{},draft.inputs,false};
    }
    if (forMarker) {
        draft.open=draft.advanced=false;
        draft.preview=result;
    } else draft={};
    return result;
}

void restoreScaleBuildControls(ScaleBuildDraft &draft,const PatternPitchGrid &grid,
                               const std::optional<ScaleBuildSource> &source) {
    const auto methodName=[](std::string_view name) {
        return name==rankScale::legacyName?rankScale::name:name;
    };
    if (source && !source->method.empty()) {
        const auto methods=scaleBuilderSpecs();
        const auto method=std::ranges::find(methods,methodName(source->method),&ScaleBuilderSpec::name);
        if (method==methods.end() || (source->inputs.size()>method->fields.size() &&
            !(method->name==rankScale::name && rankScale::validSize(source->inputs.size())))) return;
        draft.method=int(method-methods.begin())+1;
        draft.inputs=source->inputs;
        // Positional sources predate some optional trailing fields. Never
        // shift an existing input, or reinterpret a Scala integer as cents.
        for (std::size_t i=draft.inputs.size();i<method->fields.size();++i)
            draft.inputs.emplace_back(method->fields[i].label=="Structure" && grid.scale.periodic()
                ?"periodic":method->fields[i].initial);
        for (std::size_t i=0;i<method->fields.size();++i) {
            const auto name=method->fields[i].label;
            if ((name=="Period" || name=="Equave") && !draft.inputs[i].empty() &&
                draft.inputs[i].find_first_not_of("0123456789")==std::string::npos) draft.inputs[i]+="/1";
        }
        if(method->name=="Custom JI generator" || method->name=="Regular temperament")draft.preview.reset();
        else draft.preview=grid;
        return;
    }
    const auto &presets=workshopPresets();
    const auto preset=std::ranges::find_if(presets,[&](const WorkshopPreset &choice) {
        return source?choice.title==source->preset:choice.title==grid.scale.name &&
            choice.scale.intervals==grid.scale.intervals && grid.scale.periodic() && !grid.scale.keyboardMapping;
    });
    if (preset!=presets.end()) {
        draft.preset=std::size_t(preset-presets.begin());
        draft.usePresetRoot=source && source->usePresetRoot;
        return;
    }
    if (source || grid.scale.keyboardMapping || !grid.scale.periodic()) return;
    // Older projects kept the output name and intervals, but no generator inputs.
    const auto methods=scaleBuilderSpecs();
    if (grid.scale.mode=="edo") {
        draft.method=1;
        draft.inputs={std::to_string(grid.edo),scalePeriod(grid.scale).token,""};
        draft.preview=grid;
    } else if (const auto method=std::ranges::find(methods,methodName(grid.scale.name),&ScaleBuilderSpec::name);
               grid.scale.mode=="scala" && method!=methods.end()) {
        draft.method=int(method-methods.begin())+1;
        draft.inputs.resize(method->fields.size());
    }
}
}
