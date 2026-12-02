// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiSysExData.h"
#include <array>
#include <algorithm>
namespace cw {
inline constexpr unsigned maxMidiSysExBatchMessages=64,maxMidiSysExBatchBytes=65536;
struct MidiSysExView {
    std::span<const std::uint8_t> bytes;
    bool valid() const noexcept {return validMidiSysExData(bytes);}
};
// Single process owner. Pointers into this storage remain stable until clear().
// Caller validates event capacity AND this buffer before appending any message.
struct MidiSysExBuffer {
    std::array<std::uint8_t,maxMidiSysExBatchBytes> data{};
    std::uint32_t size=0,messages=0;
    bool canAppend(std::span<const MidiSysExView> batch) const noexcept {
        if(size>data.size() || messages>maxMidiSysExBatchMessages || batch.size()>maxMidiSysExBatchMessages-messages)return false;
        auto remaining=data.size()-size;
        for(const auto &m:batch){if(!m.valid() || m.bytes.size()>remaining)return false;remaining-=m.bytes.size();}
        return true;
    }
    std::span<const std::uint8_t> appendValidated(MidiSysExView m) noexcept {
        auto begin=data.data()+size;std::copy(m.bytes.begin(),m.bytes.end(),begin);
        size+=std::uint32_t(m.bytes.size());++messages;return {begin,m.bytes.size()};
    }
    void clear() noexcept {size=messages=0;}
};
} // namespace cw
