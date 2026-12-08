// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <span>

namespace cw {
inline constexpr double defaultChordToleranceCents = 2.5;
inline constexpr double maxChordToleranceCents = 100.;

struct ChordGridPoint {
    std::int64_t degree = 0;
    double cents = 0;
};
class ChordTuning {
public:
    ChordTuning(const TuningScale &, int divisions, double referenceHz);
    const TuningScale scale;
    const int divisions;
    std::string label;
    int edo = 0; // Set only for equal divisions of an octave, including equivalent SCL files.
    double period = 1200., origin = 0.;
    bool chromatic = false;
    double at(std::int64_t degree) const;
    std::optional<ChordGridPoint> nearest(double cents) const;
private:
    std::vector<double> degrees_;
    std::vector<ChordGridPoint> ordered_;
};

struct ChordVoice {
    double cents, baseCents; // Both relative to the project reference, before any 12-tone spelling.
    const ChordTuning *tuning;
    std::uint64_t occurrence;
    double globalCents = 0;
    bool operator==(const ChordVoice &) const = default;
};
struct MicroChordCandidate {
    std::string_view id, name;
    std::string symbol;
    std::uint64_t rootVoice;
    double rootCents, score, maxError;
    std::vector<std::string> evidence;
    std::vector<std::optional<double>> residuals; // In sounding order. An independent bass has no chord-role residual.
    enum class Spelling { Other, Chromatic, Traditional };
    Spelling spelling = Spelling::Other;
    double namingBias = 0.; // Breaks ties at the displayed cent precision.
};
struct MicroChordResult {
    std::string symbol = "N.C.", notes, intervalsAboveBass, native, tuning, signature, intervalReading;
    std::vector<MicroChordCandidate> candidates;
    std::optional<MicroChordCandidate> structure; // Descriptive title when no reading meets the selected tolerance.
    bool missingMapping = false;
    double rootMergeCents = .01;
    const MicroChordCandidate *reading(const ChordAnnotation &, std::span<const ChordVoice>) const;
};
std::string chordTuningName(const TuningScale &, int divisions);
std::string chordRootLabel(const ChordVoice &, bool flats);
std::string chordPitchLabel(const ChordVoice &, bool flats, std::string_view suffix = {});
MicroChordResult recognizeMicroChord(std::vector<ChordVoice>, bool flats, double tolerance, int namingEdo);
}
