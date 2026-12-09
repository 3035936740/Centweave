// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace cw {

struct EdoIntervalMapping {
    std::string_view ratio;
    std::int64_t tactical, strategic;
};

struct EdoCompatibility {
    std::array<EdoIntervalMapping,11> intervals;
    std::array<EdoIntervalMapping,6> septimalIntervals;
    unsigned matches=0;
    bool usable=false;
    unsigned septimalMatches=0;
    constexpr bool passesBoth() const {return usable && septimalMatches==septimalIntervals.size();}
};

namespace edo_detail {
// The three base-10^9 limbs encode log2(ratio) to 27 fractional digits.
// Integer products preserve near-half-step decisions even for large int EDOs.
using Logarithm=std::array<std::uint64_t,3>;
constexpr std::int64_t roundedSteps(int edo,Logarithm log) {
    constexpr std::uint64_t base=1000000000;
    const auto divisions=std::uint64_t(edo);
    const auto low=divisions*log[2];
    const auto middle=divisions*log[1]+low/base;
    const auto high=divisions*log[0]+middle/base;
    return std::int64_t((high+base/2)/base);
}
struct Interval {
    std::string_view ratio;
    int octaves, threes, fives;
    Logarithm logarithm;
    int sevens=0;
};
inline constexpr Interval intervals[]{
    {"16/15", 4,-1,-1,{ 93109404,391481470,675941626}},
    {"9/8",  -3, 2, 0,{169925001,442312362,907477887}},
    {"6/5",   1, 1,-1,{263034405,833793833,583419514}},
    {"5/4",  -2, 0, 1,{321928094,887362347,870319429}},
    {"4/3",   2,-1, 0,{415037499,278843818,546261056}},
    {"45/32",-5, 2, 1,{491853096,329674710,777797317}},
    {"3/2",  -1, 1, 0,{584962500,721156181,453738943}},
    {"8/5",   3, 0,-1,{678071905,112637652,129680570}},
    {"5/3",   0,-1, 1,{736965594,166206166,416580485}},
    {"9/5",   0, 2,-1,{847996906,554950015, 37158458}},
    {"15/8", -3, 1, 1,{906890595,608518529,324058373}},
};
// The six intervals involving 7 in the octave-reduced 7-odd-limit diamond.
inline constexpr Interval septimalIntervals[]{
    {"8/7",   3, 0, 0,{192645077,942395892,558030683},-1},
    {"7/6",  -1,-1, 0,{222392421,336447925,988230373}, 1},
    {"7/5",   0, 0,-1,{485426827,170241759,571649888}, 1},
    {"10/7",  1, 0, 1,{514573172,829758240,428350112},-1},
    {"12/7",  2, 1, 0,{777607578,663552074, 11769627},-1},
    {"7/4",  -2, 0, 0,{807354922, 57604107,441969317}, 1},
};
}

constexpr EdoCompatibility checkEdoCompatibility(int edo) {
    EdoCompatibility result{};
    if(edo<=0)return result;
    const auto three=edo_detail::roundedSteps(edo,{1584962500,721156181,453738943});
    const auto five=edo_detail::roundedSteps(edo,{2321928094,887362347,870319429});
    const auto seven=edo_detail::roundedSteps(edo,{2807354922,57604107,441969317});
    const auto map=[&](const edo_detail::Interval &interval){
        const auto tactical=edo_detail::roundedSteps(edo,interval.logarithm);
        const auto strategic=std::int64_t(edo)*interval.octaves+three*interval.threes+five*interval.fives+seven*interval.sevens;
        return EdoIntervalMapping{interval.ratio,tactical,strategic};
    };
    for(std::size_t i=0;i<result.intervals.size();++i){
        const auto mapping=result.intervals[i]=map(edo_detail::intervals[i]);
        result.matches+=mapping.tactical==mapping.strategic;
    }
    for(std::size_t i=0;i<result.septimalIntervals.size();++i){
        const auto mapping=result.septimalIntervals[i]=map(edo_detail::septimalIntervals[i]);
        result.septimalMatches+=mapping.tactical==mapping.strategic;
    }
    result.usable=edo!=7 && result.matches==result.intervals.size();
    return result;
}

} // namespace cw
