// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace cw::rankScale {
inline constexpr std::string_view name="Rank-N";
inline constexpr std::string_view legacyName="Rank-2 temperament";
// Keep the old five positional fields intact. Each additional generator
// appends its own interval, upward count and downward count.
inline constexpr std::size_t period=3, repeats=4, baseFields=5, stride=3, maxGenerators=32;
constexpr std::size_t offset(std::size_t row) {
    return row==0?0:baseFields+(row-1)*stride;
}
constexpr bool validSize(std::size_t size) {
    return size>=baseFields && size<=offset(maxGenerators) && (size-baseFields)%stride==0;
}
constexpr std::size_t generators(std::size_t size) {
    return 1+(size-baseFields)/stride;
}
// The recipe ID stays Rank-N. Its display name includes the period axis.
inline std::string displayName(std::size_t size) {
    return validSize(size) ? "Rank-"+std::to_string(1+generators(size)) : std::string(name);
}
} // namespace cw::rankScale
