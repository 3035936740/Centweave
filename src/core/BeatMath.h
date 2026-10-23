// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <limits>
#include <numeric>
namespace cw {
inline Beat combineBeat(const Beat &a,const Beat &b,int sign) {
    if(sign!=1 && sign!=-1) throw std::invalid_argument("Invalid musical time operation");
    if(a.denominator<=0 || b.denominator<=0) throw std::invalid_argument("Invalid musical time operation");
    const auto divisor=std::gcd(a.denominator,b.denominator);
    auto multiply=[](std::int64_t n,std::int64_t factor) {
        if(n>std::numeric_limits<std::int64_t>::max()/factor || n<std::numeric_limits<std::int64_t>::min()/factor)
            throw std::invalid_argument("Musical time exceeds precision limits");
        return n*factor;
    };
    auto left=multiply(a.numerator,b.denominator/divisor),right=multiply(b.numerator,a.denominator/divisor);
    if(right==std::numeric_limits<std::int64_t>::min()) throw std::invalid_argument("Musical time exceeds precision limits");
    right*=sign;
    if((right>0 && left>std::numeric_limits<std::int64_t>::max()-right) ||
       (right<0 && left<std::numeric_limits<std::int64_t>::min()-right))
        throw std::invalid_argument("Musical time exceeds precision limits");
    auto n=left+right,d=multiply(a.denominator,b.denominator/divisor);
    if(n==std::numeric_limits<std::int64_t>::min()) throw std::invalid_argument("Musical time exceeds precision limits");
    auto g=std::gcd(n,d);
    return Beat(n/g,d/g);
}
inline Beat scaleBeat(const Beat &time,const Beat &factor) {
    if(time.numerator<0 || time.denominator<=0 || factor.numerator<=0 || factor.numerator>1024 || factor.denominator<=0 || factor.denominator>1024)
        throw std::invalid_argument("Invalid musical time scale");
    // Validate public Beat fields before multiplying; cross-cancellation keeps intermediates bounded.
    const Beat value(time.numerator,time.denominator);
    const auto g1=std::gcd(value.numerator,factor.denominator),g2=std::gcd(factor.numerator,value.denominator);
    return Beat((value.numerator/g1)*(factor.numerator/g2),(value.denominator/g2)*(factor.denominator/g1));
}

}
