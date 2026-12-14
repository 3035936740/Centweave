// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace cw::midi2 {
// MIDI 2.0 Channel Voice. The caller supplies the group or CLAP port.
struct Message { std::uint32_t first,second; };

// MMA/AMEI M2-104-UM, 7.4.15.2. PNCC 3 is an absolute semitone position,
// independent of the channel wheel range. Negative pitches are unrepresentable.
inline std::optional<std::uint32_t> pitchValue(double semitones) noexcept {
    if (!(semitones>=0 && semitones<128))return {};
    constexpr double unit=double(1u<<25);
    return std::uint32_t(std::min(std::round(semitones*unit),double(UINT32_MAX)));
}
constexpr Message detachAndReset(unsigned channel,unsigned key) noexcept {
    return {0x40f00003u | (channel<<16) | (key<<8),0};
}
constexpr Message pitch(unsigned channel,unsigned key,std::uint32_t value) noexcept {
    return {0x40000003u | (channel<<16) | (key<<8),value};
}
inline Message note(unsigned channel,unsigned key,double velocity,bool on) noexcept {
    // No note-on pitch attribute: it would override the preceding PNCC 3.
    const auto v=on ? std::uint32_t(std::clamp(std::lround(velocity*65535),1L,65535L)) : 0u;
    return {(on?0x40900000u:0x40800000u) | (channel<<16) | (key<<8),v<<16};
}
// Attribute 3 sets the absolute attack pitch. Subsequent bends are
// relative to that quantized attack, never to the rotated note number.
inline std::optional<std::uint16_t> pitch79(double semitones) noexcept {
    if(!(semitones>=0 && semitones<128))return {};
    return std::uint16_t(std::min(std::round(semitones*512),65535.));
}
inline Message note79(unsigned channel,unsigned key,double velocity,std::uint16_t pitch) noexcept {
    auto event=note(channel,key,velocity,true);
    return {event.first|3u,event.second|pitch};
}
constexpr Message sensitivity(unsigned channel,unsigned semitones) noexcept {
    return {0x40200007u|(channel<<16),semitones<<25};
}
inline std::optional<Message> bend(unsigned channel,unsigned key,double offset,unsigned range) noexcept {
    if(!range || range>127 || !(std::abs(offset)<=range))return {};
    const auto value=std::min(std::round((1+offset/range)*2147483648.),double(UINT32_MAX));
    return Message{0x40600000u|(channel<<16)|(key<<8),std::uint32_t(value)};
}
inline Message pressure(unsigned channel,unsigned key,double value) noexcept {
    return {0x40a00000u | (channel<<16) | (key<<8),std::uint32_t(std::round(value*UINT32_MAX))};
}
constexpr bool supportsControl(unsigned cc) noexcept {
    // Bank select, Data Entry, RPN/NRPN and the velocity prefix are compound
    // MIDI 1.0 operations, not independent MIDI 2.0 continuous controls.
    return cc<128 && cc!=0 && cc!=6 && cc!=32 && cc!=38 && cc!=88 && (cc<96 || cc>101);
}
constexpr Message control(unsigned channel,unsigned cc,unsigned value) noexcept {
    // Min-centre-max scaling. Portamento source and mono channel count are
    // discrete numbers in the high seven bits.
    std::uint32_t data=std::uint32_t(value)<<25;
    if(value>64 && cc!=84 && cc!=126) {
        const std::uint32_t low=value&63u;
        data|=(low<<19) | (low<<13) | (low<<7) | (low<<1) | (low>>5);
    }
    return {0x40b00000u | (channel<<16) | (cc<<8),data};
}
constexpr Message program(unsigned channel,unsigned number) noexcept {
    return {0x40c00000u | (channel<<16),number<<24};
}
} // namespace cw::midi2
