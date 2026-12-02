// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Model.h"
#include <functional>
#include "engine/TempoWarp.h"
namespace cw {
// UINT64_MAX is reserved for unscoped score events. Live tempo audition
// reserves the preceding 32 contexts, one per supported instrument track.
constexpr std::uint64_t tempoAuditionScope(std::size_t track) noexcept {return UINT64_MAX-1-track;}
struct TempoOnset {
    std::uint64_t id=0,scope=0;
    std::int64_t origin=0,at=0;
    double offset=0,hz=440;
    std::uint64_t cycle=0;
    bool audition=false; // Awaitable live input: explicit cancellation, not playback deadline expiry.
    bool pitchTransition=false; // Optional transition with capacity separate from Note On.
    bool operator==(const TempoOnset &) const=default;
    bool canShareScoreStartWith(const TempoOnset &other) const noexcept {
        return !audition && !other.audition && !pitchTransition && !other.pitchTransition &&
            cycle==other.cycle && hz==other.hz && offset==other.offset && at>=other.at;
    }
};
enum class TempoOnsetRequest { Unavailable, Accepted, Full };
struct TempoOnsetBatch {
    struct Entry {TempoOnset key;std::unique_ptr<TempoStretchVoice> processor;bool available=true;};
    std::vector<Entry> entries;
    bool hasFutureCycles=false;
};
SampleAsset prepareTempoSample(const std::filesystem::path &,double,const SamplerSettings &);
void prepareSamplerPlaybackContext(IInstrument &,std::uint64_t,const PlaybackVoiceIdentity &,std::int64_t,const NotePlaybackHistory &) noexcept;
}
