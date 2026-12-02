// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <span>
#include <functional>
namespace cw {
// Compile off the audio thread. Payloads belong to the result, not the Document.
// Histories are opaque ordered commands: never reduce them to a last-value map.
struct SysExTimeline {
    struct Source {
        std::string id,captureId;
        double beat=0;
        std::uint64_t captureOrder=0;
        std::vector<std::uint8_t> bytes;
        bool operator==(const Source &) const=default;
    };
    struct Context {
        std::string clipId,channelId;
        unsigned cycle=0;
        double start=0,end=0,sourceOffset=0,sourceEnd=0;
        std::vector<std::size_t> source; // Full history, including before trim.
        std::size_t prefixCount=0;
        bool operator==(const Context &) const=default;
    };
    struct Event {
        std::uint64_t frame=0;
        double beat=0;
        std::size_t context=0,source=0;
        bool operator==(const Event &) const=default;
    };
    std::vector<Source> sources;
    std::vector<Context> contexts;
    std::vector<Event> events;
    bool operator==(const SysExTimeline &) const=default;
    // No allocation: history strictly before a source position, optionally inclusive.
    // Valid only within this context's source window. End is always exclusive.
    std::span<const std::size_t> history(std::size_t context,double sourceBeat,bool inclusive=false) const;
};
struct SysExTimelineLimits {
    std::size_t contexts=65536,historyEntries=1000000;
};
SysExTimeline compileSysExTimeline(const Document &,double sampleRate,
    const std::function<void()> &checkCancellation={},SysExTimelineLimits limits={});
} // namespace cw
