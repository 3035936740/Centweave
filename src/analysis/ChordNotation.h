// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cw {
struct NativeChordTone {
    std::int64_t degree = 0;
    double cents = 0;
    bool operator==(const NativeChordTone &) const = default;
};
struct NativeChord {
    std::string root;
    double rootCents = 0, globalCents = 0;
    bool continuous = false;
    std::vector<NativeChordTone> voices;
    bool operator==(const NativeChord &) const = default;
};
std::optional<NativeChord> parseNativeChord(std::string_view);
std::string formatNativeChord(const NativeChord &);
std::string chordCents(double value, bool signedValue = false);
}
