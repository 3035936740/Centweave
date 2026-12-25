// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"

namespace cw {
struct FrameworkPitchLabel {
    std::string name;
    std::optional<std::uint32_t> rgb;
    char nominal = 0;
    int period = 0, alteration = 0, arrows = 0;
    bool natural = false;
    double frequency = 0., offsetCents = 0.;
};

struct EdoSpelling { int letter = -1, alteration = 0, micro = 0, octave = 0; };
std::string fifthBaseName(int coordinate);
// The enharmonic pair at a 12-key selector is not a pair of equivalent
// coordinates. In particular F sharp is +6, G flat is -6.
int fifthCoordinate(int pitchClass,bool flats);
int fifthPitchClass(int coordinate);

struct FifthChain {
    int edo, fifth;
    int sharpSteps() const {return 7*fifth-4*edo;}
    bool singleStep() const {return std::abs(sharpSteps())==1;}
    int cycle() const;
    int maxLength() const;
    FifthRange defaults(bool flats) const;
    // Resolve a saved window against the active EDO without truncating the
    // user's original range when a different marker temporarily takes over.
    FifthRange resolve(FifthRange requested,bool flats) const;
};

// Part V of Alt-Tuner Manual and Primer uses Ups and Downs for equal
// divisions and Color Notation for ratios. A grid carries its own tonic.
class FrameworkNotation {
    struct Degree {
        double cents;
        int diatonic, semitones;
        std::string color;
        std::optional<std::uint32_t> rgb;
        std::map<int,int> factors;
    };
    double reference_, tonicLog2_;
    int tonicMidi_, tonicLetter_, edo_;
    int fifthSteps_ = 0;
    bool flats_;
    double periodCents_=1200.;
    int periodDiatonic_=7,periodSemitones_=12;
    std::map<int,int> periodColors_;
    std::vector<Degree> degrees_;
    std::vector<EdoSpelling> spellings_;

public:
    FrameworkNotation(const TuningScale &scale, int edo, double reference, bool flats,
                      std::optional<int> tonicMidi = {}, std::string_view wart = {});
    FrameworkPitchLabel label(double hz) const;
    void setArrowBases(FifthRange range);
    // Steps from the marker tonic. A preferred base such as C, Db or B# selects an enharmonic spelling.
    std::string edoStepName(int step, std::string_view preferredNote = {}) const;
    EdoSpelling edoSpelling(int step, std::string_view preferredNote = {}) const;
    int sharpSteps() const {return 7*fifthSteps_-4*edo_;}
};

TuningScale chromaticColorJustScale();
bool supportsRatioNotation(const TuningScale &scale);
TuningScale chromaticJustFifths();
TuningScale ascendingPythagoreanScale();
TuningScale justFifths41();
} // namespace cw
