// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/MpeOutput.h"
#include "plugins/PluginPitchAdjustment.h"
#include <array>
#include <cmath>

namespace cw {
// Reusing a member on the same sample as its Note Off can let the old
// release reset the new bend (Serum 1.301). The proxy and the VST2 worker
// must make the same choice for channel-specific pedals and All Notes Off.
class Vst2MpeMembers {
    unsigned next_=0;
public:
    std::optional<unsigned> acquire(const MpeOutputConfig &zone,unsigned occupied) noexcept {
        for(unsigned i=0;i<zone.members;++i){
            const auto index=(next_+i)%zone.members;
            const unsigned channel=zone.member(index);
            if(occupied&(1u<<channel))continue;
            next_=(index+1)%zone.members;
            return channel;
        }
        return {};
    }
};

// A smoothed wheel can stop short in the direction of travel, even when
// the target is back at the original key. Use this only for a receiver
// verified to exhibit that behaviour and with a measured loss on this patch.
struct MpeBendMotion {
    double target=0; // Uncompensated member + master bend in semitones.
    int direction=0;
    static MpeBendMotion attack(double request,unsigned wheel) noexcept {
        return {request,wheel==8192 ? 0 : (wheel<8192 ? -1 : 1)};
    }
    bool advance(double request,unsigned range) noexcept {
        const double delta=request-target;
        // A plateau must keep the prior correction. On reversal, wait for
        // half a wheel step to avoid flipping the whole trim on tiny jitter.
        // Leave target alone so consecutive small movements accumulate.
        if(std::abs(delta)<=PluginPitchAdjustment::centreTolerance ||
           (delta*direction<=0 && std::abs(delta)<range/16384.))return false;
        target=request;
        direction=delta<0?-1:1;
        return true;
    }
};

// Serum 1.301's unmodulated patch ignores non-zero Note On velocities.
// Each member still gets its real velocity. The synth returns a mixed bus,
// so use the mean of the sounding members, including pedal-held notes.
class SerumVelocityGain {
    std::array<float,16> velocities_{};
    float current_=1.f,target_=1.f;
    unsigned remaining_=0;
    bool initialized_=false,attack_=false,enabled_=false;
public:
    void noteOn(unsigned member,double velocity) noexcept {
        velocities_[member]=float(velocity);
        attack_=true;
    }
    bool hasAttack() const noexcept {return attack_;}
    void update(unsigned sounding,bool unmodulated) noexcept {
        if(attack_)enabled_=unmodulated;
        attack_=false;
        if(!sounding)return; // Keep the level through the release.
        float sum=0.f;
        unsigned count=0;
        for(unsigned i=0;i<velocities_.size();++i){
            if(!(sounding&(1u<<i)))continue;
            sum+=velocities_[i];
            ++count;
        }
        // Preserve the level of existing notes at Centweave's default velocity.
        const float gain=enabled_ && count?sum/(.75f*count):1.f;
        if(!initialized_){
            current_=target_=gain;
            initialized_=true;
        }else if(gain!=target_){
            target_=gain;
            remaining_=64;
        }
    }
    void apply(float *const *outputs,int ports,int frames) noexcept {
        if(!remaining_ && current_==1.f)return;
        for(int i=0;i<frames;++i){
            if(remaining_){
                current_+=(target_-current_)/float(remaining_);
                --remaining_;
            }
            for(int p=0;p<ports;++p)outputs[p][i]*=current_;
        }
    }
};
} // namespace cw
