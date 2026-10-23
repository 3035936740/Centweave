// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <limits>
namespace cw {
struct RecordingWindow {
    std::uint64_t first=0,last=std::numeric_limits<std::uint64_t>::max(); // Half-open callback frames from attachment.
};
struct RecordingPostroll {
    std::uint64_t trigger=std::numeric_limits<std::uint64_t>::max(),frames=0;
}; // Ordinary capture: automatic cut at trigger, then this many raw input frames.
enum class RecordingPhase {Idle,Waiting,Capturing,Postroll,Complete,Failed};
}
