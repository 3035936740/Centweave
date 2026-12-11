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
inline int tuningRatioLimit(TuningRatio ratio) {
    int largest=2;
    for (auto n : {ratio.numerator,ratio.denominator}) {
        for (int prime : tuningPrimes()) {
            if (std::uint64_t(prime)*prime>n) break;
            while (n%prime==0) {largest=std::max(largest,prime);n/=prime;}
        }
        if (n>maxRatioPresetPrime) return maxRatioPresetPrime+1;
        largest=std::max(largest,int(n));
    }
    return largest;
}
}
