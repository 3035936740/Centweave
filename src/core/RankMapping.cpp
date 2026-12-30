// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RankMapping.h"
#include <climits>
#include <numeric>
#include <stdexcept>

namespace cw::rankScale {
namespace {
[[noreturn]] void fail(const char *s) {throw std::invalid_argument(s);}
void checkSize(const Recipe &r,std::size_t count) {
    if(count!=r.axes.size() || count<2 || count>maxGenerators+1)
        fail("Generator count changed. Review the Rank-N mapping.");
}
PrimeMonzo factors(TuningRatio r) {
    const auto v=tuningMonzo(r);
    if(!r.numerator || !r.denominator || !v || std::gcd(r.numerator,r.denominator)!=1)
        fail("Invalid generator ratio.");
    return *v;
}
void includePrimes(std::vector<int> &basis,const Identities &ids) {
    for(const auto &id:ids)if(id)for(auto [p,e]:factors(*id)) {
        const auto at=std::ranges::lower_bound(basis,p);
        if(at==basis.end() || *at!=p)basis.insert(at,p);
    }
}
std::vector<double> sizes(const Recipe &r) {
    std::vector<double> result;
    for(const auto &axis:r.axes)result.push_back(axis.cents);
    return result;
}
bool unitImage(const IntervalMapping &m,std::span<const int> exponents,std::size_t axis) {
    if(axis>=m.matrix.size())return false;
    for(std::size_t i=0;i<m.matrix.size();++i) {
        const auto k=mapMonzo(exponents,m.matrix[i]);
        if(!k || *k!=int(i==axis))return false;
    }
    return true;
}
void checkPresetAxes(const IntervalMapping &m,const Recipe &r) {
    // A declared generator may be a different representative of the same
    // tempered interval. Check its image, not the literal ratio or size.
    for(std::size_t i=0;i<r.axes.size();++i)if(const auto &id=r.axes[i].ratio) {
        const auto exponents=monzoCoordinates(factors(*id),m.basis);
        if(!exponents || !unitImage(m,*exponents,i))
            fail("Generator ratios or order disagree with the preset. Check the axes or edit a custom matrix.");
    }
}
void accumulate(PrimeMonzo &out,const PrimeMonzo &v,int power) {
    for(auto [p,e]:v) {
        const auto next=std::int64_t(out[p])+std::int64_t(e)*power;
        if(next<INT_MIN || next>INT_MAX)fail("Monzo exponent overflow.");
        if(next)out[p]=int(next);
        else out.erase(p);
    }
}
}
Identities parseIdentities(std::span<const std::string> fields) {
    Identities result;
    for(const auto &field:fields) {
        auto &value=result.emplace_back();
        const auto start=field.find_first_not_of(" \t\n\r");
        if(start==field.npos)continue;
        auto text=std::string_view(field).substr(start);
        if(text.starts_with('~'))text.remove_prefix(1);
        const auto link=parseLinkInput(text);
        if(!link || link->factors.size()!=1)fail("Enter a generator ratio or Monzo.");
        value=link->factors.front();
    }
    return result;
}
Identities resolveAxes(const Recipe &r,const Identities &overrides) {
    checkSize(r,overrides.size());
    auto result=overrides;
    for(std::size_t i=0;i<result.size();++i)if(!result[i])result[i]=r.axes[i].ratio;
    return result;
}
IntervalMapping generatorMapping(const Recipe &r,Identities overrides,std::vector<int> basis,bool odd) {
    auto m=tableMapping(odd?MappingKind::OddLimit:MappingKind::Subgroup,basis);
    // The prime/odd/height filters govern suggestions, not authored identities.
    // Include their columns without increasing the user's fallback search ceiling.
    includePrimes(m.basis,resolveAxes(r,overrides));
    if(m.basis!=basis)m.rankSearchBasis=std::move(basis);
    m.rankRatios=std::move(overrides);
    m.name="Rank-N generator ratios";
    validateMapping(m);
    return m;
}
IntervalMapping temperament(const Recipe &r,Identities labels,std::vector<int> basis,std::vector<std::vector<int>> rows) {
    IntervalMapping m;
    m.name="Rank-"+std::to_string(r.rank)+" RTT";
    m.kind=MappingKind::Regular;
    m.basis=std::move(basis);
    m.rankRatios=resolveAxes(r,labels);
    m.matrix=std::move(rows);
    m.generators=sizes(r);
    validateMapping(m);
    return m;
}
void followPreset(IntervalMapping &m,const Recipe &r) {
    if(m.kind!=MappingKind::Regular || m.preset.empty() || !r.fitsPreset(m.generators.size()))
        fail("The RTT preset needs the same rank and a single octave period.");
    checkPresetAxes(m,r);
    m.generators=sizes(r);
    m.generators[0]=1200.;
    validateMapping(m);
}
double mappedOctave(const IntervalMapping &m) {
    if(m.kind!=MappingKind::Regular)return 1200.;
    double result=0.;
    for(std::size_t i=0;i<m.matrix.size();++i)result+=m.generators[i]*m.matrix[i][0];
    return result;
}
void validateAxes(const IntervalMapping &m) {
    if(m.rankRatios.empty())return;
    if(m.rankRatios.size()<2 || m.rankRatios.size()>maxGenerators+1 || !m.preset.empty() ||
       (m.kind!=MappingKind::Regular && m.kind!=MappingKind::Subgroup && m.kind!=MappingKind::OddLimit))
        fail("Invalid Rank-N axes.");
    const bool regular=m.kind==MappingKind::Regular;
    if(regular && m.rankRatios.size()!=m.matrix.size())fail("Each RTT axis needs one matrix row.");
    // https://en.xen.wiki/w/Temperament_mapping_matrix
    // Columns of R are the entered generator preimages. M R = I over the
    // integers certifies both full row rank and a saturated row lattice.
    for(std::size_t j=0;j<m.rankRatios.size();++j) {
        const auto &id=m.rankRatios[j];
        if(!id) {
            if(regular)fail("Supply a ratio or Monzo for every RTT axis.");
            continue;
        }
        const auto exponents=monzoCoordinates(factors(*id),m.basis);
        if(!exponents)fail("Generator ratio outside the prime basis.");
        if(regular && !unitImage(m,*exponents,j))
            fail("The matrix must map each generator ratio to its own unit vector.");
    }
    if(regular && !(mappedOctave(m)>=1. && mappedOctave(m)<=120000.))
        fail("The RTT mapping of 2/1 must be positive and in range.");
}
void validateRecipe(const IntervalMapping &m,const Recipe &r,bool follow) {
    if(!m.rankRatios.empty()) {
        for(const auto &id:resolveAxes(r,m.rankRatios))if(id && !monzoCoordinates(factors(*id),m.basis))
            fail("Generator ratio outside the prime basis.");
    }
    if(!follow)return;
    checkSize(r,m.generators.size());
    if(!m.preset.empty() && !r.fitsPreset(m.generators.size()))
        fail("The RTT preset needs the same rank and a single octave period.");
    // Version 101 accepted Rank-2 recipes based on size alone.
    if(!m.preset.empty() && r.rank>2)checkPresetAxes(m,r);
    for(std::size_t i=0;i<m.generators.size();++i)
        if(std::abs(m.generators[i]-r.axes[i].cents)>1.e-7)
            fail(r.rank==2?"Rank-2 generator changed. Review the interval mapping.":"Rank-N generators changed. Review the interval mapping.");
}
IntervalMapping independentMapping(const Recipe &r,const Identities &labels) {
    const auto ids=resolveAxes(r,labels);
    std::vector<int> basis{2};
    includePrimes(basis,ids);
    const auto n=ids.size();
    if(n!=basis.size())fail("Provide independent axes or enter the RTT matrix explicitly.");
    // For a square basis only, propose the integer inverse. The final
    // acceptance test in validateAxes uses exact integer arithmetic.
    std::vector<std::vector<double>> a(n,std::vector<double>(2*n,0.));
    for(std::size_t j=0;j<n;++j) {
        if(!ids[j])fail("Supply a ratio or Monzo for every RTT axis.");
        const auto x=monzoCoordinates(factors(*ids[j]),basis);
        for(std::size_t i=0;i<n;++i)a[i][j]=(*x)[i];
        a[j][n+j]=1.;
    }
    for(std::size_t k=0;k<n;++k) {
        auto pivot=k;
        for(auto i=k+1;i<n;++i)if(std::abs(a[i][k])>std::abs(a[pivot][k]))pivot=i;
        if(std::abs(a[pivot][k])<1.e-10)fail("Provide independent axes or enter the RTT matrix explicitly.");
        std::swap(a[pivot],a[k]);
        const auto divisor=a[k][k];
        for(auto &x:a[k])x/=divisor;
        for(std::size_t i=0;i<n;++i)if(i!=k) {
            const auto factor=a[i][k];
            for(std::size_t j=0;j<n*2;++j)a[i][j]-=a[k][j]*factor;
        }
    }
    std::vector<std::vector<int>> rows(n,std::vector<int>(n));
    for(std::size_t i=0;i<n;++i)for(std::size_t j=0;j<n;++j) {
        const auto x=a[i][n+j];
        if(!std::isfinite(x) || std::abs(x)>1.e6 || std::abs(x-std::round(x))>1.e-6)
            fail("No integral mapping for these axes. Check the prime basis.");
        rows[i][j]=int(std::round(x));
    }
    return temperament(r,ids,std::move(basis),std::move(rows));
}

Paths::Paths(const Recipe &r,const PatternPitchGrid &g,const IntervalMapping &m)
    :sizes_(sizes(r)),periods_(r.periods) {
    for(const auto &id:resolveAxes(r,m.rankRatios))
        axes_.push_back(id?std::optional{factors(*id)}:std::nullopt);
    auto pitches=scaleCents(g.scale,g.edo);
    if(pitches.size()<2 || std::abs(pitches.back()-r.periodCents*periods_)>mappingPrecision)
        fail("The Rank-N recipe no longer matches the grid.");
    pitches.pop_back();
    rows_.resize(pitches.size());
    // Reproduce the finite generator box before folding and merging. Different
    // spellings can land on the same degree. No enumeration on pointer moves.
    int count=1;
    for(std::size_t i=1;i<axes_.size();++i) {
        const auto &axis=r.axes[i];
        const int width=axis.up+axis.down+1;
        if(width<1 || count>maxTuningDegrees/width)fail("Invalid Rank-N axes.");
        count*=width;
    }
    if(periods_<1 || count>maxTuningDegrees/periods_)fail("Invalid Rank-N axes.");
    std::vector<int> coords(axes_.size());
    for(int index=0;index<count;++index) {
        int encoded=index;
        double cents=0.;
        for(std::size_t i=1;i<axes_.size();++i) {
            const auto &axis=r.axes[i];
            const int width=axis.up+axis.down+1;
            coords[i]=encoded%width-axis.down;
            encoded/=width;
            cents+=coords[i]*axis.cents;
        }
        const auto wraps=std::floor((cents+1.e-8)/r.periodCents);
        if(std::abs(wraps)>1.e9)fail("Invalid Rank-N axes.");
        for(int repeat=0;repeat<periods_;++repeat) {
            coords[0]=repeat-int(wraps);
            const double value=cents+coords[0]*r.periodCents;
            auto it=std::ranges::lower_bound(pitches,value-1.e-8);
            if(it==pitches.end() || std::abs(*it-value)>mappingPrecision)
                fail("The Rank-N recipe no longer matches the grid.");
            std::vector<int> unknown;
            PrimeMonzo known;
            for(std::size_t i=0;i<axes_.size();++i) {
                if(axes_[i])accumulate(known,*axes_[i],coords[i]);
                else unknown.push_back(coords[i]);
            }
            auto &paths=rows_[it-pitches.begin()][std::move(unknown)];
            paths.push_back({coords,std::move(known)});
        }
    }
    // Collapse redundant equal identities, preferring the shortest route.
    const auto cost=[](const auto &p){
        return std::accumulate(p.steps.begin(),p.steps.end(),std::int64_t(0),
                               [](auto n,int k){return n+std::abs(k);});
    };
    for(auto &row:rows_)for(auto &[key,paths]:row) {
        if(paths.size()<2)continue;
        std::ranges::sort(paths,[&](const Path &a,const Path &b) {
            return a.monzo!=b.monzo?a.monzo<b.monzo:cost(a)<cost(b);
        });
        paths.erase(std::unique(paths.begin(),paths.end(),[](const Path &a,const Path &b){
            return a.monzo==b.monzo;
        }),paths.end());
        // Folded chains are then ordered by their generator coordinates.
        if(paths.size()>=16)std::ranges::sort(paths,{},&Path::steps);
    }
}
std::vector<Identity> Paths::between(int from,int to,int periods,bool *knownRoute) const {
    if(knownRoute)*knownRoute=false;
    std::vector<Identity> out;
    if(std::size_t(from)>=rows_.size() || std::size_t(to)>=rows_.size())return out;
    const auto delta=std::int64_t(periods)*periods_;
    if(std::abs(delta)>100000000)return out;
    PrimeMonzo shift;
    if(axes_.front())accumulate(shift,*axes_.front(),int(delta));
    const auto collect=[&](const Path &a,const Path &b) {
        const auto diff=combineMonzos(b.monzo,a.monzo,true);
        if(!diff)return;
        const auto monzo=combineMonzos(*diff,shift);
        if(!monzo)return;
        const auto ratio=monzoRatio(*monzo);
        if(!ratio || std::ranges::find(out,*ratio,&Identity::ratio)!=out.end())return;
        auto steps=b.steps;
        for(std::size_t i=0;i<steps.size();++i)steps[i]-=a.steps[i];
        steps.front()+=int(delta);
        out.push_back({*ratio,std::move(steps)});
    };
    const auto &left=rows_[from],&right=rows_[to];
    // Visit the smaller index even when thousands of folded paths meet at 1/1.
    const bool forward=left.size()<=right.size();
    const auto &first=forward?left:right,&other=forward?right:left;
    for(const auto &[keys,paths]:first) {
        auto match=keys;
        if(!axes_.front())match.front()+=forward?-int(delta):int(delta);
        auto it=other.find(match);
        if(it==other.end())continue;
        if(knownRoute)*knownRoute=true;
        const auto &matches=it->second;
        // An octave-folded chain (e.g. repeated 700c fifths) can put
        // hundreds of spellings on one row. With a common stride, pairs
        // (i,j) and (i+1,j+1) always describe the same signed route.
        const auto commonStride=[&](const auto &group) {
            for(std::size_t i=1;i<group.size();++i)
                for(std::size_t k=0;k<axes_.size();++k)
                    if(group[i].steps[k]-group[i-1].steps[k]!=paths[1].steps[k]-paths[0].steps[k])return false;
            return true;
        };
        const bool linear=paths.size()>=16 && matches.size()>=16 && commonStride(paths) && commonStride(matches);
        for(std::size_t i=0;i<paths.size();++i) {
            const auto count=linear && i?std::size_t{1}:matches.size();
            for(std::size_t j=0;j<count;++j) {
                if(forward)collect(paths[i],matches[j]);else collect(matches[j],paths[i]);
                if(out.size()>=128)return out;
            }
        }
    }
    return out;
}
double Paths::evaluate(std::span<const int> steps,const PrimeMonzo &expected) const {
    if(steps.size()!=axes_.size())fail("Invalid generator route.");
    PrimeMonzo identity;
    double cents=0.;
    for(std::size_t i=0;i<steps.size();++i)if(steps[i]) {
        if(!axes_[i] || std::abs(std::int64_t(steps[i]))>(i?maxTuningDegrees:2100000000))
            fail("Invalid generator route.");
        accumulate(identity,*axes_[i],steps[i]);
        cents+=steps[i]*sizes_[i];
    }
    if(identity!=expected || !std::isfinite(cents))fail("The generator route no longer represents this ratio.");
    return cents;
}
} // namespace cw::rankScale
