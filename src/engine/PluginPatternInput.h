// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
namespace cw {
// An explicit Clip override retargets one origin; independent origins cannot
// be merged. Preserve stale source data and reject playback instead of loading
// another plugin's private state into the current instrument.
inline const Pattern::PluginInputState *patternPluginInput(const Pattern &pattern,const Clip &clip,const Channel &source){
    const Pattern::PluginInputState *state=nullptr;
    if(!clip.channelId.empty() && clip.channelId!=source.id)return nullptr;
    if(!clip.channelId.empty() && !clip.channelScoped){
        if(pattern.pluginInputStates.size()>1)throw std::runtime_error("Cannot merge independent plugin input origins through a Clip override");
        if(!pattern.pluginInputStates.empty())state=&pattern.pluginInputStates[0];
    }else{
        const auto found=std::find_if(pattern.pluginInputStates.begin(),pattern.pluginInputStates.end(),[&](const auto &s){return s.channelId==source.id;});
        if(found!=pattern.pluginInputStates.end())state=&*found;
    }
    if(state && (state->sourceKind!=source.kind || state->sourceAsset!=source.asset || state->sourceIndex!=source.preset))
        throw std::runtime_error("Plugin input initial history belongs to a different instrument; original data retained");
    return state;
}
} // namespace cw
