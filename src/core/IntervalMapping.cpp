// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/IntervalMapping.h"
#include "core/EqualDivision.h"
#include "core/MarkerScales.h"
#include "core/ScaleBuilder.h"
#include "core/ReferenceTemperaments.h"
#include "core/RankMapping.h"
#include "core/RttConstraints.h"
#include "core/WartNotation.h"
#include <bit>
#include <charconv>
#include <unordered_set>

namespace cw {
namespace {
[[noreturn]] void invalid(const std::string &s){throw std::invalid_argument(s);}
void checkBasis(std::span<const int> primes) {
    if(primes.empty() || primes.front()!=2 || primes.size()>128)
        invalid("The prime basis must start with 2.");
    int prior=1;
    for(int p:primes) {
        if(p<=prior || p>maxRatioPresetPrime || !isTuningPrime(p))
            invalid("Use increasing, distinct prime numbers for the basis.");
        prior=p;
    }
}
std::vector<int> wartSteps(int divisions,const std::vector<int> &basis,std::string_view wart) {
    std::vector<int> result;
    if(wart.empty()) {
        for(int p:basis)result.push_back(int(std::round(divisions*std::log2(double(p)))));
    } else {
        const auto width=std::ranges::find(wartPrimes,basis.back());
        if(width==wartPrimes.end())invalid("Wart notation only supports primes through 101.");
        const auto v=parseWart(wart,unsigned(width-wartPrimes.begin()+1));
        if(!v || v->divisions!=divisions || v->steps[0]!=divisions)
            invalid("The Wart must match the number of octave divisions.");
        for(char c:wart)if(c>='a' && c<='z' && !std::ranges::binary_search(basis,wartPrimes[c-'a']))
            invalid("Wart column outside the selected basis.");
        for(int p:basis)result.push_back(v->steps[std::ranges::find(wartPrimes,p)-wartPrimes.begin()]);
    }
    return result;
}
int degreeCount(const PatternPitchGrid &g) {
    return g.scale.mode=="edo"?g.edo:int(g.scale.intervals.size())+int(!g.scale.periodic());
}
}
std::vector<int> mappingPrimes(int limit) {
    std::vector<int> result;
    for(int p:tuningPrimes()) {
        if(p>limit)break;
        result.push_back(p);
    }
    checkBasis(result);
    return result;
}
std::vector<int> parseMappingNumbers(std::string_view s) {
    if(s.size()>2048)invalid("Too many mapping columns.");
    if(s.starts_with("⟨"))s.remove_prefix(std::string_view("⟨").size());
    else if(s.starts_with("<") || s.starts_with("["))s.remove_prefix(1);
    if(s.ends_with("]") || s.ends_with(">"))s.remove_suffix(1);
    std::vector<int> result;
    while(!s.empty()) {
        const auto skip=s.find_first_not_of(" ,.\t");
        if(skip==s.npos)break;
        s.remove_prefix(skip);
        const auto end=s.find_first_of(" ,.\t");
        const auto part=s.substr(0,end);
        int x=0;
        const auto [p,e]=std::from_chars(part.data(),part.data()+part.size(),x);
        if(e!=std::errc{} || p!=part.data()+part.size() || result.size()>=128)
            invalid("Invalid integer mapping column.");
        result.push_back(x);
        if(end==s.npos)break;
        s.remove_prefix(end);
    }
    if(result.empty())invalid("Missing mapping columns.");
    return result;
}
std::string mappingNumbers(std::span<const int> values,std::string_view separator) {
    std::string result;
    for(int x:values) {
        if(!result.empty())result+=separator;
        result+=std::to_string(x);
    }
    return result;
}
int mappingEdo(const PatternPitchGrid &g) {
    const auto pitches=scaleCents(g.scale,g.edo);
    auto scale=g.scale;
    scale.keyboardMapping.reset(); // Check the source scale, not the sparse playable key set.
    if(divisionKind(scale,pitches)!=DivisionKind::Octave)return 0;
    const int n=int(pitches.size()-1);
    for(int i=0;i<=n;++i)if(std::abs(pitches[i]-1200.*i/n)>1.e-7)return 0;
    return n;
}
IntervalMapping edoMapping(int n,std::vector<int> basis,std::string_view wart,std::vector<int> explicitVal) {
    checkBasis(basis);
    if(n<1 || n>maxTuningDegrees)invalid("This scale is not an octave EDO.");
    if(!wart.empty() && !explicitVal.empty())invalid("Specify either a Wart or an explicit Val.");
    IntervalMapping m;
    m.divisions=n;m.basis=std::move(basis);m.wart=wart;
    m.name=std::to_string(n)+" EDO · "+(!wart.empty()?std::string(wart):explicitVal.empty()?"Patent Val":"Val");
    m.val=explicitVal.empty()?wartSteps(n,m.basis,wart):std::move(explicitVal);
    validateMapping(m);
    return m;
}
std::string basisText(const IntervalMapping &m) {
    return m.subgroup.empty()?mappingNumbers(m.searchBasis(),"."):m.subgroup;
}
std::optional<std::vector<int>> mappingCoordinates(const IntervalMapping &m,const PrimeMonzo &v) {
    if(m.subgroup.empty() || (m.table() && !m.rankRatios.empty()))return monzoCoordinates(v,m.basis);
    return RationalBasis::parse(m.subgroup)->coordinates(v);
}
IntervalMapping subgroupEdo(int n,const RationalBasis &b,std::string_view wart,std::vector<int> explicitVal,std::vector<int> counts) {
    if(std::ranges::all_of(counts,[](int x){return !x;}))counts.clear();
    if(b.standard && b.primes.front()==2 && counts.empty() && (wart.empty() || b.primes.back()<=101))
        return edoMapping(n,b.primes,wart,std::move(explicitVal));
    if(!explicitVal.empty() && (!wart.empty() || !counts.empty()))invalid("Specify either a Wart or an explicit Val.");
    IntervalMapping m;
    m.divisions=n;m.basis=b.primes;m.subgroup=b.text;m.wart=wart;m.basisWarts=std::move(counts);
    m.name=std::to_string(n)+" EDO · "+(!wart.empty()?std::string(wart):explicitVal.empty()?"Patent Val":"Val");
    m.val=explicitVal.empty()?b.val(n,wart,m.basisWarts):std::move(explicitVal);
    validateMapping(m);
    return m;
}
IntervalMapping regularMapping(std::string_view id,std::span<const std::string> params) {
    if(auto *p=referenceTemperament(id)) {
        if(!params.empty())invalid("Invalid scale builder parameters.");
        IntervalMapping m;
        m.name=p->name;m.kind=MappingKind::Regular;m.preset=id;
        m.basis=p->basis;m.matrix=p->matrix;m.generators={1200.};
        for(const auto &g:p->generators)m.generators.push_back(g.cents);
        validateMapping(m);
        return m;
    }
    const auto *preset=regular::findPreset(id);
    if(!preset)invalid("Unknown regular temperament preset.");
    const auto defaults=regular::defaultInputs(*preset);
    const auto t=regular::tuning(*preset,params.empty()?std::span<const std::string>(defaults):params);
    IntervalMapping m;
    m.name=preset->name;m.kind=MappingKind::Regular;m.preset=id;
    m.basis=mappingPrimes(preset->primeLimit);m.matrix=regular::mapping(*preset);
    m.generators={1200.,t.fifthCents};
    if(preset->rank==3)m.generators.push_back(t.thirdCents);
    // Explicit RTT uses the published CWE for the exact selected subgroup.
    // Automatic mode supplies the scale builder's full inputs (including its
    // original tuning defaults). Changing a preset must never retune that scale.
    if(params.empty()) {
        // https://en.xen.wiki/w/Meantone_family#Septimal_meantone
        if(id=="septimal-meantone")m.generators[1]=696.6562;
        // https://en.xen.wiki/w/Marvel_family#Marvel (7-limit)
        if(id=="marvel")m.generators={1200.,700.6222,383.8540};
    }
    validateMapping(m);
    return m;
}
IntervalMapping tableMapping(MappingKind kind,std::vector<int> basis) {
    IntervalMapping m;
    m.kind=kind;m.basis=std::move(basis);
    m.name=kind==MappingKind::Subgroup?"JI subgroup":kind==MappingKind::OddLimit?"Odd limit":"Degree table";
    validateMapping(m);
    return m;
}
void validateMapping(const IntervalMapping &m) {
    const auto group=m.subgroup.empty()?nullptr:RationalBasis::parse(m.subgroup);
    const auto width=group?group->columns.size():m.basis.size();
    if(group) {
        if(group->text!=m.subgroup || group->primes!=m.searchBasis() || !m.preset.empty() ||
           (m.kind==MappingKind::Regular && m.rankRatios.empty() && !m.constraints))invalid("Invalid subgroup mapping.");
    } else checkBasis(m.basis);
    if(!m.basisWarts.empty() && (!group || m.wart.empty()))invalid("Invalid subgroup Wart count.");
    if(!m.rankSearchBasis.empty()) {
        if(!group)checkBasis(m.rankSearchBasis);
        else if(!std::ranges::is_sorted(m.basis))invalid("Invalid Rank-N search basis.");
        if(!m.table() || m.rankRatios.empty() || !std::ranges::includes(m.basis,m.rankSearchBasis))
            invalid("Invalid Rank-N search basis.");
    }
    if(m.basis.size()>128)invalid("Too many mapping columns.");
    if(m.name.size()>512 || m.id.size()>256 || m.wart.size()>128 || m.preset.size()>128)
        invalid("Invalid interval mapping name.");
    const auto validRow=[&](const auto &row){
        return row.size()==width && std::ranges::all_of(row,[](int k){return std::abs(std::int64_t(k))<=1000000;});
    };
    if(m.constraints) {
        rtt::validate(m);
        return;
    }
    if(m.kind==MappingKind::Edo) {
        const auto octave=mappingCoordinates(m,{{2,1}});
        if(!m.rankRatios.empty() || m.divisions<1 || m.divisions>maxTuningDegrees || !validRow(m.val) ||
           !octave || mapMonzo(*octave,m.val)!=m.divisions ||
           !m.matrix.empty() || !m.generators.empty() || !m.preset.empty() ||
           (!m.wart.empty() && m.val!=(group?group->val(m.divisions,m.wart,m.basisWarts):wartSteps(m.divisions,m.basis,m.wart))))
            invalid("Invalid Val. It must map 2/1 to the octave divisions.");
        return;
    }
    if(m.divisions || !m.val.empty() || !m.wart.empty())invalid("Unexpected EDO mapping fields.");
    if(m.kind==MappingKind::Regular) {
        if(const auto *p=referenceTemperament(m.preset)) {
            if(m.matrix!=p->matrix || m.basis!=p->basis)invalid("The matrix does not match the selected RTT preset.");
        } else if(const auto *spec=regular::findPreset(m.preset)) {
            if(m.matrix!=regular::mapping(*spec) || m.basis!=mappingPrimes(spec->primeLimit))
                invalid("The matrix does not match the selected RTT preset.");
        } else if(!m.preset.empty())invalid("Unknown regular temperament preset.");
        if(m.matrix.size()<2 || m.matrix.size()>width || m.generators.size()!=m.matrix.size() ||
           !std::ranges::all_of(m.matrix,validRow))
            invalid("Invalid temperament matrix or generators.");
        const bool custom=!m.rankRatios.empty();
        if(!custom && m.generators.front()!=1200.)invalid("Invalid temperament matrix or generators.");
        for(std::size_t i=0;i<m.matrix.size();++i) {
            const double v=m.generators[i];
            if(!std::isfinite(v) || (custom?(std::abs(v)>120000. || (!i && v<1.)):
               (m.matrix[i].front()!=(i==0?1:0) || v<=0. || v>1200.)))invalid("Invalid temperament generator.");
        }
    } else if(!m.matrix.empty() || !m.generators.empty() || !m.preset.empty() ||
              (m.kind!=MappingKind::Table && m.kind!=MappingKind::Subgroup && m.kind!=MappingKind::OddLimit))
        invalid("Invalid degree table.");
    rankScale::validateAxes(m);
}
const IntervalMapping *findMapping(const Document &d,std::string_view id) {
    const auto it=std::ranges::find(d.intervalMappings,id,&IntervalMapping::id);
    return it==d.intervalMappings.end()?nullptr:&*it;
}
PrimeMonzo linkMonzo(const PitchLinkInterval &i) {
    PrimeMonzo monzo;
    if(i.factors.empty() || i.factors.size()>100000)invalid("A nominal interval needs a ratio or Monzo.");
    for(auto r:i.factors) {
        const auto factors=tuningMonzo(r);
        if(!factors)invalid("Unsupported prime in the nominal ratio.");
        auto sum=combineMonzos(std::move(monzo),*factors);
        if(!sum)invalid("Monzo exponent overflow.");
        monzo=std::move(*sum);
    }
    return monzo;
}
std::optional<TuningRatio> shiftRatio(TuningRatio r,int octaves) {
    if(std::abs(std::int64_t(octaves))>126)return {};
    auto &a=octaves<0?r.denominator:r.numerator;
    auto &b=octaves<0?r.numerator:r.denominator;
    for(int i=0;i<std::abs(octaves);++i) {
        if(!(b&1))b/=2;
        else if(a>std::numeric_limits<std::uint64_t>::max()/2)return {};
        else a*=2;
    }
    return r;
}
MappingImage mapInterval(const IntervalMapping &m,const PrimeMonzo &monzo) {
    for(const auto &[p,e]:monzo)if(e && !std::ranges::binary_search(m.basis,p))
        invalid("Missing prime "+std::to_string(p)+" in mapping basis "+mappingNumbers(m.basis,".")+".");
    if(m.table())invalid("This mapping requires a confirmed source and destination degree.");
    const auto exponents=mappingCoordinates(m,monzo);
    if(!exponents)invalid("Interval outside subgroup: "+basisText(m));
    MappingImage result;
    const auto add=[&](const auto &row,double size) {
        const auto k=mapMonzo(*exponents,row);
        if(!k)invalid("Invalid or overflowing mapping column.");
        result.coordinates.push_back(*k);result.cents+=double(*k)*size;
    };
    if(m.kind==MappingKind::Edo)add(m.val,1200./m.divisions);
    else {
        if(m.generators.size()!=m.matrix.size())invalid("Invalid temperament matrix.");
        for(std::size_t i=0;i<m.matrix.size();++i)add(m.matrix[i],m.generators[i]);
    }
    if(!std::isfinite(result.cents))invalid("Invalid mapped interval.");
    return result;
}

// Stable content identity for row reconciliation. The original interval
// token is retained separately, so a changed scale cannot reuse a row by index.
std::string mappingFingerprint(const PatternPitchGrid &g) {
    std::uint64_t hash=14695981039346656037ULL;
    const auto feed=[&](std::string_view s) {
        for(unsigned char ch:s){hash^=ch;hash*=1099511628211ULL;}
        hash^=255;hash*=1099511628211ULL;
    };
    const auto &s=g.scale;
    feed(s.mode);feed(s.equalPeriod);feed(std::to_string(int(s.structure)));
    if(s.mode=="edo")feed(std::to_string(g.edo));
    for(const auto &v:s.intervals)feed(v);
    for(const auto id:s.pitchIds)feed(std::to_string(id));
    if(const auto &kb=s.keyboardMapping) {
        for(int i:{kb->size,kb->firstKey,kb->lastKey,kb->middleKey,kb->referenceKey,kb->formalOctave})
            feed(std::to_string(i));
        feed(std::to_string(std::bit_cast<std::uint64_t>(kb->referenceHz)));
        for(auto value:kb->degrees)feed(value?std::to_string(*value):"x");
    } else feed(std::to_string(std::bit_cast<std::uint64_t>(s.rootCents==0.?0.:s.rootCents)));
    return std::to_string(hash);
}
std::string degreeToken(const PatternPitchGrid &g,int i) {
    if(i<0 || i>=degreeCount(g))invalid("Scale degree outside the table.");
    if(!i)return "1/1";
    if(g.scale.mode=="edo")return std::to_string(i)+"\\"+std::to_string(g.edo);
    return g.scale.intervals.at(i-1);
}
std::optional<PrimeMonzo> periodMonzo(const MarkerMapping &s,double periodCents,int cycles) {
    if(!cycles)return PrimeMonzo{};
    if(std::abs(periodCents-1200.)<=1.e-7)return PrimeMonzo{{2,cycles}};
    // Non-octave periods carry their own prime coordinates. A decimal
    // period alone is not evidence of an exact rational identity.
    if(s.period.find('/')==std::string::npos)return {};
    const auto r=parseTuningRatio(s.period);
    if(!r || std::abs(1200.*std::log2(r->value())-periodCents)>1.e-7)return {};
    auto result=tuningMonzo(*r);
    if(!result)return {};
    for(auto &[prime,e]:*result) {
        const auto product=std::int64_t(e)*cycles;
        if(product<std::numeric_limits<int>::min() || product>std::numeric_limits<int>::max())return {};
        e=int(product);
    }
    return result;
}
const DegreeSpelling *confirmedDegree(const MarkerMapping &s,int degree) {
    const auto it=std::ranges::find_if(s.spellings,[&](const auto &r){return !r.pending && r.degree==degree;});
    return it==s.spellings.end()?nullptr:&*it;
}
void reconcileSpellings(MarkerMapping &s,const PatternPitchGrid &g) {
    const auto fingerprint=mappingFingerprint(g);
    if(s.fingerprint==fingerprint)return;
    const auto period=g.scale.periodic()?scalePeriod(g.scale).token:std::string{};
    if(!s.fingerprint.empty()) {
        s.snap.preferredByRow.clear();s.snap.preferredByStep.clear();
        std::map<std::string,int> byToken;
        for(int i=0;i<degreeCount(g);++i) {
            auto [it,unique]=byToken.emplace(degreeToken(g,i),i);
            if(!unique)it->second=-1;
        }
        std::unordered_set<int> used;
        for(auto &row:s.spellings) {
            const auto found=byToken.find(row.token);
            if(row.pending || s.period!=period || found==byToken.end() || found->second<0 ||
               !used.insert(found->second).second)row.pending=true;
            else row.degree=found->second;
        }
    }
    s.fingerprint=fingerprint;s.period=period;
}
std::vector<TuningRatio> parseRatioSubset(std::string_view text) {
    std::vector<TuningRatio> result;
    constexpr std::string_view separators=" ,;\t\r\n";
    while(!text.empty()) {
        const auto start=text.find_first_not_of(separators);
        if(start==text.npos)break;
        text.remove_prefix(start);
        const auto end=text.find_first_of(separators);
        auto ratio=parseTuningRatio(text.substr(0,end));
        if(!ratio)invalid("Separate ratios with spaces, for example 5/4 3/2 7/4.");
        ratio=shiftRatio(*ratio,-int(std::floor(std::log2(ratio->value()))));
        if(!ratio || !tuningMonzo(*ratio))invalid("Unsupported prime in the nominal ratio.");
        if(std::ranges::find(result,*ratio)==result.end())result.push_back(*ratio);
        if(result.size()>512)invalid("At most 512 ratios can be selected.");
        if(end==text.npos)break;
        text.remove_prefix(end);
    }
    return result;
}
void validateMappingSettings(const MarkerMapping &s,const PatternPitchGrid &g,const IntervalMapping &m) {
    if(!s.active() || s.scheme!=m.id || s.fingerprint!=mappingFingerprint(g) ||
       s.period!=(g.scale.periodic()?scalePeriod(g.scale).token:std::string{}))
        invalid("Scale changed. Review the interval mapping.");
    if(m.kind==MappingKind::Edo && m.divisions!=mappingEdo(g))invalid("The Val does not match this scale.");
    if(s.followRankGenerator && (s.automatic || m.kind!=MappingKind::Regular || (m.preset.empty() && m.rankRatios.empty())))
        invalid("Choose a compatible Rank-N RTT mapping.");
    if(!s.followRankGenerator && m.kind==MappingKind::Regular && !m.rankRatios.empty())
        invalid("A custom Rank-N matrix requires its generator tuning.");
    const auto &snap=s.snap;
    const auto limit=[](double v,double max){return std::isfinite(v) && v>=0. && v<=max;};
    if((snap.requireRatio && !snap.gridOnly) || (s.use!=MappingUse::Links && snap.gridOnly) ||
       snap.primeLimit<2 || snap.primeLimit>maxRatioPresetPrime || snap.oddLimit<1 || snap.oddLimit>511 ||
       !limit(snap.maxTenneyHeight,128.) || !limit(snap.recognitionCents,600.) ||
       (snap.maxDeviationCents && !limit(*snap.maxDeviationCents,1200.)) ||
       snap.preferredByStep.size()>maxTuningDegrees || snap.preferredByRow.size()>maxTuningDegrees ||
       (m.kind!=MappingKind::Edo && !snap.preferredByStep.empty()) ||
       (!m.table() && !snap.preferredByRow.empty()))invalid("Invalid nominal snap limits.");
    const auto validateRatio=[&](TuningRatio r) {
        const auto exponents=tuningMonzo(r);
        if(!exponents || std::gcd(r.numerator,r.denominator)!=1 || !mappingCoordinates(m,*exponents))
            invalid("Degree spelling outside the selected subgroup.");
    };
    if(!snap.subgroupSubset.empty()) {
        const auto sub=RationalBasis::parse(snap.subgroupSubset);
        if(sub->text!=snap.subgroupSubset || sub->primes!=snap.primeSubset)invalid("Invalid subgroup filter.");
    }
    if(!snap.primeSubset.empty()) {
        if(snap.subgroupSubset.empty())checkBasis(snap.primeSubset);
        if(!std::ranges::includes(m.searchBasis(),snap.primeSubset))
            invalid("The mapping must cover every selected prime.");
    }
    if(snap.ratioSubset.size()>512)invalid("At most 512 ratios can be selected.");
    for(const auto r:snap.ratioSubset) {
        if(r.value()<1. || r.value()>=2.)invalid("Invalid ratio subset.");
        validateRatio(r);
    }
    std::unordered_set<int> confirmed;
    if(s.spellings.size()>maxTuningDegrees*2)invalid("Too many degree spellings.");
    for(const auto &row:s.spellings) {
        if(row.degree<0 || row.degree>=maxTuningDegrees+1 || row.token.size()>4096 || row.aliases.size()>128)
            invalid("Invalid spelling row.");
        if(row.pending)continue;
        if(!confirmed.insert(row.degree).second || row.token!=degreeToken(g,row.degree) ||
           (row.degree==0 && row.primary!=TuningRatio{1,1}))invalid("Invalid confirmed degree identity.");
        validateRatio(row.primary);
        for(auto alias:row.aliases)validateRatio(alias);
    }
    for(const auto &[k,r]:snap.preferredByStep) {
        validateRatio(r);
        if(mapInterval(m,*tuningMonzo(r)).coordinates[0]!=k)invalid("The saved spelling no longer maps to its step.");
    }
    for(const auto &[key,r]:snap.preferredByRow) {
        if(key.empty() || key.size()>256)invalid("Invalid degree preference.");
        validateRatio(r);
    }
}
MappingLocation mappingLocation(const Document &d,std::string_view pattern,std::string_view channel,double local,double song) {
    MappingLocation specific,arranged;
    for(const auto &m:d.markers) {
        if(m.type!="scale")continue;
        const double t=m.at.value();
        const bool global=m.patternId.empty();
        if(global) {
            if((!m.channelId.empty() && m.channelId!=channel) || t>song+1.e-8)continue;
        } else if(m.patternId!=pattern || m.channelId!=channel || t>local+1.e-8)continue;
        auto &match=global?arranged:specific;
        const auto assign=[&](const Marker *&slot) {
            if(!slot || t>slot->at.value() ||
               (t==slot->at.value() && (slot->channelId.empty() || !m.channelId.empty())))slot=&m;
        };
        assign(match.grid);
        if(m.mapping.get().use!=MappingUse::Inherit)assign(match.rule);
    }
    return {specific.rule?specific.rule:arranged.rule,specific.grid?specific.grid:arranged.grid};
}
const Marker *MappingView::at(const Document &d,std::string_view pattern,std::string_view channel,double local,double song) {
    const auto [rule,grid]=mappingLocation(d,pattern,channel,local,song);
    if(!rule || rule==grid || !grid || !rule->mapping.get().active())return rule;
    auto [it,added]=inherited_.try_emplace(std::pair{rule,grid},*grid);
    if(added) {
        auto settings=rule->mapping.get();
        settings.snap.preferredByStep.clear();
        settings.snap.preferredByRow.clear();
        // Only unambiguous degree identities survive a grid change.
        if(grid->scaleGrid)reconcileSpellings(settings,intervalPitchGrid(*grid));
        it->second.mapping.set(std::move(settings));
    }
    return &it->second;
}
PatternPitchGrid intervalPitchGrid(const Marker &marker) {
    // A named mode can highlight seven rows but allow all twelve pitches.
    // Follow exactly the same scale/fold switches as ordinary piano-roll snap.
    if(auto grid=markerPitchSnapGrid(marker))return std::move(*grid);
    if(!marker.scaleGrid)invalid("Interval mapping requires a scale marker.");
    return *marker.scaleGrid;
}

double suggestedMatchTolerance(const PatternPitchGrid &g) {
    // Centweave's suggestion, not a psychoacoustic threshold. Include the
    // 15.641-cent error of a 12-EDO 6/5, but never span two adjacent EDO rows.
    const auto n=mappingEdo(g);
    return n>0 ? std::min(16.,(std::ceil(600000./n)-1.)/1000.) : 16.;
}

MappingGrid::MappingGrid(const PatternPitchGrid &g,double reference) {
    fingerprint=mappingFingerprint(g);
    const auto &scale=g.scale;
    root=scale.rootCents;
    const auto values=scaleCents(scale,g.edo);
    if(scale.periodic())period=values.back();
    bounded=!scale.periodic() || scale.keyboardMapping.has_value();
    const auto count=degreeCount(g);
    if(const auto &kb=scale.keyboardMapping) {
        const auto mapped=mappedKeyFrequencies(scale);
        for(auto [key,hz]:mapped) {
            const auto degree=*keyboardDegree(*kb,key);
            const int i=int((degree%count+count)%count);
            const int cycle=int((degree-i)/count);
            const auto cents=hzToCents(hz,reference);
            root=cents-values[i]-cycle*period;
            rows.push_back({i,cycle,cents});
        }
    } else for(int i=0;i<count;++i)rows.push_back({i,0,root+values[i]});
    if(rows.empty())invalid("The keyboard has no playable mapping rows.");
    std::ranges::sort(rows,{},&MappingPosition::cents);
    rows.erase(std::unique(rows.begin(),rows.end(),[](auto a,auto b){
        return a.degree==b.degree && a.period==b.period;
    }),rows.end());
    if(!bounded) {
        if(!std::isfinite(period) || period<=mappingPrecision)invalid("Invalid grid period.");
        folded.reserve(rows.size());
        for(auto row:rows) {
            const auto cycles=std::floor((row.cents-root)/period);
            if(!std::isfinite(cycles) || std::abs(cycles)>1.e8)invalid("Invalid grid period.");
            row.period-=int(cycles);
            row.cents-=cycles*period;
            folded.push_back(row);
        }
        std::ranges::sort(folded,{},&MappingPosition::cents);
    }
}
std::vector<MappingPosition> MappingGrid::adjacentRows(double cents) const {
    std::vector<MappingPosition> result;
    if(!std::isfinite(cents))return result;
    if(bounded)return rows;
    result.reserve(rows.size()*2);
    for(auto row:rows) {
        const double k=std::floor((cents-row.cents)/period);
        if(std::abs(k)>1.e9)continue;
        for(int j=0;j<2;++j)result.push_back({row.degree,int(k)+j,row.cents+(k+j)*period});
    }
    return result;
}
std::optional<MappingPosition> MappingGrid::match(double cents) const {
    std::optional<MappingPosition> result;
    const auto &ordered=bounded?rows:folded;
    const auto middle=bounded?0.:std::floor((cents-root)/period);
    if(!std::isfinite(cents) || !std::isfinite(middle) || std::abs(middle)>1.e9)return {};
    for(int k=int(middle)-(bounded?0:1);k<=int(middle)+(bounded?0:1);++k) {
        const auto center=cents-k*period;
        auto it=std::ranges::lower_bound(ordered,center-mappingPrecision,{},&MappingPosition::cents);
        for(;it!=ordered.end() && it->cents<=center+mappingPrecision;++it) {
            if(result && (it->degree!=result->degree || it->period+k!=result->period))return {};
            result=MappingPosition{it->degree,it->period+k,it->cents+k*period};
        }
    }
    return result;
}
bool MappingGrid::contains(double cents) const {
    for(auto x:rows) {
        const auto delta=cents-x.cents;
        if(std::abs(bounded?delta:std::remainder(delta,period))<=mappingPrecision)return true;
    }
    return false;
}
std::optional<MappingPosition> MappingGrid::position(int degree,int periods) const {
    for(auto x:rows)if(x.degree==degree && (!bounded || x.period==periods))
        return MappingPosition{degree,periods,x.cents+(periods-x.period)*period};
    return {};
}
std::string rowPreference(const TableBinding &t) {
    return std::to_string(t.from)+"/"+std::to_string(t.to)+"/"+std::to_string(t.periods);
}
} // namespace cw
