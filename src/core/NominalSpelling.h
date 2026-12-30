// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalMapping.h"
#include <unordered_map>

namespace cw {
struct SpellingOccurrence {
    std::size_t pattern=0;
    const Note *note=nullptr;
    double onset=0.; // Untrimmed song beat, including loop displacement.
    std::uint64_t occurrence=0;
};
struct SpelledPitch {
    enum State { Missing, Unaligned, Known, Ambiguous } state=Missing;
    PrimeMonzo relative,alternative;
    double deviation=0.;
    bool nominal=false;
    std::string_view scheme;
    const IntervalMapping *onsetMapping=nullptr;
};
using SpellingIndex=std::unordered_map<std::uint64_t,SpelledPitch>;
// Uses only authored relationships and verified anchors in a frozen score.
// All returned text views point into that score.
SpellingIndex indexSpellings(const Document &,const TonnetzView &,std::span<const SpellingOccurrence>);
} // namespace cw
