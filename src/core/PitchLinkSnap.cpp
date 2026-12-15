// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PitchLinkSnap.h"
#include "core/TuningMonzo.h"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace cw {
namespace {
std::string_view trimmed(std::string_view s) {
    const auto first=s.find_first_not_of(" \t\r\n");
    return first==s.npos ? std::string_view{} : s.substr(first,s.find_last_not_of(" \t\r\n")-first+1);
}
std::optional<double> decimal(std::string_view token) {
    token=trimmed(token);
    if(token.starts_with('+')) {
        token.remove_prefix(1);
        if(token.starts_with('-'))return {};
    }
    if(token.empty())return {};
    double value=0;
    auto [end,ec]=std::from_chars(token.data(),token.data()+token.size(),value);
    if(ec!=std::errc{} || end!=token.data()+token.size() || !std::isfinite(value))return {};
    return value;
}
std::optional<double> centValue(std::string_view token) {
    for(auto suffix:{"cents","cent","c","¢"})if(token.ends_with(suffix)) {
        token.remove_suffix(std::string_view(suffix).size());
        break;
    }
    return decimal(token);
}
std::string number(double x) {
    char buf[64];
    auto [end,ec]=std::to_chars(buf,buf+sizeof buf,x);
    return std::string(buf,end);
}
int integer(std::string_view text,int low,int high) {
    text=trimmed(text);
    if(text.starts_with('+')) {
        text.remove_prefix(1);
        if(text.starts_with('-'))throw std::invalid_argument("Invalid prime or exponent bound.");
    }
    int n=0;
    auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(ec!=std::errc{} || end!=text.data()+text.size() || n<low || n>high)
        throw std::invalid_argument("Invalid prime or exponent bound.");
    return n;
}
template<class Fn> void tokens(std::string text,bool primes,Fn accept) {
    for(auto pos=text.find("，");pos!=text.npos;pos=text.find("，",pos+1))text.replace(pos,3,",");
    std::string_view rest=text;
    while(!rest.empty()) {
        const auto end=rest.find_first_of(primes?" ,.;\n\t\r":" ,;\n\t\r");
        if(end!=0)accept(rest.substr(0,end));
        if(end==rest.npos)break;
        rest.remove_prefix(end+1);
    }
}
}

std::optional<PitchLinkInterval> parseLinkInput(std::string_view text) {
    text=trimmed(text);
    if(text.find('/')!=text.npos){
        const auto ratio=parseTuningRatio(text);
        if(!ratio || std::abs(std::log2(ratio->value()))>std::log2(1e15))return {};
        return PitchLinkInterval{{*ratio}};
    }
    const auto cents=centValue(text);
    // Two supported endpoints (1e-6..1e9 Hz) cannot be farther apart.
    if(!cents || std::abs(*cents)>1200.*std::log2(1e15))return {};
    return PitchLinkInterval{{},*cents,std::signbit(*cents) && *cents==0};
}

std::string linkInput(const PitchLinkInterval &interval) {
    std::string result;
    for(auto f:interval.factors){
        if(!result.empty())result+=" * ";
        result+=std::to_string(f.numerator)+"/"+std::to_string(f.denominator);
    }
    if(result.empty())return number(interval.cents);
    if(interval.cents)result+=(interval.cents>0?" + ":" - ")+number(std::abs(interval.cents))+"c";
    return result;
}

PitchLinkInterval directedLink(PitchLinkInterval interval,bool down) {
    const double cents=pitchLinkCents(interval);
    const bool negative=interval.factors.size()==1 && !interval.cents ?
        interval.factors.front().numerator<interval.factors.front().denominator : cents<0;
    if(negative!=down){
        for(auto &r:interval.factors)std::swap(r.numerator,r.denominator);
        interval.cents=-interval.cents;
    }
    interval.downAtUnison=down && interval.cents==0 && (interval.factors.empty() ||
        (interval.factors.size()==1 && interval.factors.front()==TuningRatio{1,1}));
    return interval;
}

namespace {
using Candidates=std::vector<LinkCandidate>;
constexpr auto tooMany="Reduce the prime basis, exponent range or Tenney height.";
constexpr auto maxWord=std::numeric_limits<std::uint64_t>::max();

std::uint64_t wordBound(std::string_view text) {
    text=trimmed(text);
    if(text.empty())return maxWord;
    std::uint64_t n=0;
    auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(ec!=std::errc{} || end!=text.data()+text.size() || !n)
        throw std::invalid_argument("Use positive integers for numerator and denominator limits.");
    return n;
}
struct Bounds {
    int low, high;
    double height, range;
    std::uint64_t numerator, denominator;
    explicit Bounds(const LinkSnapSettings &s):
        low(integer(s.minExponent,-63,63)),high(integer(s.maxExponent,-63,63)),
        height(decimal(s.height).value_or(-1)),
        range(s.range.empty()?std::numeric_limits<double>::infinity():centValue(trimmed(s.range)).value_or(-1)),
        numerator(wordBound(s.numerator)),denominator(wordBound(s.denominator)) {
        if(low>high || height<0 || range<0)
            throw std::invalid_argument("Check the exponent range, height and interval limit.");
    }
    bool accepts(TuningRatio r) const {
        return r.numerator<=numerator && r.denominator<=denominator && tenneyHeight(r)<=height;
    }
};

LinkCandidate rational(TuningRatio r,unsigned sources) {
    return {1200.*std::log2(r.value()),{{r}},sources};
}

// Equal double pitches need not be the same rational. Sort by exact identity
// within a pitch, then combine provenance without approximating either ratio.
void mergeCandidates(Candidates &items) {
    std::sort(items.begin(),items.end(),[](const auto &a,const auto &b) {
        if(a.cents!=b.cents)return a.cents<b.cents;
        const auto &x=a.interval,&y=b.interval;
        if(x.factors.size()!=y.factors.size())return x.factors.size()>y.factors.size();
        if(x.cents!=y.cents)return x.cents<y.cents;
        return std::lexicographical_compare(x.factors.begin(),x.factors.end(),y.factors.begin(),y.factors.end(),
            [](auto lhs,auto rhs){return std::tie(lhs.numerator,lhs.denominator)<std::tie(rhs.numerator,rhs.denominator);});
    });
    // Only measured grid pitches need a tolerance (Hz -> cents).
    // Never coalesce two distinct exact ratios or fine custom steps.
    const auto measured=[](const LinkCandidate &c) {
        return c.sources==LinkScaleMarker && c.interval.factors.empty();
    };
    const auto coincide=[&](const LinkCandidate &a,const LinkCandidate &b) {
        if(a.cents==b.cents)return b.interval.factors.empty() || a.interval==b.interval;
        return (measured(a) || measured(b)) && b.cents-a.cents<=1e-8;
    };
    std::size_t count=0;
    for(std::size_t i=0;i<items.size();++i){
        auto &candidate=items[i];
        if(count && coincide(items[count-1],candidate)){
            auto &prior=items[count-1];
            if(measured(prior)){
                prior.cents=candidate.cents;
                prior.interval=std::move(candidate.interval);
            }
            prior.sources|=candidate.sources;
            prior.foldedSources|=candidate.foldedSources;
        }else{
            if(count!=i)items[count]=std::move(candidate);
            ++count;
        }
    }
    items.resize(count);
}

class RatioSpace {
    const LinkSnapSettings &s;
    Bounds bounds;
    Candidates pool;
    int work=0;
    void visit() {
        if(++work>300000 || pool.size()>=65536)throw std::invalid_argument(tooMany);
    }
    bool inRange(const PrimeMonzo &m) const {
        return std::ranges::all_of(m,[&](auto term){
            return bounds.low<=term.second && term.second<=bounds.high;
        });
    }

    // Enumerate sparse prime vectors. Increasing prime indices guarantee a
    // unique product, and height only increases as more primes enter it.
    void lattice(std::span<const int> basis,unsigned source,TuningRatio ratio={1,1}) {
        visit();
        const bool skip=bounds.low<=0 && bounds.high>=0;
        if(skip || basis.empty())pool.push_back(rational(ratio,source));
        const auto remaining=bounds.height-tenneyHeight(ratio);
        for(std::size_t i=0;i<basis.size();++i) {
            const auto p=std::uint64_t(basis[i]);
            // Sorted primes cannot lower height or either word. Prune the
            // entire suffix even when a high prime limit was requested.
            if(std::log2(double(p))>remaining+1e-10 ||
               (ratio.numerator>bounds.numerator/p && ratio.denominator>bounds.denominator/p))break;
            for(int sign:{1,-1}) {
                auto next=ratio;
                auto &word=sign>0?next.numerator:next.denominator;
                for(int power=1;power<=(sign>0?bounds.high:-bounds.low);++power) {
                    visit();
                    if(word>maxWord/p)break;
                    word*=p;
                    if(!bounds.accepts(next))break;
                    if(power*sign>=bounds.low && power*sign<=bounds.high)
                        lattice(basis.subspan(i+1),source,next);
                }
            }
            if(!skip)break;
        }
    }
    void oddSpace() {
        const int q=integer(s.odd,1,maxRatioPresetPrime);
        if(q%2==0)throw std::invalid_argument("Odd limit must be an odd integer.");
        // Odd limit ignores powers of 2, regardless of the selected equave.
        // Generate each coprime pair of odd parts once and lift by 2^e.
        for(int n=1;n<=q;n+=2)for(int d=1;d<=q;d+=2) {
            visit();
            const TuningRatio odd{std::uint64_t(n),std::uint64_t(d)};
            if(!bounds.accepts(odd))break;
            if(std::gcd(n,d)!=1 || !inRange(*tuningMonzo(odd)))continue;
            if(bounds.low<=0 && bounds.high>=0)pool.push_back(rational(odd,LinkOdd));
            for(int sign:{1,-1}) {
                auto next=odd;
                auto &word=sign>0?next.numerator:next.denominator;
                for(int e=1;e<=(sign>0?bounds.high:-bounds.low);++e){
                    visit();
                    if(word>maxWord/2)break;
                    word*=2;
                    if(!bounds.accepts(next))break;
                    if(e*sign>=bounds.low && e*sign<=bounds.high)pool.push_back(rational(next,LinkOdd));
                }
            }
        }
    }
    void powers(){
        struct Axis { PrimeMonzo vector; int first,last,step; };
        std::vector<Axis> axes;
        std::size_t combinations=1;
        if(s.generators.empty() || s.generators.size()>12)
            throw std::invalid_argument("Use 1 to 12 generators.");
        for(const auto &g:s.generators){
            const auto r=parseTuningRatio(trimmed(g.ratio));
            auto basis=r?tuningMonzo(*r):std::nullopt;
            if(!basis || g.ratio.find('/')==g.ratio.npos)
                throw std::invalid_argument("Enter a generator ratio with prime factors up to 8191.");
            Axis axis{std::move(*basis),integer(g.first,-1024,1024),integer(g.last,-1024,1024),integer(g.step,1,2048)};
            if(axis.first>axis.last)throw std::invalid_argument("Minimum exponent exceeds maximum.");
            combinations*=1+(axis.last-axis.first)/axis.step;
            if(combinations>65536)throw std::invalid_argument("Too many generator combinations. Narrow the exponents or increase the step.");
            axes.push_back(std::move(axis));
        }
        // Combine prime exponents first. Large intermediate powers can cancel
        // exactly in the product, even if neither fits in a uint64_t alone.
        auto walk=[&](auto &self,std::size_t i,const PrimeMonzo &prefix)->void {
            visit();
            if(i==axes.size()){
                if(!inRange(prefix))return;
                auto r=monzoRatio(prefix);
                if(r && bounds.accepts(*r))pool.push_back(rational(*r,LinkPowers));
                return;
            }
            const auto &axis=axes[i];
            for(int e=axis.first;e<=axis.last;e+=axis.step) {
                auto power=axis.vector;
                for(auto &[prime,exponent]:power)exponent*=e;
                const auto combined=combineMonzos(prefix,power);
                if(!combined)throw std::invalid_argument(tooMany);
                self(self,i+1,*combined);
            }
        };
        walk(walk,0,{});
    }
public:
    explicit RatioSpace(const LinkSnapSettings &settings):s(settings),bounds(s) {}
    Candidates generate() {
        if(s.primeEnabled) {
            const int limit=integer(s.prime,2,maxRatioPresetPrime);
            if(!isTuningPrime(limit))throw std::invalid_argument("Choose a prime number for Prime limit.");
            const auto &primes=tuningPrimes();
            lattice(std::span(primes.begin(),std::upper_bound(primes.begin(),primes.end(),limit)),LinkPrime);
        }
        if(s.subgroupEnabled) {
            std::vector<int> basis;
            tokens(s.subgroup,true,[&](auto word){
                const int p=integer(word,2,maxRatioPresetPrime);
                if(!isTuningPrime(p) || std::ranges::find(basis,p)!=basis.end())
                    throw std::invalid_argument("Enter distinct primes, e.g. 2.3.7.");
                basis.push_back(p);
            });
            if(basis.empty())throw std::invalid_argument("Enter distinct primes, e.g. 2.3.7.");
            std::ranges::sort(basis);
            lattice(basis,LinkSubgroup);
        }
        if(s.oddEnabled)oddSpace();
        if(s.powersEnabled)powers();
        mergeCandidates(pool);
        return std::move(pool);
    }
};

// Apply the musical range after projection. Explicit custom entries and the
// independent preset library do not inherit limits from the generator panel.
void project(LinkSnapCache &cache,const ScalePeriod *period) {
    const Bounds bounds(cache.settings);
    const auto exact=period?parseTuningPeriod(period->token):std::nullopt;
    const auto monzo=exact?tuningMonzo(*exact):std::nullopt;
    for(const auto &raw:cache.unprojected) {
        if((cache.settings.reduction=="none" || cache.settings.keepOriginal) &&
           std::abs(raw.cents)<=bounds.range)cache.choices.push_back(raw);
        if(!period)continue;
        const double fraction=raw.cents/period->cents;
        // Correct roundoff at a period seam, including negative powers.
        const int cycles=int(std::abs(fraction-std::round(fraction))<1e-12 ?
                             std::round(fraction):std::floor(fraction));
        LinkCandidate item=raw;
        if(cycles) {
            if(monzo) {
                const auto base=tuningMonzo(raw.interval.factors.front());
                auto power=*monzo;
                for(auto &[p,e]:power)e*=cycles;
                auto reduced=combineMonzos(*base,power,true);
                const auto r=reduced?monzoRatio(*reduced):std::nullopt;
                if(!r || !bounds.accepts(*r))continue;
                item=rational(*r,raw.sources);
            }else if(exact) {
                // A Scala period can lie outside the generator prime table.
                // Cross-cancel its factors without spelling it as cents.
                if(std::abs(cycles)>64)continue;
                auto factor=*exact;
                if(cycles>0)std::swap(factor.numerator,factor.denominator);
                item.interval.factors.insert(item.interval.factors.end(),std::abs(cycles),factor);
                const auto product=reducedLink(item.interval);
                if(product.factors.size()>1)continue;
                const auto ratio=product.factors.empty()?TuningRatio{1,1}:product.factors.front();
                if(!bounds.accepts(ratio))continue;
                item=rational(ratio,raw.sources);
            }else{
                item.interval.cents=-cycles*period->cents;
                item.cents=pitchLinkCents(item.interval);
            }
            item.foldedSources=item.sources;
        }
        if(std::abs(item.cents)<=bounds.range)cache.choices.push_back(std::move(item));
    }
    mergeCandidates(cache.choices);
}
} // namespace

std::string linkMonzoText(TuningRatio r) {
    const auto m=tuningMonzo(r);
    if(!m)return "—";
    std::string result;
    if(!m->empty() && m->rbegin()->first>31){
        for(auto [p,e]:*m)result+=(result.empty()?"":" ")+std::to_string(p)+"^"+std::to_string(e);
        return result;
    }
    for(int p:tuningPrimes()){
        if(!result.empty())result+=" ";
        const auto term=m->find(p);
        result+=term==m->end()?"0":std::to_string(term->second);
        if(m->empty() || p==m->rbegin()->first)break;
    }
    return "["+result+">";
}

void selectLinkPeriod(LinkSnapCache &cache,const TuningScale &scale) {
    if(cache.unprojected.empty() || cache.settings.reduction!="period")return;
    const bool missing=!scale.periodic();
    if(!missing && scale.mode!="edo" && scale.intervals.empty())throw std::invalid_argument("Missing scale period.");
    std::string_view key;
    if(!missing){
        key=scale.mode=="edo"?scale.equalPeriod:scale.intervals.back();
        if(key.empty())key="2/1";
    }
    if(cache.missingPeriod==missing && cache.periodKey==key)return;
    const auto period=missing?ScalePeriod{}:scalePeriod(scale);
    cache.choices=cache.fixed;
    project(cache,missing?nullptr:&period);
    cache.periodKey=key;
    cache.missingPeriod=missing;
}

LinkSnapCache buildLinkSnap(const LinkSnapSettings &s) {
    LinkSnapCache cache;
    cache.settings=s;
    if(s.custom.size()>16384 || s.subgroup.size()>256 || s.generators.size()>12)
        throw std::invalid_argument("Snap list too long.");
    if(s.reduction!="none" && s.reduction!="octave" && s.reduction!="period")
        throw std::invalid_argument("Unsupported pitch link preset.");
    if(s.off)return cache;
    if(s.cents && !s.only)cache.step=centValue(trimmed(s.step)).value_or(-1);
    cache.distance=centValue(trimmed(s.distance)).value_or(-1);
    cache.hysteresis=centValue(trimmed(s.hysteresis)).value_or(-1);
    if(cache.step<=0 || cache.distance<0 || cache.hysteresis<0)
        throw std::invalid_argument("Use a positive step and nonnegative snap distances.");
    auto &pool=cache.choices;
    tokens(s.custom,false,[&](auto token){
        auto interval=parseLinkInput(token);
        if(!interval)throw std::invalid_argument("Invalid custom interval.");
        pool.push_back(interval->factors.empty()?LinkCandidate{interval->cents,*interval,LinkCustom}:
                       rational(interval->factors.front(),LinkCustom));
    });
    if(s.only && pool.empty())throw std::invalid_argument("Enter at least one custom interval.");
    if(!s.only && s.ratios) {
        const auto octaves=[&](TuningRatio seed){
            for(int octave=0;octave<=50;++octave) {
                pool.push_back(rational(seed,LinkPreset));
                if(seed.numerator!=seed.denominator)pool.push_back(rational({seed.denominator,seed.numerator},LinkPreset));
                if(seed.denominator%2==0)seed.denominator/=2;
                else seed.numerator*=2;
            }
        };
        for(auto seed:pitchLinkSeeds())octaves(seed);
        for(auto seed:{TuningRatio{81,80},{64,63},{225,224},{126,125},{128,125},{27,16}})octaves(seed);
    }
    if(!s.only && (s.primeEnabled || s.subgroupEnabled || s.oddEnabled || s.powersEnabled)) {
        cache.unprojected=RatioSpace(s).generate();
        if(s.reduction=="period" && !cache.unprojected.empty()) {
            cache.fixed=std::move(pool);
            selectLinkPeriod(cache,TuningScale{});
        }else{
            const ScalePeriod octave{"2/1",1200.};
            project(cache,s.reduction=="octave"?&octave:nullptr);
            cache.unprojected={};
        }
        if(pool.empty() && !s.cents && !s.markers && !s.recentEnabled && cache.unprojected.empty())
            throw std::invalid_argument("No candidates match these limits.");
    }else{
        if(pool.empty() && !s.cents && !s.markers && !s.recentEnabled)
            throw std::invalid_argument("Select a snap source or choose Off.");
        mergeCandidates(pool);
    }
    return cache;
}

LinkMarkerGrid::LinkMarkerGrid(const Document &doc,const PatternPitchGrid &value)
    :grid(value),snap(doc,&grid),degrees(scaleCents(grid.scale,grid.edo)),reference(doc.referenceHz) {}

LinkCandidate LinkMarkerGrid::nearest(double source,double desired) const {
    const double target=snap.nearest(desired);
    if(!std::isfinite(target) || target<=0)return {std::numeric_limits<double>::infinity(),{}};
    const double delta=1200.*std::log2(target/source);
    const LinkCandidate measured{delta,{{},delta}};
    const auto &scale=grid.scale;
    if(scale.keyboardMapping)return measured;
    // Recover provenance only from actual scale tokens. Never approximate an
    // arbitrary floating point frequency as a nearby small-denominator ratio.
    const bool repeats=scale.periodic();
    const double period=repeats?degrees.back():0;
    struct Position {std::size_t degree;double cycle;};
    auto position=[&](double hz)->std::optional<Position>{
        const double offset=1200.*std::log2(hz/reference)-scale.rootCents;
        if(scale.mode=="edo") {
            const double step=period/grid.edo;
            const double index=std::round(offset/step);
            if(std::abs(index*step-offset)>1.e-8)return {};
            const double cycle=std::floor(index/grid.edo);
            return Position{std::size_t(index-cycle*grid.edo),cycle};
        }
        for(std::size_t i=0;i<degrees.size()-std::size_t(repeats);++i) {
            const auto cycle=repeats?std::round((offset-degrees[i])/period):0.;
            if(std::abs(offset-degrees[i]-cycle*period)<1.e-8)return Position{i,cycle};
        }
        return {};
    };
    const auto from=position(source),to=position(target);
    if(!from || !to)return measured;
    PitchLinkInterval result;
    if(from->degree!=to->degree) {
        if(scale.mode=="edo")return measured;
        for(auto pos:{*to,*from})if(pos.degree){
            auto r=parseTuningRatio(scale.intervals[pos.degree-1]);
            if(!r)return measured;
            if(pos.degree==from->degree)std::swap(r->numerator,r->denominator);
            result.factors.push_back(*r);
        }
    }
    const double cycles=to->cycle-from->cycle;
    if(cycles){
        auto ratio=parseTuningPeriod(scalePeriod(scale).token);
        if(!ratio || std::abs(cycles)>128)return measured;
        if(cycles<0)std::swap(ratio->numerator,ratio->denominator);
        result.factors.insert(result.factors.end(),std::size_t(std::abs(cycles)),*ratio);
    }
    result=reducedLink(result);
    if(result.factors.empty())result.factors.push_back({1,1});
    if(std::abs(pitchLinkCents(result)-delta)>1e-7)return measured;
    return {delta,std::move(result)};
}

LinkSnapResult snapLink(const LinkSnapCache &cache,double source,double desired,const LinkMarkerGrid *marker,
                        bool bypass,const PitchLinkInterval *previous,std::span<const LinkCandidate> recent) {
    const auto &s=cache.settings;
    if(!std::isfinite(source) || !std::isfinite(desired) || source<=0 || desired<=0)
        throw std::invalid_argument("Invalid frequency");
    const double raw=1200.*std::log2(desired/source);
    LinkSnapResult result{{{},raw}};
    if(s.off || bypass)return result;
    double best=std::numeric_limits<double>::infinity();
    auto consider=[&](const LinkCandidate &candidate) {
        const double error=std::abs(candidate.cents-raw);
        if(!std::isfinite(error) || (cache.distance>0 && error>cache.distance))return;
        // Collapse coincident snaps. A rational interval wins over a cent label.
        const bool same=result.snapped && std::abs(candidate.cents-pitchLinkCents(result.interval))<=1e-8 &&
            (candidate.interval.factors.empty() || result.interval.factors.empty() || candidate.interval==result.interval);
        if(same)result.sources|=candidate.sources;
        if(error<best-1e-8 || (std::abs(error-best)<=1e-8 &&
           result.interval.factors.empty() && !candidate.interval.factors.empty())){
            best=error;
            result.interval=candidate.interval;
            if(!same)result.sources=candidate.sources;
            result.snapped=true;
        }
    };
    auto next=std::ranges::lower_bound(cache.choices,raw,{},&LinkCandidate::cents);
    if(next!=cache.choices.end())consider(*next);
    if(next!=cache.choices.begin())consider(*std::prev(next));
    if(!s.only && s.recentEnabled)for(const auto &c:recent)consider(c);
    if(!s.only && s.cents) {
        const double index=raw/cache.step;
        const double snapped=std::isfinite(index)?std::round(index)*cache.step:raw-std::remainder(raw,cache.step);
        consider({snapped,{{},snapped},LinkCentGrid});
    }
    if(!s.only && s.markers) {
        if(marker) {
            auto candidate=marker->nearest(source,desired);
            candidate.sources=LinkScaleMarker;
            consider(candidate);
        }
        else result.missingMarker=true;
    }
    if(result.snapped && previous && cache.hysteresis>0){
        const auto prior=pitchLinkCents(*previous);
        const double error=std::abs(prior-raw);
        if(std::abs(prior-pitchLinkCents(result.interval))>1e-8 && error<best+cache.hysteresis &&
           (!cache.distance || error<=cache.distance)){
            result.interval=*previous;
            result.sources=0; // The held candidate can belong to a different rule.
        }
    }
    if(result.interval.factors.size()==1 && result.interval.factors.front()==TuningRatio{1,1})
        result.interval.downAtUnison=raw<0;
    return result;
}

// The two live grids are infinite or depend on the source note. Preview a
// neighborhood of the source, without imposing that window on snapping.
std::vector<LinkCandidate> linkPreview(const LinkSnapCache &cache,double source,const LinkMarkerGrid *marker,
                                       std::span<const LinkCandidate> recent) {
    auto items=cache.choices;
    const auto &s=cache.settings;
    if(s.off || s.only)return items;
    if(s.recentEnabled)items.insert(items.end(),recent.begin(),recent.end());
    if(s.cents)for(int i=-24;i<=24;++i) {
        const double c=i*cache.step;
        if(std::isfinite(c))items.push_back({c,{{},c},LinkCentGrid});
    }
    if(s.markers && marker) {
        const auto &scale=marker->grid.scale;
        const auto &grid=marker->snap;
        const int center=grid.rowIndex(source);
        for(int row=center-24;row<=center+24;++row) {
            if((!scale.periodic() || scale.keyboardMapping) &&
               (row<0 || row>=grid.rowCount(marker->grid.edo)))continue;
            const double hz=grid.rowFrequency(row);
            if(!std::isfinite(hz) || hz<=0)continue;
            auto value=marker->nearest(source,hz);
            if(value.interval.factors.size()==1 && value.interval.cents==0)
                value=rational(value.interval.factors.front(),LinkScaleMarker);
            value.sources=LinkScaleMarker;
            if(std::isfinite(value.cents))items.push_back(std::move(value));
        }
    }
    mergeCandidates(items);
    return items;
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LinkPower,ratio,first,last,step)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LinkSnapSettings,prompt,off,ratios,cents,markers,only,
                                  custom,step,distance,hysteresis,prime,subgroup,height,
                                  primeEnabled,oddEnabled,subgroupEnabled,powersEnabled,recentEnabled,odd,
                                  minExponent,maxExponent,numerator,denominator,range,reduction,keepOriginal,generators)

void saveLinkSnap(const std::filesystem::path &path,const LinkSnapSettings &s) {
    const nlohmann::json data={{"centweaveLinkSnap",2},{"settings",s}};
    const auto bytes=data.dump(2);
    if(bytes.size()>131072)throw std::invalid_argument("Snap list too long.");
    auto temp=path;
    temp+="."+newId()+".tmp";
    try{
        std::ofstream file(temp,std::ios::binary);
        file.exceptions(std::ios::failbit|std::ios::badbit);
        file<<bytes;
        file.close();
        std::filesystem::rename(temp,path);
    }catch(...){
        std::error_code ignored;
        std::filesystem::remove(temp,ignored);
        throw;
    }
}
LinkSnapCache loadLinkSnap(const std::filesystem::path &path) {
    if(std::filesystem::file_size(path)>131072)throw std::invalid_argument("Snap list too long.");
    std::ifstream file(path,std::ios::binary);
    auto json=nlohmann::json::parse(file);
    const auto &data=json.at("settings");
    if(json.at("centweaveLinkSnap")==2)return buildLinkSnap(data.get<LinkSnapSettings>());
    if(json.at("centweaveLinkSnap")!=1)throw std::invalid_argument("Unsupported pitch link preset.");
    // The old generator replaced the table and optionally restricted its prime basis.
    nlohmann::json migrated=LinkSnapSettings{};
    for(auto key:{"prompt","off","ratios","cents","markers","only","custom","step","distance",
                  "hysteresis","prime","subgroup","height"})migrated[key]=data.at(key);
    auto s=migrated.get<LinkSnapSettings>();
    s.maxExponent=data.at("exponent").get<std::string>();
    s.minExponent="-"+s.maxExponent;
    if(s.ratios && data.at("generate").get<bool>()){
        s.ratios=false;
        s.primeEnabled=trimmed(s.subgroup).empty();
        s.subgroupEnabled=!s.primeEnabled;
    }
    return buildLinkSnap(s);
}
} // namespace cw
