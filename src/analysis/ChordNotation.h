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
    bool continuous = false; // The tones hold measured intervals instead of degree offsets.
    std::vector<NativeChordTone> voices;
    bool operator==(const NativeChord &) const = default;
};
std::optional<NativeChord> parseNativeChord(std::string_view);
std::string formatChordDegree(std::int64_t);
std::string formatNativeChord(const NativeChord &, bool preservePrecision = false);
std::string chordCents(double value, bool signedValue = false);
std::size_t chordCentGroupLength(std::string_view);
}
