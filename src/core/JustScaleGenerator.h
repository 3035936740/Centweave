// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/ScaleBuilder.h"
#include <array>

namespace cw {
enum class JiMode { Free, Prime, Subgroup, Neji, Detemper, Fifths, Harmonics, Ringer, Optimized };
inline constexpr std::array<std::string_view,9> jiModes{
    "Free JI","Prime Limit JI","Custom Subgroup JI","NEJI","Detempering",
    "Pythagorean","Harmonic Series","Ringer Scale","Optimized JI"};
namespace ji {
enum Field { Mode, Size, Limit, Frequency, Period, Ratios, Subgroup, Val, Complexity, Deviation,
             Required, PairWeight, Down, Partial, Bound, Denominator, Structure, ValBasis, ValWarts };
inline constexpr ScaleBuilderField fields[]{
    {"Generation mode","NEJI"},{"Scale size","13"},{"Prime limit","Auto"},{"Base frequency (Hz)",""},
    {"Period","2/1"},{"Frequency ratios","1/1 9/8 5/4 4/3 3/2 5/3 15/8 2/1"},
    {"Subgroup","2.3.7"},{"Val / wart",""},{"Complexity weight","3"},{"Maximum grid deviation","40"},
    {"Required intervals","3/2 4/3"},{"Pairwise weight","1"},{"Generators down","0"},
    {"Lowest partial","8"},{"Ratio search bound","128"},{"Harmonic denominator","0"},
    {"Structure","aperiodic"},{"Subgroup",""},{"Basis Warts",""}};
}
JiMode jiMode(std::string_view name);
PatternPitchGrid generateJustScale(std::span<const std::string> values,double referenceHz);
}
