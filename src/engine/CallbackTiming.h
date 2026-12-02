// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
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
enum class AudioDeviceEvent : unsigned {Started,Stopped,Rerouted,InterruptionBegan,InterruptionEnded,Unlocked,CaptureDiscontinuity};
class CapturePacketContinuity {
    bool seenPacket_=false;
    std::optional<std::uint64_t> expectedPosition_;
public:
    struct Packet {
        bool disrupted=false;
        std::optional<std::uint64_t> gapFrames;
    };
    void reset() noexcept {
        seenPacket_=false;
        expectedPosition_.reset();
    }
    Packet observe(unsigned frames,bool flagged,std::optional<std::uint64_t> position) noexcept {
        if(!frames)return {};
        // The first packet establishes a baseline even if it carries the flag.
        Packet result;
        // Some devices can advance or reset their position without setting the flag.
        const bool positionJump=position && expectedPosition_ && *position!=*expectedPosition_;
        result.disrupted=seenPacket_ && (flagged || positionJump);
        if(result.disrupted && position && expectedPosition_ && *position>=*expectedPosition_)
            result.gapFrames=*position-*expectedPosition_;
        seenPacket_=true;
        // An untrusted timestamp does not invalidate the packet's frame
        // count. Carry the expected boundary forward until the device
        // reports a trustworthy position again. A discontinuity without a
        // position breaks that prediction and must establish a new baseline.
        if(!position && !flagged)position=expectedPosition_;
        expectedPosition_.reset();
        if(position && *position<=UINT64_MAX-frames)expectedPosition_=*position+frames;
        return result;
    }
};
// Notifications may originate on different backend threads. Each independent
// counter is atomic; this snapshot does not promise a transactional event log.
class AudioDeviceEvents {
    std::array<std::atomic<std::uint64_t>,7> counts_{};
    std::atomic<std::uint64_t> unexpectedStops_{0};
    std::atomic<bool> expectingStart_{false};
    std::atomic<bool> disrupted_{false};
    std::atomic<std::uint64_t> captureGapFrames_{UINT64_MAX};
public:
    struct Snapshot {
        std::uint64_t started=0,stopped=0,rerouted=0,interruptionBegan=0,interruptionEnded=0,unlocked=0,unexpectedStops=0,captureDiscontinuities=0;

        bool disrupted=false;
        std::optional<std::uint64_t> captureGapFrames;
        bool streamDisrupted() const noexcept {return disrupted;}
    };
    // The backend can notify Started after its start call has returned.
    void expectStart() noexcept {expectingStart_.store(true,std::memory_order_release);}
    void cancelExpectedStart() noexcept {expectingStart_.store(false,std::memory_order_release);}
    void record(AudioDeviceEvent event,bool stopRequested=false) noexcept {
        const auto index=unsigned(event);if(index>=counts_.size())return;
        const auto previous=counts_[index].fetch_add(1,std::memory_order_relaxed);
        const bool unexpectedStop=event==AudioDeviceEvent::Stopped && !stopRequested;
        const bool unexpectedRestart=event==AudioDeviceEvent::Started &&
            !expectingStart_.exchange(false,std::memory_order_acq_rel) && previous;
        if(unexpectedStop)unexpectedStops_.fetch_add(1,std::memory_order_relaxed);
        if(unexpectedStop || unexpectedRestart ||
           event==AudioDeviceEvent::Rerouted || event==AudioDeviceEvent::InterruptionBegan ||
           event==AudioDeviceEvent::InterruptionEnded || event==AudioDeviceEvent::CaptureDiscontinuity)
            disrupted_.store(true,std::memory_order_release);
    }
    // WASAPI capture packet observations have one producer per device.
    void recordCaptureDiscontinuity(std::optional<std::uint64_t> gap) noexcept {
        if(counts_[unsigned(AudioDeviceEvent::CaptureDiscontinuity)].load(std::memory_order_relaxed)==0 && gap)
            captureGapFrames_.store(*gap,std::memory_order_relaxed);
        record(AudioDeviceEvent::CaptureDiscontinuity);
    }
    bool streamDisrupted() const noexcept {return disrupted_.load(std::memory_order_acquire);}
    Snapshot snapshot() const noexcept {
        const auto disrupted=streamDisrupted();
        const auto gap=captureGapFrames_.load(std::memory_order_relaxed);
        return {counts_[0].load(std::memory_order_relaxed),counts_[1].load(std::memory_order_relaxed),
            counts_[2].load(std::memory_order_relaxed),counts_[3].load(std::memory_order_relaxed),
            counts_[4].load(std::memory_order_relaxed),counts_[5].load(std::memory_order_relaxed),
            unexpectedStops_.load(std::memory_order_relaxed),counts_[6].load(std::memory_order_relaxed),disrupted,
            gap==UINT64_MAX?std::nullopt:std::optional(gap)};
    }
};
// Optional test/profiling observer. Must be attached while the device is stopped,
// outlive the backend, and perform no waits or allocation in either callback.
// The observer may silence the rendered buffer before it reaches the device.
struct PreviewClockBlock;
struct AudioCallbackObserver {
    virtual ~AudioCallbackObserver()=default;
    virtual void previewClock(const PreviewClockBlock &,std::uint64_t) noexcept {}
    virtual void enter() noexcept=0;
    virtual void leave(float *stereo,std::uint32_t frames) noexcept=0;
};
}
