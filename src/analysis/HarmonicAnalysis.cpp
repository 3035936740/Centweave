// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/HarmonicAnalysis.h"
#include "analysis/Spectrum.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <stdexcept>
namespace cw {
void validateHarmonicSettings(const HarmonicSettings &s){
    if(!std::isfinite(s.minimumHz) || !std::isfinite(s.maximumHz) || s.minimumHz<=0 || s.maximumHz<=s.minimumHz || s.maximumHz>1e6 || !std::isfinite(s.toleranceCents) || s.toleranceCents<1 || s.toleranceCents>100 || !std::isfinite(s.minimumSnrDb) || s.minimumSnrDb<0 || s.minimumSnrDb>60 || s.maximumGroups<1 || s.maximumGroups>16 || s.maximumPartial<2 || s.maximumPartial>32 || s.minimumMatches<2 || s.minimumMatches>s.maximumPartial)
        throw std::invalid_argument("Invalid harmonic analysis settings");
}
HarmonicAnalysis analyzeHarmonics(const std::vector<SpectralPeak> &peaks,const HarmonicSettings &s,double floor){
    validateHarmonicSettings(s);
    if(peaks.size()>128 || !std::isfinite(floor))throw std::invalid_argument("Invalid harmonic analysis peaks or noise floor");
    for(const auto &p:peaks)if(!std::isfinite(p.hz) || p.hz<=0 || !std::isfinite(p.db) || p.db>100)throw std::invalid_argument("Invalid harmonic peak");
    HarmonicAnalysis result;result.noiseFloorDb=floor;
    std::vector<bool> used(peaks.size());
    std::vector<double> peakLog;for(const auto &p:peaks)peakLog.push_back(std::log2(p.hz));
    std::array<double,33> orderLog{};for(unsigned n=1;n<orderLog.size();++n)orderLog[n]=std::log2(double(n));
    double loudest=-180;for(const auto &p:peaks)loudest=std::max(loudest,p.db);
    auto eligible=[&](std::size_t i){return !used[i] && peaks[i].db>=floor+s.minimumSnrDb;};
    auto match=[&](double hz){
        HarmonicGroup g;g.hz=hz;
        const auto rootLog=std::log2(hz);std::array<std::size_t,33> chosen;chosen.fill(peaks.size());std::array<double,33> errors{};
        for(std::size_t i=0;i<peaks.size();++i)if(eligible(i)){
            const auto ratio=peaks[i].hz/hz;if(ratio<.5 || ratio>=s.maximumPartial+.5)continue;
            const auto n=unsigned(ratio+.5);if(!n)continue;
            const auto error=1200*(peakLog[i]-rootLog-orderLog[n]);if(std::abs(error)>s.toleranceCents)continue;
            if(chosen[n]==peaks.size() || std::abs(error)<std::abs(errors[n]) || (std::abs(error)==std::abs(errors[n]) && peaks[i].db>peaks[chosen[n]].db)){chosen[n]=i;errors[n]=error;}
        }
        for(unsigned n=1;n<=unsigned(s.maximumPartial);++n)if(chosen[n]<peaks.size())g.partials.push_back({chosen[n],n,errors[n]});
        return g;
    };
    for(int family=0;family<s.maximumGroups;++family){
        HarmonicGroup best;double bestScore=0;
        for(std::size_t i=0;i<peaks.size();++i)if(eligible(i))for(int divisor=1;divisor<=s.maximumPartial;++divisor){
            const auto hz=peaks[i].hz/divisor;if(hz<s.minimumHz || hz>s.maximumHz)continue;
            auto g=match(hz);if(g.partials.size()<std::size_t(s.minimumMatches))continue;
            unsigned common=0;double weight=0,logSum=0,score=0;
            for(const auto &p:g.partials){common=std::gcd(common,p.number);const auto w=std::pow(10.,(peaks[p.peak].db-loudest)/20)/std::sqrt(double(p.number));weight+=w;logSum+=w*std::log2(peaks[p.peak].hz/p.number);score+=w;}
            // Reject an artificial lower octave supported only by even (or
            // otherwise common-factor) harmonic numbers.
            if(common!=1 || weight<=0)continue;
            const auto refined=std::exp2(logSum/weight);if(refined<s.minimumHz || refined>s.maximumHz)continue;
            g=match(refined);if(g.partials.size()<std::size_t(s.minimumMatches))continue;
            common=0;score=0;for(const auto &p:g.partials){common=std::gcd(common,p.number);score+=std::pow(10.,(peaks[p.peak].db-loudest)/20);}if(common!=1)continue;
            g.observedFundamental=g.partials.front().number==1;g.confirmed=true;
            score*=std::sqrt(double(g.partials.size()))*(.75+.25*double(g.partials.size())/g.partials.back().number);
            if(!g.observedFundamental)score*=.95;
            if(score>bestScore || (score==bestScore && g.hz>best.hz)){bestScore=score;best=std::move(g);}
        }
        if(best.partials.empty())break;
        for(const auto &p:best.partials)used[p.peak]=true;
        result.groups.push_back(std::move(best));
    }
    // A resolved isolated sinusoid has an observed pitch, but no evidence for
    // a harmonic family. Keep that distinction visible to the user.
    std::vector<std::size_t> remaining;for(std::size_t i=0;i<peaks.size();++i)if(eligible(i) && peaks[i].hz>=s.minimumHz && peaks[i].hz<=s.maximumHz)remaining.push_back(i);
    std::stable_sort(remaining.begin(),remaining.end(),[&](auto a,auto b){return peaks[a].db>peaks[b].db;});
    for(auto i:remaining)if(result.groups.size()<std::size_t(s.maximumGroups)){result.groups.push_back({peaks[i].hz,true,false,{{i,1,0}}});used[i]=true;}
    std::sort(result.groups.begin(),result.groups.end(),[](const auto &a,const auto &b){return a.hz<b.hz;});
    for(std::size_t i=0;i<peaks.size();++i)if(!used[i])result.residual.push_back(i);
    return result;
}
}
