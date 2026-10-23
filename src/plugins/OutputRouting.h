// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include <algorithm>
#include <stdexcept>
namespace cw {
inline Channel reconcileOutputPorts(const Channel &source,const std::vector<PluginOutputBus> &ports,bool removeMissing=false){
    if(source.kind!="clap" || source.pluginOutputIds.empty() || source.pluginOutputIds.size()!=source.pluginOutputRoutes.size())throw std::invalid_argument("Stable CLAP routes required");
    if(ports.empty() || ports.size()>32)throw std::invalid_argument("Unsupported output layout");
    auto result=source;
    if(removeMissing){
        result.pluginOutputIds.clear();result.pluginOutputRoutes.clear();
        for(std::size_t i=0;i<source.pluginOutputIds.size();++i){
            if(std::any_of(ports.begin(),ports.end(),[&](const auto &port){return port.id==source.pluginOutputIds[i];})){
                result.pluginOutputIds.push_back(source.pluginOutputIds[i]);result.pluginOutputRoutes.push_back(source.pluginOutputRoutes[i]);
            }
        }
    }
    std::vector<std::uint32_t> seen;
    for(const auto &port:ports){
        if(!port.stableId || port.id==0xffffffffu || std::find(seen.begin(),seen.end(),port.id)!=seen.end())throw std::invalid_argument("Invalid output identity");
        seen.push_back(port.id);
        if(std::find(result.pluginOutputIds.begin(),result.pluginOutputIds.end(),port.id)==result.pluginOutputIds.end()){
            if(result.pluginOutputIds.size()>=32)throw std::invalid_argument("Retained output routes exceed 32; remove obsolete routes before adding ports");
            result.pluginOutputIds.push_back(port.id);result.pluginOutputRoutes.push_back(-1);
        }
    }
    return result;
}
}
