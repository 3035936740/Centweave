// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/IntervalMapping.h"
#include "core/JustScaleGenerator.h"
#include "core/RankScale.h"
#include "core/TuningRatio.h"
#include "core/WartNotation.h"
#include <bit>
#include <charconv>
#include <deque>
#include <set>
#include <sstream>
#include <tuple>

namespace cw {
JiMode jiMode(std::string_view name) {
    const auto it=std::ranges::find(jiModes,name);
    if(it==jiModes.end())throw std::invalid_argument("Unknown JI generation mode.");
    return JiMode(it-jiModes.begin());
}

namespace {
using Inputs=std::span<const std::string>;
constexpr TuningRatio unison{1,1},octave{2,1};
constexpr double epsilon=1e-8;
[[noreturn]] void invalid(const char *message) {throw std::invalid_argument(message);}
template<class T> T number(std::string_view text,T low,T high) {
    T n{};
    const auto [end,err]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(err!=std::errc{} || end!=text.data()+text.size() || !std::isfinite(double(n)) || n<low || n>high)
        invalid("JI generator value is outside its range.");
    return n;
}
std::vector<std::string> words(std::string text) {
    for(char &c:text)if(c==',' || c==';')c=' ';
    std::istringstream in(text);
    std::vector<std::string> result;
    for(std::string word;in>>word;)result.push_back(std::move(word));
    return result;
}
TuningRatio readRatio(std::string_view text) {
    const auto r=parseTuningRatio(text);
    if(!r)invalid("Enter positive integer ratios such as 5/4.");
    return *r;
}
std::string token(TuningRatio r) {return std::to_string(r.numerator)+"/"+std::to_string(r.denominator);}
double cents(TuningRatio r) {return 1200.*std::log2(r.value());}
double between(TuningRatio a,TuningRatio b) {
    return tenneyHeight(a)+tenneyHeight(b)-2.*(std::log2(double(std::gcd(a.numerator,b.numerator)))+
                                    std::log2(double(std::gcd(a.denominator,b.denominator))));
}
// The existing pitch grid stores cents as doubles. Reject indistinguishable inputs before applying it.
void sortRatios(std::vector<TuningRatio> &ratios) {
    std::ranges::sort(ratios,{},&TuningRatio::value);
    ratios.erase(std::unique(ratios.begin(),ratios.end()),ratios.end());
    for(std::size_t i=1;i<ratios.size();++i)
        if(ratios[i].value()==ratios[i-1].value())invalid("Two ratios exceed the pitch grid precision.");
}
std::vector<TuningRatio> ratioList(const std::string &text,TuningRatio period) {
    std::vector<TuningRatio> list;
    for(const auto &word:words(text)) {
        auto r=readRatio(word);
        if(r==unison || r==period)continue;
        if(r.value()<=1. || r.value()>=period.value())invalid("Ratios must lie within the chosen period.");
        list.push_back(r);
    }
    sortRatios(list);
    return list;
}

struct Basis {
    int limit=maxRatioPresetPrime;
    std::shared_ptr<const RationalBasis> subgroup;
    std::vector<int> columns;
    bool explicitVal=false;
    bool unrestricted=false;
    double stepsPerOctave=0;
    std::optional<int> column(int prime) const {
        if(prime>limit || (subgroup && !std::ranges::binary_search(subgroup->primes,prime)))return {};
        if(subgroup)return 0; // prune integers by support only, then map the complete ratio
        if(!columns.empty()) {
            const auto &primes=tuningPrimes();
            const auto index=std::ranges::lower_bound(primes,prime)-primes.begin();
            if(std::size_t(index)<columns.size())return columns[index];
            if(explicitVal)return {};
        }
        const auto nearest=std::llround(stepsPerOctave*std::log2(double(prime)));
        if(nearest>std::numeric_limits<int>::max())return {};
        return int(nearest);
    }
    std::optional<std::int64_t> mapInteger(std::uint64_t value) const {
        if(unrestricted)return 0;
        std::int64_t total=0;
        if (!visitTuningFactors(value,[&](int prime,int exponent) {
            const auto mapped=column(prime);
            if(!mapped)return false;
            total+=std::int64_t(exponent)*(*mapped);
            return true;
        })) return {};
        return total;
    }
    std::optional<std::int64_t> map(TuningRatio r) const {
        const auto n=mapInteger(r.numerator),d=mapInteger(r.denominator);
        if(!n || !d)return {};
        if(subgroup) {
            const auto m=tuningMonzo(r);
            const auto x=m?subgroup->coordinates(*m):std::nullopt;
            if(!x)return {};
            return columns.empty()?std::optional<std::int64_t>{0}:mapMonzo(*x,columns);
        }
        return *n-*d;
    }
};

Basis basisFor(Inputs in,JiMode mode,int size,TuningRatio period) {
    Basis basis;
    const auto &limit=in[ji::Limit];
    if(mode==JiMode::Prime && limit=="Auto")basis.limit=5;
    if(mode!=JiMode::Subgroup && limit!="Auto" && !limit.empty()) {
        basis.limit=number<int>(limit,2,maxRatioPresetPrime);
        if(!isTuningPrime(basis.limit))invalid("Select a prime limit.");
    }
    if(mode==JiMode::Subgroup)basis.subgroup=RationalBasis::parse(in[ji::Subgroup]);
    const bool mapped=mode==JiMode::Detemper || mode==JiMode::Ringer;
    basis.unrestricted=!mapped && mode!=JiMode::Prime && mode!=JiMode::Subgroup &&
                       (limit.empty() || limit=="Auto");
    basis.stepsPerOctave=mapped?size/std::log2(period.value()):0.;
    const auto &val=in[ji::Val];
    if(mapped && !val.empty()) {
        if(val.front()=='<') {
            if(val.back()!=']')invalid("Use a wart or a val row such as <12 19 28].");
            for(const auto &word:words(val.substr(1,val.size()-2)))
                basis.columns.push_back(number<int>(word,-1000000,1000000));
            if(basis.columns.empty() || basis.columns.size()>tuningPrimes().size())
                invalid("Use a wart or a val row such as <12 19 28].");
            basis.explicitVal=true;
        } else {
            const auto parsed=parseWart(val);
            if(!parsed)invalid("Use a wart or a val row such as <12 19 28].");
            basis.columns=parsed->steps;
            basis.stepsPerOctave=parsed->divisions;
        }
    }
    if(mapped && in.size()>ji::ValBasis && !trimBasis(in[ji::ValBasis]).empty()) {
        basis.subgroup=RationalBasis::parse(in[ji::ValBasis]);
        const auto counts=in.size()>ji::ValWarts && !trimBasis(in[ji::ValWarts]).empty()?
            parseMappingNumbers(in[ji::ValWarts]):std::vector<int>{};
        if(!counts.empty() && counts.size()!=basis.subgroup->ratios.size())invalid("Invalid number of subgroup columns.");
        if(basis.explicitVal) {
            if(basis.columns.size()!=basis.subgroup->columns.size())invalid("Invalid number of subgroup columns.");
        } else if(val.empty() && period!=octave) {
            for(const auto &r:basis.subgroup->ratios) {
                const double exact=basis.stepsPerOctave*std::log2(r.value());
                if(!std::isfinite(exact) || std::abs(exact)>1000000.)invalid("Invalid subgroup Val.");
                const int nearest=int(std::round(exact)),k=counts.empty()?0:counts[basis.columns.size()];
                if(k<0 || k>128)invalid("Invalid subgroup Wart count.");
                basis.columns.push_back(nearest+(exact>=nearest?1:-1)*(k%2?(k+1)/2:-k/2));
            }
        } else {
            basis.columns=basis.subgroup->val(int(basis.stepsPerOctave),val,counts);
        }
    }
    const auto mappedPeriod=basis.map(period);
    if(!mappedPeriod)invalid("The period uses primes outside the selected basis.");
    if(mapped && *mappedPeriod!=size)invalid("The val must map the period to the scale size.");
    return basis;
}

struct Candidate {TuningRatio ratio; double pitch,tenney; std::int64_t step; int partial=0;};
std::vector<Candidate> candidates(int bound,TuningRatio period,const Basis &basis,bool ringer,
                                  const std::vector<TuningRatio> &required) {
    std::vector<Candidate> pool;
    const auto add=[&](TuningRatio r,std::int64_t mapped,int partial=0) {
        pool.push_back({r,cents(r),tenneyHeight(r),mapped,partial});
    };
    add(unison,0,1);
    if(ringer) {
        for(int odd=3;odd<=bound;odd+=2) {
            const TuningRatio r{unsigned(odd),std::bit_floor(unsigned(odd))};
            if(auto k=basis.map(r))add(r,*k,odd);
        }
    } else {
        std::vector<std::optional<std::int64_t>> maps(bound+1);
        for(int i=1;i<=bound;++i)maps[i]=basis.mapInteger(i);
        for(int d=1;d<bound;++d)if(maps[d]) {
            for(int n=d+1;n<=bound && double(n)/d<period.value();++n) {
                if(!maps[n] || std::gcd(n,d)!=1)continue;
                const TuningRatio ratio{unsigned(n),unsigned(d)};
                if(!basis.subgroup)add(ratio,*maps[n]-*maps[d]);
                else if(auto image=basis.map(ratio))add(ratio,*image);
            }
        }
        for(TuningRatio r:required) {
            const auto k=basis.map(r);
            if(!k)invalid("A required interval uses primes outside the selected basis.");
            if(std::max(r.numerator,r.denominator)>std::uint64_t(bound))add(r,*k);
        }
    }
    add(period,*basis.map(period));
    std::ranges::sort(pool,{},&Candidate::pitch);
    return pool;
}

// Pin the longest compatible prefix of odd harmonics for this val. Among monotone
// completions, the search below minimizes the sum of the remaining harmonic numbers.
std::vector<int> ringerPins(const std::vector<Candidate> &pool,int size,int bound) {
    std::vector<int> byPartial(bound+1,-1),byStep(size+1,-1),pins;
    std::vector<std::vector<int>> candidatesByStep(size+1);
    for(int i=1;i+1<int(pool.size());++i) {
        byPartial[pool[i].partial]=i;
        if(pool[i].step>0 && pool[i].step<size)candidatesByStep[pool[i].step].push_back(i);
    }
    // Choosing the lowest possible pitch at each free step leaves maximum room for its successors.
    const auto canFill=[&](int first,int last,int lower,int upper) {
        for(int step=first+1;step<last;++step) {
            const auto &choices=candidatesByStep[step];
            auto next=std::ranges::upper_bound(choices,lower);
            if(next==choices.end() || *next>=upper)return false;
            lower=*next;
        }
        return lower<upper;
    };
    byStep[0]=0;byStep[size]=int(pool.size())-1;
    for(int odd=3;odd<=bound;odd+=2) {
        const int i=byPartial[odd];
        if(i<0)break;
        const auto k=pool[i].step;
        if(k<=0 || k>=size || byStep[k]>=0)break;
        auto hi=std::find_if(byStep.begin()+k,byStep.end(),[](int v){return v>=0;});
        auto lo=std::find_if(std::make_reverse_iterator(byStep.begin()+k),byStep.rend(),[](int v){return v>=0;});
        const int loStep=int(lo.base()-byStep.begin())-1,hiStep=int(hi-byStep.begin());
        if(!canFill(loStep,int(k),*lo,i) || !canFill(int(k),hiStep,i,*hi))break;
        pins.push_back(i);byStep[k]=i;
    }
    std::ranges::sort(pins);
    return pins;
}

struct Choice {int index; double unary,total; int previous=-1;};
using Layers=std::vector<std::vector<Choice>>;
std::vector<int> selectPath(Layers &layers,const std::vector<int> &pins) {
    // Each layer is in pitch order. The sliding minimum admits only increasing
    // transitions that do not skip a required tone between consecutive notes.
    for(std::size_t k=1;k<layers.size();++k) {
        auto &prev=layers[k-1];
        std::deque<int> queue;
        int cursor=0,minimum=0;
        auto pin=pins.begin();
        for(auto &choice:layers[k]) {
            while(pin!=pins.end() && *pin<choice.index)minimum=*pin++;
            while(cursor<int(prev.size()) && prev[cursor].index<choice.index) {
                if(std::isfinite(prev[cursor].total)) {
                    while(!queue.empty() && prev[queue.back()].total>prev[cursor].total)queue.pop_back();
                    queue.push_back(cursor);
                }
                ++cursor;
            }
            while(!queue.empty() && prev[queue.front()].index<minimum)queue.pop_front();
            if(!queue.empty()) {
                choice.previous=queue.front();choice.total=choice.unary+prev[queue.front()].total;
            }
        }
    }
    if(!std::isfinite(layers.back().front().total))
        invalid("No ascending scale satisfies these constraints within the search bound.");
    std::vector<int> picks(layers.size());
    int position=0;
    for(int k=int(layers.size())-1;k>=0;--k) {
        const auto &choice=layers[k][position];
        picks[k]=choice.index;position=choice.previous;
    }
    return picks;
}

void refinePairs(std::vector<int> &picks,const Layers &layers,const std::vector<Candidate> &pool,
                 const std::vector<int> &pins,double weight) {
    if(weight==0)return;
    // Coordinate descent over the best 24 unary candidates per degree plus the
    // current solution. The octave repeats the tonic and is counted only once.
    for(int pass=0;pass<4;++pass) {
        bool changed=false;
        for(int k=1;k+1<int(picks.size());++k) {
            if(std::binary_search(pins.begin(),pins.end(),picks[k]))continue;
            std::vector<Choice> local;
            for(auto c:layers[k])if(c.index>picks[k-1] && c.index<picks[k+1])local.push_back(c);
            const auto current=std::ranges::find(local,picks[k],&Choice::index);
            const auto score=[&](Choice c) {
                double value=c.unary;
                for(int j=0;j+1<int(picks.size());++j)if(j!=k)
                    value+=weight*between(pool[c.index].ratio,pool[picks[j]].ratio);
                return value;
            };
            double best=score(*current);
            const auto count=std::min<std::size_t>(24,local.size());
            std::partial_sort(local.begin(),local.begin()+count,local.end(),[](Choice a,Choice b){
                return std::tie(a.unary,a.index)<std::tie(b.unary,b.index);
            });
            for(std::size_t j=0;j<count;++j) {
                const double cost=score(local[j]);
                if(cost+epsilon<best) {best=cost;picks[k]=local[j].index;changed=true;}
            }
        }
        if(!changed)break;
    }
}

std::vector<TuningRatio> gridScale(Inputs in,JiMode mode,int size,TuningRatio period,const Basis &basis,int bound) {
    const bool ringer=mode==JiMode::Ringer, mapped=ringer || mode==JiMode::Detemper;
    const double deviation=ringer?cents(period):number<double>(in[ji::Deviation],0.,1200.);
    const double complexity=ringer?0.:number<double>(in[ji::Complexity],0.,100.);
    const auto required=ringer?std::vector<TuningRatio>{}:ratioList(in[ji::Required],period);
    if(int(required.size())>=size)invalid("Too many required intervals for the chosen scale size.");
    const auto pool=candidates(bound,period,basis,ringer,required);
    auto pins=ringer?ringerPins(pool,size,bound):std::vector<int>{};
    for(TuningRatio r:required) {
        const auto it=std::ranges::find(pool,r,&Candidate::ratio);
        pins.push_back(int(it-pool.begin()));
    }
    const double step=cents(period)/size;
    Layers layers(size+1);
    layers.front().push_back({0,0.,0.});
    std::size_t entries=0;
    for(int i=1;i+1<int(pool.size());++i) {
        const auto &c=pool[i];
        int low=std::max(1,int(std::ceil((c.pitch-deviation-epsilon)/step)));
        int high=std::min(size-1,int(std::floor((c.pitch+deviation+epsilon)/step)));
        if(mapped) {
            if(c.step<low || c.step>high)continue;
            low=high=int(c.step);
        }
        if(high<low)continue;
        entries+=high-low+1;
        if(entries>1500000)invalid("Reduce the grid deviation or ratio search bound.");
        for(int k=low;k<=high;++k) {
            const double cost=ringer?double(c.partial):std::abs(c.pitch-k*step)+complexity*c.tenney;
            layers[k].push_back({i,cost,std::numeric_limits<double>::infinity()});
        }
    }
    layers.back().push_back({int(pool.size())-1,0.,std::numeric_limits<double>::infinity()});
    auto picks=selectPath(layers,pins);
    if(mode==JiMode::Optimized)
        refinePairs(picks,layers,pool,pins,number<double>(in[ji::PairWeight],0.,100.));
    std::vector<TuningRatio> result;
    for(int k=1;k<=size;++k)result.push_back(pool[picks[k]].ratio);
    return result;
}

std::vector<TuningRatio> harmonicApproximation(Inputs in,int size,TuningRatio period,const Basis &basis,int denominator) {
    // Scale Workshop: Approximate by harmonics (toHarmonics).
    if(std::uint64_t(denominator)%period.denominator)
        invalid("The period cannot be represented with this harmonic denominator.");
    const double step=cents(period)/size,tolerance=number<double>(in[ji::Deviation],0.,1200.);
    std::vector<TuningRatio> notes;
    double last=1.;
    for(int k=1;k<size;++k) {
        const auto raw=denominator*std::exp2(step*k/1200.);
        if(raw>9007199254740991.)invalid("This JI scale exceeds the exact ratio range.");
        const auto n=std::uint64_t(std::llround(raw)),d=std::uint64_t(denominator),g=std::gcd(n,d);
        const TuningRatio r{n/g,d/g};
        if(r.value()<=last || r.value()>=period.value() || !basis.map(r) || std::abs(cents(r)-k*step)>tolerance+epsilon)
            invalid("This harmonic denominator cannot satisfy the grid and prime constraints.");
        notes.push_back(r);last=r.value();
    }
    for(TuningRatio r:ratioList(in[ji::Required],period))if(std::ranges::find(notes,r)==notes.end())
        invalid("The harmonic approximation misses a required interval.");
    notes.push_back(period);
    return notes;
}
} // namespace

PatternPitchGrid generateJustScale(Inputs in,double referenceHz) {
    if(in.size()!=std::size(ji::fields) && in.size()!=ji::Structure && in.size()!=ji::ValBasis)invalid("Invalid scale builder parameters.");
    const auto mode=jiMode(in[ji::Mode]);
    PatternPitchGrid grid;
    grid.scale.mode="just";
    grid.scale.name=in[ji::Mode];
    if(!in[ji::Frequency].empty())
        grid.scale.rootCents=hzToCents(number<double>(in[ji::Frequency],.001,1000000.),referenceHz);
    const auto period=mode==JiMode::Ringer || mode==JiMode::Harmonics?octave:readRatio(in[ji::Period]);
    if(cents(period)<1.)invalid("The equave must be at least one cent.");
    const bool gridSearch=mode==JiMode::Optimized || mode==JiMode::Detemper || mode==JiMode::Neji || mode==JiMode::Ringer;
    const int size=mode==JiMode::Free?1:number<int>(in[ji::Size],1,gridSearch?256:maxTuningDegrees);
    std::vector<TuningRatio> ratios;
    if(mode==JiMode::Harmonics || mode==JiMode::Fifths) {
        const auto specs=scaleBuilderSpecs();
        const bool series=mode==JiMode::Harmonics;
        const auto method=std::ranges::find(specs,series?"Harmonic series segment":rankScale::name,&ScaleBuilderSpec::name);
        std::vector<std::string> args;
        if(series) {
            const int partial=number<int>(in[ji::Partial],1,1000000);
            args={std::to_string(partial),std::to_string(partial+size),"1",in.size()>ji::Structure?in[ji::Structure]:"periodic"};
        } else {
            const int down=number<int>(in[ji::Down],0,size-1);
            // The native exact ratio representation has finite numerator and denominator.
            if(std::max(down,size-1-down)>40)invalid("This JI scale exceeds the exact ratio range.");
            args={"3/2",std::to_string(size-1-down),std::to_string(down),token(period),"1"};
        }
        auto built=buildScale(method-specs.begin(),args);
        if (series) {
            grid.scale.structure=built.scale.structure;
            grid.scale.partialIds=built.scale.partialIds;
            grid.scale.pitchIds=std::move(built.scale.pitchIds);
        }
        for(const auto &s:built.scale.intervals) {
            auto r=parseTuningRatio(s);
            if(!r)invalid("This JI scale exceeds the exact ratio range.");
            ratios.push_back(*r);
        }
        if(int(ratios.size())!=size)invalid("The fifth chain repeats before reaching the requested size.");
    } else {
        const auto basis=basisFor(in,mode,size,period);
        if(mode==JiMode::Free) {
            ratios=ratioList(in[ji::Ratios],period);
            if(words(in[ji::Ratios]).empty())invalid("Enter at least one interval.");
            if(in[ji::Limit]!="Auto")
                for(TuningRatio r:ratios)if(!basis.map(r))invalid("An interval uses primes outside the selected basis.");
            ratios.push_back(period);
        } else {
            const int denominator=mode==JiMode::Neji?number<int>(in[ji::Denominator],0,1000000):0;
            if(denominator)ratios=harmonicApproximation(in,size,period,basis,denominator);
            else {
                const int bound=number<int>(in[ji::Bound],2,mode==JiMode::Ringer?8191:512);
                if(gridSearch)ratios=gridScale(in,mode,size,period,basis,bound);
                else {
                    auto pool=candidates(bound,period,basis,false,{});
                    pool.pop_back();pool.erase(pool.begin());
                    if(int(pool.size())<size-1)invalid("Too few ratios within the subgroup and search bound.");
                    std::partial_sort(pool.begin(),pool.begin()+size-1,pool.end(),[](auto &a,auto &b){
                        return std::tie(a.tenney,a.pitch)<std::tie(b.tenney,b.pitch);
                    });
                    for(int i=0;i<size-1;++i)ratios.push_back(pool[i].ratio);
                    sortRatios(ratios);ratios.push_back(period);
                }
            }
        }
    }
    for(auto r:ratios)grid.scale.intervals.push_back(token(r));
    (void)scaleCents(grid.scale);
    return grid;
}
} // namespace cw
