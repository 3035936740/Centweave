// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cw {
enum class ChordBasis { Ratio, EdoSteps, SpelledDegrees };
struct ChordRealization {
    ChordBasis basis;
    int edo;
    std::vector<int> tones; // Ascending partials, steps, or chromatic roles; negative roles denote a JI partial.
    std::vector<double> cents; // Unfolded ratio or EDO intervals, including compound intervals.
    std::string description;
};
struct ChordIdentity {
    std::string_view id, name;
    const char *suffix; // nullptr uses the proper name; "" is the major triad.
    std::vector<ChordRealization> realizations;
    struct Alias { int edo; std::string_view profile, suffix; };
    std::vector<Alias> aliases;
    const char *traditionalSuffix = nullptr;
};
std::span<const ChordIdentity> microtonalChordDictionary();
const char *traditionalChordSuffix(unsigned pitchClassMask);
}
