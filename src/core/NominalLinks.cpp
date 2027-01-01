// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/IntervalMapping.h"
#include "core/Fjs.h"
#include "core/RankMapping.h"
#include "core/AdaptiveJI.h"
#include "core/BeatMath.h"
#include "core/PatternClone.h"
#include <set>
#include <cstdio>
#include <unordered_set>
#include <unordered_map>

namespace cw {
namespace {
struct SharedConflict : std::invalid_argument {using std::invalid_argument::invalid_argument;};
[[noreturn]] void fail(const std::string &s){throw std::invalid_argument(s);}
std::string centsText(double v) {
    char buffer[64];
    std::snprintf(buffer,sizeof buffer,"%+.6f ¢",v);
    return buffer;
}
double absPitch(const Note &n,double reference) {return hzToCents(n.pitch.hz(reference),reference);}
const IntervalMapping &requiredMapping(const Document &d,std::string_view id) {
    const auto *m=findMapping(d,id);
    if(!m)fail("Missing interval mapping: "+std::string(id));
    return *m;
}
std::vector<MappingOnset> placements(const Document &d,const Pattern &p,const Note &n,const Note *timing=nullptr) {
    // A trimmed-out source still has an onset relative to this target's
    // occurrence. Test visibility on the target, then resolve the chosen end.
    const auto &at=timing?*timing:n;
    std::vector<MappingOnset> result;
    for(const auto &clip:d.clips)if(clip.patternId==p.id && clip.includesChannel(n.channelId)) {
        const auto period=clip.repeat?clip.loopLength.value():clip.length.value();
        const auto count=clipCycleCount(clip);
        if(count>4096 || period<=0.)fail("Invalid clip repetition time.");
        const double origin=clip.sourceOffset.value();
        const double begin=n.start.value()-origin;
        if(begin>=period || begin+n.duration.value()<=0.)continue;
        for(unsigned cycle=0;cycle<count;++cycle) {
            const double start=cycle*period-clip.repeatPhase.value();
            if(start+begin>=clip.length.value())break;
            if(start+begin+n.duration.value()<=0.)continue;
            if(result.size()>=100000)fail("Too many nominal link instances.");
            result.push_back(mappingOnset(d,p,at,&clip,cycle));
        }
    }
    if(result.empty())result.push_back(mappingOnset(d,p,at,nullptr,0));
    return result;
}
std::string instanceText(const MappingOnset &onset) {
    std::string result=onset.clip?onset.clip->id+" #"+std::to_string(onset.repeat+1):"PAT";
    return result+" @ "+std::to_string(onset.songBeat);
}
// Only reuse grids within one immutable view of a document. Nothing to
// invalidate across marker edits, reference changes or history restores.
struct GridIndex {
    const Document &d;
    std::unordered_map<const Marker *,MappingGrid> data;
    std::map<std::pair<const Marker *,std::string>,rankScale::Paths> paths;
    explicit GridIndex(const Document &doc):d(doc){}
    const rankScale::Paths &routes(const Marker &marker,const IntervalMapping &m) {
        const auto key=std::pair{&marker,m.id};
        if(auto it=paths.find(key);it!=paths.end())return it->second;
        if(paths.size()>=16)paths.clear();
        const auto recipe=rankScale::verifiedRecipe(marker);
        if(!recipe || m.rankRatios.empty())fail("The Rank-N recipe no longer matches the grid.");
        return paths.try_emplace(key,*recipe,intervalPitchGrid(marker),m).first->second;
    }
    const MappingGrid &get(const Marker &marker) {
        if(auto it=data.find(&marker);it!=data.end())return it->second;
        if(data.size()>=16)data.clear();
        return data.try_emplace(&marker,intervalPitchGrid(marker),d.referenceHz).first->second;
    }
};
void checkGrid(GridIndex &grids,const Pattern &p,const Note &target,double targetCents) {
    const auto &d=grids.d;
    for(const auto &at:placements(d,p,target)) {
        const auto *grid=at.pitchMarker();
        if(!grid || !grid->scaleGrid ||
           !grids.get(*grid).contains(targetCents))
            fail("Outside the target marker grid. Freeze or edit the link. "+instanceText(at));
    }
}
const Note *noteById(const Pattern &p,std::string_view id) {
    auto it=std::ranges::find(p.notes,id,&Note::id);
    return it==p.notes.end()?nullptr:&*it;
}
struct NoteIndex {
    std::unordered_map<std::string_view,const Note *> byId;
    explicit NoteIndex(const Pattern *p) {
        if(!p)return;
        byId.reserve(p->notes.size());
        for(const auto &n:p->notes)byId.emplace(n.id,&n);
    }
    const Note *get(std::string_view id) const {
        const auto it=byId.find(id);
        return it==byId.end()?nullptr:it->second;
    }
};
const PitchLink *priorEdge(const NoteIndex &old,const Note &to,std::string_view from) {
    if(const auto *n=old.get(to.id)) {
        const auto it=std::ranges::find(n->pitchLinks,from,&PitchLink::source);
        if(it!=n->pitchLinks.end())return &*it;
    }
    return nullptr;
}
const Pattern *oldPattern(const Document *old,const Pattern &p) {
    if(old) {
        const auto it=std::ranges::find(old->patterns,p.id,&Pattern::id);
        if(it!=old->patterns.end())return &*it;
    }
    return nullptr;
}
}
MappingOnset mappingOnset(const Document &d,const Pattern &p,const Note &n,const Clip *clip,unsigned repeat) {
    const double local=n.start.value();
    // A trim changes visibility, not the onset of an already sustained note.
    const double song=clip?clip->start.value()-clip->sourceOffset.value()-clip->repeatPhase.value()+
        (clip->repeat?repeat*clip->loopLength.value():0.)+local:local;
    const auto context=mappingLocation(d,p.id,n.channelId,local,song);
    return {context.rule,clip,song,repeat,context.grid};
}
bool hasNominalLinks(const Pattern &p) {
    return std::ranges::any_of(p.notes,[](const Note &n){
        return std::ranges::any_of(n.pitchLinks,[](const PitchLink &l){return bool(l.nominal);});
    });
}
bool hasIntervalMappings(const Document &d) {
    return d.tonnetz.spelling || !d.intervalMappings.empty() ||
           std::ranges::any_of(d.markers,[](const Marker &m){return bool(m.mapping);}) ||
           std::ranges::any_of(d.patterns,hasNominalLinks);
}
std::string nominalLabel(const PitchLink &link,bool arrows,bool expandFjs) {
    auto label=expandFjs?fjsExpression(link.interval,arrows):std::string{};
    if(label.empty())label=pitchLinkLabel(link.interval,arrows);
    if(!link.nominal)return label;
    const bool exact=std::abs(pitchLinkCents({link.interval.factors})-link.nominal->mappedCents)<=ratioEqualityCents;
    return (exact?"":"~")+label+(link.nominal->binding==NominalBinding::Fixed?" *":"");
}
void validateIntervalMappings(const Document &d) {
    if(d.intervalMappings.size()>4096)fail("Too many interval mappings.");
    std::unordered_set<std::string_view> ids;
    for(const auto &m:d.intervalMappings) {
        if(m.id.empty() || !ids.insert(m.id).second)fail("Missing or duplicate interval mapping ID.");
        validateMapping(m);
    }
    for(const auto &marker:d.markers)if(marker.mapping) {
        if(marker.type!="scale" || !marker.scaleGrid)fail("Interval mapping requires a scale marker.");
        const auto &s=marker.mapping.get();
        if(s.active()) {
            const auto &mapping=requiredMapping(d,s.scheme);
            validateMappingSettings(s,intervalPitchGrid(marker),mapping);
            if(s.followRankGenerator || !mapping.rankRatios.empty()) {
                const auto recipe=rankScale::verifiedRecipe(marker);
                if(!recipe)fail("The Rank-N recipe no longer matches the grid.");
                rankScale::validateRecipe(mapping,*recipe,s.followRankGenerator);
            }
        } else if(s.use!=MappingUse::Inherit || s!=MarkerMapping{.use=MappingUse::Inherit})
            fail("Invalid mapping inheritance.");
    }
}
namespace {
enum class RoutePass { Verify, BeforeRetune, AfterRetune };
LinkResolution resolveIndexed(GridIndex &grids,const Pattern &p,const Note &from,const Note &to,
                              const PitchLinkInterval &interval,const NominalLink &rule,const MappingOnset *only=nullptr,
                              RoutePass pass=RoutePass::Verify) {
    const auto &d=grids.d;
    const auto monzo=linkMonzo(interval);
    if(!std::isfinite(interval.cents) || rule.scheme.size()>512)fail("Invalid nominal interval.");
    LinkResolution result;
    if(rule.binding==NominalBinding::Fixed) {
        if(!std::isfinite(rule.mappedCents) || std::abs(rule.mappedCents)>120000. ||
           rule.scheme.empty() || rule.gridBound || rule.table)fail("Invalid frozen interval.");
        result.image.cents=rule.mappedCents;result.name=rule.scheme;
        return result;
    }
    const auto &timing=rule.binding==NominalBinding::SourceOnset?from:to;
    const auto at=only?std::vector<MappingOnset>{*only}:placements(d,p,to,&timing);
    if(rule.binding!=NominalBinding::Scheme && !rule.scheme.empty())fail("Unexpected fixed mapping reference.");
    const auto base=absPitch(from,d.referenceHz);
    bool first=true;
    for(const auto &where:at) {
        const auto *marker=where.marker;
        const auto *pitchMarker=where.pitchMarker();
        if(rule.binding!=NominalBinding::Scheme && (!marker || marker->mapping.get().use!=MappingUse::Links))
            fail("No nominal mapping at note onset. "+instanceText(where));
        const auto &m=requiredMapping(d,rule.binding==NominalBinding::Scheme?rule.scheme:marker->mapping.get().scheme);
        MappingImage image;
        std::optional<TableBinding> resolved;
        if(m.table()) {
            if(rule.binding==NominalBinding::Scheme || !pitchMarker || !pitchMarker->scaleGrid)
                fail("Degree tables require a marker with confirmed scale rows.");
            for(auto [prime,e]:monzo)if(e && !std::ranges::binary_search(m.basis,prime))
                fail("Missing prime "+std::to_string(prime)+" in mapping basis "+mappingNumbers(m.basis,".")+".");
            if(!mappingCoordinates(m,monzo))fail("Interval outside subgroup: "+basisText(m));
            const auto &grid=grids.get(*pitchMarker);
            if(!rule.table)fail("Confirm the source and destination degrees.");
            auto row=grid.match(base);
            const auto &t=*rule.table;
            if(!t.rankSteps.empty()) {
                const auto &paths=grids.routes(*pitchMarker,m);
                image.cents=paths.evaluate(t.rankSteps,monzo);
                if(pass==RoutePass::BeforeRetune) {
                    // A chained source can itself move in the pending solve.
                    resolved=t;
                } else {
                    const auto target=grid.match(base+image.cents);
                    if(!row || !target)fail("The generator route leaves the current grid.");
                    resolved=TableBinding{grid.fingerprint,row->degree,target->degree,target->period-row->period,t.rankSteps};
                    if(pass==RoutePass::Verify && *resolved!=t)fail("Invalid generator route.");
                    const auto ids=paths.between(resolved->from,resolved->to,resolved->periods);
                    if(std::ranges::find(ids,t.rankSteps,&rankScale::Identity::steps)==ids.end())
                        fail("The generator route leaves the current grid.");
                }
            } else {
                if(!row || row->degree!=t.from || t.fingerprint!=grid.fingerprint ||
                   std::abs(std::int64_t(t.periods))>1000000)
                    fail("The table source changed. Confirm both degrees again.");
                const auto target=grid.position(t.to,row->period+t.periods);
                if(!target)fail("The table destination is not playable.");
                image.cents=target->cents-base;
                resolved=t;
            }
        } else {
            if(rule.table)fail("Review the old degree binding before changing mappings.");
            image=mapInterval(m,monzo);
            if(m.kind==MappingKind::Regular && pitchMarker && pitchMarker->scaleGrid)
                result.inGrid&=grids.get(*pitchMarker).contains(base+image.cents+interval.cents);
        }
        if(!std::isfinite(image.cents) || std::abs(image.cents)>120000.)fail("Mapped interval exceeds the pitch range.");
        if(first) {
            result.name=m.name;result.divisions=m.divisions;result.image=image;result.table=resolved;first=false;
        } else if(std::abs(result.image.cents-image.cents)>mappingPrecision || resolved!=result.table) {
            throw SharedConflict("Shared pattern conflict: "+result.instances.front()+" "+centsText(result.image.cents)+
                 " / "+instanceText(where)+" "+centsText(image.cents)+". Freeze or split the pattern.");
        }
        if(result.instances.size()<64)result.instances.push_back(instanceText(where));
    }
    return result;
}
}
// The editor may request a single occurrence when freezing a link.
LinkResolution resolveNominal(const Document &d,const Pattern &p,const Note &from,const Note &to,
                              const PitchLinkInterval &interval,const NominalLink &rule,const MappingOnset *only) {
    GridIndex grids(d);
    return resolveIndexed(grids,p,from,to,interval,rule,only);
}
namespace {
// Structural diagnostics only for paths in a single reference and mapping.
// A zero in pitch space alone does not establish membership in the kernel.
struct PathEdge {std::string_view to;PrimeMonzo delta;};
void reportClosure(const Document &d,const Pattern &p,const NoteIndex &index,NominalImpact *impact) {
    using Paths=std::unordered_map<std::string_view,std::vector<PathEdge>>;
    std::map<std::pair<std::string,std::string>,Paths> graphs;
    for(const auto &note:p.notes)for(const auto &link:note.pitchLinks) {
        if(!link.nominal || link.interval.cents!=0.)continue;
        const auto &rule=*link.nominal;
        if(rule.binding==NominalBinding::Fixed || rule.table)continue;
        const auto *from=index.get(link.source);
        if(!from)fail("Missing nominal source.");
        std::pair<std::string,std::string> key{rule.scheme,{}};
        if(rule.binding!=NominalBinding::Scheme) {
            const auto refs=placements(d,p,note,rule.binding==NominalBinding::SourceOnset?from:nullptr);
            if(!refs.front().marker)continue;
            const auto &a=refs.front().marker->mapping.get();
            key={a.scheme,a.fingerprint};
            if(std::ranges::any_of(refs,[&](auto r){return !r.marker || r.marker->mapping.get().scheme!=key.first ||
               r.marker->mapping.get().fingerprint!=key.second;}))continue;
        }
        auto &graph=graphs[key];
        const auto monzo=linkMonzo(link.interval);
        graph[link.source].push_back({note.id,monzo});
        graph[note.id].push_back({link.source,*combineMonzos({},monzo,true)});
    }
    for(const auto &[key,edges]:graphs) {
        std::map<std::string_view,PrimeMonzo> monzos;
        const auto &m=requiredMapping(d,key.first);
        for(const auto &[root,_]:edges)if(!monzos.contains(root)) {
            monzos.emplace(root,PrimeMonzo{});
            std::vector<std::string_view> queue{root};
            for(std::size_t i=0;i<queue.size();++i) {
                const auto here=queue[i];
                for(const auto &edge:edges.at(here)) {
                    auto sum=combineMonzos(monzos.at(here),edge.delta);
                    if(!sum)fail("Monzo exponent overflow.");
                    auto [it,inserted]=monzos.try_emplace(edge.to,*sum);
                    if(inserted){queue.push_back(edge.to);continue;}
                    if(here<edge.to || it->second==*sum)continue;
                    auto diff=combineMonzos(*sum,it->second,true);
                    if(!diff)fail("Monzo exponent overflow.");
                    auto image=mapInterval(m,*diff);
                    auto ratio=monzoRatio(*diff);
                    std::string name="Monzo";
                    if(ratio) {
                        if(ratio->numerator<ratio->denominator) {
                            std::swap(ratio->numerator,ratio->denominator);
                            image.cents=-image.cents;
                        }
                        name=linkInput({{*ratio}});
                    }
                    if(std::abs(image.cents)>mappingPrecision)
                        fail("Pitch link conflict: "+name+" / "+centsText(image.cents)+" · "+std::string(here)+" → "+std::string(edge.to));
                    if(impact)impact->closures.push_back(name+(image.zero()?" · tempered out":" · current tuning only"));
                }
            }
        }
    }
}
}

void refreshNominalLinks(Document &d,const Document *before,NominalImpact *impact,bool loading) {
    validateIntervalMappings(d);
    // A draft can already contain a previous preview. In that case changes
    // to the projected targets are not manual pitch edits. Keep the graph
    // anchor stable while switching mappings or freezing the old result.
    const bool remapping=before && (before->intervalMappings!=d.intervalMappings || before->markers!=d.markers);
    const bool retune=remapping && !loading;
    GridIndex grids(d);
    std::vector<std::pair<std::size_t,Pattern>> staged;
    for(std::size_t i=0;i<d.patterns.size();++i) {
        const auto &original=d.patterns[i];
        if(!hasNominalLinks(original))continue;
        const auto *old=oldPattern(before,original);
        if(!impact && before && !loading && old && old->notes==original.notes &&
           d.referenceHz==before->referenceHz && d.markers==before->markers &&
           d.intervalMappings==before->intervalMappings && d.clips==before->clips)continue;
        auto &p=staged.emplace_back(i,original).second;
        const NoteIndex index(&p),previous(impact?old:nullptr);
        // A review can contain different notes at precisely the same Hz.
        // Name them by their graph paths and stable pattern row, never by
        // quantizing the pitch. Resolve at most once per affected pattern.
        std::optional<FjsIndex> names;
        const auto describe=[&](const Note &note) {
            auto text="#"+std::to_string(1+(&note-p.notes.data()));
            if(p.fjs.enabled) {
                if(!names)names.emplace(p);
                if(const auto *value=names->find(note.id);value && value->spelling) {
                    text+="  "+fjsText(*value->spelling);
                    if(value->other)text+=" / "+fjsText(*value->other);
                }
            }
            return text;
        };
        try {
            for(auto &to:p.notes) {
                int primary=0;
                for(auto &link:to.pitchLinks)if(link.nominal) {
                    auto &rule=*link.nominal;
                    if(rule.primary && ++primary>1)fail("Choose a single primary path per note.");
                    const auto *from=index.get(link.source);
                    if(!from || from==&to)fail("Missing nominal source.");
                    const auto resolution=resolveIndexed(grids,p,*from,to,link.interval,rule,nullptr,
                        retune?RoutePass::BeforeRetune:RoutePass::Verify);
                    if(impact) {
                        if(rule.binding==NominalBinding::Fixed)++impact->frozen;
                        else ++impact->followed;
                        const auto *prior=priorEdge(previous,to,link.source);
                        const auto was=prior?pitchLinkCents(resolvedInterval(*prior)):rule.mappedCents+link.interval.cents;
                        const auto next=resolution.image.cents+link.interval.cents;
                        if(std::abs(was-next)>1.e-9)impact->changes.push_back({p.name,link.source,to.id,was,next,
                            resolution.instances,linkInput(link.interval),rule.binding,
                            describe(*index.byId.at(link.source))+" → "+describe(to)});
                    }
                    rule.mappedCents=resolution.image.cents;
                }
            }
            reportClosure(d,p,index,impact);
            if(!loading)solveNominalComponents(p,d.referenceHz,remapping?nullptr:old);
            validatePitchLinks(p,d.referenceHz);
            // A pure or frozen downstream link may move as a whole even
            // though its interval was untouched. Review the solved pitches.
            if(impact && old)for(const auto &to:p.notes)if(const auto *prior=previous.get(to.id)) {
                const auto a=prior->pitch.hz(before->referenceHz),b=to.pitch.hz(d.referenceHz);
                if(std::abs(1200.*std::log2(b/a))<=ratioEqualityCents)continue;
                const auto ch=std::ranges::find(d.channels,to.channelId,&Channel::id);
                auto &change=impact->pitches.emplace_back(NominalImpact::PitchChange{p.name,to.channelId,to.id,a,b,{},
                    describe(to)+"    ·    "+(ch==d.channels.end()?to.channelId:ch->name)});
                if(to.pitchLinks.empty() || std::ranges::none_of(to.pitchLinks,[](const PitchLink &l){
                    return l.nominal && l.nominal->binding!=NominalBinding::Fixed;
                })) {
                    for(const auto &pos:placements(d,p,to)) {
                        if(change.instances.size()>=64)break;
                        change.instances.push_back(instanceText(pos));
                    }
                }
            }
            for(auto &to:p.notes)for(auto &link:to.pitchLinks)if(link.nominal) {
                auto &rule=*link.nominal;
                if(rule.gridBound)checkGrid(grids,p,to,absPitch(to,d.referenceHz));
                if(rule.table) {
                    const auto &from=*index.byId.at(link.source);
                    const auto again=resolveIndexed(grids,p,from,to,link.interval,rule,nullptr,
                        retune?RoutePass::AfterRetune:RoutePass::Verify);
                    if(retune && !rule.table->rankSteps.empty())rule.table=again.table;
                    if(std::abs(again.image.cents-rule.mappedCents)>mappingPrecision)
                        fail("Source-dependent degree binding must be confirmed again.");
                }
            }
            if(!loading && old && p.notes!=old->notes)reconcileAdaptive(p,*old,d.referenceHz);
        } catch(const std::exception &e) {
            if(!impact)throw;
            ++impact->conflicts;
            if(dynamic_cast<const SharedConflict *>(&e))impact->sharedPatterns.push_back(p.id);
            impact->issues.push_back(p.name+" · "+e.what());
        }
    }
    if(impact && impact->conflicts)return;
    for(auto &[i,p]:staged)for(std::size_t j=0;j<p.notes.size();++j)
        if(d.patterns[i].notes[j]!=p.notes[j])d.patterns[i].notes[j]=std::move(p.notes[j]);
}
void validateResolvedLinks(const Document &d) {
    validateIntervalMappings(d);
    GridIndex grids(d);
    for(const auto &p:d.patterns)if(hasNominalLinks(p)) {
        validatePitchLinks(p,d.referenceHz);
        const NoteIndex index(&p);
        for(const auto &to:p.notes)for(const auto &link:to.pitchLinks)if(link.nominal) {
            const auto *from=index.get(link.source);
            if(!from)fail("Missing nominal source.");
            const auto res=resolveIndexed(grids,p,*from,to,link.interval,*link.nominal);
            if(std::abs(res.image.cents-link.nominal->mappedCents)>1.e-9)fail("Recalculate the nominal links before saving.");
            if(link.nominal->gridBound)checkGrid(grids,p,to,absPitch(to,d.referenceHz));
        }
    }
}
bool checkNominalChanges(Document &draft,const Document &before,NominalImpact &impact) {
    impact={};
    try {refreshNominalLinks(draft,&before,&impact);}
    catch(const std::exception &e){++impact.conflicts;impact.issues.push_back(e.what());}
    return !impact.conflicts;
}
void checkNominalGrid(const Document &d,const Pattern &p,const Note &target,double targetHz) {
    GridIndex grids(d);
    checkGrid(grids,p,target,hzToCents(targetHz,d.referenceHz));
}
void setNominalLink(Document &d,Pattern &p,std::string_view source,std::string_view target,
                    PitchLinkInterval interval,NominalLink rule,PitchLinkEndpoints endpoints,bool keepTarget) {
    const auto *a=noteById(p,source),*b=noteById(p,target);
    if(!a || !b)fail("Missing nominal link endpoint.");
    GridIndex grids(d);
    const auto res=resolveIndexed(grids,p,*a,*b,interval,rule);
    rule.mappedCents=res.image.cents;
    if(rule.gridBound)checkGrid(grids,p,*b,keepTarget?absPitch(*b,d.referenceHz):absPitch(*a,d.referenceHz)+rule.mappedCents+interval.cents);
    const auto targetIndex=std::size_t(b-p.notes.data());
    const bool primary=rule.primary;
    const std::string sourceId(source);
    setPitchLink(p,source,target,std::move(interval),d.referenceHz,endpoints,std::move(rule),keepTarget);
    if(primary)for(auto &link:p.notes[targetIndex].pitchLinks)if(link.nominal && link.source!=sourceId)link.nominal->primary=false;
}
void freezeNominalLinks(Document &d,const Document &before,bool conflictsOnly) {
    GridIndex grids(d),priorGrids(before);
    for(auto &p:d.patterns)if(hasNominalLinks(p)) {
        const auto *prior=oldPattern(&before,p);
        const NoteIndex previous(prior),index(&p);
        for(auto &n:p.notes)for(auto &link:n.pitchLinks)if(link.nominal && link.nominal->binding!=NominalBinding::Fixed) {
            const auto *old=priorEdge(previous,n,link.source);
            if(!old || !old->nominal)continue;
            const auto *source=index.get(link.source);
            if(!source)fail("Missing nominal source.");
            if(conflictsOnly) {
                try {
                    const auto current=resolveIndexed(grids,p,*source,n,link.interval,*link.nominal);
                    if(link.nominal->gridBound)checkGrid(grids,p,n,absPitch(*source,d.referenceHz)+current.image.cents+link.interval.cents);
                    if(std::abs(current.image.cents-old->nominal->mappedCents)<=1.e-9)continue;
                } catch(const std::invalid_argument &) {}
            }
            const auto *a=previous.get(link.source),*b=previous.get(n.id);
            if(!a || !b)fail("Missing original endpoints.");
            const auto oldValue=resolveIndexed(priorGrids,*prior,*a,*b,old->interval,*old->nominal);
            link.nominal=NominalLink{.binding=NominalBinding::Fixed,.scheme=oldValue.name,
                                      .primary=link.nominal->primary,.mappedCents=oldValue.image.cents};
        }
    }
}
// Called only on the pending transaction after the user chooses Split.
// Keep runs of identical repetitions together. A cut is needed only if at
// least one bound onset actually switches its applicable arrangement marker.
void splitNominalPlacements(Document &d,std::string_view pattern) {
    auto it=std::ranges::find(d.patterns,pattern,&Pattern::id);
    if(it==d.patterns.end())fail("Unknown nominal pattern.");
    const Pattern original=*it;
    std::unordered_map<std::string_view,const Note *> notes;
    for(const auto &n:original.notes)notes.emplace(n.id,&n);
    std::vector<Clip> clips;
    clips.reserve(d.clips.size());
    for(const auto &clip:d.clips) {
        if(clip.patternId!=original.id || !clip.repeat) {clips.push_back(clip);continue;}
        std::set<unsigned> boundaries;
        const auto cycles=clipCycleCount(clip);
        if(cycles>4096)fail("Invalid clip repetition time.");
        const auto inspect=[&](const Note &n) {
            const auto start=mappingOnset(d,original,n,&clip,0).songBeat;
            for(const auto &m:d.markers) {
                if(!m.patternId.empty() || m.type!="scale" || (!m.channelId.empty() && m.channelId!=n.channelId))continue;
                const double cycle=std::ceil((m.at.value()-start-1.e-8)/clip.loopLength.value());
                if(cycle<1. || cycle>=cycles)continue;
                const auto index=unsigned(cycle);
                const auto a=mappingOnset(d,original,n,&clip,index-1);
                const auto b=mappingOnset(d,original,n,&clip,index);
                if(a.marker!=b.marker || a.grid!=b.grid)boundaries.insert(index);
            }
        };
        for(const auto &target:original.notes)if(clip.includesChannel(target.channelId))
            for(const auto &edge:target.pitchLinks)if(edge.nominal) {
                const auto &r=*edge.nominal;
                if(r.binding==NominalBinding::TargetOnset || r.gridBound)inspect(target);
                if(r.binding==NominalBinding::SourceOnset)inspect(*notes.at(edge.source));
            }
        auto rest=clip;
        for(const auto index:boundaries) {
            const auto &period=clip.loopLength;
            const Beat cyclesAtCut{period.numerator*index,period.denominator};
            const auto offset=combineBeat(cyclesAtCut,clip.repeatPhase,-1);
            auto [left,right]=sliceClip(rest,combineBeat(clip.start,offset,1));
            clips.push_back(std::move(left));
            rest=std::move(right);
        }
        clips.push_back(std::move(rest));
    }
    unsigned count=0;
    for(auto &clip:clips)if(clip.patternId==original.id && ++count>1) {
        auto copy=original;
        renewPatternIds(copy);
        copy.name=original.name+" #"+std::to_string(count);
        clonePatternMarkers(d,original.id,copy.id);
        clip.patternId=copy.id;
        d.patterns.push_back(std::move(copy));
    }
    d.clips=std::move(clips);
}
Document fixedIntervalCopy(const Document &d) {
    validateResolvedLinks(d);
    auto copy=d;
    for(auto &p:copy.patterns)if(hasNominalLinks(p)) {
        for(auto &n:p.notes)for(auto &link:n.pitchLinks)if(link.nominal) {
            link.interval=resolvedInterval(link);link.nominal.reset();
        }
        selectPitchLinkAnchors(p);
        validatePitchLinks(p,d.referenceHz);
    }
    copy.intervalMappings.clear();copy.tonnetz.spelling=false;
    for(auto &p:copy.patterns) {
        p.fjs={};
        for(auto &n:p.notes)n.fjsOrigin={};
    }
    for(auto &marker:copy.markers)marker.mapping={};
    return copy;
}
} // namespace cw
