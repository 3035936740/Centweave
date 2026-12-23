// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"

namespace cw {
// Only controls read atomically by AudioEngine::updateMix. Compare the
// entire remaining document so even a simultaneous note or automation
// change must go through the scheduler.
inline bool onlyMixLevelsChanged(const Document &before,const Document &after){
    if(before.channels.size()!=after.channels.size() || before.mixer.size()!=after.mixer.size() ||
       (before.masterGain==after.masterGain && before.channels==after.channels && before.mixer==after.mixer))return false;
    auto adjusted=before;
    adjusted.masterGain=after.masterGain;
    const auto levels=[](auto &a,const auto &b){
        a.gain=b.gain;a.pan=b.pan;a.muted=b.muted;a.solo=b.solo;
    };
    for(std::size_t i=0;i<after.channels.size();++i)levels(adjusted.channels[i],after.channels[i]);
    for(std::size_t i=0;i<after.mixer.size();++i)levels(adjusted.mixer[i],after.mixer[i]);
    return adjusted==after;
}
} // namespace cw
