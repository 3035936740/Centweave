// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace cw {
enum class PitchNotation { TwelveTone, Frequency, Automatic, Kud, Lambda, Reference, Color, Degree };
enum class KeyPattern { Natural, Layered, Groups, Uniform, Custom, WhiteDegrees };
enum class KeyFace { White, Grey, Black };
struct KeyboardKey {
    KeyFace face=KeyFace::White;
    float width=1.f;
    std::string name, background;
    bool group=false, period=false;
    bool operator==(const KeyboardKey &) const = default;
};
struct KeyboardLayer {
    float width=1.f, brightness=.5f;
    std::string color;
    bool operator==(const KeyboardLayer &) const = default;
};
// Coordinates on ... Bb F C G D A E B F# ... with C at zero.
struct FifthRange {
    static constexpr int maxSteps=1000000; // numeric input guard, independent of EDO
    int origin=0,down=1,up=10;
    int length() const {return down+1+up;}
    int first() const {return origin-down;}
    int last() const {return origin+up;}
    FifthRange oriented(bool flats) const;
    bool valid() const {
        return origin>=-maxSteps && origin<=maxSteps && down>=0 && down<=maxSteps && up>=0 && up<=maxSteps;
    }
    bool operator==(const FifthRange &) const = default;
};
struct KeyboardLayout {
    bool tuning=false, bothNames=false, fifthChain=false;
    KeyPattern pattern=KeyPattern::Natural;
    std::array<KeyboardLayer,3> layers{{{1,.9f,{}},{.8f,.5f,{}},{.62f,.1f,{}}}};
    std::vector<KeyboardKey> keys=std::vector<KeyboardKey>(12);
    std::optional<FifthRange> arrowBases;
    // A marker or saved layout can retain its own leading spelling. Old
    // layouts inherit the application preference until explicitly edited.
    std::optional<bool> preferFlats;
    bool operator==(const KeyboardLayout &) const = default;
};
enum class MarkerKeyboardMode { Automatic, Off, Custom, WhiteDegrees };
}
