// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace cw {
class IInstrument;
// Transient export metadata. The native state still carries all opaque
// program data, while these controls start at their pre-playback values.
using PluginAutomationOrigin = std::pair<std::uint32_t,double>;
void attachPluginAutomationOrigins(std::string &snapshot, std::span<const PluginAutomationOrigin> origins);
bool canPrimeClapAutomation(const IInstrument &plugin, std::uint32_t id) noexcept;
}
