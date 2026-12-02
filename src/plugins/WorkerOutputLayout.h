// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorkerProtocol.h"
#include "instruments/IInstrument.h"
#include <span>
#include <algorithm>
namespace cw {
// Validate into a temporary buffer so a rejected layout never partially replaces
// preparation metadata. Only used before publication, on the control thread.
template<std::size_t Size>
inline bool writeWorkerBusLayout(std::array<worker::OutputBus,Size> &target,std::uint32_t &count,std::span<const PluginOutputBus> buses,bool allowEmpty) {
    if((buses.empty() && !allowEmpty) || buses.size()>target.size())return false;
    auto next=std::array<worker::OutputBus,Size>{};
    for(std::size_t i=0;i<buses.size();++i){
        const auto &bus=buses[i];
        if(!bus.channels || bus.channels>8 || bus.name.size()>=next[i].name.size())return false;
        if(bus.stableId)for(std::size_t j=0;j<i;++j)if(buses[j].stableId && buses[j].id==bus.id)return false;
        auto &entry=next[i];entry.id=bus.id;entry.channels=bus.channels;entry.main=bus.main;entry.stableId=bus.stableId;
        std::copy(bus.name.begin(),bus.name.end(),entry.name.begin());
    }
    target=next;count=static_cast<std::uint32_t>(buses.size());return true;
}
inline bool writeWorkerOutputLayout(worker::Wire &wire,std::span<const PluginOutputBus> buses){return writeWorkerBusLayout(wire.buses,wire.busCount,buses,false);}
inline bool writeWorkerInputLayout(worker::Wire &wire,std::span<const PluginInputBus> buses){return writeWorkerBusLayout(wire.inputBuses,wire.inputBusCount,buses,true);}
inline bool writeWorkerLayouts(worker::Wire &wire,std::span<const PluginInputBus> inputs,std::span<const PluginOutputBus> outputs){
    decltype(wire.inputBuses) in{};
    decltype(wire.buses) out{};
    std::uint32_t inputCount=0,outputCount=0;
    if(!writeWorkerBusLayout(in,inputCount,inputs,true) || !writeWorkerBusLayout(out,outputCount,outputs,false))return false;
    unsigned channels=0;for(const auto &bus:inputs)channels+=bus.channels;for(const auto &bus:outputs)channels+=bus.channels;if(channels>128)return false;
    wire.inputBuses=in;wire.inputBusCount=inputCount;wire.buses=out;wire.busCount=outputCount;return true;
}
// Non-realtime control boundary. Names may change without changing routing.
inline bool matchesWorkerBusLayout(std::span<const worker::OutputBus> beforeBuses,std::uint32_t count,std::span<const PluginOutputBus> buses) {
    if(buses.size()!=count || buses.size()>beforeBuses.size())return false;
    for(std::size_t i=0;i<buses.size();++i){
        const auto &before=beforeBuses[i];const auto &after=buses[i];
        if(before.channels!=after.channels || bool(before.main)!=after.main || bool(before.stableId)!=after.stableId)return false;
        if(after.stableId && before.id!=after.id)return false;
    }
    return true;
}
inline bool matchesWorkerOutputLayout(const worker::Wire &wire,std::span<const PluginOutputBus> buses){return matchesWorkerBusLayout(wire.buses,wire.busCount,buses);}
inline bool matchesWorkerInputLayout(const worker::Wire &wire,std::span<const PluginInputBus> buses){return matchesWorkerBusLayout(wire.inputBuses,wire.inputBusCount,buses);}
}
