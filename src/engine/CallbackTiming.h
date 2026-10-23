// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace cw {
// One callback writer; bounded GUI snapshot retries. No I/O or dynamic storage.
class CallbackTiming {
    static constexpr unsigned bins=4096;
    std::atomic<std::uint64_t> revision_{0},callbacks_{0},frames_{0},maxNs_{0},maxIntervalNs_{0},overBudget_{0},invalid_{0};
    std::atomic<double> maxLoad_{0};
    std::array<std::atomic<std::uint64_t>,bins> histogram_{};
public:
    struct Snapshot {
        bool coherent=false;
        std::uint64_t callbacks=0,frames=0,maxNs=0,maxIntervalNs=0,overBudget=0,invalid=0;
        double maxLoad=0;
        std::array<std::uint64_t,bins> histogram{};
        double percentile(double q) const noexcept {
            if(!coherent || !callbacks || !std::isfinite(q) || q<0 || q>1)return -1;
            const auto target=std::max(std::uint64_t(1),std::uint64_t(std::ceil(q*double(callbacks))));std::uint64_t count=0;
            for(unsigned i=0;i<bins;++i){count+=histogram[i];if(count>=target)return i==bins-1?maxLoad:double(i)/1024;}
            return -1;
        }
    };
    void record(std::uint32_t frames,double rate,std::uint64_t elapsedNs,std::uint64_t intervalNs=0) noexcept {
        revision_.fetch_add(1,std::memory_order_acq_rel);
        if(!frames || !std::isfinite(rate) || rate<=0){invalid_.fetch_add(1,std::memory_order_relaxed);revision_.fetch_add(1,std::memory_order_release);return;}
        const double load=double(elapsedNs)*rate/(1e9*frames);
        if(!std::isfinite(load)){invalid_.fetch_add(1,std::memory_order_relaxed);revision_.fetch_add(1,std::memory_order_release);return;}
        const auto bin=unsigned(std::min(double(bins-1),std::ceil(load*1024)));
        callbacks_.fetch_add(1,std::memory_order_relaxed);frames_.fetch_add(frames,std::memory_order_relaxed);histogram_[bin].fetch_add(1,std::memory_order_relaxed);
        if(load>1)overBudget_.fetch_add(1,std::memory_order_relaxed);
        maxNs_.store(std::max(maxNs_.load(std::memory_order_relaxed),elapsedNs),std::memory_order_relaxed);
        maxIntervalNs_.store(std::max(maxIntervalNs_.load(std::memory_order_relaxed),intervalNs),std::memory_order_relaxed);
        maxLoad_.store(std::max(maxLoad_.load(std::memory_order_relaxed),load),std::memory_order_relaxed);
        revision_.fetch_add(1,std::memory_order_release);
    }
    Snapshot snapshot() const noexcept {
        Snapshot s;
        for(unsigned attempt=0;attempt<4;++attempt){const auto before=revision_.load(std::memory_order_acquire);if(before&1)continue;
            s.callbacks=callbacks_.load(std::memory_order_relaxed);s.frames=frames_.load(std::memory_order_relaxed);s.maxNs=maxNs_.load(std::memory_order_relaxed);s.maxIntervalNs=maxIntervalNs_.load(std::memory_order_relaxed);s.overBudget=overBudget_.load(std::memory_order_relaxed);s.invalid=invalid_.load(std::memory_order_relaxed);s.maxLoad=maxLoad_.load(std::memory_order_relaxed);
            for(unsigned i=0;i<bins;++i)s.histogram[i]=histogram_[i].load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);if(before==revision_.load(std::memory_order_acquire)){s.coherent=true;return s;}
        }
        return s;
    }
};
// Optional test/profiling observer. Must be attached while the device is stopped,
// outlive the backend, and perform no waits or allocation in either callback.
struct AudioCallbackObserver {
    virtual ~AudioCallbackObserver()=default;
    virtual void enter() noexcept=0;
    virtual void leave(const float *stereo,std::uint32_t frames) noexcept=0;
};
}
