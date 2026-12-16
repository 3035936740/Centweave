// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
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
struct KeyboardLayout {
    bool tuning=false, bothNames=false, fifthChain=false;
    KeyPattern pattern=KeyPattern::Natural;
    std::array<KeyboardLayer,3> layers{{{1,.9f,{}},{.8f,.5f,{}},{.62f,.1f,{}}}};
    std::vector<KeyboardKey> keys=std::vector<KeyboardKey>(12);
    bool operator==(const KeyboardLayout &) const = default;
};
enum class MarkerKeyboardMode { Automatic, Off, Custom, WhiteDegrees };
}
