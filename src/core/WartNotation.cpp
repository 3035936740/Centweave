// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/WartNotation.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>

namespace cw {
std::optional<WartVal> parseWart(std::string_view text, unsigned minimumColumns) {
    if (text.empty() || text.size() > 128 || minimumColumns > wartPrimes.size()) return {};
    const auto isLetter = [](char c) { return c >= 'a' && c <= 'z'; };
    int divisions = 0;
    const auto end = text.data() + text.size();
    const auto [suffix, error] = std::from_chars(text.data(), end, divisions);
    if (error != std::errc{} || divisions <= 0) return {};
    unsigned columns = std::max(2u, minimumColumns);
    std::array<int, wartPrimes.size()> counts{};
    for (auto p = suffix; p != end; ++p) {
        if (!isLetter(*p)) return {};
        const auto index = unsigned(*p - 'a');
        ++counts[index];
        columns = std::max(columns, index + 1);
    }
    WartVal val{divisions, {}};
    val.steps.reserve(columns);
    for (unsigned i = 0; i < columns; ++i) {
        const double exact = divisions * std::log2(double(wartPrimes[i]));
        const double nearest = std::round(exact);
        // Rank successive integers by distance. At an exact integer take the higher neighbor first.
        const int count = counts[i];
        const int firstDirection = exact >= nearest ? 1 : -1;
        const int offset = firstDirection * (count % 2 ? (count + 1) / 2 : -count / 2);
        const double mapped = nearest + offset;
        if (mapped > std::numeric_limits<int>::max()) return {};
        val.steps.push_back(static_cast<int>(mapped));
    }
    return val;
}

std::optional<WartVal> edoNotationVal(int edo, std::string_view text) {
    auto val = text.empty() ? parseWart(std::to_string(edo)) : parseWart(text);
    if (!val || val->divisions != edo || val->steps[0] != edo) return {};
    return val;
}
}
