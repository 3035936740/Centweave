// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <filesystem>
namespace cw::gui {
// Writes an opaque RGB PNG of the surface (used for headless interface tests).
void writePng(const Surface &surface, const std::filesystem::path &path);
}
