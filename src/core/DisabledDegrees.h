// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <nlohmann/json.hpp>

namespace cw {
// Project markers, scale appearance presets and custom scales share the same
// one-period indices. A missing list replaces the previous mask with an empty one.
inline std::vector<int> readDisabledDegrees(const nlohmann::json &data,const PatternPitchGrid *grid) {
    const auto it=data.find("disabledDegrees");
    if(it==data.end())return {};
    if(!grid || !it->is_array() || it->size()>maxTuningDegrees)
        throw std::invalid_argument("Invalid disabled scale degrees");
    const int count=grid->scale.mode=="edo"?grid->edo:int(grid->scale.intervals.size());
    std::vector<int> result;
    for(const auto &id:*it) {
        if(!grid->scale.periodic() || grid->scale.keyboardMapping || !id.is_number_integer() ||
           id<=(result.empty()?0:result.back()) || id>=count)
            throw std::invalid_argument("Invalid disabled scale degrees");
        result.push_back(id.get<int>());
    }
    return result;
}
} // namespace cw
