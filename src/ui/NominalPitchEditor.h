// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "ui/NominalControls.h"
#include "gui/Gui.h"
#include "core/Localization.h"
#include <stdexcept>

namespace cw::nominal_ui {
inline std::string spellingSuggestion(const NominalSnapResult &hit,int divisions,Language language) {
    auto L=[&](const char *s){return localized(s,language);};
    if(!hit.snapped)return L("No eligible marker degree.");
    std::string result;
    if(!hit.choices.empty()) {
        const auto &c=hit.choices.front();
        result=displayedRatio(c.ratio,hit.delta,c.named());
        if(hit.choices.size()>1)result+=" (+"+std::to_string(hit.choices.size()-1)+")";
    } else result=L("No candidate");
    if(hit.steps && divisions>0)result+="   ·   "+std::to_string(*hit.steps)+"/"+std::to_string(divisions);
    result+="   ·   "+mappingCents(hit.delta);
    if(!hit.choices.empty()) {
        const auto &c=hit.choices.front();
        result+="   ·   "+std::string(L("Deviation"))+" "+mappingCents(c.deviation(),true);
        if(std::abs(c.residual)>mappingPrecision)
            result+="   ·   "+std::string(L("Residual"))+" "+mappingCents(c.residual,true);
    }
    if(hit.distance>mappingPrecision)result+="   ·   "+std::string(L("Pointer"))+" "+mappingCents(hit.distance);
    return result;
}
inline NominalLink gridRule(const NominalSnapResult &hit,std::size_t choice,bool strict) {
    return {.table=hit.binding(choice),.gridBound=strict};
}
inline void storePreference(Document &d,const NominalLinkDraft &edit) {
    if(!edit.remember || !edit.snap || !edit.enabled || edit.choice<0 || edit.edited ||
       edit.binding!=int(NominalBinding::TargetOnset))return;
    const auto &hit=*edit.snap;
    const auto marker=std::ranges::find(d.markers,edit.markerId,&Marker::id);
    if(marker==d.markers.end() || !marker->mapping.get().active())throw std::invalid_argument("Missing interval mapping.");
    auto s=marker->mapping.get();
    const auto ratio=hit.choices.at(edit.choice).ratio;
    if(hit.table)s.snap.preferredByRow[rowPreference(*hit.table)]=ratio;
    else if(hit.steps)s.snap.preferredByStep[*hit.steps]=ratio;
    else return;
    const auto *m=findMapping(d,s.scheme);
    if(!m || !marker->scaleGrid)throw std::invalid_argument("Missing interval mapping.");
    validateMappingSettings(s,intervalPitchGrid(*marker),*m);
    marker->mapping.set(std::move(s));
}
inline std::optional<PitchLinkInterval> choose(NominalLinkDraft &edit,int choice) {
    if(!edit.snap)return {};
    const auto &hit=*edit.snap;
    edit.choice=choice;
    edit.confirmed=true;edit.edited=false;edit.binding=int(NominalBinding::TargetOnset);edit.error.clear();
    edit.gridCents=choice<0;
    edit.enabled=!edit.gridCents;edit.table=hit.table;
    if(edit.gridCents) {
        edit.remember=false;edit.correction=0.;
        return PitchLinkInterval{{},hit.delta};
    }
    const auto &candidate=hit.choices.at(choice);
    edit.table=hit.binding(choice);
    edit.correction=std::abs(candidate.residual)>mappingPrecision?candidate.residual:0.;
    return PitchLinkInterval{{candidate.ratio}};
}
inline void invalidateChoice(NominalLinkDraft &edit) {
    edit.edited=true;edit.remember=false;edit.correction=0.;edit.table.reset();edit.error.clear();
    edit.confirmed=true;edit.choice=-1;edit.gridCents=false;
    edit.targets.reset();edit.displayedCents.reset();
}
inline std::optional<PitchLinkInterval> choiceFields(gui::Gui &ui,NominalLinkDraft &edit,Language language) {
    if(!edit.snap || !edit.choosing)return {};
    auto L=[&](const char *s){return localized(s,language);};
    const auto &hit=*edit.snap;
    auto label=[&](const NominalCandidate &c) {
        auto text=displayedRatio(c.ratio,c.mapped+c.residual,true)+"    "+mappingCents(c.mapped)+"    "+L("Deviation")+" "+mappingCents(c.deviation(),true);
        if(std::abs(c.residual)>mappingPrecision)text+="    "+std::string(L("Correction"))+" "+mappingCents(c.residual,true);
        return text;
    };
    std::optional<PitchLinkInterval> result;
    if(edit.showAlternatives && hit.choices.size()<=4) {
        ui.label(ui.menuRow(20),L("Confirm a spelling or keep the grid interval."),ui.theme().accent,ui.theme().smallFont);
        for(int i=0;i<int(hit.choices.size());++i) {
            gui::Gui::Scope scope(ui,std::uint64_t(i));
            if(ui.selectable(label(hit.choices[i]),ui.menuRow(24),edit.choice==i))result=choose(edit,i);
        }
        if(!edit.requireRatio && ui.selectable(L("Keep grid cents · fixed"),ui.menuRow(24),edit.gridCents))result=choose(edit,-1);
    } else {
        const std::string title=edit.choice>=0?label(hit.choices[edit.choice]):
            edit.gridCents?L("Keep grid cents · fixed"):L("Choose a spelling");
        if(ui.beginCombo("spellings",ui.menuRow(27).shrink(0,2),title,460)) {
            for(int i=0;i<int(hit.choices.size());++i)
                if(ui.selectable(label(hit.choices[i]),ui.menuRow(24),edit.choice==i)) {result=choose(edit,i);ui.closePopup();}
            if(!edit.requireRatio && ui.selectable(L("Keep grid cents · fixed"),ui.menuRow(24),edit.gridCents)) {
                result=choose(edit,-1);ui.closePopup();
            }
            ui.endCombo();
        }
    }
    if(edit.enabled && !edit.markerId.empty() && (hit.table || hit.steps) && edit.choice>=0 &&
       edit.binding==int(NominalBinding::TargetOnset))
        ui.checkbox(L("Remember this choice for this marker"),ui.menuRow(24),edit.remember);
    return result;
}
inline void modeFields(gui::Gui &ui,NominalLinkDraft &edit,Language language) {
    auto L=[&](const char *s){return localized(s,language);};
    const std::string_view modes[]{L("Exact"),L("Nominal")};
    const auto row=ui.menuRow(27).shrink(0,2);
    const int mode=ui.segmented("pitch-meaning",row.takeLeft(156),modes,int(edit.enabled),
        !edit.choosing || edit.confirmed);
    if(mode!=int(edit.enabled)) {
        edit.enabled=mode!=0;
        edit.remember=false;
        edit.error.clear();
    }
    if(edit.enabled)ui.checkbox(L("Primary Tonnetz path"),row.cutLeft(168),edit.primary);
    else ui.label(row.cutLeft(168),L("Prefix a ratio or Monzo with ~"),ui.theme().textDim,ui.theme().smallFont);
}
inline bool bindingFields(gui::Gui &ui,const Document &d,NominalLinkDraft &edit,Language language) {
    auto L=[&](const char *s){return localized(s,language);};
    const std::string_view policy[]{L("Target onset"),L("Source onset"),L("Scheme"),L("Freeze")};
    const int binding=ui.segmented("binding",ui.menuRow(27).shrink(0,2),policy,edit.binding);
    bool changed=binding!=edit.binding;
    if(changed) {
        if(binding==int(NominalBinding::Fixed))edit.freezeFrom=edit.binding;
        else if(binding!=edit.freezeFrom)edit.table.reset();
        edit.binding=binding;edit.remember=false;edit.error.clear();
    }
    if(binding==int(NominalBinding::Scheme)) {
        const auto *current=findMapping(d,edit.scheme);
        if(ui.beginCombo("scheme",ui.menuRow(27).shrink(0,2),current?current->name:L("Choose a project mapping"))) {
            for(const auto &m:d.intervalMappings)if(!m.table()) {
                gui::Gui::Scope key(ui,m.id);
                if(ui.selectable(m.name+"  ·  "+mappingNumbers(m.basis,".")+"    "+m.id.substr(0,6),ui.menuRow(24),edit.scheme==m.id)) {
                    edit.scheme=m.id;edit.table.reset();changed=true;ui.closePopup();
                }
            }
            ui.endCombo();
        }
    }
    return changed;
}

struct EditorPreview {
    std::optional<NominalLink> rule;
    std::optional<PitchLinkInterval> actual;
    std::string error;
};
inline EditorPreview preview(gui::Gui &ui,const Document &d,const Pattern &pattern,const Note &from,const Note &to,
                             const Marker *sourceMarker,const Marker *targetMarker,NominalLinkDraft &edit,
                             const std::optional<PitchLinkInterval> &input,bool bypass,Language language,
                             const auto &candidatesFor) {
    auto L=[&](const char *s){return localized(s,language);};
    EditorPreview out{.actual=input};
    try {
        if(edit.choosing && !edit.confirmed)throw std::invalid_argument("Choose a spelling");
        const double source=hzToCents(from.pitch.hz(d.referenceHz),d.referenceHz);
        if(edit.enabled) {
            bindingFields(ui,d,edit,language);
            if(!input || input->factors.empty())throw std::invalid_argument("A nominal interval needs a ratio or Monzo.");
            const auto binding=NominalBinding(edit.binding);
            const bool fixed=binding==NominalBinding::Fixed;
            const auto mode=fixed?NominalBinding(edit.freezeFrom):binding;
            const auto *marker=mode==NominalBinding::SourceOnset?sourceMarker:targetMarker;
            const auto *m=findMapping(d,mode==NominalBinding::Scheme?edit.scheme:marker?marker->mapping.get().scheme:std::string{});
            NominalLink rule{.binding=mode,.gridBound=edit.gridBound,.primary=edit.primary};
            LinkResolution res;
            if(fixed && edit.original && edit.original->binding==binding && !edit.edited) {
                rule=*edit.original;
                rule.primary=edit.primary;
                res=resolveNominal(d,pattern,from,to,*input,rule);
            } else {
                if(!m)throw std::invalid_argument("Choose a project mapping or enable one at note onset.");
                if(mode==NominalBinding::Scheme)rule.scheme=m->id;
                if(m->table() && marker && marker->scaleGrid) {
                    const auto cache=candidatesFor(marker);
                    if(!cache)throw std::invalid_argument("No eligible marker degree.");
                    const auto &grid=cache->grid();
                    if(!edit.targets || edit.targets->candidates!=cache || edit.targets->source!=source ||
                       edit.targets->input!=*input) {
                        auto options=tableTargets(grid,marker->mapping.get(),source,*input,cache->paths());
                        if(options.empty())throw std::invalid_argument("No eligible marker degree.");
                        // Explicit nominal input may select a unique generator
                        // route. Never auto-choose the nearest unlabelled row.
                        if(!edit.table && options.size()==1 && !options.front().rankSteps.empty())
                            edit.table=options.front();
                        if(edit.table && std::ranges::find(options,*edit.table)==options.end())
                            options.insert(options.begin(),*edit.table);
                        edit.targets=NominalLinkDraft::Targets{cache,source,*input,std::move(options)};
                    }
                    const auto &rows=edit.targets->rows;
                    const auto rowName=[&](const TableBinding &row) {
                        const auto position=grid.match(source);
                        const auto end=grid.position(row.to,position?position->period+row.periods:0);
                        return std::to_string(row.from)+"  →  "+std::to_string(row.to)+"    ·    "+
                              std::to_string(row.periods)+" × "+mappingCents(grid.period)+
                              (end?"    ·    "+mappingCents(end->cents-source,false,6):"");
                    };
                    if(ui.beginCombo("bind-degree",ui.menuRow(27).shrink(0,2),edit.table?rowName(*edit.table):L("Confirm the source and destination degrees."))) {
                        for(const auto &row:rows)if(ui.selectable(rowName(row),ui.menuRow(24),edit.table==row)) {
                            edit.table=row;ui.closePopup();
                        }
                        ui.endCombo();
                    }
                    rule.table=edit.table;
                }
                // A single selected occurrence is sufficient only when the
                // user explicitly requests a frozen relative interval.
                const MappingOnset only{marker};
                res=resolveNominal(d,pattern,from,to,*input,rule,fixed?&only:nullptr);
                rule.mappedCents=res.image.cents;
                if(fixed)rule={.binding=NominalBinding::Fixed,.scheme=res.name,.primary=edit.primary,
                              .mappedCents=res.image.cents};
            }
            const auto just=pitchLinkCents({input->factors});
            auto caption=std::string(L(res.name.c_str()));
            if(res.divisions && !res.image.coordinates.empty())
                caption+="    ·    "+std::to_string(res.image.coordinates[0])+" "+L("steps");
            if(marker && mode!=NominalBinding::Scheme && !fixed)caption+="    ·    "+marker->label;
            const auto row=ui.menuRow(21);
            ui.label(row,caption,ui.theme().accent,ui.theme().smallFont);
            if(ui.hoverable(row))ui.tooltip(caption);
            ui.label(ui.menuRow(21),mappingCents(just,false,6)+"    →    "+mappingCents(rule.mappedCents,false,6)+"    ·    "+
                     L("Deviation")+"  "+mappingCents(rule.mappedCents-just,true,6),ui.theme().text,ui.theme().smallFont);
            if(input->cents)ui.label(ui.menuRow(21),std::string(L("Correction"))+"   "+mappingCents(input->cents,true,6),ui.theme().yellow);
            if(!fixed && marker && mode!=NominalBinding::Scheme) {
                const auto limit=marker->mapping.get().snap.maxDeviationCents;
                if(limit && std::abs(rule.mappedCents-just)>*limit+1.e-8)
                    ui.label(ui.menuRow(21),L("Beyond the suggested deviation limit. Manual spelling is allowed."),
                             ui.theme().yellow,ui.theme().smallFont);
            }
            if(!res.inGrid)ui.label(ui.menuRow(21),L("Outside the current scale table."),ui.theme().yellow,ui.theme().smallFont);
            out.rule=std::move(rule);
            out.actual=PitchLinkInterval{{},res.image.cents+input->cents};
        }
        if(out.actual)edit.displayedCents=pitchLinkCents(*out.actual);
        if(!bypass && edit.gridBound && targetMarker && targetMarker->scaleGrid && out.actual &&
           !MappingGrid(intervalPitchGrid(*targetMarker),d.referenceHz).contains(source+*edit.displayedCents))
            throw std::invalid_argument("Outside the target grid. Hold Alt when placing for free pitch.");
        if(edit.requireRatio && !edit.enabled && (!input || input->factors.empty()))
            throw std::invalid_argument("This marker requires a ratio.");
    } catch(const std::exception &e) {
        std::string_view message=e.what();
        constexpr std::string_view prefix="Missing prime ",separator=" in mapping basis ";
        if(const auto pos=message.find(separator);message.starts_with(prefix) && pos!=message.npos) {
            auto primes=message.substr(pos+separator.size());
            if(primes.ends_with('.'))primes.remove_suffix(1);
            out.error=std::string(L("Missing prime"))+" "+std::string(message.substr(prefix.size(),pos-prefix.size()))+
                "    ·    "+L("Mapping basis")+" "+std::string(primes);
        } else out.error=L(e.what());
        edit.displayedCents.reset();out.actual.reset();out.rule.reset();
    }
    return out;
}
} // namespace cw::nominal_ui
