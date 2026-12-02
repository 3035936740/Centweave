// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BeatMath.h"
#include <numeric>

namespace cw {
struct ExactBeatDifference {
    std::int64_t whole=0,numerator=0,denominator=1;
};
inline ExactBeatDifference beatDifference(const Beat &left,const Beat &right,unsigned rightCount=1){
    const auto valid=[](const Beat &beat){
        return beat.numerator>=0 && beat.numerator<=1000000000000LL &&
               beat.denominator>0 && beat.denominator<=1000000000LL;
    };
    if(!valid(left) || !valid(right))throw std::invalid_argument("Invalid Clip musical time");
    const auto scaledRight=right.numerator*std::int64_t(rightCount);
    const auto gcd=std::gcd(left.denominator,right.denominator);
    const auto leftScale=right.denominator/gcd,rightScale=left.denominator/gcd;
    const auto denominator=left.denominator*leftScale;
    auto remainder=(left.numerator%left.denominator)*leftScale-(scaledRight%right.denominator)*rightScale;
    auto whole=left.numerator/left.denominator-scaledRight/right.denominator;
    if(remainder<0){--whole;remainder+=denominator;}
    return {whole,remainder,denominator};
}
inline bool beatDifferenceLess(ExactBeatDifference left,ExactBeatDifference right){
    if(left.whole!=right.whole)return left.whole<right.whole;
    // Compare fractions by continued division, avoiding cross-products of
    // the two common denominators, which can each be as large as 1e18.
    bool inverted=false;
    for(;;){
        const auto l=left.numerator/left.denominator,r=right.numerator/right.denominator;
        if(l!=r)return inverted?l>r:l<r;
        const auto lr=left.numerator%left.denominator,rr=right.numerator%right.denominator;
        if(!lr || !rr)return inverted?(lr>rr):(lr<rr);
        left={0,left.denominator,lr};right={0,right.denominator,rr};inverted=!inverted;
    }
}

inline ExactBeatDifference clipSourceWindow(const Clip &clip,unsigned cycle=0){
    const auto &period=clip.repeat?clip.loopLength:clip.length;
    const auto maximum=beatDifference(period,Beat{});
    const auto remaining=beatDifference(clip.length,period,cycle);
    return beatDifferenceLess(remaining,maximum)?remaining:maximum;
}
inline std::optional<Beat> exactClipSourceEnd(const Clip &clip,unsigned cycle){
    const auto window=clipSourceWindow(clip,cycle);
    const auto divisor=std::gcd(window.numerator,window.denominator);
    const auto denominator=window.denominator/divisor;
    if(denominator>1000000000LL || window.whole<0 || window.whole>1000000000000LL/denominator)return {};
    try{
        const Beat duration(window.whole*denominator+window.numerator/divisor,denominator);
        return combineBeat(clip.sourceOffset,duration,1);
    }catch(const std::invalid_argument &){
        return {};
    }
}
}
