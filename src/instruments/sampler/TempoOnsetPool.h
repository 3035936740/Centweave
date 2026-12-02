// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SamplerTempo.h"
#include <memory>
#include <optional>
namespace cw {
class TempoStretchVoice;
// Current-frame speculative work only. The audio owner can adopt the final
// state, resume a published checkpoint, or prime locally without waiting.
class TempoColdStartWorkers {
    struct Impl;std::unique_ptr<Impl> impl_;
public:
    static constexpr unsigned capacity=2,unavailable=capacity;
    explicit TempoColdStartWorkers(const TempoStretchVoice &prototype);
    ~TempoColdStartWorkers();
    unsigned start(const TempoOnset &,double factor) noexcept;
    enum class Take {Unavailable,Full,Partial};
    Take take(unsigned,std::unique_ptr<TempoStretchVoice> &,const TempoOnset &,double factor) noexcept;
    void cancel(unsigned) noexcept;
};
struct TempoOnsetPoolStats {
    std::uint64_t requests=0,prepared=0,taken=0,expired=0,failed=0,full=0,cancelled=0,retired=0;
    std::uint64_t reusedPriming=0,parallelAuditionStarts=0,parallelScoreStarts=0;
};
// One audio producer/consumer, one preparation owner. Construct/reset/destroy
// with exclusive non-realtime ownership; public request/take/advance never wait.
class TempoOnsetPool {
    struct Impl;std::unique_ptr<Impl> impl_;
public:
    // A score pool reserves burst slots within this many frames and separate pitch slots.
    TempoOnsetPool(std::unique_ptr<TempoStretchVoice> immutablePrototype,unsigned capacity,double rootHz,
                   double fineCents,unsigned burstFrames=0,unsigned auditionPitchSlots=0,
                   std::shared_ptr<const TempoStretchVoice> nativeStart={});
    ~TempoOnsetPool();
    void reset();
    unsigned auditionPitchCapacity() const noexcept;
    bool identityMapping() const noexcept;
    std::optional<double> pitchFactor(double hz,double sampleRate) const noexcept;
    // A prefetch pass can publish all ordinary score notes at one deadline
    // together. Flush the last staged deadline before leaving the pass.
    TempoOnsetRequest tryRequest(const TempoOnset &,bool batchScoreFrame=false) noexcept;
    void flushRequests() noexcept;
    bool request(const TempoOnset &key) noexcept {return tryRequest(key)==TempoOnsetRequest::Accepted;}
    bool cancel(const TempoOnset &) noexcept; // Same audio owner; never waits for priming.
    bool ready(const TempoOnset &) const noexcept;
    bool take(const TempoOnset &,std::unique_ptr<TempoStretchVoice> &) noexcept;
    bool reuseReadyScoreStart(const TempoOnset &,TempoStretchVoice &,double factor) noexcept;
    void recycle(std::unique_ptr<TempoStretchVoice> &) noexcept;
    // Independent audition revision preserves live requests across note-plan edits.
    // Omitted revision keeps legacy all-request invalidation. Reset always cancels both.
    void advance(std::uint64_t cycle,std::int64_t frame,std::uint64_t generation=0,std::optional<std::uint64_t> auditionGeneration={},bool allowFutureCycles=true, std::uint64_t loopEnd=UINT64_MAX) noexcept;
    TempoOnsetPoolStats stats() const noexcept;
};
}
