// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/MenuAppearance.h"
#include "instruments/PluginEditorChrome.h"

namespace cw::gui {
inline constexpr int presetMenuWidth = 248;
inline constexpr struct PresetMenuEntry {
    const char *label;
    Icon icon;
    PluginPresetAction action;
} presetMenuEntries[]{
    {"Browse presets...", Icon::FolderOpen, PluginPresetAction::Browse},
    {"Save preset as...", Icon::Save, PluginPresetAction::Save},
    {"Browse preset favorites...", Icon::Star, PluginPresetAction::BrowseFavorites},
    {"Add preset to favorites...", Icon::StarFilled, PluginPresetAction::Favorite},
    {"Show preset name", Icon::None, PluginPresetAction::ShowName},
};
} // namespace cw::gui
