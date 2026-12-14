// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace cw::mts {
using Message=std::array<std::uint8_t,12>;

// Universal real-time Single Note Tuning Change. Program zero, all devices.
// 7F 7F 7F means "no change", not the top of the pitch range.
inline std::optional<unsigned> pitchValue(double pitch) noexcept {
    if(!(pitch>=0 && pitch<128))return {};
    return std::min(unsigned(std::round(pitch*16384)),0x1ffffeu);
}
constexpr Message tune(unsigned key,unsigned value) noexcept {
    return {0xf0,0x7f,0x7f,8,2,0,1,std::uint8_t(key),std::uint8_t(value>>14),
            std::uint8_t((value>>7)&127),std::uint8_t(value&127),0xf7};
}

// One tuning table spans all channels of a receiver. Use the nearest free
// address on unison overlaps, retaining the address through Note Off.
inline int availableKey(int preferred,const std::array<bool,128> &used) noexcept {
    for(int distance=0;distance<128;++distance) {
        if(preferred+distance<128 && !used[preferred+distance])return preferred+distance;
        if(preferred>=distance && !used[preferred-distance])return preferred-distance;
    }
    return -1;
}

// A non-real-time dump is loaded once. Unused keys explicitly retain
// their tuning. The reserved "no change" value is never a sounding pitch.
struct Table {
    static constexpr unsigned unchanged=0x1fffff;
    std::array<unsigned,128> pitches;
    Table(){pitches.fill(unchanged);}
    int assign(int preferred,unsigned value) noexcept {
        const auto existing=std::find(pitches.begin(),pitches.end(),value);
        if(existing!=pitches.end())return int(existing-pitches.begin());
        std::array<bool,128> used{};
        for(std::size_t i=0;i<used.size();++i)used[i]=pitches[i]!=unchanged;
        const auto key=availableKey(preferred,used);
        if(key>=0)pitches[key]=value;
        return key;
    }
    std::array<std::uint8_t,408> dump() const noexcept {
        std::array<std::uint8_t,408> data{0xf0,0x7e,0x7f,8,1,0};
        constexpr char name[]="Centweave       ";
        static_assert(sizeof(name)==17);
        std::copy_n(name,16,data.begin()+6);
        std::size_t pos=22;
        for(const auto value:pitches){
            data[pos++]=std::uint8_t(value>>14);
            data[pos++]=std::uint8_t((value>>7)&127);
            data[pos++]=std::uint8_t(value&127);
        }
        for(std::size_t i=1;i<pos;++i)data[pos]^=data[i];
        data.back()=0xf7;
        return data;
    }
};
} // namespace cw::mts
