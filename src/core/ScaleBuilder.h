// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <span>
#include <string_view>

namespace cw {
struct ScaleBuilderField {
    std::string_view label, initial;
};
struct ScaleBuilderSpec {
    std::string_view name;
    std::span<const ScaleBuilderField> fields;
};

namespace regular {
enum Field { PresetId, Fifth, FifthsUp, FifthsDown, Third, ThirdsUp, ThirdsDown, FieldCount };

struct Preset {
    std::string_view id, name, commas;
    int rank, primeLimit;
    double commaFraction, fifthCents, thirdCents;
    std::string_view fifthsUp, fifthsDown, thirdsUp, thirdsDown;
};

struct Tuning {
    double fifthCents, thirdCents;
    std::optional<double> seventhCents;
};

std::span<const Preset> presets();
std::vector<std::vector<int>> mapping(const Preset &);
const Preset *findPreset(std::string_view id);
std::vector<std::string> defaultInputs(const Preset &preset);
Tuning tuning(const Preset &preset, std::span<const std::string> values);
} // namespace regular

std::span<const ScaleBuilderSpec> scaleBuilderSpecs();
using ScaleAnalysis = std::vector<std::pair<std::string,std::string>>;
ScaleAnalysis scaleBuildAnalysis(std::size_t method, std::span<const std::string> values,
                                 const PatternPitchGrid &grid, std::string_view probe={});
PatternPitchGrid buildScale(std::size_t method, std::span<const std::string> values,double referenceHz=440.);
} // namespace cw
