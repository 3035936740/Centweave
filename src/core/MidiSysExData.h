// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <span>
namespace cw {
inline constexpr unsigned maxMidiSysExBytes=16384;
inline constexpr unsigned maxProjectSysExBytes=16*1024*1024,maxPatternSysExEvents=4096;
inline bool validMidiSysExData(std::span<const std::uint8_t> bytes) noexcept {
    if(bytes.size()<3 || bytes.size()>maxMidiSysExBytes || bytes.front()!=0xf0 || bytes.back()!=0xf7 ||
       (bytes[1]==0 && bytes.size()<5))return false;
    for(unsigned i=1;i+1<bytes.size();++i)if(bytes[i]>=0x80)return false;
    return true;
}
} // namespace cw
