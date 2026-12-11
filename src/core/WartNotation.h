// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace cw {
inline constexpr std::array wartPrimes{2,3,5,7,11,13,17,19,23,29,31,37,41,
                                      43,47,53,59,61,67,71,73,79,83,89,97,101};
struct WartVal {
    int divisions;
    std::vector<int> steps; // One row, in ascending prime order.
    int fifth() const { return steps[1] - steps[0]; }
    std::int64_t sharpness() const { return 7LL * fifth() - 4LL * steps[0]; }
};
// Octave-based wart: number followed by zero or more prime letters.
// Return the 2 and 3 columns plus every column through the highest requested prime.
std::optional<WartVal> parseWart(std::string_view text, unsigned minimumColumns = 2);
// A piano-roll EDO divides 2/1 into exactly edo steps. Empty selects the patent val.
std::optional<WartVal> edoNotationVal(int edo, std::string_view text);
}
