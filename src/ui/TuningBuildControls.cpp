// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/TuningBuildControls.h"
#include "core/ScaleBuilder.h"
#include "core/WorkshopPresets.h"
#include <SDL3/SDL_misc.h>
#include <algorithm>

namespace cw {
namespace {
void tuningAbout(gui::Gui &g,gui::Rect anchor,Language language) {
    if(!g.beginPopup("about-tuning-tools",anchor,350))return;
    const auto l=[&](const char *label){return localized(label,language);};
    const auto paragraph=[&](const char *copy){
        const auto text=l(copy);
        const auto row=g.menuRow(g.wrappedHeight(319,text)+9).shrink(5,3);
        g.textWrapped(row,text,g.theme().textDim);
    };
    g.menuLabel(l("Centweave tuning tools"));
    paragraph("Build and import pitch grids for note editing. Supported input files are Scala SCL, AnaMark TUN and SonicWeave SWI.");
    paragraph("Scale Workshop presets provide fixed pitch collections. Maqam, jins and makam practice can use pitches and phrases that vary by context.");
    g.menuSeparator();
    g.menuLabel(l("Supported equal temperament presets"));
    paragraph("Reference colors: 12, 17, 19, 22, 24, 26, 27 and 31 EDO. Other 5–72 EDOs use approximate color mappings.");
    g.menuLabel(l("Supported just intonation presets"));
    paragraph("Part V informs the notation for both just intonation presets. Centweave derives the 53-tone scale by stacking 26 pure fifths (3/2) in each direction from the tonic and folding the pitches into one octave. Both presets use Centweave palettes.");
    const auto link=[&](const char *name,const char *url){
        if(g.menuItem(l(name),{},false,true,gui::Icon::Link) && !SDL_OpenURL(url))g.setClipboard(url);
    };
    link("alt-tuner Manual and Primer · Part V","https://www.tallkite.com/misc_files/alt-tuner_manual_and_primer.pdf#page=163");
    link("Scale Workshop","https://scaleworkshop.plainsound.org/");
    link("Source and MIT license","https://github.com/xenharmonic-devs/scale-workshop/blob/3e92d4f1df388279a5859978f083e50f02ce4a6c/LICENSE");
    link("MaqamWorld","https://www.maqamworld.com/en/maqam.php");
    link("Alsiadi maqam examples","https://www.alsiadi.com/maqamat.html");
    g.endPopup();
}
}

std::optional<PatternPitchGrid> tuningBuildControls(Form &form,ScaleBuildDraft &draft,Language language,
                                                   double rootCents,double referenceHz,
                                                   std::optional<ScaleBuildSource> *source) {
    const auto l=[&](const char *label){return localized(label,language);};
    auto &g=form.gui();
    const auto buttonWidth=[&](std::string_view label){
        return std::max(64.f,g.font().measure(label,g.fontSize())+24.f);
    };
    const auto toggleLabel=l(draft.open?"Hide scale builder":"Build scale...");
    const auto aboutLabel=l("About tuning tools");
    const auto header=form.row(24);
    const auto toggle=header.takeRight(buttonWidth(toggleLabel));
    auto about=header.takeRight(toggle.w+6+buttonWidth(aboutLabel)).takeLeft(buttonWidth(aboutLabel));
    if(g.button(toggleLabel,toggle,gui::ButtonStyle::Normal))draft.open=!draft.open;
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
        for(std::size_t i=0;i<method.fields.size();++i){
            const gui::Gui::Scope scope(g,std::uint64_t(i));
            if(form.textField(l(std::string(method.fields[i].label).c_str()),draft.inputs[i]))
                needsBuild=true;
        }
        if(!draft.preview && draft.error.empty())needsBuild=true;
        if(needsBuild){
            try{
                draft.preview=buildScale(std::size_t(draft.method-1),draft.inputs);
                draft.error.clear();
            }catch(const std::exception &e){draft.preview.reset();draft.error=e.what();}
        }
    }
    form.warning(draft.error);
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
        const auto summary=name+" · "+std::to_string(count)+" "+l("Scale steps");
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
        draft.preview=grid;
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
