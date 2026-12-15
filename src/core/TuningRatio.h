// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string_view>
#include <vector>

namespace cw {
struct TuningRatio {
    std::uint64_t numerator, denominator;
    double value() const { return double(numerator)/double(denominator); }
    bool operator==(const TuningRatio &) const = default;
};

inline std::optional<TuningRatio> parseTuningRatio(std::string_view token) {
    const auto integer=[](std::string_view part) -> std::uint64_t {
        std::uint64_t value=0;
        const auto [end,error]=std::from_chars(part.data(),part.data()+part.size(),value);
        return error==std::errc{} && end==part.data()+part.size() ? value : 0;
    };
    const auto slash=token.find('/');
    const auto n=integer(token.substr(0,slash)), d=slash==token.npos ? 1 : integer(token.substr(slash+1));
    if (!n || !d) return {};
    const auto gcd=std::gcd(n,d);
    return TuningRatio{n/gcd,d/gcd};
}

inline double tenneyHeight(TuningRatio reduced) {
    return std::log2(double(reduced.numerator))+std::log2(double(reduced.denominator));
}
inline constexpr int maxRatioPresetPrime=8191;
inline std::optional<TuningRatio> parseTuningPeriod(std::string_view token) {
    if (token.starts_with("1200.") && token.find_first_not_of('0',5)==token.npos) return TuningRatio{2,1};
    return parseTuningRatio(token);
}
inline bool isTuningPrime(int value) {
    if (value<2) return false;
    for (int d=2;d<=value/d;++d) if (value%d==0) return false;
    return true;
}
inline const std::vector<int> &tuningPrimes() {
    static const auto primes=[] {
        std::vector<int> result;
        for (int i=2;i<=maxRatioPresetPrime;++i) if (isTuningPrime(i)) result.push_back(i);
        return result;
    }();
    return primes;
}
// Factor only within the same prime table used by JI generation. A missing
// prime is an unsupported basis, not a zero exponent or an approximate pitch.
template<class Visit>
bool visitTuningFactors(std::uint64_t n,Visit visit) {
    if (!n) return false;
    for (int prime:tuningPrimes()) {
        if (std::uint64_t(prime)*prime>n) break;
        if (n%prime) continue;
        int exponent=0;
        do {++exponent;n/=prime;} while (n%prime==0);
        if (!visit(prime,exponent)) return false;
    }
    return n==1 || (n<=maxRatioPresetPrime && visit(int(n),1));
}
inline int tuningRatioLimit(TuningRatio ratio) {
    int largest=2;
    const auto track=[&](int prime,int){largest=std::max(largest,prime);return true;};
    return visitTuningFactors(ratio.numerator,track) && visitTuningFactors(ratio.denominator,track)
        ? largest : maxRatioPresetPrime+1;
}
}
