// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Subgroup.h"
#include "core/WartNotation.h"
#include <array>
#include <stdexcept>

namespace cw {
namespace {
[[noreturn]] void fail(const std::string &message){throw std::invalid_argument(message);}
constexpr std::string_view spaces=" \t\r\n";
using I=std::int64_t;
constexpr I bound=std::numeric_limits<I>::max();
I multiply(I x,I y) {
    if(x && std::abs(y)>bound/std::abs(x))fail("Subgroup coefficients overflow.");
    return x*y;
}
I plus(I x,I y) {
    if((y>0 && x>bound-y) || (y<0 && x< -bound-y))fail("Subgroup coefficients overflow.");
    return x+y;
}
std::uint64_t positive(std::string_view s) {
    if(s.empty())fail("Empty subgroup column.");
    std::uint64_t n=0;
    const auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),n);
    if(error!=std::errc{} || end!=s.data()+s.size() || !n)fail("Enter a subgroup such as 2.3.25.7.13/11.");
    return n;
}
TuningRatio element(std::string_view s) {
    const auto op=s.find_first_of("/^");
    auto n=positive(trimBasis(s.substr(0,op)));
    if(op==s.npos)return {n,1};
    const auto d=positive(trimBasis(s.substr(op+1)));
    if(s[op]=='/'){
        const auto g=std::gcd(n,d);
        return {n/g,d/g};
    }
    if(d>63)fail("Subgroup power out of range.");
    const auto base=n;
    for(std::uint64_t i=1;i<d;++i) {
        if(n>UINT64_MAX/base)fail("Subgroup power out of range.");
        n*=base;
    }
    return {n,1};
}
}
std::string_view trimBasis(std::string_view s) {
    const auto i=s.find_first_not_of(spaces);
    return i==s.npos?std::string_view{}:s.substr(i,s.find_last_not_of(spaces)-i+1);
}
std::string defaultSubgroup(std::size_t width) {
    if(!width || width>128)fail("Invalid number of subgroup columns.");
    std::string text;
    for(std::size_t i=0;i<width;++i) {
        if(i)text+='.';
        text+=std::to_string(tuningPrimes()[i]);
    }
    return text;
}
// Fraction-free column elimination. Positive keys are primes, negative
// keys track the input columns and key 0 tracks the target multiplier.
// Every elimination scales the whole augmented vector, including key 0.
void RationalBasis::reduce(Row &v) const {
    for(const auto &pivot:pivots_) {
        const auto [p,k]=*pivot.rbegin();
        const auto found=v.find(p);
        if(found==v.end())continue;
        const I g=std::gcd(k,found->second),a=k/g,b=found->second/g;
        if(a!=1)for(auto &[_,c]:v)c=multiply(c,a);
        for(auto [i,c]:pivot) {
            auto &x=v[i];
            x=plus(x,multiply(-b,c));
            if(!x)v.erase(i);
        }
        I common=0;
        for(auto [_,c]:v)common=std::gcd(common,c);
        if(common>1)for(auto &[_,c]:v)c/=common;
    }
}
RationalBasis::RationalBasis(std::string_view s) {
    s=trimBasis(s);
    if(s.size()>2048 || s.empty())fail("Enter a subgroup such as 2.3.25.7.13/11.");
    // Keep the separators accepted by older interval-space presets.
    std::string normalized;
    if(s.find_first_of(";，")!=s.npos) {
        normalized=s;
        std::ranges::replace(normalized,';',',');
        for(auto i=normalized.find("，");i!=normalized.npos;i=normalized.find("，",i+1))
            normalized.replace(i,std::string_view("，").size(),",");
        s=normalized;
    }
    while(!s.empty()) {
        if(names.size()>=128)fail("Too many mapping columns.");
        const auto split=s.find_first_of("., \t\r\n");
        const auto r=element(s.substr(0,split));
        const auto name=std::to_string(r.numerator)+(r.denominator==1?"":"/"+std::to_string(r.denominator));
        const auto m=tuningMonzo(r);
        if(!m)fail("Unsupported prime in subgroup: "+name);
        Row v(m->begin(),m->end());
        v[-int(names.size()+1)]=1;
        reduce(v);
        if(v.rbegin()->first<=0) {
            std::string explanation=name;
            for(auto [i,c]:v)if(i<0 && -i<=int(names.size()) && c)explanation+=" · "+names[-i-1];
            fail("Dependent subgroup basis: "+explanation);
        }
        pivots_.push_back(std::move(v));
        for(auto [p,_]:*m)primes.push_back(p);
        if(r.denominator!=1 || m->size()!=1 || m->begin()->second!=1 ||
           (!ratios.empty() && ratios.back().numerator>=r.numerator))standard=false;
        if(!text.empty())text+='.';
        text+=name;
        names.push_back(name);ratios.push_back(r);columns.push_back(*m);
        if(split==s.npos)break;
        s=trimBasis(s.substr(split));
        if(!s.empty() && (s.front()=='.' || s.front()==',')) {
            s=trimBasis(s.substr(1));
            if(s.empty())fail("Empty subgroup column.");
        }
    }
    if(text.size()>2048)fail("Too many mapping columns.");
    std::ranges::sort(primes);
    primes.erase(std::unique(primes.begin(),primes.end()),primes.end());
}
std::shared_ptr<const RationalBasis> RationalBasis::parse(std::string_view s) {
    // Candidate searches and UI previews reuse the same short list of bases.
    thread_local std::array<std::shared_ptr<const RationalBasis>,8> cache;
    thread_local unsigned next=0;
    for(auto &item:cache)if(item && item->text==s)return item;
    auto item=std::shared_ptr<const RationalBasis>(new RationalBasis(s));
    cache[next++%cache.size()]=item;
    return item;
}
std::optional<std::vector<int>> RationalBasis::coordinates(const PrimeMonzo &m) const {
    if(standard)return monzoCoordinates(m,primes);
    Row v{{0,1}};
    for(auto [p,e]:m)if(e) {
        if(!std::ranges::binary_search(primes,p))return {};
        v[p]=e;
    }
    reduce(v);
    if(v.rbegin()->first!=0)return {};
    const auto d=v.at(0);
    std::vector<int> out(columns.size());
    for(auto [i,c]:v)if(i<0) {
        if(c%d || -c/d<INT32_MIN || -c/d>INT32_MAX)return {};
        out[-i-1]=int(-c/d);
    }
    return out;
}
std::optional<PrimeMonzo> RationalBasis::expand(std::span<const int> x) const {
    if(x.size()!=columns.size())return {};
    Row m;
    for(std::size_t i=0;i<x.size();++i)for(auto [p,e]:columns[i])m[p]+=I(x[i])*e;
    PrimeMonzo out;
    for(auto [p,e]:m)if(e) {
        if(e<INT32_MIN || e>INT32_MAX)return {};
        out[p]=int(e);
    }
    return out;
}
std::vector<int> RationalBasis::val(int n,std::string_view wart,std::span<const int> counts) const {
    std::vector<int> w(columns.size());
    if(n<1 || n>1000000 || (!counts.empty() && counts.size()!=w.size()))fail("Invalid subgroup Val.");
    if(!wart.empty()) {
        const auto parsed=parseWart(wart);
        if(!parsed || parsed->divisions!=n)fail("The Wart must match the number of octave divisions.");
        for(char c:wart)if(c>='a' && c<='z') {
            const auto it=std::ranges::find(ratios,TuningRatio{unsigned(wartPrimes[c-'a']),1});
            if(it==ratios.end())fail("Wart column outside the selected basis.");
            ++w[it-ratios.begin()];
        }
    }
    std::vector<int> row;
    for(std::size_t i=0;i<w.size();++i) {
        const int count=counts.empty()?0:counts[i];
        if(count<0 || count>128 || (count && w[i]))fail("Invalid subgroup Wart count.");
        const double exact=n*std::log2(ratios[i].value());
        const int nearest=int(std::round(exact)),k=count+w[i];
        row.push_back(nearest+(exact>=nearest?1:-1)*(k%2?(k+1)/2:-k/2));
    }
    return row;
}
std::vector<int> RationalBasis::rebind(const RationalBasis &old,std::span<const int> values,std::vector<int> out) const {
    if(out.size()!=names.size() || values.size()!=old.names.size())fail("Invalid number of subgroup columns.");
    for(std::size_t i=0;i<names.size();++i) {
        const auto at=std::ranges::find(old.names,names[i]);
        if(at!=old.names.end())out[i]=values[at-old.names.begin()];
    }
    return out;
}
// Octave followed by the first two non-octave axes folded to [1,2).
std::array<int,3> subgroupAxes(const RationalBasis &b,std::span<const int> row,std::string *labels) {
    const auto oct=std::ranges::find(b.names,"2");
    if(oct==b.names.end() || row.size()!=b.names.size() || row.size()<3)
        fail("The lattice needs 2 and two other basis elements.");
    const int n=row[oct-b.names.begin()];
    if(n<=0 || n>1000000)fail("Invalid subgroup Val.");
    std::array<int,3> axes{n};
    std::size_t j=1;
    for(std::size_t i=0;i<row.size() && j<3;++i) {
        if(b.names[i]=="2")continue;
        auto [num,den]=b.ratios[i];
        int shift=0;
        while(num/den>=2) {++shift;den*=2;}
        while(num<den) {
            --shift;
            if(!(den%2))den/=2;
            else if(num<=UINT64_MAX/2)num*=2;
            else {num=0;break;}
        }
        axes[j++]=row[i]-n*shift;
        if(labels) {
            const auto g=std::gcd(num,den);
            if(j>2)*labels+="   ";
            *labels+=num?std::to_string(num/g)+"/"+std::to_string(den/g):b.names[i];
        }
    }
    return axes;
}
} // namespace cw
