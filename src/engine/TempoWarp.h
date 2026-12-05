// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/sampler/SampleAsset.h"
#include <functional>
#include <memory>
#include <optional>
#include <span>
namespace cw {
// Immutable musical-time mapping. Coordinates refer to PCM prepared at outputRate.
class TempoWarpMap {
    struct Origin {double beat,frame,offsetFrames;};
    TempoMap tempo_;double rate_,sourceBpm_;
    Origin origin_;
    double constantBpm_=0,constantRatio_=0;
    bool unitRate_=false;
    double projectBeatAt(double seconds) const noexcept;
    double sourceFrameAt(std::int64_t frame,const Origin &) const noexcept;
    std::optional<Origin> originAt(std::int64_t frame,double offsetSeconds) const noexcept;
    friend class TempoStretchVoice;
public:
    TempoWarpMap(const Document &,double outputRate,double sourceBpm,double originBeat=0,double sourceOffsetSeconds=0,
                 double playbackRate=1.);
    double sourceFrameAt(std::int64_t projectFrame) const noexcept;
    double outputRate() const noexcept{return rate_;}
    bool unitRate() const noexcept{return unitRate_;}
    bool setOriginFrame(std::int64_t,double sourceOffsetSeconds) noexcept;
};
// One prepared stereo voice. Construct on a worker; process/seek share one owner.
// Does not own a file, use a disk API, or replace the existing sampler automatically.
// The source must remain immutable resident PCM already converted to outputRate.
class TempoStretchVoice {
    class Impl;std::unique_ptr<Impl> impl_;
    explicit TempoStretchVoice(std::unique_ptr<Impl>);
public:
    TempoStretchVoice(std::shared_ptr<const SampleAsset>,TempoWarpMap,unsigned maximumBlock=256,
                      bool loop=false,bool prepareSourcePrefix=true);
    ~TempoStretchVoice();
    TempoStretchVoice(const TempoStretchVoice &)=delete;
    TempoStretchVoice &operator=(const TempoStretchVoice &)=delete;
    // Bounded reset + priming. All buffers and library seek capacity are warmed
    // at construction. A discontinuous timeline must explicitly seek first.
    struct PrimingCancellation {
        void *context;
        bool (*requested)(void *) noexcept;
    };
    bool seek(std::int64_t projectFrame,const PrimingCancellation *cancel=nullptr) noexcept;
    // A worker can publish one intermediate state to a caller-owned sibling.
    // After publication, the worker only uses its original processor.
    struct PrimingCheckpoint {
        TempoStretchVoice &destination;
        void *context;
        void (*completed)(void *) noexcept;
    };
    bool seekWithColdCheckpoint(std::int64_t projectFrame,const PrimingCancellation &,
                                const PrimingCheckpoint &) noexcept;
    bool resumeColdCheckpoint() noexcept;
    bool canStageColdStart(std::int64_t at,double offset,double pitch) const noexcept;
    // Both processors must be caller-owned. Match the immutable workspace
    // and time mapping without comparing a voice's current start or cursor.
    bool canExchangeColdStartWorkspace(const TempoStretchVoice &) const noexcept;
    // Reuse a completed spectral seek from an unrendered sibling with the
    // same source, mapping and pitch. Both voices retain independent state.
    bool hasReusablePrimedOnset() const noexcept;
    bool onsetTimelineMatches(std::int64_t origin,std::int64_t at,
                              std::int64_t otherOrigin,std::int64_t otherAt,double sourceOffset) const noexcept;
    bool reusePrimedOnset(const TempoStretchVoice &,std::int64_t origin,std::int64_t at,
                          double offset,double pitchFactor) noexcept;
    // A first bend from PCM reads can adopt an equivalent fresh spectral seek.
    bool reusePrimedPitchChange(const TempoStretchVoice &,double pitchFactor) noexcept;
    bool process(std::span<float> interleavedStereo) noexcept;
    // Only siblings cloned from the same priming state have a common token.
    std::uint64_t renderState() const noexcept;
    // Exact simultaneous starts can defer their private DSP copy until an edit.
    bool canBorrowExactOnset(const TempoStretchVoice &,std::int64_t origin,std::int64_t at,
                             double offset,double pitchFactor) const noexcept;
    bool copyExactRenderedSibling(const TempoStretchVoice &) noexcept;
    bool canFollowRenderedSibling(const TempoStretchVoice &,unsigned frames) const noexcept;
    bool followRenderedSibling(const TempoStretchVoice &,unsigned frames) noexcept;
    bool setPitchFactor(double) noexcept;
    bool identityMapping() const noexcept;
    bool looping() const noexcept;
    const void *workspaceSource() const noexcept; // Immutable PCM/analysis owner.
    bool matchesIdentityVoice(std::int64_t origin,std::int64_t at,double sourceOffset) const noexcept;
    // Offset spectral work within a hop without changing its PCM or latency.
    void setComputationLane(unsigned lane) noexcept;
    bool setOriginFrame(std::int64_t,double sourceOffsetSeconds) noexcept;
    // Exclusive non-realtime owner. Shares immutable PCM, creates independent
    // DSP state and completes latency priming before publication to audio.
    std::unique_ptr<TempoStretchVoice> preparedAt(std::int64_t origin,std::int64_t at,double offset,double pitchFactor,
                                                   const PrimingCancellation *cancel=nullptr,
                                                   const TempoStretchVoice *primedSibling=nullptr) const;
    std::unique_ptr<TempoStretchVoice> unpreparedSibling() const;
    // Captures immutable construction data only. The original DSP can be
    // used for audio or returned to the pool while siblings are constructed.
    using SiblingFactory = std::function<std::unique_ptr<TempoStretchVoice>(double pitchFactor)>;
    SiblingFactory onsetSiblingFactory() const;
    std::int64_t position() const noexcept;
    double sourceFrame() const noexcept;
    unsigned inputLatency() const noexcept;
    unsigned outputLatency() const noexcept;
    // Diagnostic counter for the voice's processing owner.
    std::uint64_t sharedAnalysisHits() const noexcept;
    std::uint64_t coldSourceAnalysisHits() const noexcept;
};
}
