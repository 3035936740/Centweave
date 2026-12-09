// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <string_view>

namespace cw {
TuningScale parseAnaMarkTun(std::string_view text, std::string_view fallbackName = {});
TuningScale parseSonicWeaveInterchange(std::string_view text, std::string_view fallbackName = {});
}
