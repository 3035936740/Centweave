// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/MicrotonalChords.h"
#include "core/EqualDivision.h"
#include "core/IntervalMapping.h"
#include "core/NominalSpelling.h"
#include "core/PitchLinkSnap.h"
#include "ui/TonnetzGrid.h"
#include <span>
#include <unordered_map>

namespace cw {
// Chord analysis tolerates a slightly stretched octave. Repeating an EDO
// Tonnetz requires an actual octave. A KBM changes which keys play the degrees,
// not the interval table, so inspect the scale separately from the key map.
inline int tonnetzDivisions(const ChordTuning &tuning) {
    const auto &scale=tuning.scale;
    if(!tuning.edo || !scale.periodic())return 0;
    if(scale.mode=="edo")return std::abs(tuning.period-1200.)<1e-9?tuning.edo:0;
    auto intervals=scale;
    intervals.keyboardMapping.reset();
    return divisionKind(intervals,scaleCents(intervals))==DivisionKind::Octave?tuning.edo:0;
}

namespace tonnetz_detail {
// A rational interval modulo 2/1. Cancel the quotient BEFORE deciding whether
// it belongs to the five-limit plane. In particular (21/16)/(7/4) = 3/4.
// Keep larger cofactors separate so long products need no uint64 multiplication.
struct RatioClass {
    TonnetzGrid::Point p;
    std::vector<std::uint64_t> top,bottom;
    void factor(std::uint64_t n,int sign) {
        if(!n)throw std::invalid_argument("Invalid tuning ratio");
        while(!(n%2))n/=2;
        while(!(n%3)){n/=3;p.i+=sign;}
        while(!(n%5)){n/=5;p.j+=sign;}
        if(n==1)return;
        auto &den=sign>0?bottom:top;
        for(auto &other:den){
            const auto common=std::gcd(n,other);
            n/=common;
            other/=common;
            if(n==1)break;
        }
        std::erase(den,std::uint64_t{1});
        if(n!=1)(sign>0?top:bottom).push_back(n);
    }
    void multiply(TuningRatio r,int sign=1) {
        factor(r.numerator,sign);
        factor(r.denominator,-sign);
    }
    bool fiveLimit() const {return top.empty() && bottom.empty();}
};
inline constexpr double precision=1.e-6;
inline bool sameClass(double delta) {
    return std::abs(std::remainder(delta,1200.))<=precision;
}

// A ratio in a scale is relative to its degree zero, including the KBM
// reference shift. Do not treat the last note of a non-repeating set as a period.
inline std::optional<RatioClass> scaleClass(const ChordTuning &t,double note,double anchor,
                                             std::optional<TuningRatio> offset) {
    const auto &s=t.scale;
    if(s.intervals.empty() || s.mode=="edo" || s.mode=="measured")return {};
    const auto target=t.nearest(note);
    if(!target || std::abs(target->cents-note)>precision)return {};
    const auto count=std::int64_t(s.intervals.size());
    const auto relative=[&](std::int64_t degree)->std::optional<TuningRatio>{
        if(s.periodic())degree=(degree%count+count)%count;
        if(!degree)return TuningRatio{1,1};
        return parseTuningRatio(s.intervals.at(std::size_t(degree-1)));
    };
    const auto source=sameClass(anchor-t.origin)?std::optional<ChordGridPoint>{{0,t.origin}}:t.nearest(anchor);
    if(!source || !sameClass(source->cents-anchor))return {};
    const auto num=relative(target->degree),den=relative(source->degree);
    if(!num || !den)return {};
    RatioClass result;
    result.multiply(*num);
    result.multiply(*den,-1);
    if(offset)result.multiply(*offset,-1);
    if(s.periodic()){
        const auto cycle=[count](std::int64_t d){return (d-(d%count+count)%count)/count;};
        const auto repeats=cycle(target->degree)-cycle(source->degree);
        if(repeats){
            const auto period=parseTuningPeriod(s.intervals.back());
            if(!period)return {};
            if(*period!=TuningRatio{2,1}){
                // A rational period contributes its own generators. Even very
                // small periods can repeat many times for ordinary pitches.
                RatioClass step;
                step.multiply(*period);
                if(step.fiveLimit()){
                    result.p.i+=int(repeats*step.p.i);
                    result.p.j+=int(repeats*step.p.j);
                }else{
                    // At most three 64-bit factors on either side can cancel
                    // primes from this reduced period (target, source, offset).
                    if(std::abs(repeats)>3*64)return step;
                    for(int k=0;k<std::abs(repeats);++k)result.multiply(*period,repeats>0?1:-1);
                }
            }
        }
    }
    return result;
}
} // namespace tonnetz_detail

// Resolve explicitly authored relationships and per-onset mappings once for
// this immutable score and origin. Never search the entire score per frame.
struct TonnetzSources {
    using Class=tonnetz_detail::RatioClass;
    const Document *score;
    TonnetzView view;
    double origin,anchor;
    std::optional<TuningRatio> offset;
    std::unordered_map<const Note*,Class> linked;

    SpellingIndex spellings;

    TonnetzSources(const Document &doc,const TonnetzView &v,std::span<const SpellingOccurrence> requests={})
        :score(&doc),view(v),origin(v.originCents().value()),anchor(origin),
         spellings(indexSpellings(doc,v,requests)) {
        if(v.notation){
            anchor=(v.octave*12+v.note-57)*100.;
            offset=v.notation==1?parsePitchLinkRatio(v.offset,false):parseMonzoRatio(v.offset);
        }
        if(!v.spelling && v.edo<=0)for(const auto &part:doc.patterns)indexLinks(part);
    }
    const SpelledPitch *spelling(const ChordVoice &voice) const {
        const auto it=spellings.find(voice.occurrence);
        return it==spellings.end()?nullptr:&it->second;
    }
    static std::optional<TonnetzGrid::Point> markerAxes(int n,const IntervalMapping *m,std::string *labels=nullptr) {
        if(!m || m->kind!=MappingKind::Edo) {
            if(labels)*labels="3/2   5/4";
            return TonnetzGrid::patent(n);
        }
        if(m->divisions!=n || m->val.size()<3)return {};
        if(m->subgroup.empty() && m->basis.size()>=3 && m->basis[0]==2 && m->basis[1]==3 && m->basis[2]==5) {
            if(labels)*labels="3/2   5/4";
            return TonnetzGrid::Point{m->val[1]-n,m->val[2]-2*n};
        }
        try {
            const auto [oct,a,b]=subgroupAxes(*RationalBasis::parse(basisText(*m)),m->val,labels);
            if(oct!=n)return {};
            return TonnetzGrid::Point{a,b};
        } catch(const std::invalid_argument &){return {};}
    }
    static std::optional<TonnetzGrid::Point> independentAxes(const TonnetzView &v,int n) {
        if(n && v.valMode==TonnetzValMode::Patent && !v.valBasis.empty())try {
            const auto b=RationalBasis::parse(v.valBasis);
            const auto axes=subgroupAxes(*b,b->val(n));
            return TonnetzGrid::Point{axes[1],axes[2]};
        } catch(const std::invalid_argument &){return {};}
        if(!n || !v.hasValInput())return TonnetzGrid::patent(n);
        const auto row=v.valColumns();
        if(!row || row->front()!=n)return {};
        return TonnetzGrid::Point{(*row)[1]-n,(*row)[2]-2*n};
    }
    // A fixed Val overrides all onset mappings. In marker mode, do not
    // combine different axis intervals even if their step images coincide.
    std::optional<TonnetzGrid::Point> axes(int n,std::span<const ChordVoice> voices) const {
        if(!n || view.effectiveValMode()!=TonnetzValMode::Marker)return independentAxes(view,n);
        std::optional<TonnetzGrid::Point> common;
        const IntervalMapping *previous=nullptr;
        std::string sharedLabels;
        for(const auto &v:voices) {
            const auto *p=spelling(v);
            const auto *mapping=p?p->onsetMapping:nullptr;
            if(common && mapping==previous)continue;
            std::string labels;
            const auto axis=markerAxes(n,mapping,&labels);
            if(!axis || (common && (*common!=*axis || labels!=sharedLabels)))return {};
            previous=mapping;
            sharedLabels=std::move(labels);
            common=axis;
        }
        return common.value_or(TonnetzGrid::patent(n));
    }
    std::optional<Class> resolve(const Note &note,const ChordVoice &voice) const {
        using namespace tonnetz_detail;
        if(!sameClass(voice.cents-voice.globalCents-voice.baseCents))return {};
        if(auto it=linked.find(&note);it!=linked.end())return it->second;
        // Pitch::exactRatio is relative to project A4, not necessarily the
        // scale root. Stale spelling is not evidence for the sounding pitch.
        if(note.pitch.exactRatio && sameClass(anchor)){
            const auto &r=*note.pitch.exactRatio;
            if(auto ratio=parseTuningRatio(r.numerator+"/"+r.denominator);
               ratio && std::abs(voice.baseCents-1200.*std::log2(ratio->value()))<=precision){
                Class c;
                c.multiply(*ratio);
                if(offset)c.multiply(*offset,-1);
                return c;
            }
        }
        if(voice.tuning){
            if(auto c=scaleClass(*voice.tuning,voice.baseCents,anchor,offset))return c;
            if(offset && sameClass(origin-voice.tuning->origin))
                return scaleClass(*voice.tuning,voice.baseCents,origin,{});
        }
        return {};
    }
private:
    void indexLinks(const Pattern &pattern) {
        using namespace tonnetz_detail;
        if(std::ranges::none_of(pattern.notes,[](const Note &n){
            return !n.pitchLinks.empty() || !n.diagramRatio.empty();
        }))return;
        std::unordered_map<std::string_view,const Note*> notes;
        for(const auto &n:pattern.notes)notes.emplace(n.id,&n);
        struct Edge {const Note *other;std::vector<TuningRatio> factors;int sign;};
        std::unordered_map<const Note*,std::vector<Edge>> graph;
        const auto pitch=[&](const Note &n){return 1200.*std::log2(n.pitch.hz(score->referenceHz)/score->referenceHz);};
        for(const auto &n:pattern.notes){
            auto add=[&](std::string_view id,const PitchLinkInterval &interval){
                if(interval.cents!=0. || interval.factors.empty())return;
                const auto it=notes.find(id);
                if(it==notes.end() || std::abs(pitch(n)-pitch(*it->second)-pitchLinkCents(interval))>precision)return;
                graph[it->second].push_back({&n,interval.factors,1});
                graph[&n].push_back({it->second,interval.factors,-1});
            };
            for(const auto &link:n.pitchLinks)if(!link.nominal)add(link.source,link.interval);
            if(!n.diagramRatio.empty())if(auto r=parseTuningRatio(n.diagramRatio))add(n.diagramParent,{{*r}});
        }
        std::vector<const Note*> queue;
        for(const auto &n:pattern.notes)if(graph.contains(&n)){
            Class start;
            if(sameClass(pitch(n)-anchor)){
                if(offset)start.multiply(*offset,-1);
            }else if(!sameClass(pitch(n)-origin))continue;
            linked.emplace(&n,std::move(start));
            queue.push_back(&n);
        }
        for(std::size_t i=0;i<queue.size();++i){
            const auto *parent=queue[i];
            for(const auto &edge:graph.at(parent)){
                if(linked.contains(edge.other))continue;
                auto value=linked.at(parent);
                for(const auto &r:edge.factors)value.multiply(r,edge.sign);
                linked.emplace(edge.other,std::move(value));
                queue.push_back(edge.other);
            }
        }
    }
};

struct TonnetzPosition {
    enum Kind { Pitch, Exact, Ambiguous, Outside, HigherPrime, Spelling, Unaligned };
    Kind kind=Outside;
    int degree=-1;
    TonnetzGrid::Point cell;
    double error=0.;
    bool matched() const {return kind==Pitch || kind==Exact || kind==Spelling;}
};
inline std::optional<TonnetzGrid::Point> spellingCell(const PrimeMonzo &identity) {
    TonnetzGrid::Point cell;
    for(const auto &[p,e]:identity) {
        if(p==3)cell.i=e;
        else if(p==5)cell.j=e;
        else if(p!=2 && e)return {};
    }
    return cell;
}
inline TonnetzPosition tonnetzPosition(const TonnetzGrid &grid,const TonnetzSources *sources,
                                       const ChordVoice &voice,const Note &note,double origin,double tolerance) {
    using Pos=TonnetzPosition;
    const auto delta=voice.cents-voice.globalCents-origin;
    if(!grid.edo && sources){
        if(sources->view.spelling) {
            const auto *spelling=sources->spelling(voice);
            if(!spelling || spelling->state==SpelledPitch::Missing)return {Pos::Outside};
            if(spelling->state==SpelledPitch::Unaligned)return {Pos::Unaligned};
            if(spelling->state==SpelledPitch::Ambiguous)return {Pos::Ambiguous};
            const auto cell=spellingCell(spelling->relative);
            if(!cell)return {Pos::HigherPrime};
            return {Pos::Spelling,-1,*cell,spelling->deviation};
        }
        if(const auto r=sources->resolve(note,voice)){
            if(!r->fiveLimit())return {Pos::HigherPrime};
            const double cents=1200.*(r->p.i*std::log2(1.5)+r->p.j*std::log2(1.25));
            const double error=std::remainder(delta-cents,1200.);
            if(std::abs(error)<=tonnetz_detail::precision)return {Pos::Exact,-1,r->p,error};
        }
    }
    const auto m=grid.locate(delta,tolerance);
    if(m.node<0)return {m.ambiguous?Pos::Ambiguous:Pos::Outside};
    return {Pos::Pitch,m.node,grid.nodes[m.node].p,m.error};
}
} // namespace cw
