// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/IntervalMapping.h"
#include "core/RankMapping.h"
#include <bit>
#include <set>
#include <tuple>

namespace cw {
namespace {
double justCents(TuningRatio ratio) {return 1200.*std::log2(ratio.value());}
std::uint64_t oddPart(std::uint64_t n){return n>>std::countr_zero(n);}
bool allowedPrimes(const PrimeMonzo &v,const IntervalMapping &m,const GridSnap &s) {
    if(!s.primeSubset.empty())return monzoCoordinates(v,s.primeSubset).has_value();
    return (v.empty() || v.rbegin()->first<=s.primeLimit) && monzoCoordinates(v,m.searchBasis()).has_value();
}
bool allowed(TuningRatio r,const IntervalMapping &m,const GridSnap &s,bool fold=true) {
    if(!r.numerator || !r.denominator)return false;
    auto pitchClass=r;
    if(r.value()<1. || r.value()>=2.) {
        const auto reduced=shiftRatio(r,-int(std::floor(std::log2(r.value()))));
        if(!reduced)return false;
        pitchClass=*reduced;
        if(fold)r=*reduced;
    }
    if(!s.ratioSubset.empty() && pitchClass!=TuningRatio{1,1} && std::ranges::find(s.ratioSubset,pitchClass)==s.ratioSubset.end())return false;
    if(oddPart(r.numerator)>std::uint64_t(s.oddLimit) ||
       oddPart(r.denominator)>std::uint64_t(s.oddLimit) || tenneyHeight(r)>s.maxTenneyHeight+1.e-9)return false;
    const auto monzo=tuningMonzo(r);
    return monzo && allowedPrimes(*monzo,m,s) &&
        (m.subgroup.empty() || RationalBasis::parse(m.subgroup)->coordinates(*monzo)) &&
        (s.subgroupSubset.empty() || RationalBasis::parse(s.subgroupSubset)->coordinates(*monzo));
}
std::vector<TuningRatio> degreeRatios(const MarkerMapping &s,int i) {
    std::vector<TuningRatio> out;
    if(const auto *r=confirmedDegree(s,i)){
        out.push_back(r->primary);
        out.insert(out.end(),r->aliases.begin(),r->aliases.end());
    } else if(i==0)out.push_back({1,1});
    return out;
}
std::optional<TuningRatio> quotient(TuningRatio a,TuningRatio b,const PrimeMonzo &shift) {
    auto p=tuningMonzo(a),q=tuningMonzo(b);
    if(!p || !q)return {};
    auto result=combineMonzos(*p,*q,true);
    if(!result)return {};
    auto shifted=combineMonzos(std::move(*result),shift);
    return shifted?monzoRatio(*shifted):std::nullopt;
}
}
std::optional<std::size_t> NominalSnapResult::automatic() const {
    if(!snapped)return {};
    // A unique, acoustically exact interval on a table needs no tolerance
    // guess. Keep the binding so the two rows can still be checked on load.
    for(std::size_t i=0;i<choices.size();++i) {
        const auto &c=choices[i];
        if((!table || c.named() || c.matchesJust()) &&
           (choices.size()==1 || c.preferred) && std::abs(c.residual)<=mappingPrecision)return i;
    }
    return {};
}
std::optional<TableBinding> NominalSnapResult::binding(std::size_t choice) const {
    auto result=table;
    if(result)result->rankSteps=choices.at(choice).rankSteps;
    return result;
}
NominalCandidates::NominalCandidates(const PatternPitchGrid &g,double reference,const IntervalMapping &m,
                                     const MarkerMapping &s,std::span<const LinkCandidate> extra,
                                     std::span<const LinkCandidate> recent,const rankScale::Recipe *recipe)
    :mapping_(m),settings_(s),grid_(g,reference) {
    validateMapping(m);
    validateMappingSettings(s,g,m);
    octaveCents_=rankScale::mappedOctave(m);
    if(recipe && !m.rankRatios.empty())paths_=std::make_shared<rankScale::Paths>(*recipe,g,m);
    const auto &filter=s.snap;
    // Do not merge different identities just because they map to the same step.
    using Key=std::pair<std::uint64_t,std::uint64_t>;
    std::map<Key,unsigned> ratios;
    const auto insert=[&](TuningRatio r,unsigned flags) {
        if(!r.numerator || !r.denominator)return;
        const auto divisor=std::gcd(r.numerator,r.denominator);
        r.numerator/=divisor;r.denominator/=divisor;
        if(!octaveCents_) {
            // Without 2/1, octave copies need their own membership check.
            // Start with the odd parts, then enumerate only representable shifts.
            const TuningRatio base{oddPart(r.numerator),oddPart(r.denominator)};
            const int extent=std::ranges::binary_search(m.basis,2)?
                std::min(63,int(std::floor(filter.maxTenneyHeight-tenneyHeight(base)+1.e-9))):0;
            for(int k=-extent;k<=extent;++k)if(auto actual=shiftRatio(base,k);actual && allowed(*actual,m,filter,false)) {
                ratios[{actual->numerator,actual->denominator}]|=flags;
                if(ratios.size()>65536)throw std::invalid_argument("Too many nominal candidates. Lower the search limits.");
            }
            return;
        }
        const auto reduced=shiftRatio(r,-int(std::floor(std::log2(r.value()))));
        if(reduced && allowed(*reduced,m,filter))ratios[{reduced->numerator,reduced->denominator}]|=flags;
    };
    std::vector<int> odds;
    if(!filter.ratioSubset.empty()) {
        insert({1,1},LinkCustom);
        for(auto r:filter.ratioSubset)insert(r,LinkCustom);
    } else for(int i=1;i<=filter.oddLimit;i+=2) {
        const auto v=tuningMonzo({std::uint64_t(i),1});
        if(v && allowedPrimes(*v,m,filter))odds.push_back(i);
    }
    for(int n:odds)for(int d:odds)if(std::gcd(n,d)==1)
        insert({std::uint64_t(n),std::uint64_t(d)},m.kind==MappingKind::OddLimit?LinkOdd:
            m.kind==MappingKind::Subgroup?LinkSubgroup:LinkPrime);
    if(filter.includeSources)for(auto inputs:{extra,recent})for(const auto &item:inputs) {
        if(item.interval.cents || item.interval.factors.empty())continue;
        const auto reduced=reducedLink(item.interval);
        if(reduced.factors.size()==1)insert(reduced.factors.front(),item.sources);
    }
    if(ratios.size()>65536)throw std::invalid_argument("Too many nominal candidates. Lower the search limits.");
    for(const auto &[key,flags]:ratios) {
        TuningRatio ratio{key.first,key.second};
        const auto ji=justCents(ratio);
        const auto cents=m.table()?ji:mapInterval(m,*tuningMonzo(ratio)).cents;
        if(octaveCents_==1200. && filter.maxDeviationCents && std::abs(cents-ji)>*filter.maxDeviationCents+1.e-8)continue;
        if(!octaveCents_) {
            octave_.push_back({ratio,flags,ji,cents});
            continue;
        }
        // Index by mapped position, including a custom Val that crosses the seam.
        const auto cycle=std::floor(cents/octaveCents_);
        if(std::abs(cycle)>126)continue;
        const auto shifted=shiftRatio(ratio,-int(cycle));
        if(shifted)octave_.push_back({*shifted,flags,ji-1200.*cycle,cents-octaveCents_*cycle});
    }
    std::ranges::sort(octave_,{},&NominalCandidate::mapped);
}
NominalSnapResult NominalCandidates::identify(double source,double target) const {
    NominalSnapResult out;
    if(!std::isfinite(source) || !std::isfinite(target))return out;
    const auto &s=settings_.snap;
    out.snapped=true;out.target=target;out.delta=target-source;
    const auto delta=out.delta;
    std::optional<TuningRatio> preferred;
    if(mapping_.kind==MappingKind::Edo) {
        const double steps=delta*mapping_.divisions/1200.;
        if(std::abs(steps)<=1.e9) {
            const auto k=int(std::round(steps));
            if(std::abs(steps-k)*1200./mapping_.divisions<=mappingPrecision)out.steps=k;
            if(out.steps)if(auto it=s.preferredByStep.find(k);it!=s.preferredByStep.end())preferred=it->second;
        }
    }
    const bool table=mapping_.table();
    bool knownRoute=false;
    auto add=[&](NominalCandidate c) {
        // Exact generator paths bypass approximation ceilings, but respect
        // an explicit choice of which primes may appear in suggestions.
        if((c.sources&LinkGenerator) && !s.primeSubset.empty()) {
            const auto v=tuningMonzo(c.ratio);
            if(!v || !allowedPrimes(*v,mapping_,s) ||
               (!s.subgroupSubset.empty() && !RationalBasis::parse(s.subgroupSubset)->coordinates(*v)))return;
        }
        if(!(c.sources&LinkGenerator) && s.maxDeviationCents && std::abs(c.deviation())>*s.maxDeviationCents+1.e-8)return;
        if(preferred)c.preferred=c.ratio==*preferred;
        auto same=std::ranges::find(out.choices,c.ratio,&NominalCandidate::ratio);
        if(same!=out.choices.end()) {
            same->sources|=c.sources;
            if(c.confirmed){same->confirmed=true;same->preferred|=c.preferred;}
            if(!c.rankSteps.empty())same->rankSteps=std::move(c.rankSteps);
        } else out.choices.push_back(c);
    };
    // Only a unique, reachable source row can establish a local table binding.
    if(paths_ || table || !settings_.spellings.empty()) {
        const auto from=grid_.match(source),to=grid_.match(target);
        if(from && to) {
            const int cycles=to->period-from->period;
            if(table) {
                out.table=TableBinding{grid_.fingerprint,from->degree,to->degree,cycles};
                const auto it=s.preferredByRow.find(rowPreference(*out.table));
                if(it!=s.preferredByRow.end())preferred=it->second;
            }
            if(paths_) {
                for(auto &id:paths_->between(from->degree,to->degree,cycles,&knownRoute)) {
                    const auto cents=table?delta:mapInterval(mapping_,*tuningMonzo(id.ratio)).cents;
                    if(std::abs(cents-delta)>mappingPrecision)continue;
                    add({id.ratio,LinkGenerator,justCents(id.ratio),cents,delta-cents,false,true,std::move(id.steps)});
                }
            }
            if(auto shift=periodMonzo(settings_,grid_.period,cycles)) {
                const auto left=degreeRatios(settings_,from->degree),right=degreeRatios(settings_,to->degree);
                for(auto a:right)for(auto b:left)if(auto r=quotient(a,b,*shift)) {
                    if(!allowed(*r,mapping_,s))continue;
                    const auto mapped=table?delta:mapInterval(mapping_,*tuningMonzo(*r)).cents;
                    if(std::abs(mapped-delta)>s.recognitionCents+1.e-8)continue;
                    add({*r,LinkScaleMarker,justCents(*r),mapped,delta-mapped,a==right.front() && b==left.front(),true});
                }
            }
        }
    }
    // Reverse lookup permits multiple spellings. Only a table interprets a
    // confirmed approximation as the actual distance between those two rows.
    // Never replace an exact product that overflowed the display ratio
    // with a simpler, unrelated suggestion.
    const bool authored=table && paths_ && (knownRoute || !out.choices.empty());
    const double cycle=octaveCents_?std::floor(delta/octaveCents_):0.;
    if(!authored && std::abs(cycle)<=126)for(int j=-1;j<=1;++j) {
        if(!octaveCents_ && j)continue;
        const int n=int(cycle)+j;
        const auto center=delta-octaveCents_*n;
        const double tolerance=s.recognitionCents+1.e-8;
        if(octaveCents_ && (center+tolerance<0 || center-tolerance>octaveCents_))continue;
        auto it=std::ranges::lower_bound(octave_,center-tolerance,{},&NominalCandidate::mapped);
        for(;it!=octave_.end() && it->mapped<=center+tolerance;++it) {
            auto ratio=shiftRatio(it->ratio,n);
            if(!ratio)continue;
            auto c=*it;c.ratio=*ratio;c.just+=1200.*n;c.mapped+=octaveCents_*n;
            if(table && out.table)c.mapped=delta;
            c.residual=delta-c.mapped;
            add(c);
        }
    }
    const auto score=[](const NominalCandidate &c){
        return std::tuple{!c.preferred,!c.confirmed,!(c.sources&LinkGenerator),!c.matchesJust(),std::abs(c.residual),tenneyHeight(c.ratio),
            std::abs(c.deviation()),c.ratio.numerator,c.ratio.denominator};
    };
    std::ranges::sort(out.choices,{},score);
    return out;
}
NominalSnapResult NominalCandidates::nearest(double source,double desired,double distance,double hysteresis,
                                             std::optional<double> previous) const {
    NominalSnapResult best;
    best.distance=std::numeric_limits<double>::infinity();
    const auto &s=settings_.snap;
    const auto inspect=[&](double x) {
        const double d=std::abs(x-desired);
        if(distance>0. && d>distance+1.e-8)return;
        const bool prior=previous && std::abs(x-*previous)<=mappingPrecision;
        const bool keep=previous && best.snapped && std::abs(best.target-*previous)<=mappingPrecision;
        const double diff=d-best.distance;
        if(diff>(prior?hysteresis:0.)+1.e-8 || (keep && diff>=-hysteresis-1.e-8) ||
           (std::abs(diff)<=1.e-8 && !prior && x>=best.target))return;
        auto hit=identify(source,x);
        if(!hit.snapped || (s.requireRatio && (hit.choices.empty() || (mapping_.table() && !hit.table))))return;
        best=std::move(hit);best.distance=d;
    };
    if(previous && grid_.contains(*previous))inspect(*previous);
    auto rows=grid_.adjacentRows(desired);
    std::ranges::sort(rows,{},[&](auto x){return std::abs(x.cents-desired);});
    for(const auto &r:rows) {
        if(best.snapped && std::abs(r.cents-desired)>best.distance+1.e-8)break;
        inspect(r.cents);
    }
    return best;
}
std::vector<NominalSnapResult> NominalCandidates::degrees() const {
    std::vector<NominalSnapResult> result;
    result.reserve(grid_.rows.size());
    for(auto row:grid_.rows)result.push_back(identify(grid_.root,row.cents));
    return result;
}
std::vector<TableBinding> tableTargets(const MappingGrid &g,const MarkerMapping &s,double source,
                                      const PitchLinkInterval &interval,const rankScale::Paths *paths) {
    const auto from=g.match(source);
    if(!from)throw std::invalid_argument("The source must be on a unique playable scale degree.");
    const auto wanted=linkMonzo(interval);
    const auto expected=source+pitchLinkCents({interval.factors});
    std::vector<TableBinding> matches,nearest;
    double smallest=std::numeric_limits<double>::infinity();
    const auto left=degreeRatios(s,from->degree);
    for(auto row:g.adjacentRows(expected)) {
        TableBinding t{g.fingerprint,from->degree,row.degree,row.period-from->period};
        const auto error=std::abs(row.cents-expected);
        if(error<smallest-1.e-8){nearest.clear();smallest=error;}
        if(error<=smallest+1.e-8)nearest.push_back(t);
        if(paths) {
            for(auto &id:paths->between(t.from,t.to,t.periods))if(tuningMonzo(id.ratio)==wanted) {
                t.rankSteps=std::move(id.steps);
                break;
            }
            if(!t.rankSteps.empty()){matches.push_back(std::move(t));continue;}
        }
        const auto shift=periodMonzo(s,g.period,t.periods);
        if(!shift)continue;
        bool exact=false;
        for(auto a:degreeRatios(s,row.degree))for(auto b:left)if(auto ratio=quotient(a,b,*shift))
            exact|=tuningMonzo(*ratio)==wanted;
        if(exact)matches.push_back(t);
    }
    return matches.empty()?nearest:matches;
}
} // namespace cw
