// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <optional>
namespace cw {
struct EffectLocation {std::size_t bus,slot;};
inline std::optional<EffectLocation> effectLocation(const Document &document,const std::string &id){
    if(id.empty())return {};
    for(std::size_t bus=0;bus<document.mixer.size();++bus)
        for(std::size_t slot=0;slot<document.mixer[bus].effects.size();++slot)
            if(document.mixer[bus].effects[slot].id==id)return EffectLocation{bus,slot};
    return {};
}
}
