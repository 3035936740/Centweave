// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/TuningRatio.h"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace cw {struct Marker;}
namespace cw::rankScale {
// The optional cent trim is stored alongside the unchanged written generator.
struct GeneratorSetting { std::string base; double baseCents=0., trim=0.; };
GeneratorSetting generatorSetting(std::string_view token);
// Read the actual recipe, never infer a temperament from a scale name or note count.
struct Axis {
    double cents;
    std::optional<TuningRatio> ratio;
    int up=0,down=0;
};
struct Recipe {
    int rank,periods;
    double periodCents,firstGenerator;
    std::vector<Axis> axes; // period, then G1, G2, ...
    bool supportsOctaveRtt() const;
    bool fitsPreset(std::size_t rows) const;
};
std::optional<Recipe> verifiedRecipe(const Marker &);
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
