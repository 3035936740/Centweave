// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/NominalSpelling.h"
#include "core/RankMapping.h"
#include <deque>
#include <map>

namespace cw {
namespace {
constexpr double eps=1.e-6;
bool sameClass(double delta) {return std::abs(std::remainder(delta,1200.))<=eps;}
double just(const PrimeMonzo &m) {
    double value=0.;
    for(auto [p,e]:m)value+=e*std::log2(double(p));
    return value*1200.;
}
std::optional<PrimeMonzo> transpose(PrimeMonzo v,int octaves,const PrimeMonzo &offset) {
    if(octaves) {
        const auto result=combineMonzos(std::move(v),{{2,octaves}});
        if(!result)return {};
        v=*result;
    }
    return combineMonzos(std::move(v),offset,true);
}
struct Anchor {
    const Document &doc;
    const TonnetzView &view;
    double origin,base;
    std::optional<PrimeMonzo> offset;
    struct SourceGrid {
        PatternPitchGrid pitch;
        MappingGrid axis;
        const IntervalMapping *resource;
        std::optional<rankScale::Paths> paths;
        SourceGrid(const Marker &marker,const Document &d)
            :pitch(intervalPitchGrid(marker)),axis(pitch,d.referenceHz),
             resource(findMapping(d,marker.mapping.get().scheme)) {
            if(resource && !resource->rankRatios.empty()) {
                const auto recipe=rankScale::verifiedRecipe(marker);
                if(recipe && recipe->axes.size()==resource->rankRatios.size())
                    paths.emplace(*recipe,pitch,*resource);
            }
        }
    };
    MappingView mappings;
    std::unordered_map<const Marker *,SourceGrid> grids;
    Anchor(const Document &d,const TonnetzView &v)
        :doc(d),view(v),origin(*v.originCents()),base(v.notation?(v.octave*12+v.note-57)*100.:origin) {
        if(v.notation) {
            auto r=v.notation==1?parsePitchLinkRatio(v.offset,false):parseMonzoRatio(v.offset);
            if(r)offset=tuningMonzo(*r);
        } else offset=PrimeMonzo{};
    }
    double pitch(const Note &n) const {return hzToCents(n.pitch.hz(doc.referenceHz),doc.referenceHz);}
    SpelledPitch seed(const Note &n,const Marker *marker,bool incoming) {
        SpelledPitch value;
        if(!offset){value.state=SpelledPitch::Unaligned;return value;}
        const auto sound=pitch(n);
        auto put=[&](std::optional<PrimeMonzo> ratio,int octaves,bool nominal,std::string_view scheme={}) {
            if(!ratio)return;
            if(auto mapped=transpose(std::move(*ratio),octaves,*offset)) {
                value.state=SpelledPitch::Known;
                value.relative=std::move(*mapped);
                value.nominal=nominal;value.scheme=scheme;
            }
        };
        // A link refers to the source voice, not to the most popular spelling
        // of the destination row. Only an explicit anchor may start a cycle.
        if(incoming && !n.pitchLinkAnchor)return value;
        if(marker && marker->scaleGrid && marker->mapping.get().active()) {
            const auto &s=marker->mapping.get();
            const auto &source=grids.try_emplace(marker,*marker,doc).first->second;
            const auto &grid=source.axis;
            const auto row=grid.match(sound);
            if(marker->scaleRoot!=view.note || !sameClass(grid.root-base)) {
                value.state=SpelledPitch::Unaligned;
            } else if(row) {
                const auto *confirmed=confirmedDegree(s,row->degree);
                const auto *resource=source.resource;
                const std::string_view label=resource?std::string_view(resource->name):std::string_view{};
                const int octaves=int(std::llround((grid.root-base)/1200.));
                // A named axis is an authored spelling even if its pitch was
                // entered in cents. A guessed tolerance match is not.
                if(!confirmed && source.paths && (row->degree || row->period)) {
                    const auto ids=source.paths->between(0,row->degree,row->period);
                    if(!ids.empty()) {
                        put(tuningMonzo(ids.front().ratio),octaves,true,label);
                        if(ids.size()>1 && value.state==SpelledPitch::Known) {
                            const auto other=tuningMonzo(ids[1].ratio);
                            if(other)if(auto alt=transpose(*other,octaves,*offset)) {
                                value.state=SpelledPitch::Ambiguous;
                                value.alternative=std::move(*alt);
                            }
                        }
                        return value;
                    }
                }
                std::optional<TuningRatio> ratio;
                bool nominal=false;
                if(confirmed){ratio=confirmed->primary;nominal=true;}
                else if(!row->degree)ratio=TuningRatio{1,1};
                else {
                    const auto token=degreeToken(source.pitch,row->degree);
                    if(token.find('/')!=std::string::npos)ratio=parseTuningRatio(token);
                }
                if(ratio) {
                    const auto shift=periodMonzo(s,grid.period,row->period);
                    const auto degree=tuningMonzo(*ratio);
                    if(shift && degree)put(combineMonzos(*shift,*degree),octaves,nominal,label);
                    else value.state=SpelledPitch::Unaligned;
                }
            }
        }
        if(value.state==SpelledPitch::Known)return value;
        if(n.pitch.exactRatio && sameClass(base)) {
            const auto &r=*n.pitch.exactRatio;
            const auto ratio=parseTuningRatio(r.numerator+"/"+r.denominator);
            if(ratio && std::abs(sound-1200.*std::log2(ratio->value()))<=eps)
                put(tuningMonzo(*ratio),-int(std::llround(base/1200.)),false);
        }
        if(n.pitchLinkAnchor && value.state==SpelledPitch::Missing && sameClass(sound-base))
            put(PrimeMonzo{},int(std::llround((sound-base)/1200.)),false);
        return value;
    }
};
struct Node {
    struct Arc {std::size_t to; PrimeMonzo interval; bool nominal; std::string_view name;};
    const Note *note=nullptr;
    SpelledPitch pitch;
    std::vector<Arc> out;
};
struct Group {
    std::vector<Node> graph;
    std::unordered_map<const Note *,std::size_t> ids;
    std::size_t add(const Note *n) {
        const auto [it,inserted]=ids.emplace(n,graph.size());
        if(inserted)graph.push_back({n});
        return it->second;
    }
    void build(Anchor &anchor,const Pattern &pattern,double shift,
               const std::unordered_map<std::string_view,const Note*> &byId) {
        const auto &doc=anchor.doc;
        const auto markerAt=[&](const Note &n) {
            return anchor.mappings.at(doc,pattern.id,n.channelId,n.start.value(),n.start.value()+shift);
        };
        // Include sources outside a trimmed clip. Only the sounding occurrence
        // is emitted, but the chain leading to it can begin before the trim.
        for(std::size_t i=0;i<graph.size();++i) {
            const Note &n=*graph[i].note;
            const auto *marker=markerAt(n);
            const auto primary=std::ranges::find_if(n.pitchLinks,[](const PitchLink &l){return l.nominal && l.nominal->primary;});
            bool incoming=false;
            const auto connect=[&](std::string_view id,const PitchLinkInterval &input,const NominalLink *nominal) {
                const auto it=byId.find(id);
                if(it==byId.end() || input.factors.empty() || (!nominal && input.cents))return;
                const auto *parent=it->second;
                const auto expected=nominal?nominal->mappedCents+input.cents:pitchLinkCents(input);
                if(std::abs(anchor.pitch(n)-anchor.pitch(*parent)-expected)>mappingPrecision)return;
                std::string_view tag;
                if(nominal) {
                    const auto mode=nominal->binding;
                    const auto *source=mode==NominalBinding::SourceOnset?markerAt(*parent):marker;
                    if(mode==NominalBinding::Fixed)tag=nominal->scheme;
                    else if(mode==NominalBinding::Scheme || source) {
                        if(const auto *m=findMapping(doc,mode==NominalBinding::Scheme?nominal->scheme:source->mapping.get().scheme))
                            tag=m->name;
                    }
                }
                PrimeMonzo delta;
                try {delta=linkMonzo(input);} catch(const std::invalid_argument &){return;}
                const auto from=add(parent);
                graph[from].out.push_back({i,std::move(delta),nominal!=nullptr,tag});
                incoming=true;
            };
            for(const auto &l:n.pitchLinks)if(primary==n.pitchLinks.end() || &l==&*primary)
                connect(l.source,l.interval,l.nominal?&*l.nominal:nullptr);
            if(!incoming && !n.diagramRatio.empty())
                if(auto r=parseTuningRatio(n.diagramRatio))connect(n.diagramParent,{{*r}},nullptr);
            graph[i].pitch=anchor.seed(n,marker,incoming);
            if(marker && marker->mapping.get().active())
                graph[i].pitch.onsetMapping=findMapping(doc,marker->mapping.get().scheme);
        }
    }
    void solve(const Anchor &anchor) {
        // Carry at most two distinct paths. A second independent identity is
        // enough to prove ambiguity, even in cycles with a tempered comma.
        std::deque<std::pair<std::size_t,bool>> queue;
        std::vector<bool> pinned(graph.size());
        for(std::size_t i=0;i<graph.size();++i) {
            const auto state=graph[i].pitch.state;
            pinned[i]=state==SpelledPitch::Known || state==SpelledPitch::Ambiguous;
            if(pinned[i])queue.emplace_back(i,false);
            if(state==SpelledPitch::Ambiguous)queue.emplace_back(i,true);
        }
        while(!queue.empty()) {
            const auto [i,alternate]=queue.front();queue.pop_front();
            const auto &source=graph[i].pitch;
            for(const auto &arc:graph[i].out) {
                auto &target=graph[arc.to].pitch;
                if(pinned[arc.to] || target.state==SpelledPitch::Ambiguous)continue;
                auto identity=combineMonzos(alternate?source.alternative:source.relative,arc.interval);
                if(!identity)continue;
                const bool second=target.state==SpelledPitch::Known;
                if(second && target.relative==*identity)continue;
                if(second) {
                    target.alternative=std::move(*identity);
                    target.state=SpelledPitch::Ambiguous;
                } else {
                    target.relative=std::move(*identity);
                    target.state=SpelledPitch::Known;
                    target.scheme=arc.name.empty()?source.scheme:arc.name;
                }
                target.nominal|=source.nominal || arc.nominal;
                queue.emplace_back(arc.to,second);
            }
        }
        for(std::size_t i=0;i<graph.size();++i) {
            auto &p=graph[i].pitch;
            if(p.state==SpelledPitch::Unaligned)queue.emplace_back(i,false);
            if(p.state==SpelledPitch::Known)
                p.deviation=anchor.pitch(*graph[i].note)-anchor.origin-just(p.relative);
        }
        while(!queue.empty()) {
            const auto i=queue.front().first;queue.pop_front();
            for(const auto &arc:graph[i].out) {
                auto &target=graph[arc.to].pitch;
                if(target.state!=SpelledPitch::Missing)continue;
                target.state=SpelledPitch::Unaligned;
                queue.emplace_back(arc.to,false);
            }
        }
    }
};
} // namespace

SpellingIndex indexSpellings(const Document &doc,const TonnetzView &view,
                             std::span<const SpellingOccurrence> requests) {
    SpellingIndex result;
    if(!view.originCents() || requests.empty())return result;
    Anchor anchor(doc,view);
    using Key=std::pair<std::size_t,long long>;
    std::map<Key,std::vector<const SpellingOccurrence*>> groups;
    for(const auto &request:requests) {
        if(!request.note || request.pattern>=doc.patterns.size())continue;
        const double shift=request.onset-request.note->start.value();
        if(!std::isfinite(shift))continue;
        groups[{request.pattern,std::llround(shift*1.e8)}].push_back(&request);
    }
    std::size_t last=doc.patterns.size();
    std::unordered_map<std::string_view,const Note *> byId;
    result.reserve(requests.size());
    for(const auto &[key,occurrences]:groups) {
        const auto &pattern=doc.patterns[key.first];
        if(key.first!=last) {
            last=key.first;byId.clear();
            for(const auto &n:pattern.notes)byId.emplace(n.id,&n);
        }
        Group group;
        for(const auto *r:occurrences)group.add(r->note);
        group.build(anchor,pattern,key.second/1.e8,byId);
        group.solve(anchor);
        for(const auto *r:occurrences)
            result.emplace(r->occurrence,group.graph[group.ids.at(r->note)].pitch);
    }
    return result;
}
} // namespace cw
