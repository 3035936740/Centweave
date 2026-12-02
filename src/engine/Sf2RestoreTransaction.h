// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sf2/Sf2Instrument.h"
#include <span>
namespace cw {
struct Sf2RestoreTarget {
    Sf2Instrument *receiver=nullptr;
    std::span<const Sf2Instrument::RestoreRequest> notes;
    std::span<const MidiControlEdit> controls{};
    std::span<const MidiVoiceEdit> gates{};
    std::span<const PlaybackTailEdit> tails{};
};
// One exclusive audio owner, at drained native boundaries, up to 32 receivers.
// All receiver staging succeeds before any logical registry is committed.
// Receivers are distinct and cannot also act as donors in this transaction.
// Borrowed request spans/donors are needed only for this call. No allocation,
// deletion, rendering or waiting. Engine epoch/deadline checks belong upstream.
bool restoreSf2Transaction(std::span<const Sf2RestoreTarget>) noexcept;
}
