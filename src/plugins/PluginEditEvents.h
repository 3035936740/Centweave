// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
namespace cw {
inline constexpr std::size_t pluginParameterCapacity=8192;
// A guard travels with its render packet. Touch follows the live gesture.
// A Latch take owns the first recorded value through release, even when no
// audio callback ran between disarming one take and arming the next.
inline constexpr std::uint32_t latchGuardBit=1u<<31;
constexpr bool isLatchGuard(std::uint32_t guard) noexcept {return (guard&latchGuardBit)!=0;}
enum class PluginEditKind {Begin,Value,End,GroupBegin,GroupEnd,DeferredValue};
struct PluginEditEvent {
    PluginEditKind kind=PluginEditKind::Value;
    std::uint32_t parameter=0;
    double value=0;
    std::uint64_t timestampNs=0,group=0;
    std::uint32_t sampleOffset=0;
    std::int64_t sampleFrame=-1;
    std::int64_t projectFrame=-1; // Exact project frame; -1 if no engine transport attached.
};
// One serialized producer / one serialized consumer. VST3 produces on UI, CLAP on audio.
// Consumer is normally GUI; an isolated worker may consume on its audio-reply owner.
// Never allocate or block. Overflow is explicit and must invalidate an automation take.
class PluginEditEvents {
    std::array<PluginEditEvent,256> events_{};
    std::atomic<unsigned> write_{0},read_{0};
    std::atomic<bool> overflow_{false};
public:
    bool push(const PluginEditEvent &event) {
        const auto write=write_.load(std::memory_order_relaxed);
        const auto next=(write+1)%events_.size();
        if(next==read_.load(std::memory_order_acquire)){overflow_.store(true);return false;}
        events_[write]=event;write_.store(unsigned(next),std::memory_order_release);return true;
    }
    bool pop(PluginEditEvent &event) {
        const auto read=read_.load(std::memory_order_relaxed);
        if(read==write_.load(std::memory_order_acquire))return false;
        event=events_[read];read_.store(unsigned((read+1)%events_.size()),std::memory_order_release);return true;
    }
    void markOverflow(){overflow_.store(true,std::memory_order_release);}
    bool takeOverflow(){return overflow_.exchange(false);}
};
}
