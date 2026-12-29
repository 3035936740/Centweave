// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace cw {
// A key released under CC64 can still be sounding. Its wheel may be
// borrowed at its existing value, never turned to tune a different key.
// The native piano uses channel zero for the source and 1..15 as members.
struct Vst3PianoWheels {
    // Forecast and Note On must use the same key tie-break, calibration
    // order and 14-bit rounding.
    static double nearestKey(double midi) noexcept {
        const double lower=std::floor(midi);
        return midi-lower>.5+1e-9?lower+1:lower;
    }
    static std::optional<int> noteKey(double midi) noexcept {
        const auto key=nearestKey(midi);
        if(!(key>=0 && key<=127))return {};
        return int(key);
    }
    static std::optional<unsigned> wheel(double semitones,unsigned range) noexcept {
        if(!range || !std::isfinite(semitones) || std::abs(semitones)>range+1e-9)return {};
        return unsigned(std::clamp(std::lround(8192+8192*semitones/range),0l,16383l));
    }
    unsigned occupied=0,shared=0,protectedChannels=0,live=0;

    void observe(unsigned channel,unsigned owner,bool pedalOnly,bool fixed=false) noexcept {
        const unsigned bit=1u<<channel;
        shared|=occupied&bit;
        occupied|=bit;
        if(owner)protectedChannels|=1u<<owner;
        if(!pedalOnly)live|=bit;
        if(owner || (!pedalOnly && !fixed))protectedChannels|=bit;
    }
    bool canRestrike(unsigned channel) const noexcept {
        return (occupied & ~(live|shared|protectedChannels) & (1u<<channel))!=0;
    }
    bool canShare(unsigned channel) const noexcept {
        return (occupied & ~protectedChannels & (1u<<channel))!=0;
    }
    // Equality here is exact in the receiver's 14-bit domain. No pitch
    // classes, key distances or rounded-cent tolerances enter the decision.
    template<class Members>
    std::optional<unsigned> matching(unsigned bend,const Members &members) const noexcept {
        for(unsigned ch=0;ch<members.size();++ch)
            if(canShare(ch) && members[ch].value==bend)return ch;
        return {};
    }
    // More than 16 bends. Compare with the existing source-channel fallback.
    // Never steal from a key that could still receive live expression.
    template<class Members>
    std::optional<unsigned> nearestHeld(unsigned bend,const Members &members) const noexcept {
        int error=std::abs(int(bend)-int(members[0].value));
        std::optional<unsigned> best;
        for(unsigned ch=1;ch<members.size() && error;++ch){
            if(!canShare(ch) || (live & (1u<<ch)))continue;
            const int delta=std::abs(int(bend)-int(members[ch].value));
            if(delta<error){best=ch;error=delta;}
        }
        return best;
    }
};
} // namespace cw
