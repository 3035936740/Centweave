// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <algorithm>
#include <optional>
#include <span>
#include <cstdint>
#include <cmath>
namespace cw {
// Shared by the live receiver and the worker's pointer-free state compiler.
struct SamplerMidiState {
    unsigned volume=100,expression=127,pan=64,sustain=0,sostenuto=0;
    int masterPressure=-1,masterBrightness=-1;
    bool setMaster(double value,bool brightness) noexcept {
        if(!std::isfinite(value) || value<0 || value>1)return false;
        (brightness?masterBrightness:masterPressure)=int(std::lround(value*127));
        return true;
    }
    static bool supports(unsigned cc) noexcept {return cc==7 || cc==10 || cc==11 || cc==64 || cc==66 || cc==120 || cc==121 || cc==123;}
    bool apply(unsigned cc,unsigned value) noexcept {
        if(value>127 || !supports(cc))return false;
        switch(cc){case 7:volume=value;break;case 10:pan=value;break;case 11:expression=value;break;case 64:sustain=value;break;case 66:sostenuto=value;break;case 121:expression=127;sustain=sostenuto=0;if(masterPressure>=0)masterPressure=0;if(masterBrightness>=0)masterBrightness=64;break;}
        return true;
    }
    std::size_t encodedSize() const noexcept {return masterPressure<0 && masterBrightness<0?9:11;}
    std::array<std::uint8_t,11> bytes() const noexcept {
        return {'C','W','S',std::uint8_t(encodedSize()==9?1:2),std::uint8_t(volume),std::uint8_t(expression),
                std::uint8_t(pan),std::uint8_t(sustain),std::uint8_t(sostenuto),std::uint8_t(masterPressure+1),std::uint8_t(masterBrightness+1)};
    }
    static std::optional<SamplerMidiState> parse(std::span<const std::uint8_t> b) noexcept {
        if((b.size()!=9 && b.size()!=11) || b[0]!='C' || b[1]!='W' || b[2]!='S' ||
           b[3]!=(b.size()==9?1:2) || std::any_of(b.begin()+4,b.begin()+9,[](auto v){return v>127;}))return {};
        if(b.size()==11 && (b[9]>128 || b[10]>128 || (!b[9] && !b[10])))return {};
        return SamplerMidiState{b[4],b[5],b[6],b[7],b[8],b.size()==11?int(b[9])-1:-1,b.size()==11?int(b[10])-1:-1};
    }
};
}
