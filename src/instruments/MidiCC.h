// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
namespace cw {
inline constexpr std::size_t maxMidiCCBatch=1024;
inline constexpr char mappedMidiControlOrderError[]=
    "Mapped plugin controls cannot follow MIDI/SysEx in the same sample; separate the events or use an ordered MIDI input port";
// SDK delivery capabilities, not a promise that project state can be chased.
struct MidiProgramCapabilities {
    std::array<std::uint16_t,16> counts{};
    std::uint16_t restoreSettleMs=0; // Non-RT minimum wait after restoring native state, before Program delivery.
    std::uint8_t stopTransportOnRetirement=0; // An outgoing sequencer must stop triggering its own notes.
    std::uint8_t restorableProgramSnapshot=0; // Verified native restore of note-free Program and volume history.
    bool valid() const noexcept {if(restoreSettleMs>5000 || stopTransportOnRetirement>1 || restorableProgramSnapshot>1)return false;for(auto count:counts)if(count>128)return false;return true;}
    bool supports(unsigned channel,unsigned program) const noexcept {return channel<16 && program<128 && program<counts[channel];}
    bool operator==(const MidiProgramCapabilities &) const=default;
};
struct MidiProgramMessage {
    unsigned channel=0,program=0;
    bool valid() const noexcept {return channel<16 && program<128;}
    std::uint64_t packed() const noexcept {return (std::uint64_t(channel)<<8)|program;}
    static bool unpack(std::uint64_t value,MidiProgramMessage &out) noexcept {
        MidiProgramMessage candidate{unsigned((value>>8)&255),unsigned(value&255)};
        if(value>0xffff || !candidate.valid())return false;
        out=candidate;return true;
    }
};
struct MidiParameterValue {std::uint32_t id=UINT32_MAX;double value=0;};
using MidiParameterMap=std::array<std::array<MidiParameterValue,128>,16>;
// Immutable receiver capabilities, queried during preparation, never by calling
// plugin controller interfaces from the audio callback.
struct MidiCCCapabilities {
    std::array<std::array<std::uint64_t,2>,16> channels{};
    bool supports(unsigned channel,unsigned cc) const noexcept {
        return channel<16 && cc<128 && (channels[channel][cc/64]&(std::uint64_t(1)<<(cc%64)));
    }
    void enable(unsigned channel,unsigned cc) noexcept {
        if(channel<16 && cc<128)channels[channel][cc/64]|=std::uint64_t(1)<<(cc%64);
    }
    bool operator==(const MidiCCCapabilities &) const=default;
};
struct MidiCCMessage {
    unsigned channel=0,controller=0,value=0;
    bool valid() const noexcept {return channel<16 && controller<128 && value<128;}
    bool validForPlayback() const noexcept {
        // Preserve raw seven-bit bytes for capture/wire roundtrips. At the
        // receiver boundary these mode commands require zero; Mono On retains
        // its channel-count byte instead of being collapsed to a boolean.
        return valid() && (controller<124 || controller==126 || value==0);
    }
    std::uint64_t packed() const noexcept {return (std::uint64_t(channel)<<16)|(std::uint64_t(controller)<<8)|value;}
    static bool unpack(std::uint64_t packed,MidiCCMessage &out) noexcept {
        MidiCCMessage candidate{unsigned((packed>>16)&255),unsigned((packed>>8)&255),unsigned(packed&255)};
        if(packed>0xffffff || !candidate.valid())return false;
        out=candidate;return true;
    }
};
static_assert(std::is_trivially_copyable_v<MidiCCCapabilities> && sizeof(MidiCCCapabilities)==256);
} // namespace cw
