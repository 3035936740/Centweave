// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include "gui/Theme.h"
#include <algorithm>

namespace cw {
using ArrangementTrackOverrides = std::array<std::optional<std::uint32_t>, Clip::maxRow + 1>;

inline ArrangementTrackOverrides arrangementTrackOverrides(const Document &document, const gui::Theme &theme) {
    ArrangementTrackOverrides result{};
    // Older projects stored the palette index on each instrument.
    for(const auto &channel : document.channels) {
        if(!channel.arrangementColor)continue;
        for(const auto &clip : document.clips)
            if(clip.channelId == channel.id && !result[std::size_t(clip.row)])
                result[std::size_t(clip.row)] = theme.clipColors[channel.arrangementColor - 1] & 0xffffffu;
    }
    for(const auto &[row,track] : document.arrangementTracks)
        if(track.color || track.automaticColor)result[std::size_t(row)] = track.color;
    return result;
}

inline gui::Rgba arrangementTrackColor(const ArrangementTrackOverrides &overrides, const gui::Theme &theme, int row) {
    const auto &color = overrides[std::size_t(row)];
    return color ? (0xff000000u | *color) : theme.clipColors[std::size_t(row) % theme.clipColors.size()];
}

inline gui::Rgba arrangementPatternColor(const Pattern &pattern, gui::Rgba track) {
    return pattern.clipColor ? (0xff000000u | *pattern.clipColor) : track;
}
} // namespace cw
