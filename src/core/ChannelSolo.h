#pragma once
#include "core/Model.h"
#include <algorithm>

namespace cw {
inline bool channelMutedByMix(bool muted, bool solo, bool anySolo) noexcept {
    return anySolo ? !solo : muted;
}

inline bool hasChannelSolo(const Document &document) {
    return std::ranges::any_of(document.channels, &Channel::solo);
}

inline void toggleChannelSolo(Channel &selected) {
    selected.solo = !selected.solo;
}
}
