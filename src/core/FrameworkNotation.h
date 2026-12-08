// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"

namespace cw {
struct FrameworkPitchLabel {
    std::string name;
    std::optional<std::uint32_t> rgb;
};

// Part V of Alt-Tuner Manual and Primer uses Ups and Downs for equal
// divisions and Color Notation for ratios. A grid carries its own tonic.
class FrameworkNotation {
    struct Degree {
        double cents;
        int diatonic, semitones;
        std::string color;
        std::optional<std::uint32_t> rgb;
    };
    double reference_, tonicLog2_;
    int tonicMidi_, tonicLetter_, edo_;
    bool flats_;
    std::vector<Degree> degrees_;

public:
    FrameworkNotation(const TuningScale &scale, int edo, double reference, bool flats,
                      std::optional<int> tonicMidi = {});
    FrameworkPitchLabel label(double hz) const;
};

TuningScale chromaticColorJustScale();
TuningScale chromaticJustFifths();
} // namespace cw
