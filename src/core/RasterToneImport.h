// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/RasterSettings.h"
#include <filesystem>
#include <string_view>
namespace cw {
// Non-realtime: imports only four custom tone slots, never plugin code or paths.
RasterToneBank parseRasterToneBank(std::string_view);
RasterToneBank importRasterToneBank(const std::filesystem::path &);
}
