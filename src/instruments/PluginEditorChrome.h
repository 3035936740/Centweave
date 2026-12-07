// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>

namespace cw {
enum class PluginPresetAction : std::uint32_t {None, Browse, Save, BrowseFavorites, Favorite, ShowName};

struct PluginEditorAppearance {
    // sRGB, 0xRRGGBB. Defaults match Centweave's dark theme.
    std::uint32_t top = 0x465057, bottom = 0x394248, activeTop = 0x56626a, activeBottom = 0x444f56;
    std::uint32_t border = 0x181d21, borderLight = 0x5c6971, text = 0xd6dee2, textBright = 0xf0f4f6;
    std::uint32_t muted = 0x8c99a0, highlight = 0x48545c;
    std::uint32_t menu = 0x2d353a, menuHover = 0xf7a03c, menuText = 0xced7dc, menuOnAccent = 0x221a10;
    std::uint32_t menuDisabled = 0x687379, accent = 0xf7a03c, close = 0xf0544c;
    bool presetsEnabled = true, showPresetName = true;
    int titleFont = 12, menuFont = 12, smallFont = 11, preferredFace = 0;
    float fontGamma = .8f;
    std::array<char, 1024> fontPath{}, preferredPath{};
    std::array<char, 128> presetName{};
    std::array<std::array<char, 128>, 5> actions{};
    bool operator==(const PluginEditorAppearance &) const = default;
};
} // namespace cw
