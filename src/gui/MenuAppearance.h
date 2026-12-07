// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Font.h"
#include "gui/Icons.h"
#include "gui/Theme.h"

namespace cw::gui {
inline constexpr float menuPadding = 3, menuItemHeight = 22, menuLabelHeight = 20;

inline void drawMenuItem(DrawList &draw, Font &font, const Theme &theme, Rect row, std::string_view label,
                         std::string_view shortcut, bool checked, bool enabled, bool hovered, Icon icon) {
    if (hovered) draw.fill(row, theme.menuHover);
    const auto text = !enabled ? theme.textDisabled : hovered ? theme.textOnAccent : theme.menuText;
    const Rect iconBox{row.x + 5, row.cy() - 6, 12, 12};
    if (checked) drawIcon(draw, Icon::Check, iconBox, hovered ? theme.textOnAccent : theme.accent);
    else if (icon != Icon::None) drawIcon(draw, icon, iconBox, hovered ? theme.textOnAccent : theme.textDim);
    const float shortcutWidth = shortcut.empty() ? 0 : font.measure(shortcut, theme.smallFont) + 12;
    draw.textIn(font, {row.x + 24, row.y, row.w - 30 - shortcutWidth, row.h}, label, text, theme.fontSize);
    if (!shortcut.empty())
        draw.textIn(font, {row.right() - shortcutWidth - 4, row.y, shortcutWidth, row.h}, shortcut,
                    hovered ? theme.textOnAccent : theme.menuShortcut, theme.smallFont, Align::Right);
}

inline void drawMenuLabel(DrawList &draw, Font &font, const Theme &theme, Rect row, std::string_view label) {
    draw.textIn(font, row.shrink(8, 0), label, theme.textDim, theme.smallFont);
}
} // namespace cw::gui
