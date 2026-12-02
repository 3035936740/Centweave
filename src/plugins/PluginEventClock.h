// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
namespace cw {
// One audio producer; UI readers. Snapshot fields are atomic even during a failed read.
// UI timestamps are estimated within the last submitted callback, not hardware latency calibrated.
class PluginEventClock {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::int64_t>::is_always_lock_free && std::atomic<double>::is_always_lock_free);
    std::atomic<std::uint64_t> revision_{0},ns_{0},frames_{0},sequence_{0},spanNs_{0};
    std::atomic<std::int64_t> frame_{-1};
    std::atomic<double> rate_{48000},deviceFrameNs_{0},devicePhaseNs_{0};
public:
    void publish(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t ns,
                 std::uint64_t sequence=0,std::uint64_t spanNs=0,
                 double deviceFrameNs=0,double devicePhaseNs=0) noexcept {
        revision_.fetch_add(1,std::memory_order_acq_rel);
        frame_.store(frame,std::memory_order_relaxed);frames_.store(frames,std::memory_order_relaxed);
        rate_.store(rate,std::memory_order_relaxed);ns_.store(ns,std::memory_order_relaxed);
        sequence_.store(sequence,std::memory_order_relaxed);
        spanNs_.store(spanNs,std::memory_order_relaxed);
        deviceFrameNs_.store(deviceFrameNs,std::memory_order_relaxed);
        devicePhaseNs_.store(devicePhaseNs,std::memory_order_relaxed);
        revision_.fetch_add(1,std::memory_order_release);
    }
    struct Snapshot {
        std::int64_t frame=-1;
        std::uint64_t frames=0,ns=0;
        double rate=48000;
        std::uint64_t sequence=0,spanNs=0;
        double deviceFrameNs=0,devicePhaseNs=0;
    };
    bool snapshot(Snapshot &result) const noexcept {
        for(int attempt=0;attempt<4;++attempt){
            const auto before=revision_.load(std::memory_order_acquire);if(before&1)continue;
            Snapshot value{frame_.load(std::memory_order_relaxed),frames_.load(std::memory_order_relaxed),
                ns_.load(std::memory_order_relaxed),rate_.load(std::memory_order_relaxed),
                sequence_.load(std::memory_order_relaxed),spanNs_.load(std::memory_order_relaxed),
                deviceFrameNs_.load(std::memory_order_relaxed),devicePhaseNs_.load(std::memory_order_relaxed)};
            std::atomic_thread_fence(std::memory_order_acquire);
            if(before!=revision_.load(std::memory_order_acquire))continue;
            result=value;return true;
        }
        return false;
    }
    std::int64_t frameAt(std::uint64_t timestamp,bool strictBlock=false) const noexcept {
        Snapshot value;if(!snapshot(value))return -1;
        return frameAt(value,timestamp,strictBlock);
    }
    static long double nearestDeviceOffset(std::uint64_t elapsedNs,double frameNs,double phaseNs) noexcept {
        // Elapsed time is measured from the rounded origin. Remove the
        // fractional shift so internal splits retain the same half-frame ties.
        return std::floor((static_cast<long double>(elapsedNs)-phaseNs)/frameNs+.5L);
    }
    static std::int64_t frameAt(const Snapshot &value,std::uint64_t timestamp,bool strictBlock) noexcept {
        if(value.frame<0 || !value.frames || !std::isfinite(value.rate) || value.rate<=0 || timestamp<value.ns)return -1;
        const double offset=double(timestamp-value.ns)*value.rate/1e9;
        if(!std::isfinite(offset) || offset>double(value.frames)*(strictBlock?1:2))return -1;
        const auto delta=std::uint64_t(std::min(offset,double(value.frames)));
        if(delta>std::uint64_t(std::numeric_limits<std::int64_t>::max()-value.frame))return -1;
        return value.frame+std::int64_t(delta);
    }
};
}
