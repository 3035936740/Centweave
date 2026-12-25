// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/PluginPitchTest.h"
#include "plugins/PluginPitchAdjustment.h"

namespace cw::pitchTest {

// The held bends stay on the original MIDI key. Fresh attacks use less
// than 50 cents to avoid the tie between two adjacent keys.
inline constexpr std::array offsets{50.,-50.,25.,-25.,25.,-25.};
inline constexpr std::array probeKeys{69,64};
struct BendProbe {
    double centreHz=0;
    std::array<std::optional<double>,offsets.size()> cents;
};
enum class ResponseKind { Inconclusive, Matched, Unresponsive, OnsetOnly, Inconsistent, Scaled };
struct BendResponse {
    std::array<BendProbe,probeKeys.size()> probes;
    ResponseKind kind=ResponseKind::Inconclusive;
    double up=1,down=1;
    bool matched() const noexcept {return kind==ResponseKind::Matched;}
    std::optional<double> mean(std::size_t offset) const {
        double sum=0;
        for(const auto &probe:probes) {
            if(!probe.cents.at(offset))return {};
            sum+=*probe.cents[offset];
        }
        return sum/probes.size();
    }
    // Some receivers lose nearly the same number of cents on either
    // side of the wheel centre. Only propose a trial for a repeatable
    // loss at both magnitudes, keys and attack types.
    double centreLoss() const {
        if(!matched())return 0;
        double minimum=2,maximum=0,total=0;
        for(std::size_t i=0;i<offsets.size();++i) {
            const auto actual=mean(i);
            if(!actual)return 0;
            const double error=std::abs(offsets[i])-std::abs(*actual);
            if(error<.4 || error>1.75)return 0;
            for(const auto &probe:probes)
                if(std::abs(*probe.cents[i]-*actual)>.12)return 0;
            minimum=std::min(minimum,error);
            maximum=std::max(maximum,error);
            // Give the repeated 25-cent measurement half weight each.
            total+=error*(i<2?.25:.125);
        }
        return maximum-minimum<=.5 && total>=.65 ? total : 0;
    }
    // A small gain error can sit inside the normal drift tolerance. Fit each
    // direction through zero, with equal weight for each key and magnitude.
    // Keep this a trial only: an exact centre, a fixed dead zone, or a
    // disagreement between attacks and held bends must not induce a trim.
    std::array<double,2> fineScales() const {
        std::array<double,2> scale{1.,1.};
        if(!matched())return scale;
        for(unsigned side=0;side<2;++side){
            double ratio=0;
            for(const auto &probe:probes)
                for(unsigned i=side;i<offsets.size();i+=2)
                    ratio+=probe.cents[i].value_or(0)/offsets[i]*(i<2?.5:.25)/probes.size();
            if(!(std::abs(ratio-1)>=.012 && std::abs(ratio-1)<=.035))continue;
            bool consistent=true;
            for(const auto &probe:probes)
                for(unsigned i=side;i<offsets.size();i+=2)
                    consistent&=std::abs(probe.cents[i].value_or(0)-offsets[i]*ratio)<=.09;
            if(consistent)scale[side]=1./ratio;
        }
        return scale;
    }
    void classify() {
        up=down=1;
        kind=ResponseKind::Inconclusive;
        bool silentBend=true,heldMatch=true,attacksMatch=true;
        // Allow small unavoidable wheel quantization and oscillator drift.
        constexpr double tolerance=1.75;
        std::array<double,2> ratios{};
        for(const auto &probe:probes) {
            if(!(probe.centreHz>0 && std::isfinite(probe.centreHz)))return;
            for(std::size_t i=0;i<offsets.size();++i) {
                if(!probe.cents[i] || !std::isfinite(*probe.cents[i]))return;
                const double actual=*probe.cents[i];
                const bool close=std::abs(actual-offsets[i])<=tolerance;
                if(i<4)heldMatch&=close;
                else attacksMatch&=close;
                silentBend&=std::abs(actual)<=tolerance;
                if(i<2)ratios[i]+=actual/offsets[i]/probes.size();
            }
        }
        if(heldMatch && attacksMatch){kind=ResponseKind::Matched;return;}
        if(attacksMatch && !heldMatch){kind=ResponseKind::OnsetOnly;return;}

        // A correction is safe only for a consistent slope, including the
        // second key and the independent note-on paths. Never fit an offset.
        // A fixed +/-1 st receiver on a +/-48 st MPE route only moves
        // 1.04 cents for a 50-cent probe. Require matching signs and slopes
        // at both magnitudes before treating a tiny response as a real bend.
        kind=silentBend?ResponseKind::Unresponsive:ResponseKind::Inconsistent;
        for(double ratio:ratios)if(!(ratio>=1./96 && ratio<=96))return;
        for(const auto &probe:probes)
            for(std::size_t i=0;i<offsets.size();++i) {
                const double expected=offsets[i]*ratios[i%2];
                if(*probe.cents[i]*offsets[i]<=0 ||
                   std::abs(*probe.cents[i]-expected)>std::min(tolerance,std::abs(expected)*.12))return;
            }
        const auto correction=[](double ratio) {
            if(std::abs(ratio-1)<.035)return 1.;
            // Avoid imprinting measurement noise on common integer range ratios.
            const double nearest=ratio>=1?std::round(ratio):1./std::round(1./ratio);
            return std::abs(nearest/ratio-1)<.004 ? 1./nearest : 1./ratio;
        };
        up=correction(ratios[0]);
        down=correction(ratios[1]);
        if(up!=1 || down!=1)kind=ResponseKind::Scaled;
    }
};

inline double measureProbe(Renderer &renderer,double hz,double cents,bool held) {
    const std::array target{hz*std::exp2(cents/1200)};
    std::array<Reading,1> readings{{{"",target[0]}}};
    const auto &sound=held ? renderer.capture(std::array{hz},0,false,target,true) :
                             renderer.capture(target,0,false,{},true);
    measure(sound,readings,renderer.accepted);
    return readings[0].status==Reading::Status::Measured ? readings[0].measuredHz : 0.;
}

inline bool verifiesSmallBends(IInstrument &receiver,const BendResponse &control,Progress &progress) {
    Renderer renderer(receiver,&progress.cancel);
    // Use out-of-sample intervals from a just major triad, including the
    // small difference between a pure fifth and seven equal semitones.
    const double fifth=1200*std::log2(1.5)-700;
    const double third=1200*std::log2(1.25)-400;
    for(std::size_t i=0;i<probeKeys.size();++i) {
        for(double cents:{fifth,-fifth,third,-third}) {
            const auto hz=measureProbe(renderer,standardHz(probeKeys[i]),cents,i==0);
            if(!(hz>0 && std::abs(1200*std::log2(hz/control.probes[i].centreHz)-cents)<.45))return false;
        }
    }
    return true;
}

inline BendResponse probeResponse(IInstrument &receiver,Progress &progress) {
    Renderer renderer(receiver,&progress.cancel);
    BendResponse response;
    for(std::size_t k=0;k<probeKeys.size();++k) {
        const double hz=standardHz(probeKeys[k]);
        auto &probe=response.probes[k];
        // A detuned preset changes the control and probes together. Normalize
        // to the actual centre so the test preserves the musician's fine tune.
        probe.centreHz=measureProbe(renderer,hz,0,true);
        if(!(probe.centreHz>0))continue;
        for(std::size_t i=0;i<offsets.size();++i) {
            const auto measured=measureProbe(renderer,hz,offsets[i],i<4);
            if(measured>0)probe.cents[i]=1200*std::log2(measured/probe.centreHz);
        }
    }
    response.classify();
    return response;
}
} // namespace cw::pitchTest
