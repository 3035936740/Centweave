// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/TuningRatio.h"
#include <limits>
#include <map>
#include <span>

namespace cw {
// Sparse prime coordinates for exact positive rational intervals. Fractional
// exponents and Hz dimensions remain in the SonicWeave reader.
using PrimeMonzo=std::map<int,int>;

inline std::optional<PrimeMonzo> tuningMonzo(TuningRatio ratio) {
    PrimeMonzo result;
    if (!visitTuningFactors(ratio.numerator,[&](int p,int e){result[p]=e;return true;}) ||
        !visitTuningFactors(ratio.denominator,[&](int p,int e){
            if ((result[p]-=e)==0) result.erase(p);
            return true;
        }))return {};
    return result;
}

// Addition multiplies ratios. Subtraction divides them, including 1 / r.
inline std::optional<PrimeMonzo> combineMonzos(PrimeMonzo a,const PrimeMonzo &b,bool subtract=false) {
    for (const auto &[p,e]:b) {
        const auto sum=std::int64_t(a[p])+(subtract?-std::int64_t(e):e);
        if (sum<std::numeric_limits<int>::min() || sum>std::numeric_limits<int>::max())return {};
        if (sum) a[p]=int(sum);
        else a.erase(p);
    }
    return a;
}

inline std::optional<TuningRatio> monzoRatio(const PrimeMonzo &m) {
    TuningRatio result{1,1};
    for (const auto &[p,e]:m) {
        if (p>maxRatioPresetPrime || !isTuningPrime(p))return {};
        auto &factor=e<0?result.denominator:result.numerator;
        for (auto i=std::abs(std::int64_t(e));i>0;--i) {
            if (factor>std::numeric_limits<std::uint64_t>::max()/p)return {};
            factor*=p;
        }
    }
    return result;
}

inline std::optional<std::vector<int>> monzoCoordinates(const PrimeMonzo &m,std::span<const int> primes) {
    std::vector<int> result;
    result.reserve(primes.size());
    std::size_t found=0;
    int previous=1;
    for (int p:primes) {
        if (p<=previous || p>maxRatioPresetPrime || !isTuningPrime(p))return {};
        const auto it=m.find(p);
        if (it!=m.end())++found;
        result.push_back(it==m.end()?0:it->second);
        previous=p;
    }
    if (found!=m.size())return {};
    return result;
}

// An interval belongs to the kernel of a mapping iff each row maps it to zero.
inline std::optional<std::int64_t> mapMonzo(std::span<const int> exponents,std::span<const int> val) {
    if (exponents.size()!=val.size())return {};
    std::int64_t sum=0;
    for (std::size_t i=0;i<val.size();++i) {
        const auto term=std::int64_t(exponents[i])*val[i];
        if ((term>0 && sum>std::numeric_limits<std::int64_t>::max()-term) ||
            (term<0 && sum<std::numeric_limits<std::int64_t>::min()-term))return {};
        sum+=term;
    }
    return sum;
}
}
