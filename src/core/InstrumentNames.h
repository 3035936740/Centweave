// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <charconv>

namespace cw {
inline std::string uniqueInstrumentName(std::span<const Channel> channels, std::string_view base) {
    const auto used = [&](std::string_view name) {return std::ranges::find(channels, name, &Channel::name) != channels.end();};
    if (!used(base)) return std::string(base);
    const auto prefix = std::string(base) + " #";
    for (std::size_t number = 2;; ++number) {
        auto candidate = prefix + std::to_string(number);
        if (!used(candidate)) return candidate;
    }
}

inline std::string_view instrumentNameBase(std::string_view name) {
    const auto suffixAt = name.rfind(" #");
    if (suffixAt == std::string_view::npos || suffixAt == 0) return name;
    const auto suffix = name.substr(suffixAt + 2);
    std::size_t number = 0;
    const auto end = suffix.data() + suffix.size();
    const auto [position, error] = std::from_chars(suffix.data(), end, number);
    return error == std::errc{} && position == end && number >= 2 ? name.substr(0, suffixAt) : name;
}
} // namespace cw
