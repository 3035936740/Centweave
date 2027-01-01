// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/ScaleBuilder.h"
#include "core/RankScale.h"
#include "core/PitchLinkSnap.h"
#include "core/JustScaleGenerator.h"
#include "core/TuningMonzo.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cw {
namespace {
constexpr int degreeLimit=maxTuningDegrees;
constexpr double epsilon=1e-8;
constexpr std::uint64_t exactLimit=9007199254740991ULL;
using Field=ScaleBuilderField;

constexpr Field equalFields[]={{"Divisions","12"},{"Equave","2/1"},{"Degree indices (blank for all)",""}};
constexpr Field rankFields[]={{"Generator interval","3/2"},{"Generators up","5"},{"Generators down","1"},
    {"Period","2/1"},{"Number of periods","1"}};
constexpr Field seriesFields[]={{"Lowest partial","8"},{"Highest partial","16"},{"Subdivisions per step","1"},{"Structure","aperiodic"}};
constexpr Field chordFields[]={{"Chord tones (colon or space separated)","4:5:6:8"},{"Subdivisions per step","1"},
    {"Reverse intervals (0 or 1)","0"},{"Structure","finite"}};
constexpr Field stepsFields[]={{"Step intervals","9/8 10/9 16/15 9/8 10/9 9/8 16/15"},{"Structure","periodic"}};
constexpr Field cpsFields[]={{"Factors","1 3 5 7"},{"Factors per combination","2"},{"Equave","2/1"},
    {"Keep original unison (0 or 1)","0"}};
constexpr Field mosFields[]={{"Number of large steps","5"},{"Number of small steps","2"},
    {"Large step size","2"},{"Small step size","1"},{"Brightness (generators up)","5"},{"Equave","2/1"},
    {"Rotation","0"},{"Generator direction","ascending"}};
constexpr Field historicalFields[]={{"Pure generator","3/2"},{"Comma","81/80"},{"Comma fraction per generator","-1/4"},
    {"Generators up","8"},{"Generators down","3"},{"Period","2/1"},{"Comma fractions for well temperament (optional)",""}};
constexpr Field eulerFields[]={{"Guide tone","45"},{"Root tone","1"},{"Integer equave","2"}};
constexpr Field latticeFields[]={{"Generator intervals","3/2 5/4"},{"Generators up","3 2"},
    {"Generators down","0 0"},{"Equave","2/1"}};
constexpr Field sequenceFields[]={{"Generator intervals","8/7 7/6"},{"Scale size","7"},{"Period","2/1"},
    {"Number of periods","1"}};
constexpr Field shellFields[]={{"Lowest partial","32"},{"Exclusive upper partial","128"},{"Divisions","22"},
    {"Tolerance in cents","3.5"},{"Equave","2/1"},{"Output exact harmonics (0 or 1)","0"},
    {"Free alignment result (0 for rooted)","0"},{"Structure","finite"}};
constexpr Field sv3Fields[]={{"Step word (L, M, s)","LsMLsMs"},{"Large step size","3"},
    {"Medium step size","2"},{"Small step size","1"},{"Equave","2/1"},
    {"Exact L, M, s intervals (optional)",""}};
constexpr Field fokkerFields[]={{"Scale size","7"},
    {"MOS factors (large count:large size:small size:brightness)","4:2:1:0 5:2:1:0"},{"Equave","2/1"}};

constexpr Field regularFields[]={{"Regular temperament preset","quarter-comma"},
    {"Fifth generator (cents)",""},{"Ascending fifths","8"},{"Descending fifths","3"},
    {"Third generator (cents)",""},{"Ascending thirds","0"},{"Descending thirds","0"}};
static_assert(std::size(regularFields)==regular::FieldCount);

// Meantone fractions use the syntonic comma. The 7-limit POTE sizes come
// from xenharmonic-devs/temperaments 0.5.3: fromCommas(..., "2.3.5.7").tune(ratio).
constexpr regular::Preset regularPresets[]{
    {"quarter-comma","1/4-comma Meantone","81/80",2,5,1./4.,0.,0.,"8","3","0","0"},
    {"third-comma","1/3-comma Meantone","81/80",2,5,1./3.,0.,0.,"8","3","0","0"},
    {"two-sevenths-comma","2/7-comma Meantone","81/80",2,5,2./7.,0.,0.,"8","3","0","0"},
    {"septimal-meantone","Septimal meantone","81/80, 126/125",2,7,0.,696.494895383293,0.,"10","3","0","0"},
    {"marvel","Marvel","225/224",3,7,0.,700.407487483167,383.637647719012,"2","1","2","1"}
};

constexpr ScaleBuilderSpec specs[]{
    {"Equal temperament",equalFields},{rankScale::name,rankFields},
    {"Harmonic series segment",seriesFields},{"Subharmonic series segment",seriesFields},
    {"Enumerate chord",chordFields},{"Stack steps",stepsFields},{"Combination product set",cpsFields},
    {"Moment of symmetry scale",mosFields},{"Historical temperament",historicalFields},
    {"Euler-Fokker genus",eulerFields},{"Parallelotope / Lattice",latticeFields},
    {"Generator sequence",sequenceFields},{"Concordance shell",shellFields},
    {"Strict Variety 3",sv3Fields},{"Fokker block",fokkerFields},
    {"Regular temperament",regularFields},{"Custom JI generator",ji::fields},
};
enum Method {Equal,Rank,Harmonics,Subharmonics,Chord,Steps,Cps,Mos,Historical,Euler,Lattice,Sequence,Shell,Sv3,Fokker,Regular};

bool validInputCount(std::size_t method,std::size_t size) {
    if(method==Rank)return rankScale::validSize(size);
    return method<std::size(specs) && size==specs[method].fields.size();
}

[[noreturn]] void invalid(const char *message) {throw std::invalid_argument(message);}
void checkSize(std::size_t size) {
    if(size>degreeLimit)invalid("The generated scale exceeds 8192 degrees.");
}
constexpr std::string_view spaces=" \t\r\n";
std::string_view trim(std::string_view text) {
    const auto start=text.find_first_not_of(spaces);
    return start==text.npos?std::string_view{}:text.substr(start,text.find_last_not_of(spaces)-start+1);
}
template<class T>
T parseNumber(std::string_view text) {
    text=trim(text);
    if(text.starts_with('+'))text.remove_prefix(1);
    if(text.empty())invalid("Invalid number in scale builder.");
    T value{};
    const auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),value);
    if(ec!=std::errc{} || end!=text.data()+text.size() || !std::isfinite(double(value)))
        invalid("Invalid number in scale builder.");
    return value;
}
int integer(std::string_view text,int low,int high) {
    const auto value=parseNumber<int>(text);
    if(value<low || value>high)invalid("Scale builder parameter is out of range.");
    return value;
}
double fraction(std::string_view text) {
    const auto slash=text.find('/');
    if(slash==text.npos)return parseNumber<double>(text);
    const auto numerator=parseNumber<double>(text.substr(0,slash));
    const auto denominator=parseNumber<double>(text.substr(slash+1));
    if(!denominator)invalid("Scale builder fraction has a zero denominator.");
    const auto value=numerator/denominator;
    if(!std::isfinite(value))invalid("Invalid number in scale builder.");
    return value;
}
std::vector<std::string_view> tokens(std::string_view text,std::string_view separators=" \t\r\n,;") {
    std::vector<std::string_view> values;
    for(auto start=text.find_first_not_of(separators);start!=text.npos;){
        const auto end=text.find_first_of(separators,start);
        values.push_back(text.substr(start,end==text.npos?end:end-start));
        checkSize(values.size());
        if(end==text.npos)break;
        start=text.find_first_not_of(separators,end);
    }
    return values;
}

struct Interval {
    double cents=0.;
    std::uint64_t numerator=1,denominator=1; // Zero marks an inexact ratio.
};
Interval cents(double value) {return {value,0,0};}
Interval ratio(std::uint64_t n,std::uint64_t d) {
    if(!n || !d || n>exactLimit || d>exactLimit)invalid("Scale builder ratios must use positive integers.");
    const auto gcd=std::gcd(n,d);n/=gcd;d/=gcd;
    return {1200.*std::log2(double(n)/double(d)),n,d};
}
Interval compose(Interval a,Interval b) {
    const double value=a.cents+b.cents;
    if(!a.numerator || !b.numerator)return cents(value);
    const auto crossA=std::gcd(a.numerator,b.denominator),crossB=std::gcd(a.denominator,b.numerator);
    a.numerator/=crossA;b.denominator/=crossA;
    a.denominator/=crossB;b.numerator/=crossB;
    if(a.numerator>exactLimit/b.numerator || a.denominator>exactLimit/b.denominator)return cents(value);
    return {value,a.numerator*b.numerator,a.denominator*b.denominator};
}
Interval inverse(Interval a) {return {-a.cents,a.denominator,a.numerator};}
Interval power(Interval value,std::int64_t exponent) {
    Interval result;
    if(exponent<0){value=inverse(value);exponent=-exponent;}
    for(;exponent;exponent/=2){
        if(exponent%2)result=compose(result,value);
        if(exponent>1)value=compose(value,value);
    }
    return result;
}
Interval parseInterval(std::string_view text) {
    text=trim(text);
    if(text.starts_with('[') || text.find(',')!=text.npos || text.find("，")!=text.npos ||
       (text.find_first_of(" \t")!=text.npos && text.find_first_not_of("0123456789+- \t")==text.npos)) {
        const auto parsed=parseMonzoRatio(text);
        if(!parsed)invalid("Invalid generator Monzo.");
        return ratio(parsed->numerator,parsed->denominator);
    }
    const auto slash=text.find('/');
    const auto ed=text.find('\\');
    if(ed!=text.npos){
        const auto open=text.find('<',ed+1);
        const auto steps=integer(text.substr(0,ed),-1000000,1000000);
        const auto divisions=integer(text.substr(ed+1,open==text.npos?open:open-ed-1),1,1000000);
        if(open!=text.npos && (!text.ends_with('>') || text.substr(open+1).find('<')!=text.npos))
            invalid("Invalid equal-division interval.");
        const auto period=open==text.npos?1200.:parseInterval(text.substr(open+1,text.size()-open-2)).cents;
        return cents(period*steps/divisions);
    }
    if(text.find('*')!=text.npos || text.find("×")!=text.npos) {
        const auto parsed=parsePitchLinkRatio(text,false);
        if(!parsed)invalid("Invalid generator ratio.");
        return ratio(parsed->numerator,parsed->denominator);
    }
    if(slash!=text.npos)
        return ratio(parseNumber<std::uint64_t>(text.substr(0,slash)),parseNumber<std::uint64_t>(text.substr(slash+1)));
    if(text.ends_with('c') || text.ends_with("cent") || text.ends_with("cents")){
        text.remove_suffix(text.ends_with('c')?1:text.ends_with("cent")?4:5);
        return cents(parseNumber<double>(text));
    }
    if(text.find_first_of(".eE")!=text.npos)return cents(parseNumber<double>(text));
    return ratio(parseNumber<std::uint64_t>(text),1);
}
Interval checkedInterval(std::string_view text) {
    const auto value=parseInterval(text);
    if(std::abs(value.cents)>120000.)invalid("Scale builder interval is out of range.");
    return value;
}
Interval equave(std::string_view text) {
    const auto value=parseInterval(text);
    if(!std::isfinite(value.cents) || !std::isfinite(std::exp2(value.cents/1200.)))
        invalid("Period exceeds the numeric range.");
    if(value.cents<1.)invalid("The pitch grid requires a period of at least 1 cent.");
    return value;
}
Interval reduce(Interval a,Interval period) {
    const auto wraps=std::int64_t(std::floor((a.cents+epsilon)/period.cents));
    return compose(a,power(period,-wraps));
}
std::vector<Interval> intervalList(std::string_view text,std::string_view separators=" \t\r\n,;") {
    std::vector<Interval> result;
    for(auto token:tokens(text,separators))result.push_back(checkedInterval(token));
    if(result.empty())invalid("Enter at least one interval.");
    return result;
}
bool changedPitch(Interval a,Interval b) {return std::abs(a.cents-b.cents)>epsilon;}
void sortUnique(std::vector<Interval> &notes) {
    std::stable_sort(notes.begin(),notes.end(),[](auto a,auto b){return a.cents<b.cents;});
    notes.erase(std::unique(notes.begin(),notes.end(),[](auto a,auto b){return !changedPitch(a,b);}),notes.end());
}
std::vector<Interval> periodic(std::vector<Interval> notes,Interval period,int repeats=1) {
    for(auto &pitch:notes)pitch=reduce(pitch,period);
    sortUnique(notes);
    std::erase_if(notes,[](auto note){return std::abs(note.cents)<=epsilon;});
    notes.push_back(period);
    checkSize(notes.size()*std::size_t(repeats));
    std::vector<Interval> output;
    output.reserve(notes.size()*std::size_t(repeats));
    for(int repeat=0;repeat<repeats;++repeat){
        const auto shift=power(period,repeat);
        for(auto note:notes)output.push_back(compose(note,shift));
    }
    return output;
}
struct Generator {
    Interval step;
    int up,down;
};
Interval rankStep(std::string_view token) {
    if(token.find('~')==token.npos)return checkedInterval(token);
    const auto setting=rankScale::generatorSetting(token);
    return setting.trim==0.?checkedInterval(setting.base):cents(setting.baseCents+setting.trim);
}
std::vector<Generator> rankGenerators(std::span<const std::string> values,int repeats) {
    std::vector<Generator> axes;
    for(std::size_t row=0;row<rankScale::generators(values.size());++row){
        const auto i=rankScale::offset(row);
        const int up=integer(values[i+1],0,degreeLimit),down=integer(values[i+2],0,degreeLimit);
        if(up%repeats || down%repeats)invalid("Each generator count must be divisible by the number of periods.");
        axes.push_back({rankStep(values[i]),up/repeats,down/repeats});
    }
    return axes;
}
// One generator is the period. Enumerate a finite box on the remaining
// axes before folding it into that period and merging coincident pitches.
std::vector<Interval> ranked(const std::vector<Generator> &axes,Interval period,int repeats=1) {
    std::size_t size=repeats;
    for(const auto &axis:axes){
        size*=std::size_t(axis.up+axis.down+1);
        checkSize(size);
    }
    std::vector<Interval> notes{{}};
    for(const auto &axis:axes){
        if(!axis.up && !axis.down)continue;
        std::vector<Interval> expanded;
        expanded.reserve(notes.size()*std::size_t(axis.up+axis.down+1));
        for(int n=-axis.down;n<=axis.up;++n){
            const auto offset=power(axis.step,n);
            for(auto note:notes)expanded.push_back(compose(note,offset));
        }
        notes=std::move(expanded);
    }
    return periodic(std::move(notes),period,repeats);
}
std::vector<Interval> interpolate(const std::vector<Interval> &notes,int divisions) {
    checkSize(notes.size()*std::size_t(divisions));
    if(divisions==1)return notes;
    std::vector<Interval> result;
    double previous=0.;
    for(auto interval:notes){
        for(int i=1;i<divisions;++i)result.push_back(cents(std::lerp(previous,interval.cents,double(i)/divisions)));
        result.push_back(interval);
        previous=interval.cents;
    }
    return result;
}
std::vector<Interval> stack(const std::vector<Interval> &steps) {
    Interval total;
    std::vector<Interval> notes;
    notes.reserve(steps.size());
    for(auto step:steps){total=compose(total,step);notes.push_back(total);}
    return notes;
}
std::vector<Interval> harmonicChord(std::vector<Interval> notes,bool reverse,int divisions) {
    sortUnique(notes);
    if(notes.size()<2)invalid("Enter at least two distinct chord tones.");
    const auto start=reverse?notes.back():notes.front();
    if(reverse)std::ranges::reverse(notes);
    notes.erase(notes.begin());
    for(auto &note:notes)note=reverse?compose(start,inverse(note)):compose(note,inverse(start));
    return interpolate(notes,divisions);
}
std::string mosWord(int large,int small,int up) {
    const int size=large+small,gcd=std::gcd(large,small);
    if(up>size-gcd || up%gcd)invalid("Invalid MOS brightness for this step pattern.");
    std::string word;
    word.reserve(size);
    for(int l=0,s=0;l<large || s<small;){
        if(large*(s+1)<=small*l){word.push_back('s');++s;}
        else{word.push_back('L');++l;}
    }
    std::vector<std::string> rotations;
    for(int i=0;i<size/gcd;++i)rotations.push_back(word.substr(i)+word.substr(0,i));
    std::ranges::sort(rotations);
    return rotations[(size-gcd-up)/gcd];
}
std::string orientedMosWord(std::span<const std::string> values,int large,int small) {
    const int n=large+small;
    int up=integer(values[4],0,n-1);
    if (values[7]=="descending") up=n-std::gcd(large,small)-up;
    else if (values[7]!="ascending") invalid("Invalid generator direction.");
    if (up<0) invalid("Invalid MOS brightness for this step pattern.");
    auto word=mosWord(large,small,up);
    const auto rotation=integer(values[6],-n,n);
    std::rotate(word.begin(),word.begin()+(rotation+n)%n,word.end());
    return word;
}
std::vector<Interval> normalizedSteps(std::vector<double> weights,Interval period) {
    double sum=std::accumulate(weights.begin(),weights.end(),0.);
    if(!std::isfinite(sum) || sum<=0.)invalid("Invalid step sizes.");
    double total=0.;
    std::vector<Interval> scale;
    for(double step:weights){
        if(!(step>0.))invalid("Step sizes must be positive.");
        total+=step;
        scale.push_back(cents(period.cents*total/sum));
    }
    scale.back()=period;
    return scale;
}
std::vector<double> mosWeights(std::string_view word,double large,double small) {
    std::vector<double> steps;
    for(char step:word)steps.push_back(step=='L'?large:small);
    return steps;
}
std::vector<Interval> combinations(const std::vector<Interval> &factors,int count,bool keepUnison,Interval period) {
    const auto size=int(factors.size());
    if(count>size || size>256)invalid("Use at most 256 factors and a valid combination size.");
    std::vector<int> index(count);
    std::iota(index.begin(),index.end(),0);
    std::vector<Interval> notes;
    for(;;){
        Interval note;
        for(int i:index)note=compose(note,factors[i]);
        notes.push_back(note);
        checkSize(notes.size());
        int last=count-1;
        while(last>=0 && index[last]==size-count+last)--last;
        if(last<0)break;
        ++index[last];
        for(int next=last+1;next<count;++next)index[next]=index[next-1]+1;
    }
    if(!keepUnison){
        const auto root=std::ranges::min_element(notes,{},&Interval::cents);
        const auto shift=inverse(*root);
        for(auto &note:notes)note=compose(note,shift);
    }
    return periodic(std::move(notes),period);
}
std::vector<Interval> lattice(const std::vector<Interval> &basis,const std::vector<std::string_view> &up,
                             const std::vector<std::string_view> &down,Interval period) {
    if((!up.empty() && up.size()!=basis.size()) || (!down.empty() && down.size()!=basis.size()) || basis.size()>rankScale::maxGenerators)
        invalid("Give one lattice count per generator (up to 32 generators).");
    std::vector<Generator> axes;
    for(std::size_t i=0;i<basis.size();++i){
        const int above=up.empty()?1:integer(up[i],0,degreeLimit);
        const int below=down.empty()?0:integer(down[i],0,degreeLimit);
        axes.push_back({basis[i],above,below});
    }
    return ranked(axes,period);
}
struct AlignedHarmonic {
    Interval pitch;
    int degree;
};
struct FreeAlignment {
    double error;
    std::vector<AlignedHarmonic> notes;
};

FreeAlignment alignFreely(std::vector<AlignedHarmonic> notes,double step) {
    // Cutting the largest gap between grid phases gives the shortest arc
    // containing every pitch, and therefore the minimax shared offset.
    std::vector<double> phases;
    phases.reserve(notes.size());
    for(auto note:notes)phases.push_back(std::fmod(note.pitch.cents,step));
    std::ranges::sort(phases);
    double cut=phases.front(),gap=step+cut-phases.back();
    for(std::size_t i=1;i<phases.size();++i){
        const auto distance=phases[i]-phases[i-1];
        if(distance>gap){gap=distance;cut=phases[i];}
    }
    const auto root=std::floor((notes.front().pitch.cents-cut+epsilon)/step);
    for(auto &note:notes)note.degree=int(std::floor((note.pitch.cents-cut+epsilon)/step)-root);
    return {(step-gap)/2.,std::move(notes)};
}

std::vector<AlignedHarmonic> rootedShell(int low,int high,double tolerance,Interval period,double step) {
    constexpr double witnessTolerance=1e-6;
    std::set<double> witnesses;
    std::vector<AlignedHarmonic> notes;
    for(int harmonic=low;harmonic<high;++harmonic){
        const auto pitch=ratio(harmonic,low);
        const int degree=int(std::round(pitch.cents/step));
        if(std::abs(pitch.cents-degree*step)>tolerance)continue;
        const auto phase=reduce(pitch,period).cents;
        const auto next=witnesses.lower_bound(phase);
        const auto previous=next==witnesses.begin()?witnesses.end():std::prev(next);
        if((next!=witnesses.end() && std::abs(*next-phase)<witnessTolerance) ||
           (previous!=witnesses.end() && std::abs(phase-*previous)<witnessTolerance))continue;
        if(!witnesses.empty() && (period.cents+*witnesses.begin()-phase<witnessTolerance ||
                                period.cents+phase-*witnesses.rbegin()<witnessTolerance))continue;
        witnesses.insert(phase);
        notes.push_back({pitch,degree});
        checkSize(notes.size());
    }
    return notes;
}

std::vector<Interval> concordance(int low,int high,int divisions,double tolerance,Interval period,bool exact,int free) {
    const double step=period.cents/divisions;
    if(tolerance<0. || tolerance>120000.)invalid("Concordance-shell tolerance is out of range.");
    auto notes=rootedShell(low,high,tolerance,period,step);
    if(free){
        if(high-low>1024)invalid("Free concordance alignment can search up to 1024 partials.");
        auto candidates=rootedShell(low,high,2.*tolerance,period,step);
        std::vector<std::vector<AlignedHarmonic>> alternatives;
        int probes=10000;
        const auto search=[&](const auto &extend,const std::vector<AlignedHarmonic> &selected,std::size_t first)->void{
            if(selected.size()+candidates.size()-first<5 || probes<=0 || alternatives.size()>=20)return;
            bool grew=false;
            for(;first<candidates.size() && --probes>=0;++first){
                auto candidate=selected;
                candidate.push_back(candidates[first]);
                auto aligned=alignFreely(std::move(candidate),step);
                if(aligned.error>tolerance)continue;
                grew=true;
                extend(extend,aligned.notes,first+1);
                if(alternatives.size()>=20 || probes<=0)break;
            }
            if(grew || selected.size()<5 || alternatives.size()>=20)return;
            const auto subset=[&](const auto &prior){
                return std::ranges::includes(prior,selected,{},[](auto note){return note.pitch.cents;},
                                                              [](auto note){return note.pitch.cents;});
            };
            if(std::ranges::none_of(alternatives,subset))alternatives.push_back(selected);
        };
        search(search,{candidates.front()},1);
        std::stable_sort(alternatives.begin(),alternatives.end(),[](const auto &a,const auto &b){return a.size()>b.size();});
        if(std::size_t(free)<=alternatives.size())notes=std::move(alternatives[free-1]);
        else if(!alternatives.empty() || free!=1)invalid("The requested free concordance result was not found.");
    }
    std::vector<Interval> result;
    if(exact){
        if(notes.size()<2)invalid("The concordance search produced fewer than two distinct harmonics.");
        for(std::size_t i=1;i<notes.size();++i)result.push_back(notes[i].pitch);
        if(result.back().cents<1.)invalid("The final harmonic interval is smaller than one cent.");
    }else{
        for(auto note:notes){
            const int degree=note.degree%divisions;
            if(degree)result.push_back(cents(step*degree));
        }
        sortUnique(result);
        result.push_back(period);
    }
    return result;
}

std::vector<Interval> regularScale(std::span<const std::string> values) {
    const auto *preset=regular::findPreset(values[regular::PresetId]);
    if(!preset)invalid("Unknown regular temperament preset.");
    const auto tuning=regular::tuning(*preset,values);
    const auto octave=ratio(2,1);
    const auto fifth=cents(tuning.fifthCents);
    if(preset->rank==2)
        return ranked({{fifth,integer(values[regular::FifthsUp],0,degreeLimit),
                      integer(values[regular::FifthsDown],0,degreeLimit)}},octave);
    return lattice({fifth,cents(tuning.thirdCents)},
                   {values[regular::FifthsUp],values[regular::ThirdsUp]},
                   {values[regular::FifthsDown],values[regular::ThirdsDown]},octave);
}

std::vector<Interval> generate(Method method,std::span<const std::string> value) {
    switch(method){
    case Equal:{
        const auto divisions=integer(value[0],1,degreeLimit);
        const auto period=equave(value[1]);
        std::vector<Interval> notes;
        const auto selected=tokens(value[2]);
        if(selected.empty())
            for(int i=1;i<divisions;++i)notes.push_back(cents(period.cents*i/divisions));
        else for(auto degree:selected){
            const int index=integer(degree,0,divisions);
            if(index && index!=divisions)notes.push_back(cents(period.cents*index/divisions));
        }
        sortUnique(notes);
        notes.push_back(period);
        return notes;
    }
    case Regular:return regularScale(value);
    case Rank:{
        const int repeats=integer(value[rankScale::repeats],1,degreeLimit);
        return ranked(rankGenerators(value,repeats),equave(value[rankScale::period]),repeats);
    }
    case Harmonics:
    case Subharmonics:{
        const auto low=integer(value[0],1,1000000000),high=integer(value[1],low+1,low+1000);
        std::vector<Interval> notes;
        for(int i=1;i<=high-low;++i)
            notes.push_back(method==Harmonics?ratio(low+i,low):ratio(high,high-i));
        return interpolate(notes,integer(value[2],1,degreeLimit));
    }
    case Chord:return harmonicChord(intervalList(value[0]," \t\r\n,:;"),integer(value[2],0,1)!=0,
                                    integer(value[1],1,degreeLimit));
    case Steps:return stack(intervalList(value[0]));
    case Cps:return combinations(intervalList(value[0]),integer(value[1],1,degreeLimit),integer(value[3],0,1)!=0,
                                 equave(value[2]));
    case Mos:{
        const auto large=integer(value[0],1,1000),small=integer(value[1],1,1000);
        const auto l=fraction(value[2]),s=fraction(value[3]);
        if(s>l)invalid("A MOS large step must not be smaller than its small step.");
        return normalizedSteps(mosWeights(orientedMosWord(value,large,small),l,s),equave(value[5]));
    }
    case Historical:{
        const auto pure=checkedInterval(value[0]),comma=checkedInterval(value[1]),period=equave(value[5]);
        const auto up=integer(value[3],0,128),down=integer(value[4],0,128);
        const auto distribution=tokens(value[6]);
        const auto tempered=[&](std::string_view text){
            const auto amount=fraction(text);
            if(std::abs(amount)>1000)invalid("Comma fraction is too large.");
            if(std::trunc(amount)==amount)return compose(pure,power(comma,int(amount)));
            return cents(pure.cents+amount*comma.cents);
        };
        if(distribution.empty())return ranked({{tempered(value[2]),up,down}},period);
        if(int(distribution.size())!=up+down)invalid("Give one comma fraction per step in the historical generator chain.");
        std::vector<Interval> steps;
        for(auto token:distribution)steps.push_back(tempered(token));
        auto notes=stack(steps);
        notes.insert(notes.begin(),Interval{});
        const auto origin=inverse(notes[down]);
        for(auto &note:notes)note=compose(note,origin);
        return periodic(std::move(notes),period);
    }
    case Euler:{
        auto guide=integer(value[0],1,1000000000);
        const auto tonic=integer(value[1],1,1000000000),repeat=integer(value[2],2,1000000000);
        if(guide%tonic)invalid("The root tone must divide the guide tone.");
        while(guide%repeat==0)guide/=repeat;
        std::vector<Interval> notes;
        for(int divisor=1;divisor<=guide/divisor;++divisor)if(guide%divisor==0){
            notes.push_back(ratio(divisor,tonic));
            if(guide/divisor!=divisor)notes.push_back(ratio(guide/divisor,tonic));
        }
        return periodic(std::move(notes),ratio(repeat,1));
    }
    case Lattice:return lattice(intervalList(value[0]),tokens(value[1]),tokens(value[2]),equave(value[3]));
    case Sequence:{
        const auto generators=intervalList(value[0]);
        const auto size=integer(value[1],1,degreeLimit),repeats=integer(value[3],1,size);
        if(size%repeats)invalid("The scale size must be divisible by the number of periods.");
        std::vector<Interval> steps;
        for(int i=0;i<size/repeats-1;++i)steps.push_back(generators[i%generators.size()]);
        return periodic(stack(steps),equave(value[2]),repeats);
    }
    case Shell:{
        const auto low=integer(value[0],1,1000000000),high=integer(value[1],low+1,low+20000);
        return concordance(low,high,integer(value[2],1,degreeLimit),fraction(value[3]),equave(value[4]),
                           integer(value[5],0,1)!=0,integer(value[6],0,20));
    }
    case Sv3:{
        const auto word=trim(value[0]);
        if(word.size()<3 || word.size()>128 || word.find_first_not_of("LMs")!=word.npos)
            invalid("Enter 3 to 128 letters L, M and s in the step word.");
        const auto exact=tokens(value[5]);
        std::array<double,3> sizes;
        std::vector<Interval> exactSizes;
        if(exact.empty())sizes={fraction(value[1]),fraction(value[2]),fraction(value[3])};
        else {
            if(exact.size()!=3)invalid("Enter exactly three intervals for L, M and s.");
            for(auto token:exact)exactSizes.push_back(checkedInterval(token));
            for(int i=0;i<3;++i)sizes[i]=exactSizes[i].cents;
        }
        if(!(sizes[0]>sizes[1] && sizes[1]>sizes[2] && sizes[2]>0.))
            invalid("Strict Variety 3 requires L > M > s > 0.");
        std::vector<double> steps;
        std::vector<Interval> exactSteps;
        for(char symbol:word){
            const auto i=std::string_view("LMs").find(symbol);
            steps.push_back(sizes[i]);
            if(!exactSizes.empty())exactSteps.push_back(exactSizes[i]);
        }
        for(std::size_t span=1;span<steps.size();++span){
            std::vector<Interval> variants;
            for(std::size_t i=0;i<steps.size();++i){
                double sum=0.;
                for(std::size_t n=0;n<span;++n)sum+=steps[(i+n)%steps.size()];
                variants.push_back(cents(sum));
            }
            sortUnique(variants);
            if(variants.size()!=3)invalid("The chosen step word and sizes do not have strict variety 3.");
        }
        return exactSteps.empty()?normalizedSteps(std::move(steps),equave(value[4])):stack(exactSteps);
    }
    case Fokker:{
        const auto size=integer(value[0],2,1000);
        const auto factors=tokens(value[1]);
        if(factors.size()<2 || factors.size()>16)invalid("Use 2 to 16 MOS factors for a Fokker block.");
        std::vector<double> average(size,0.);
        for(auto factor:factors){
            const auto fields=tokens(factor,":");
            if(fields.size()!=4)invalid("Each Fokker factor needs large count, large size, small size and brightness.");
            const auto large=integer(fields[0],1,size-1);
            const auto steps=mosWeights(mosWord(large,size-large,integer(fields[3],0,size-1)),
                integer(fields[1],1,1000),integer(fields[2],1,1000));
            const auto total=std::accumulate(steps.begin(),steps.end(),0.);
            for(int i=0;i<size;++i)average[i]+=steps[i]/total;
        }
        return normalizedSteps(std::move(average),equave(value[2]));
    }
    }
    invalid("Unknown scale builder method.");
}
} // namespace

namespace regular {
std::span<const Preset> presets() {return regularPresets;}

// Coordinates are in physical octaves, fifths and (Marvel) major thirds.
// https://en.xen.wiki/w/Meantone#Septimal_meantone  https://en.xen.wiki/w/Marvel
std::vector<std::vector<int>> mapping(const Preset &preset) {
    if(preset.id=="marvel")return {{1,1,2,1},{0,1,0,2},{0,0,1,2}};
    if(preset.primeLimit==7)return {{1,1,0,-3},{0,1,4,10}};
    return {{1,1,0},{0,1,4}};
}

const Preset *findPreset(std::string_view id) {
    const auto choices=presets();
    const auto found=std::ranges::find(choices,id,&Preset::id);
    return found==choices.end()?nullptr:&*found;
}

std::vector<std::string> defaultInputs(const Preset &preset) {
    return {std::string(preset.id),{},std::string(preset.fifthsUp),std::string(preset.fifthsDown),
            {},std::string(preset.thirdsUp),std::string(preset.thirdsDown)};
}

Tuning tuning(const Preset &preset,std::span<const std::string> values) {
    if(values.size()!=FieldCount)invalid("Invalid scale builder parameters.");
    constexpr double octave=1200.;
    const auto octaveReduce=[](double cents) {
        const double reduced=std::fmod(cents,octave);
        return reduced<0.?reduced+octave:reduced;
    };
    const auto generator=[&](Field field,double fallback) {
        if(trim(values[field]).empty())return fallback;
        const double cents=parseNumber<double>(values[field]);
        if(cents<=0. || cents>=octave)invalid("Generator size must be between 0 and 1200 cents.");
        return cents;
    };
    const double defaultFifth=preset.commaFraction==0.?preset.fifthCents:
        ratio(3,2).cents-preset.commaFraction*ratio(81,80).cents;
    const double fifth=generator(Fifth,defaultFifth);
    const double third=preset.rank==3?generator(Third,preset.thirdCents):octaveReduce(4*fifth);
    // The 7/4 image is ten fifths in septimal meantone. In Marvel it
    // is two mapped major sevenths (fifth + third), minus one octave.
    std::optional<double> seventh;
    if(preset.primeLimit>=7)seventh=octaveReduce(preset.rank==3?2*(fifth+third):10*fifth);
    return {fifth,third,seventh};
}
} // namespace regular

namespace {
std::string analysisNumber(double value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<std::setprecision(9)<<value;
    return out.str();
}

// A bright generator contains x large and y small steps with x*s-y*L=1
// in the primitive MOS. Its complement traverses the opposite direction.
void analyzeMos(ScaleAnalysis &out,std::span<const std::string> v,double period) {
    const int large=integer(v[0],1,1000),small=integer(v[1],1,1000);
    const int repeats=std::gcd(large,small),a=large/repeats,b=small/repeats;
    const double l=fraction(v[2]),s=fraction(v[3]);
    out.emplace_back("MOS signature",std::to_string(large)+"L "+std::to_string(small)+"s   ·   "+
        std::to_string(repeats)+" × "+analysisNumber(period/repeats)+" ¢");
    if (!(s>0.) || !(l>=s)) invalid("Invalid step sizes.");
    const double unit=period/(large*l+small*s);
    out.emplace_back("Step sizes","L = "+analysisNumber(l*unit)+" ¢    s = "+analysisNumber(s*unit)+" ¢");
    if (l==s) {
        out.emplace_back("Distinct step sizes","1");
        return;
    }
    int x=1;
    while (x<a && (x*b-1)%a) ++x;
    const int y=(x*b-1)/a;
    const double bright=(x*l+y*s)/(a*l+b*s);
    const double g=v[7]=="descending"?1.-bright:bright;
    out.emplace_back("Generator interval",analysisNumber(g*period/repeats)+" ¢    ·    g = "+analysisNumber(g));
    // Farey parents for this MOS, not the closest fractions of order a+b.
    // x*b - y*a = 1 and their denominators sum to the primitive size.
    // https://en.xen.wiki/w/Mathematics_of_MOS
    const bool descending=v[7]=="descending";
    const int lo=descending?a-x:y,ld=descending?a:b;
    const int hi=descending?b-y:x,hd=descending?b:a;
    out.emplace_back("Farey bounds",std::to_string(lo)+"/"+std::to_string(ld)+" < g < "+
        std::to_string(hi)+"/"+std::to_string(hd)+"   (N = "+std::to_string(a+b)+")");
    std::string cf="[0";
    double rest=g;
    for (int i=0;i<10 && rest>1e-9;++i) {
        const double inv=1./rest;
        const auto n=std::floor(inv+1e-9);
        cf+=(i?", ":"; ")+analysisNumber(n);
        rest=inv-n;
    }
    out.emplace_back("Continued fraction",cf+(rest>1e-9?", …]":"]"));
}

void analyzeMapping(ScaleAnalysis &out,const regular::Preset &preset,std::string_view probe) {
    constexpr std::array primes{2,3,5,7};
    const auto rows=regular::mapping(preset);
    const int width=int(rows.front().size());
    out.emplace_back("Rank / prime basis",std::to_string(preset.rank)+(width==4?"   ·   2.3.5.7":"   ·   2.3.5"));
    std::string mapping;
    for (int i=0;i<preset.rank;++i) {
        mapping+=i?"   <":"<";
        for (int j=0;j<width;++j) mapping+=(j?" ":"")+std::to_string(rows[i][j]);
        mapping+="]";
    }
    out.emplace_back("Generator mapping",mapping);
    const auto image=[&](std::string_view token) -> std::string {
        const auto r=parseTuningRatio(token);
        if (!r) return {};
        const auto m=tuningMonzo(*r);
        if (!m) return {};
        const auto coords=monzoCoordinates(*m,std::span(primes).first(width));
        if (!coords) return {};
        std::string result="(";
        for (int i=0;i<preset.rank;++i) {
            const auto n=mapMonzo(*coords,std::span(rows[i]).first(width));
            if (!n) return {};
            result+=(i?", ":"")+std::to_string(*n);
        }
        return result+")";
    };
    for (auto comma:tokens(preset.commas))
        out.emplace_back("Comma basis",std::string(comma)+" → "+image(comma));
    if (!trim(probe).empty()) {
        auto mapped=image(trim(probe));
        out.emplace_back("Interval image",mapped.empty()?"—":mapped);
    }
}
}

ScaleAnalysis scaleBuildAnalysis(std::size_t method,std::span<const std::string> v,
                                 const PatternPitchGrid &grid,std::string_view probe) {
    if (!validInputCount(method,v.size()))
        invalid("Invalid scale builder parameters.");
    const auto &scale=grid.scale;
    const auto pitches=scaleCents(scale,grid.edo);
    const auto count=std::to_string(pitches.size()-int(scale.periodic()));
    ScaleAnalysis out;
    const auto range=[&](std::string key,double low,double high) {
        out.emplace_back(std::move(key),analysisNumber(low)+" – "+analysisNumber(high)+" ¢");
    };
    if (method==std::size(specs)-1) {
        int limit=1;
        for (const auto &token:scale.intervals) {
            const auto r=parseTuningRatio(token);
            if (!r) {limit=0;break;}
            const auto m=tuningMonzo(*r);
            if (!m) {limit=0;break;}
            if (!m->empty()) limit=std::max(limit,m->rbegin()->first);
        }
        out.emplace_back("Generated prime limit",limit?std::to_string(limit):"—");
        return out;
    }
    switch (Method(method)) {
    case Equal:
        out.emplace_back("Selected degrees",count+" / "+v[0]);
        if (scale.mode!="edo") out.emplace_back("Step size",analysisNumber(pitches.back()/parseNumber<int>(v[0]))+" ¢");
        break;
    case Rank:{
        const auto axes=rankGenerators(v,integer(v[rankScale::repeats],1,degreeLimit));
        for(std::size_t i=0;i<axes.size();++i){
            const auto &axis=axes[i];
            out.emplace_back("Generator chain","G"+std::to_string(i+1)+"   ·   −"+std::to_string(axis.down)+
                " … +"+std::to_string(axis.up)+"   ·   "+analysisNumber(axis.step.cents)+" ¢");
        }
        out.emplace_back("Distinct degrees",count);
        break;
    }
    case Harmonics: case Subharmonics:
        out.emplace_back("Partial range",method==Harmonics?v[0]+" → "+v[1]:v[1]+" → "+v[0]);
        break;
    case Chord: case Steps: {
        double low=pitches[1],high=low;
        for (std::size_t i=2;i<pitches.size();++i) {
            const double distance=pitches[i]-pitches[i-1];
            low=std::min(low,distance);high=std::max(high,distance);
        }
        range("Adjacent intervals",low,high);
        break;
    }
    case Cps:
        out.emplace_back("Distinct degrees","C("+std::to_string(tokens(v[0]).size())+", "+v[1]+") → "+count);
        break;
    case Mos: analyzeMos(out,v,pitches.back());break;
    case Historical: {
        const double pure=checkedInterval(v[0]).cents,comma=checkedInterval(v[1]).cents;
        const auto distribution=tokens(v[6]);
        const int n=integer(v[3],0,128)+integer(v[4],0,128);
        double sum=0.,low=std::numeric_limits<double>::infinity(),high=-low;
        for (int i=0;i<n;++i) {
            const double offset=comma*(distribution.empty()?fraction(v[2]):fraction(distribution.at(i)));
            sum+=offset;
            low=std::min(low,pure+offset);high=std::max(high,pure+offset);
        }
        if(n)range("Tempered generators",low,high);
        out.emplace_back("Total adjustment",analysisNumber(sum)+" ¢");
        break;
    }
    case Euler:
        out.emplace_back("Distinct degrees",v[0]+" / "+v[1]+" → "+count);
        break;
    case Lattice:
        out.emplace_back("Dimensions",std::to_string(tokens(v[0]).size())+" → "+count);
        break;
    case Sequence:
        out.emplace_back("Steps per period",std::to_string(integer(v[1],1,degreeLimit)/integer(v[3],1,degreeLimit)));
        break;
    case Shell:
        out.emplace_back("Selected pitches",count+" / "+std::to_string(integer(v[1],1,1000020000)-integer(v[0],1,1000000000)));
        break;
    case Sv3:
        out.emplace_back("Step counts",std::to_string(std::ranges::count(v[0],'L'))+"L "+
            std::to_string(std::ranges::count(v[0],'M'))+"M "+std::to_string(std::ranges::count(v[0],'s'))+"s");
        break;
    case Fokker:
        out.emplace_back("MOS factors",std::to_string(tokens(v[1]).size())+" → "+count);
        break;
    case Regular:
        if (const auto *preset=regular::findPreset(v[regular::PresetId])) analyzeMapping(out,*preset,probe);
        break;
    }
    return out;
}

std::span<const ScaleBuilderSpec> scaleBuilderSpecs() {return specs;}

PatternPitchGrid buildScale(std::size_t method,std::span<const std::string> values,double referenceHz) {
    if(method>=std::size(specs)) invalid("Invalid scale builder parameters.");
    const auto fields=specs[method].fields;
    // Old positional recipes had an implicit repeat at the final interval.
    if ((method==Mos && values.size()==6) ||
        (specs[method].name=="Custom JI generator" && (values.size()==ji::Structure || values.size()==ji::ValBasis)) ||
        (fields.back().label=="Structure" && values.size()+1==fields.size())) {
        std::vector<std::string> migrated(values.begin(),values.end());
        for (auto field:fields.subspan(values.size()))
            migrated.emplace_back(field.label=="Structure"?"periodic":field.initial);
        return buildScale(method,migrated,referenceHz);
    }
    if (!validInputCount(method,values.size()))
        invalid("Invalid scale builder parameters.");
    for(const auto &value:values)if(value.size()>65536)invalid("Scale builder input is too large.");
    if(specs[method].name=="Custom JI generator")return generateJustScale(values,referenceHz);
    if(method==Equal && trim(values[2]).empty()){
        PatternPitchGrid result;
        result.edo=integer(values[0],1,degreeLimit);
        // The builder also accepts Scala integers (3 means 3/1) and n\m
        // expressions. Keep simple ratios exact, without building a degree list.
        auto token=std::string(trim(values[1]));
        if(token.find('\\')!=token.npos){
            std::ostringstream text;
            text.imbue(std::locale::classic());
            text<<std::setprecision(std::numeric_limits<double>::max_digits10)<<equave(token).cents;
            token=text.str();
        }else if(token.find_first_not_of("0123456789")==token.npos)token+="/1";
        result.scale=withScalePeriod(result.scale,token);
        result.scale.name=result.scale.equalPeriod.empty()?std::to_string(result.edo)+"-EDO":
            equalDivisionName(result.scale,result.edo);
        return result;
    }
    const auto notes=generate(Method(method),values);
    if(notes.empty())invalid("No scale degrees were generated.");

    PatternPitchGrid result;
    const auto &spec=specs[method];
    if(method==Rank)result.scale.name=rankScale::displayName(values.size());
    else if(method==Regular)result.scale.name=regular::findPreset(values[regular::PresetId])->name;
    else result.scale.name=spec.name;
    result.scale.mode="scala";
    for(auto note:notes){
        if(note.numerator)result.scale.intervals.push_back(std::to_string(note.numerator)+"/"+std::to_string(note.denominator));
        else{
            std::ostringstream text;
            text.imbue(std::locale::classic());
            text<<std::fixed<<std::setprecision(12)<<note.cents;
            result.scale.intervals.push_back(text.str());
        }
    }
    if (fields.back().label=="Structure" && values.back()!="periodic" &&
        (method!=Shell || integer(values[5],0,1)!=0)) {
        auto &scale=result.scale;
        if (values.back()=="finite") scale.structure=ScaleStructure::Finite;
        else if (values.back()=="aperiodic") scale.structure=ScaleStructure::Aperiodic;
        else invalid("Invalid scale structure.");
        checkSize(notes.size()+1);
        scale.partialIds=method==Harmonics || method==Subharmonics || method==Shell;
        const int subdivisions=scale.partialIds && method!=Shell?parseNumber<int>(values[2]):1;
        const int first=scale.partialIds?parseNumber<int>(values[method==Subharmonics?1:0]):0;
        for (int i=0;i<=int(notes.size());++i) {
            if (method==Shell) {
                const auto interval=i?notes[i-1]:Interval{};
                scale.pitchIds.push_back(int(first/interval.denominator*interval.numerator));
            } else if (scale.partialIds && i%subdivisions==0) {
                scale.pitchIds.push_back(first+(method==Harmonics?1:-1)*(i/subdivisions));
            } else {
                // Non-partials use the canonical interval, never the row number.
                // Keep IDs distinct from partial numbers and reject collisions in scaleCents.
                const std::string_view token=i?std::string_view(scale.intervals[i-1]):"1/1";
                std::uint32_t hash=2166136261u;
                for (unsigned char c:token) hash=(hash^c)*16777619u;
                scale.pitchIds.push_back(-1-int(hash%2147483647u));
            }
        }
    }
    (void)scaleCents(result.scale);
    return result;
}
rankScale::GeneratorSetting rankScale::generatorSetting(std::string_view token) {
    const auto sep=token.find('~');
    const auto base=token.substr(0,sep);
    const double initial=checkedInterval(base).cents;
    const double delta=sep==token.npos?0.:parseNumber<double>(token.substr(sep+1));
    if(std::abs(delta)>50. || std::abs(initial+delta)>120000.)invalid("Scale builder interval is out of range.");
    return {std::string(base),initial,delta};
}
bool rankScale::Recipe::supportsOctaveRtt() const {
    return fitsPreset(2);
}
bool rankScale::Recipe::fitsPreset(std::size_t rows) const {
    return rows==axes.size() && periods==1 && std::abs(periodCents-1200.)<=1.e-7 &&
           std::all_of(axes.begin()+1,axes.end(),[](const Axis &g) {return g.cents>0. && g.cents<1200.;});
}
std::optional<rankScale::Recipe> rankScale::verifiedRecipe(const Marker &marker) {
    const auto &source=marker.scaleBuildSource;
    if(!source || (source->method!=name && source->method!=legacyName) || !validSize(source->inputs.size()) ||
       !marker.scaleGrid || marker.scaleGrid->scale.mode!="scala" || !marker.scaleGrid->scale.periodic())return {};
    const auto &v=source->inputs;
    try {
        // Imported or manually edited scales can retain a stale recipe. Compare
        // the intervals, leaving the root, key map and appearance independent.
        if(buildScale(Rank,v).scale.intervals!=marker.scaleGrid->scale.intervals)return {};
        const int count=integer(v[repeats],1,degreeLimit);
        const auto p=equave(v[period]);
        const auto axis=[](const Interval &u,int up=0,int down=0) {
            return Axis{u.cents,u.numerator?std::optional{TuningRatio{u.numerator,u.denominator}}:std::nullopt,up,down};
        };
        Recipe r{int(generators(v.size()))+1,count,p.cents,rankStep(v.front()).cents,{axis(p)}};
        if(!r.axes.front().ratio && std::abs(p.cents-1200.)<1.e-8)r.axes.front().ratio=TuningRatio{2,1};
        for(const auto &g:rankGenerators(v,count)) {
            // The offset changes the sounding size, not the nominal generator.
            const auto &input=v[offset(r.axes.size()-1)];
            auto generator=axis(g.step,g.up,g.down);
            if(const auto sep=input.find('~');sep!=input.npos)
                generator.ratio=axis(checkedInterval(input.substr(0,sep))).ratio;
            r.axes.push_back(generator);
        }
        return r;
    } catch(const std::invalid_argument &) {return {};}
}
} // namespace cw
