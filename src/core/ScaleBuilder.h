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

std::span<const ScaleBuilderSpec> scaleBuilderSpecs();
PatternPitchGrid buildScale(std::size_t method, std::span<const std::string> values);
} // namespace cw
