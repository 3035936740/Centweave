// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/TuningBuildControls.h"
#include "core/ScaleBuilder.h"
#include "core/JustScaleGenerator.h"
#include "core/TuningRatio.h"
#include "core/WorkshopPresets.h"
#include "gui/MenuAppearance.h"
#include <charconv>
#include <cstdio>
#include <sstream>
#include <SDL3/SDL_misc.h>
#include <algorithm>

namespace cw {
namespace {
bool regularFields(Form &form,std::vector<std::string> &values,
                   std::span<const ScaleBuilderField> fields,Language language) {
    const auto l=[&](const char *label){return localized(label,language);};
    auto &g=form.gui();
    const auto *preset=regular::findPreset(values[regular::PresetId]);
    bool changed=false;
    if(form.beginCombo(l(fields[regular::PresetId].label.data()),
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
    char hint[32];
    std::snprintf(hint,sizeof(hint),"%.6f",defaults.fifthCents);
    field(regular::Fifth,hint);
    field(regular::FifthsUp);
    field(regular::FifthsDown);
    if(preset->rank==3) {
        std::snprintf(hint,sizeof(hint),"%.6f",defaults.thirdCents);
        field(regular::Third,hint);
        field(regular::ThirdsUp);
        field(regular::ThirdsDown);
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

bool justGeneratorFields(Form &form,std::vector<std::string> &v,Language language,double rootHz) {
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
    if(form.combo(label(ji::Mode),index,modes)) {
        v[ji::Mode]=jiModes[index];changed=true;
    }
    const auto mode=JiMode(index);
    const bool grid=mode==JiMode::Neji || mode==JiMode::Detemper || mode==JiMode::Optimized;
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
    char hz[40];std::snprintf(hz,sizeof(hz),"%.4f Hz",rootHz);
    field(ji::Frequency,hz);
    if(mode!=JiMode::Harmonics && mode!=JiMode::Ringer)field(ji::Period);
    if(mode==JiMode::Free)field(ji::Ratios);
    if(mode==JiMode::Subgroup)field(ji::Subgroup);
    if(mode==JiMode::Fifths)integer(ji::Down,0,int(std::clamp(value(ji::Size,13),1.,double(maxTuningDegrees)))-1);
    if(mode==JiMode::Harmonics)integer(ji::Partial,1,1000000);
    if(mode==JiMode::Ringer || mode==JiMode::Detemper)field(ji::Val,l("Patent val"));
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
    paragraph("The piano roll repeats a fixed set of degrees using the selected scale period. The default is the octave (2/1). Other periods, such as the tritave (3/1), are supported.");
    paragraph("In just intonation and other unequal tunings, each degree uses the frequency ratio chosen by the preset. The same note name can have other pitches in different harmonic contexts.");
    paragraph("In 5-limit just intonation, stacking four perfect fifths gives 81/16 (path A). Two octaves and a just major third give 5/1 (path B).");
    paragraph("The paths differ by 81/80, or about 21.506 cents. This interval is the syntonic comma.");
    paragraph("Centweave uses fixed scale degrees and does not retune pitches based on harmony. Whether a fifth or a major third realizes 3/2 or 5/4 depends on the degrees chosen.");
    paragraph("All presets are available for music creation.");
    g.menuSeparator();
    g.menuLabel(l("Theory references · Xenharmonic Wiki"));
    link("Period","https://en.xen.wiki/w/Period");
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

std::optional<PatternPitchGrid> tuningBuildControls(Form &form,ScaleBuildDraft &draft,Language language,
                                                   double rootCents,double referenceHz,
                                                   std::optional<ScaleBuildSource> *source) {
    const auto l=[&](const char *label){return localized(label,language);};
    auto &g=form.gui();
    const auto buttonWidth=[&](std::string_view label){
        return std::max(64.f,g.font().measure(label,g.fontSize())+24.f);
    };
    const auto aboutLabel=l("About tuning tools");
    const auto header=form.row(24);
    const auto about=header.takeRight(buttonWidth(aboutLabel));
    if(g.button(aboutLabel,about,gui::ButtonStyle::Flat))g.togglePopup("about-tuning-tools");
    tuningAbout(g,about,language);
    if(!draft.open)return {};
    g.label(header.takeLeft(150),l("Scale builder"),g.theme().accent,g.fontSize());

    const auto methods=scaleBuilderSpecs();
    const auto &presets=workshopPresets();
    std::vector<std::string> choices{l("Load preset scale")};
    for(const auto &method:methods)choices.emplace_back(l(std::string(method.name).c_str()));
    if(form.combo(l("Scale source"),draft.method,choices)){
        draft.inputs.clear();
        draft.preview.reset();
        draft.error.clear();
    }
    bool needsBuild=false;
    if(draft.method==0){
        if(form.beginCombo(l("Scale preset"),presets[draft.preset].title,335)){
            std::string_view group;
            for(std::size_t i=0;i<presets.size();++i){
                const auto &preset=presets[i];
                if(preset.group!=group){
                    group=preset.group;
                    g.menuLabel(l(std::string(group).c_str()));
                }
                const gui::Gui::Scope scope(g,std::uint64_t(i));
                if(form.option(preset.title,i==draft.preset))draft.preset=i;
            }
            form.endCombo();
        }
        const auto &preset=presets[draft.preset];
        if(!preset.description.empty())form.dim(preset.description);
    } else {
        const auto &method=methods[std::size_t(draft.method-1)];
        if(draft.inputs.empty()){
            for(const auto &field:method.fields)draft.inputs.emplace_back(field.initial);
            needsBuild=true;
        }
        if(method.name=="Custom JI generator"){
            if(justGeneratorFields(form,draft.inputs,language,referenceHz*std::exp2(rootCents/1200.)))needsBuild=true;
        }else if(method.name=="Regular temperament") {
            if(regularFields(form,draft.inputs,method.fields,language))needsBuild=true;
        }else for(std::size_t i=0;i<method.fields.size();++i){
            const gui::Gui::Scope scope(g,std::uint64_t(i));
            if(form.textField(l(std::string(method.fields[i].label).c_str()),draft.inputs[i]))
                needsBuild=true;
        }
        if(!draft.preview && draft.error.empty())needsBuild=true;
        if(needsBuild && method.name=="Custom JI generator" && g.down()) {
            draft.preview.reset();
            draft.error.clear();
            needsBuild=false;
        }
        if(needsBuild){
            try{
                draft.preview=buildScale(std::size_t(draft.method-1),draft.inputs,referenceHz);
                draft.error.clear();
            }catch(const std::exception &e){draft.preview.reset();draft.error=e.what();}
        }
        if(draft.preview && method.name=="Regular temperament")regularSummary(form,draft.inputs,language);
    }
    if(!draft.error.empty())form.warning(l(draft.error.c_str()));
    const auto actions=form.row(24);
    const auto useLabel=l("Use scale");
    const auto resetLabel=l("Reset to 12-EDO");
    const auto apply=actions.takeRight(buttonWidth(useLabel));
    const auto reset=actions.takeRight(apply.w+6+buttonWidth(resetLabel)).takeLeft(buttonWidth(resetLabel));
    const auto left=actions.cutRight(apply.w+6+reset.w+8);
    if(draft.method==0){
        if(left.w>0.f)g.checkbox(l("Use the preset's reference pitch"),left.shrink(0,1),draft.usePresetRoot,form.enabled());
    } else if(draft.preview){
        const auto &grid=*draft.preview;
        const auto count=grid.scale.mode=="edo"?std::size_t(grid.edo):grid.scale.intervals.size();
        const auto name=grid.scale.mode=="edo"?std::to_string(grid.edo)+" EDO":grid.scale.name;
        const auto summary=std::string(l(name.c_str()))+" · "+std::to_string(count)+" "+l("Scale steps");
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
    const bool use=g.button(useLabel,apply,gui::ButtonStyle::Normal,draft.method==0 || draft.preview.has_value());
    const bool restore=g.button(resetLabel,reset,gui::ButtonStyle::Flat);
    form.separator();
    if(restore){
        draft={};
        if(source)source->reset();
        return PatternPitchGrid{TuningScale{.rootCents=rootCents},12};
    }
    if(!use)return {};
    PatternPitchGrid result;
    if(draft.method==0){
        const auto &preset=presets[draft.preset];
        result.scale=preset.scale;
        result.scale.rootCents=draft.usePresetRoot?hzToCents(preset.baseFrequency,referenceHz):rootCents;
    }else{
        result=std::move(*draft.preview);
        if(methods[std::size_t(draft.method-1)].name!="Custom JI generator" || draft.inputs[ji::Frequency].empty())
            result.scale.rootCents=rootCents;
    }
    if(source) {
        ScaleBuildSource saved;
        if(draft.method==0) {
            saved.preset=presets[draft.preset].title;
            saved.usePresetRoot=draft.usePresetRoot;
        } else {
            saved.method=methods[std::size_t(draft.method-1)].name;
            saved.inputs=draft.inputs;
            draft.preview=result;
        }
        *source=std::move(saved);
        draft.open=false;
    } else draft={};
    return result;
}

void restoreScaleBuildControls(ScaleBuildDraft &draft,const PatternPitchGrid &grid,
                               const std::optional<ScaleBuildSource> &source) {
    if (source && !source->method.empty()) {
        const auto methods=scaleBuilderSpecs();
        const auto method=std::ranges::find(methods,source->method,&ScaleBuilderSpec::name);
        if (method==methods.end() || method->fields.size()!=source->inputs.size()) return;
        draft.method=int(method-methods.begin())+1;
        draft.inputs=source->inputs;
        if(method->name=="Custom JI generator" || method->name=="Regular temperament")draft.preview.reset();
        else draft.preview=grid;
        return;
    }
    const auto &presets=workshopPresets();
    const auto preset=std::ranges::find_if(presets,[&](const WorkshopPreset &choice) {
        return source?choice.title==source->preset:choice.title==grid.scale.name &&
            choice.scale.intervals==grid.scale.intervals && !grid.scale.keyboardMapping;
    });
    if (preset!=presets.end()) {
        draft.preset=std::size_t(preset-presets.begin());
        draft.usePresetRoot=source && source->usePresetRoot;
        return;
    }
    if (source || grid.scale.keyboardMapping) return;
    // Older projects kept the output name and intervals, but no generator inputs.
    const auto methods=scaleBuilderSpecs();
    if (grid.scale.mode=="edo" && grid.scale.name==std::to_string(grid.edo)+"-EDO") {
        draft.method=1;
        draft.inputs={std::to_string(grid.edo),"2/1",""};
        draft.preview=grid;
    } else if (const auto method=std::ranges::find(methods,grid.scale.name,&ScaleBuilderSpec::name);
               grid.scale.mode=="scala" && method!=methods.end()) {
        draft.method=int(method-methods.begin())+1;
        draft.inputs.resize(method->fields.size());
    }
}
}
