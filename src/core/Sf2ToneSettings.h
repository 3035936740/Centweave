// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace cw {
struct Sf2ToneControl {
    const char *label;
    double min, max, step;
};
// Also defines the order of the versioned project array and FluidSynth mapping.
inline constexpr std::array sf2ToneControls{
    Sf2ToneControl{"Attack offset (timecents)", -12000, 12000, 25},
    Sf2ToneControl{"Decay offset (timecents)", -12000, 12000, 25},
    Sf2ToneControl{"Sustain offset (dB)", -96, 96, .1},
    Sf2ToneControl{"Release offset (timecents)", -12000, 12000, 25},
    Sf2ToneControl{"Vibrato delay offset (timecents)", -12000, 12000, 25},
    Sf2ToneControl{"Vibrato depth offset (cents)", -1200, 1200, 1},
    Sf2ToneControl{"Vibrato rate offset (cents)", -3600, 3600, 10},
    Sf2ToneControl{"Filter cutoff offset (cents)", -12000, 12000, 25},
    Sf2ToneControl{"Filter resonance offset (dB)", -24, 24, .1},
    Sf2ToneControl{"Reverb send (%)", 0, 100, 1},
    Sf2ToneControl{"Chorus send (%)", 0, 100, 1},
};
struct Sf2ToneSettings {
    static constexpr std::size_t reverb = 9, chorus = 10;
    std::array<double,sf2ToneControls.size()> values{};
    bool operator==(const Sf2ToneSettings &) const = default;
};
inline void validateSf2Tone(const Sf2ToneSettings &tone) {
    for(std::size_t i=0;i<tone.values.size();++i) {
        const auto &control=sf2ToneControls[i];
        const auto value=tone.values[i];
        if(!std::isfinite(value) || value<control.min || value>control.max)
            throw std::invalid_argument("Invalid SoundFont tone parameter");
    }
}
} // namespace cw
