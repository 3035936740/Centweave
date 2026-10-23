// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorkerProtocol.h"
#include "instruments/IInstrument.h"
#include <span>
namespace cw {
// Non-realtime control boundary. Names may change without changing routing.
inline bool matchesWorkerOutputLayout(const worker::Wire &wire,std::span<const PluginOutputBus> buses) {
    if(buses.size()!=wire.busCount || buses.size()>wire.buses.size())return false;
    for(std::size_t i=0;i<buses.size();++i){
        const auto &before=wire.buses[i];const auto &after=buses[i];
        if(before.channels!=after.channels || bool(before.main)!=after.main || bool(before.stableId)!=after.stableId)return false;
        if(after.stableId && before.id!=after.id)return false;
    }
    return true;
}
}
