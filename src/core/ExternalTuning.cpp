// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/ExternalTuning.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <numeric>
#include <sstream>

namespace cw {
namespace {
constexpr int keyCount=128;
constexpr double midiZeroHz=8.1757989156437073336;
constexpr std::string_view white=" \t\r\n";

std::string_view trimmed(std::string_view text) {
    const auto first=text.find_first_not_of(white);
    return first==std::string_view::npos?std::string_view{}:
        text.substr(first,text.find_last_not_of(white)-first+1);
}
std::string_view takeLine(std::string_view &text) {
    const auto at=text.find_first_of(std::string_view("\r\n\0",3));
    const auto line=text.substr(0,at);
    text.remove_prefix(at==std::string_view::npos?text.size():at+1);
    return trimmed(line);
}
std::string lowerAscii(std::string_view text) {
    std::string result(text);
    for(auto &ch:result)if(ch>='A' && ch<='Z')ch=char(ch-'A'+'a');
    return result;
}
void checkInput(std::string_view &text) {
    if(text.size()>1024*1024)throw std::runtime_error("Tuning file exceeds 1 MiB");
    if(text.starts_with("\xef\xbb\xbf"))text.remove_prefix(3);
}
template<class Number> Number takeNumber(std::string_view &text, const char *error) {
    text=trimmed(text);
    if(text.starts_with('+'))text.remove_prefix(1);
    if(text.empty())throw std::runtime_error(error);
    Number result{};
    const auto [end,code]=std::from_chars(text.data(),text.data()+text.size(),result);
    if(code!=std::errc{} || !std::isfinite(double(result)))throw std::runtime_error(error);
    text.remove_prefix(std::size_t(end-text.data()));
    return result;
}
template<class Number> Number number(std::string_view text, const char *error) {
    const auto result=takeNumber<Number>(text,error);
    if(!trimmed(text).empty())throw std::runtime_error(error);
    return result;
}
std::string centsText(double cents) {
    std::ostringstream out;out.imbue(std::locale::classic());
    out<<std::fixed<<std::setprecision(17)<<cents;
    return out.str();
}
std::string_view withoutTunComment(std::string_view line) {
    bool quoted=false, escaped=false;
    for(std::size_t i=0;i<line.size();++i) {
        const auto ch=line[i];
        if(ch==';' && !quoted)return trimmed(line.substr(0,i));
        if(ch=='"' && !escaped)quoted=!quoted;
        escaped=quoted && ch=='\\' && !escaped;
    }
    return line;
}
std::string quotedTitle(std::string_view value) {
    try {
        const auto decoded=nlohmann::json::parse(value);
        if(decoded.is_string())return decoded.get<std::string>();
    }catch(const nlohmann::json::exception &) {}
    if(value.size()>=2 && value.front()=='"' && value.back()=='"')
        return std::string(value.substr(1,value.size()-2));
    return {};
}
std::string scaleTitle(std::string name,std::string_view fallback,std::string_view extension,bool stripTitleExtension) {
    if(name.empty()){name=fallback;stripTitleExtension=true;}
    if(stripTitleExtension && name.size()>=extension.size() &&
       lowerAscii(std::string_view(name).substr(name.size()-extension.size()))==extension)
        name.resize(name.size()-extension.size());
    for(auto &ch:name)if(static_cast<unsigned char>(ch)<32)ch=' ';
    return std::string(trimmed(name));
}

using Keys=std::array<double,keyCount>;
constexpr auto invalidTun="Invalid AnaMark tuning";
constexpr auto invalidSwi="Invalid SonicWeave interchange scale";
void checkKey(int key,const char *error) {
    if(key<0 || key>=keyCount)throw std::runtime_error(error);
}
void initializeEqual(Keys &notes,int reference,double hz) {
    checkKey(reference,invalidTun);
    if(hz<=0)throw std::runtime_error(invalidTun);
    for(int i=0;i<keyCount;++i)notes[i]=hz*std::exp2((i-reference)/12.);
}
struct FrequencyTerm {
    double literal;
    char reference=0;
    int index=0;
    double value(const Keys &keys,int here) const {
        if(!reference)return literal;
        const auto key=reference=='>'?std::int64_t(here)+index:index;
        if(key<0 || key>=keyCount)throw std::runtime_error(invalidTun);
        return keys[std::size_t(key)];
    }
};
FrequencyTerm frequencyTerm(std::string_view &text) {
    text=trimmed(text);
    if(!text.empty() && (text.front()=='=' || text.front()=='>')){
        const auto kind=text.front();text.remove_prefix(1);
        return {0,kind,takeNumber<int>(text,invalidTun)};
    }
    return {takeNumber<double>(text,invalidTun)};
}
void applyFormula(Keys &keys,int key,std::string_view formula,int &reference) {
    if(formula.starts_with('!')){
        const auto hz=number<double>(formula.substr(1),invalidTun);
        if(hz<=0 || keys[key]<=0)throw std::runtime_error(invalidTun);
        const auto ratio=hz/keys[key];
        for(auto &freq:keys)freq*=ratio;
        reference=key;
        return;
    }
    FrequencyTerm base{0,'>',0}, shift{0};
    double mul=1,div=1,cents=0;
    int count=1;
    while(!formula.empty()){
        const auto token=formula.front();formula.remove_prefix(1);
        switch(token){
        case '#':base=frequencyTerm(formula);break;
        case '+':shift=frequencyTerm(formula);break;
        case '*':mul=takeNumber<double>(formula,invalidTun);break;
        case '/':div=takeNumber<double>(formula,invalidTun);break;
        case '%':cents=takeNumber<double>(formula,invalidTun);break;
        case '~':count=std::clamp(takeNumber<int>(formula,invalidTun),-keyCount,keyCount);break;
        default:throw std::runtime_error("Unsupported AnaMark tuning formula");
        }
        formula=trimmed(formula);
    }
    if(div==0)throw std::runtime_error(invalidTun);
    const auto direction=count<0?-1:1;
    const auto pitchRatio=(mul/div)*std::exp2(cents/1200.);
    for(int i=0;i<std::abs(count);++i){
        const auto note=key+i*direction;
        if(note<0 || note>=keyCount)break;
        const auto hz=base.value(keys,note)*pitchRatio+shift.value(keys,note);
        if(!std::isfinite(hz) || hz<=0)throw std::runtime_error(invalidTun);
        keys[note]=hz;
    }
}
TuningScale scaleFromKeys(std::string name,const Keys &keys,int reference) {
    if(std::ranges::any_of(keys,[](double hz){return !std::isfinite(hz) || hz<=0;}))
        throw std::runtime_error(invalidTun);
    const auto validReference=[&](int key){return keys[key]>=1. && keys[key]<=1e6;};
    if(!validReference(reference)){
        reference=0;
        while(reference<keyCount && !validReference(reference))++reference;
        if(reference==keyCount)throw std::runtime_error("Tuning reference frequency out of range");
    }
    const auto base=std::log2(keys.front());
    Keys cents{};
    for(int i=1;i<keyCount;++i)cents[i]=1200.*(std::log2(keys[i])-base);
    TuningScale result{"scala",std::move(name),{},1200.*(base-std::log2(440.))};
    // Use the repeating interval when the complete imported key map confirms it.
    // An arbitrary note table needs a final, unused Scala interval to represent key 127.
    bool periodic=false;
    for(int period=1;period<=keyCount/2;++period){
        if(cents[period]<1. || cents[period]>120000.)continue;
        bool matches=true;
        for(int i=period+1;i<keyCount && matches;++i)
            matches=std::abs(cents[i]-cents[i-period]-cents[period])<1e-8;
        if(!matches)continue;
        for(int i=1;i<=period;++i)result.intervals.push_back(centsText(cents[i]));
        periodic=true;
        break;
    }
    if(!periodic){
        for(int i=1;i<keyCount;++i)result.intervals.push_back(centsText(cents[i]));
        result.intervals.push_back("2/1");
    }
    KeyboardMapping mapping;
    mapping.middleKey=0;
    mapping.referenceKey=reference;
    mapping.referenceHz=keys[reference];
    result.keyboardMapping=std::move(mapping);
    scaleCents(result);
    return result;
}

std::string removeSwiComments(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    bool quoted=false,escaped=false;
    unsigned depth=0;
    while(!text.empty()){
        const auto ch=text.front();
        if(!quoted && text.starts_with("(*")){
            if(!depth)result.push_back(' ');
            ++depth;text.remove_prefix(2);
            continue;
        }
        if(depth && text.starts_with("*)")){
            --depth;text.remove_prefix(2);
            continue;
        }
        if(!depth){
            result.push_back(ch);
            if(ch=='"' && !escaped)quoted=!quoted;
            escaped=quoted && ch=='\\' && !escaped;
        }else if(ch=='\n' || ch=='\r')result.push_back(ch);
        text.remove_prefix(1);
    }
    if(depth || quoted)throw std::runtime_error(invalidSwi);
    return result;
}
double fraction(std::string_view input) {
    const auto numerator=takeNumber<double>(input,invalidSwi);
    input=trimmed(input);
    if(input.empty())return numerator;
    if(!input.starts_with('/'))throw std::runtime_error(invalidSwi);
    const auto denominator=number<double>(input.substr(1),invalidSwi);
    if(denominator==0)throw std::runtime_error(invalidSwi);
    return numerator/denominator;
}
std::string_view takeToken(std::string_view &text,std::string_view separators) {
    const auto split=text.find_first_of(separators);
    const auto token=text.substr(0,split);
    text.remove_prefix(split==std::string_view::npos?text.size():split+1);
    return token;
}
double nextPrime(double prime) {
    if(prime<2 || prime>1000000 || std::floor(prime)!=prime)throw std::runtime_error(invalidSwi);
    for(int candidate=int(prime)+1;;++candidate){
        int divisor=2;
        while(divisor*divisor<=candidate && candidate%divisor!=0)++divisor;
        if(divisor*divisor>candidate)return candidate;
    }
}
struct Monzo {
    double cents=0.,hzPower=0.;
    std::uint64_t numerator=1,denominator=1;
    bool exact=true;
};
Monzo parseMonzo(std::string_view expression) {
    constexpr std::array implicitPrimes{2.,3.,5.,7.,11.,13.,17.,19.,23.};
    const auto close=expression.find('>');
    if(close==std::string_view::npos || !expression.starts_with('['))throw std::runtime_error(invalidSwi);
    auto exponents=trimmed(expression.substr(1,close-1));
    auto suffix=trimmed(expression.substr(close+1));
    const bool explicitBasis=suffix.starts_with('@');
    if(explicitBasis)suffix.remove_prefix(1);
    auto basis=explicitBasis?takeToken(suffix,white):std::string_view{};
    const bool expanding=basis.ends_with("..");
    if(expanding)basis.remove_suffix(2);
    Monzo result;
    double lastBase=0.;
    std::size_t component=0;
    while(!exponents.empty()){
        const auto exponent=fraction(takeToken(exponents,white));
        exponents=trimmed(exponents);
        if(!std::isfinite(exponent))throw std::runtime_error(invalidSwi);
        const auto unit=takeToken(basis,".");
        if(unit=="deg")continue; // Notational step count, independent of sounding pitch.
        if(unit=="Hz"){
            if(exponent==0 || result.hzPower!=0)throw std::runtime_error(invalidSwi);
            result.hzPower=exponent;
            continue;
        }
        if(unit=="rc"){
            result.cents+=exponent;
            result.exact=false;
            continue;
        }
        if(unit=="inf" || unit=="0" || unit=="-1")
            throw std::runtime_error("SonicWeave file contains a non-positive or non-finite pitch");
        double base=0.;
        if(!explicitBasis){
            if(component>=implicitPrimes.size())throw std::runtime_error(invalidSwi);
            base=implicitPrimes[component++];
        }else if(!unit.empty())base=fraction(unit);
        else if(expanding)base=nextPrime(lastBase);
        if(base<=0 || !std::isfinite(base))throw std::runtime_error(invalidSwi);
        lastBase=base;
        result.cents+=1200.*exponent*std::log2(base);
        constexpr std::uint64_t limit=9007199254740991ull;
        if(std::floor(base)!=base || base>double(limit) || std::floor(exponent)!=exponent || std::abs(exponent)>53)
            result.exact=false;
        if(result.exact){
            auto &factor=exponent>=0?result.numerator:result.denominator;
            for(int n=0;n<int(std::abs(exponent)) && result.exact;++n){
                if(factor>limit/std::uint64_t(base))result.exact=false;
                else factor*=std::uint64_t(base);
            }
        }
    }
    if(!basis.empty())throw std::runtime_error(invalidSwi);
    return result;
}
}

TuningScale parseAnaMarkTun(std::string_view text,std::string_view fallbackName) {
    checkInput(text);
    auto table=[]{
        Keys keys{};
        for(int i=0;i<keyCount;++i)keys[i]=100.*i;
        return keys;
    };
    auto legacy=table(), exact=table();
    Keys functional{};
    initializeEqual(functional,69,440.);
    std::array<int,keyCount> keyMap{};
    std::iota(keyMap.begin(),keyMap.end(),0);
    std::string section,name;
    bool haveLegacy=false,haveExact=false,haveFunctional=false,haveScale=false;
    int highestExact=0, reference=69,loopSize=0;
    double base=midiZeroHz;
    while(!text.empty()){
        const auto line=withoutTunComment(takeLine(text));
        if(line.empty())continue;
        if(line.starts_with('[') && line.ends_with(']')){
            section=lowerAscii(trimmed(line.substr(1,line.size()-2)));
            if(section=="scale begin"){
                if(haveScale)throw std::runtime_error("AnaMark file contains multiple scales");
                haveScale=true;
            }
            haveLegacy|=section=="tuning";haveExact|=section=="exact tuning";
            haveFunctional|=section=="functional tuning";
            continue;
        }
        const auto assignment=line.find('=');
        if(assignment==std::string_view::npos)continue;
        const auto key=lowerAscii(trimmed(line.substr(0,assignment)));
        const auto value=trimmed(line.substr(assignment+1));
        if(section=="info" && key=="name")name=quotedTitle(value);
        if(section=="exact tuning" && key=="basefreq")base=number<double>(value,invalidTun);
        if(section=="mapping" && key=="loopsize"){
            loopSize=number<int>(value,invalidTun);
            if(loopSize<0 || loopSize>keyCount)throw std::runtime_error(invalidTun);
        }
        if(section=="mapping" && (key.starts_with("keyboard ") || key.starts_with("keyboard\t"))){
            const auto note=number<int>(std::string_view(key).substr(9),invalidTun);
            const auto mapped=number<int>(value,invalidTun);
            checkKey(note,invalidTun);checkKey(mapped,invalidTun);
            keyMap[note]=mapped;
        }
        if(section=="functional tuning" && key=="initequal"){
            if(!value.starts_with('(') || !value.ends_with(')'))throw std::runtime_error(invalidTun);
            auto args=value.substr(1,value.size()-2);
            reference=number<int>(takeToken(args,","),invalidTun);
            initializeEqual(functional,reference,number<double>(args,invalidTun));
        }
        if(!key.starts_with("note ") && !key.starts_with("note\t"))continue;
        if(section!="tuning" && section!="exact tuning" && section!="functional tuning")continue;
        const auto note=number<int>(std::string_view(key).substr(5),invalidTun);
        checkKey(note,invalidTun);
        if(section=="tuning")legacy[note]=number<double>(value,invalidTun);
        else if(section=="exact tuning"){
            exact[note]=number<double>(value,invalidTun);
            highestExact=std::max(highestExact,note);
        }else{
            if(value.size()<2 || !value.starts_with('"') || !value.ends_with('"'))throw std::runtime_error(invalidTun);
            applyFormula(functional,note,trimmed(value.substr(1,value.size()-2)),reference);
        }
    }
    auto title=scaleTitle(std::move(name),fallbackName,".tun",true);
    if(title.empty())title="AnaMark tuning";
    if(haveFunctional){
        Keys keys{};
        int mappedReference=69;
        for(int key=0;key<keyCount;++key){
            const auto mapped=loopSize>0?keyMap[key%loopSize]+(key/loopSize)*loopSize:keyMap[key];
            checkKey(mapped,invalidTun);
            keys[key]=functional[mapped];
            if(mapped==reference)mappedReference=key;
        }
        return scaleFromKeys(std::move(title),keys,mappedReference);
    }
    if(!haveExact && !haveLegacy)throw std::runtime_error("AnaMark tuning section missing");
    if(haveExact && highestExact>0 && highestExact<keyCount-1){
        const double period=exact[highestExact];
        for(int key=highestExact;key<keyCount;++key)exact[key]=exact[key-highestExact]+period;
    }
    auto keys=haveExact?exact:legacy;
    const auto frequency=haveExact?base:midiZeroHz;
    for(auto &value:keys)value=frequency*std::exp2(value/1200.);
    return scaleFromKeys(std::move(title),keys,69);
}

TuningScale parseSonicWeaveInterchange(std::string_view text,std::string_view fallbackName) {
    checkInput(text);
    const auto visible=removeSwiComments(text);
    text=visible;
    std::string title;
    bool haveTitle=false, absoluteIntervals=false;
    std::optional<double> unison;
    std::vector<Monzo> intervals;
    while(!text.empty()){
        const auto line=takeLine(text);
        if(line.empty())continue;
        if(!haveTitle){
            if(line.front()!='"' || line.back()!='"')throw std::runtime_error(invalidSwi);
            const auto value=nlohmann::json::parse(line,nullptr,false);
            if(!value.is_string())throw std::runtime_error(invalidSwi);
            title=value.get<std::string>();haveTitle=true;
        }else if(line.starts_with('1') && trimmed(line.substr(1)).starts_with('=')){
            const auto absolute=parseMonzo(trimmed(trimmed(line.substr(1)).substr(1)));
            if(unison || absolute.hzPower==0. || !intervals.empty())throw std::runtime_error(invalidSwi);
            unison=absolute.cents/absolute.hzPower;
        }else{
            const auto interval=parseMonzo(line);
            absoluteIntervals|=interval.hzPower!=0.;
            intervals.push_back(interval);
            if(intervals.size()>maxTuningDegrees)throw std::runtime_error(invalidSwi);
        }
    }
    title=scaleTitle(std::move(title),fallbackName,".swi",false);
    if(title.empty())title="SonicWeave scale";
    TuningScale result{"scala",std::move(title)};
    const auto defaultRoot=1200.*std::log2(standardHz(60));
    const auto root=unison.value_or(defaultRoot);
    if(unison || absoluteIntervals){
        KeyboardMapping mapping;
        mapping.referenceKey=60;
        mapping.referenceHz=std::exp2(root/1200.);
        validateKeyboardMapping(mapping);
        result.rootCents=root-1200.*std::log2(440.);
        result.keyboardMapping=std::move(mapping);
    }
    for(const auto &interval:intervals){
        if(interval.hzPower!=0.)result.intervals.push_back(centsText(interval.cents/interval.hzPower-root));
        else if(interval.exact){
            const auto divisor=std::gcd(interval.numerator,interval.denominator);
            result.intervals.push_back(std::to_string(interval.numerator/divisor)+"/"+
                                       std::to_string(interval.denominator/divisor));
        }else result.intervals.push_back(centsText(interval.cents));
    }
    scaleCents(result);
    if(result.keyboardMapping)mappedKeyFrequencies(result);
    return result;
}
}
