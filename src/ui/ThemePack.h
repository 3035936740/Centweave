// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Localization.h"
#include "gui/Theme.h"
#include <filesystem>

namespace cw {
struct ThemePack {
    std::string id;
    std::filesystem::path source;
    bool bundled = false;
    TranslationTable names;
    gui::Theme theme;
    std::shared_ptr<const gui::Texture> cover;
    std::string_view title(std::string_view locale) const;
};
ThemePack readThemePack(const std::filesystem::path &, bool loadTextures, std::string *validatedBytes = nullptr);
std::shared_ptr<const gui::Texture> readPackTexture(std::string_view png, std::size_t &pixelsLeft);
}
