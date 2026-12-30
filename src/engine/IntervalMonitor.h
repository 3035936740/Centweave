// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace cw {
// Monitor output only, after the score, mixer, capture and recording taps.
// The editor publishes a single latest pair, never a backlog of note-ons.
// Neither the offline renderer nor MIDI/automation sees these voices.
class IntervalMonitor {
    std::atomic<std::uint64_t> sequence_{0};
    std::atomic<double> root_{0.},target_{0.};
    std::uint64_t read_=0;
    double phase_[2]{},hz_[2]{},goal_[2]{};
    double amplitude_=0.;
    unsigned left_=0;
public:
    // Long enough to hear slow beats. The audio thread also enforces the
    // limit if a modal operation stalls the UI.
    static constexpr unsigned durationSeconds=4;
    // Single UI writer. An odd sequence denotes a pair being replaced.
    void play(double root,double target) noexcept {
        sequence_.fetch_add(1);
        root_.store(root);
        target_.store(target);
        sequence_.fetch_add(1);
    }
    void release() noexcept {play(0.,0.);}
    // Called only while the device is stopped or parked. A stopped output
    // may not have rendered the release ramp before its last callback.
    void resetForStart() noexcept {
        left_=0;
        amplitude_=0.;
        read_=sequence_.load();
    }
    void mix(float *out,unsigned frames,unsigned rate) noexcept {
        const auto version=sequence_.load();
        if(version!=read_ && !(version&1)) {
            const double root=root_.load(),target=target_.load();
            if(sequence_.load()==version) {
                read_=version;
                if(rate && root>0. && root<.49*rate && target>0. && target<.49*rate) {
                    goal_[0]=root;goal_[1]=target;
                    if(amplitude_==0.) {
                        hz_[0]=root;hz_[1]=target;
                        phase_[0]=phase_[1]=0.;
                    }
                    left_=durationSeconds*rate;
                } else left_=0;
            }
        }
        if((!left_ && !amplitude_) || !rate)return;
        constexpr double tau=2.*std::numbers::pi;
        const double slew=1.-std::exp(-600./rate);
        for(unsigned i=0;i<frames;++i) {
            if(left_) {--left_;amplitude_=std::min(1.,amplitude_+180./rate);}
            else if((amplitude_=std::max(0.,amplitude_-65./rate))==0.)break;
            double sample=0.;
            for(int j=0;j<2;++j) {
                hz_[j]+=slew*(goal_[j]-hz_[j]);
                sample+=std::sin(phase_[j]);
                phase_[j]+=tau*hz_[j]/rate;
                if(phase_[j]>=tau)phase_[j]-=tau;
            }
            const auto level=float(sample*.0625*amplitude_);
            out[2*i]=std::clamp(out[2*i]+level,-1.f,1.f);
            out[2*i+1]=std::clamp(out[2*i+1]+level,-1.f,1.f);
        }
    }
};
}
