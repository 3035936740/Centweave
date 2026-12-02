// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include <algorithm>
#include <stdexcept>
namespace cw {
inline bool samePluginPortAtIndex(const PluginOutputBus &a,const PluginOutputBus &b) noexcept {
    return a.id==b.id && a.channels==b.channels && a.main==b.main && a.stableId==b.stableId &&
           (a.stableId || a.name==b.name);
}
inline bool samePluginPortLayout(std::span<const PluginOutputBus> before,std::span<const PluginOutputBus> after) noexcept {
    return std::equal(before.begin(),before.end(),after.begin(),after.end(),samePluginPortAtIndex);
}
// Map a fixed graph's logical ports to a receiver's physical ordinals.
// If a layout differs, every matched identity must be unique on both sides.
// A missing auxiliary output can retain its logical slot as silence.
inline constexpr std::uint8_t missingPluginPort=UINT8_MAX;
inline bool mapPluginPortOrder(std::span<const PluginOutputBus> expected,
                               std::span<const PluginOutputBus> actual,
                               std::span<std::uint8_t> order,
                               bool allowAuxiliaryChanges=false) noexcept {
    if(expected.size()>order.size() || actual.size()>order.size() ||
       (!allowAuxiliaryChanges && expected.size()!=actual.size()))return false;
    if(std::equal(expected.begin(),expected.end(),actual.begin(),actual.end(),samePluginPortAtIndex)){
        for(std::size_t i=0;i<expected.size();++i)order[i]=std::uint8_t(i);
        return true;
    }
    for(std::size_t i=0;i<expected.size();++i){
        const auto &port=expected[i];
        const auto matches=[&](const auto &candidate){
            return port.stableId==candidate.stableId &&
                   (port.stableId?port.id==candidate.id:!port.name.empty() && port.name==candidate.name);
        };
        const auto count=std::count_if(actual.begin(),actual.end(),matches);
        if(std::count_if(expected.begin(),expected.end(),matches)!=1 || count>1)return false;
        if(count==0){
            if(!allowAuxiliaryChanges || port.main)return false;
            order[i]=missingPluginPort;
            continue;
        }
        const auto physical=std::find_if(actual.begin(),actual.end(),matches);
        if(physical->channels!=port.channels || physical->main!=port.main)return false;
        order[i]=std::uint8_t(physical-actual.begin());
    }
    const auto mapped=order.first(expected.size());
    for(std::size_t i=0;i<actual.size();++i)
        if(actual[i].main && std::find(mapped.begin(),mapped.end(),i)==mapped.end())return false;
    return true;
}
// A replacement module can have a different native label or ID for its
// only main output. The mixer has just one unambiguous role to retain.
inline bool mapInstrumentMainOutput(std::span<const PluginOutputBus> expected,
                                    std::span<const PluginOutputBus> actual,
                                    std::span<std::uint8_t> order) noexcept {
    if(expected.size()!=1 || actual.size()!=1 || order.empty() ||
       !expected.front().main || !actual.front().main ||
       expected.front().channels!=actual.front().channels)return false;
    order.front()=0;
    return true;
}
inline bool isPluginAuxiliaryInput(std::span<const PluginInputBus> ports, std::size_t index) noexcept {
    // Input zero carries the insert signal. Other main inputs cannot be assigned sidechain sends.
    return index > 0 && index < ports.size() && !ports[index].main;
}
inline std::vector<int> reconcileVst3OrdinalOutputs(const std::vector<int> &routes,
        const std::vector<PluginOutputBus> &before,const std::vector<PluginOutputBus> &after,
        const char *layoutError="Program output layout changed; disable separate outputs before selecting this program."){
    if(routes.empty())return {};
    if(before.size()!=routes.size() || after.empty() || after.size()>32)
        throw std::runtime_error(layoutError);
    // VST3 exposes an index, name, width and role, without a stable port ID.
    const auto same=[](const auto &a,const auto &b){
        return a.name==b.name && a.channels==b.channels && a.main==b.main;
    };
    if(before.size()==after.size() && std::equal(before.begin(),before.end(),after.begin(),same))return routes;
    std::vector<int> result(after.size(),-1);
    for(std::size_t i=0;i<before.size();++i){
        if(routes[i]<0)continue;
        const auto &old=before[i];
        const auto matches=[&](const auto &port){return same(old,port);};
        if(old.name.empty() || std::count_if(before.begin(),before.end(),matches)!=1 ||
            std::count_if(after.begin(),after.end(),matches)!=1)
            throw std::runtime_error(layoutError);
        const auto port=std::find_if(after.begin(),after.end(),matches);
        result[std::size_t(port-after.begin())]=routes[i];
    }
    return result;
}
inline Vst3OutputIdentity vst3OutputIdentity(const PluginOutputBus &port){
    return {port.name,port.channels,port.main};
}
inline std::vector<int> resolveVst3OutputRoutes(const Channel &source,std::span<const PluginOutputBus> ports){
    const auto &saved=source.vst3OutputIdentities;
    if(saved.size()!=source.pluginOutputRoutes.size())
        throw std::runtime_error("VST3 output identities do not match saved routes");
    std::vector<int> result(ports.size(),-1);
    for(std::size_t i=0;i<ports.size();++i){
        const auto identity=vst3OutputIdentity(ports[i]);
        const auto found=std::find(saved.begin(),saved.end(),identity);
        if(found==saved.end())continue;
        const auto matches=[&](const auto &port){return vst3OutputIdentity(port)==identity;};
        if(std::count_if(ports.begin(),ports.end(),matches)!=1)
            throw std::runtime_error("Ambiguous VST3 output identity");
        result[i]=source.pluginOutputRoutes[std::size_t(found-saved.begin())];
    }
    return result;
}
inline Channel assignVst3OutputRoute(Channel source,std::span<const PluginOutputBus> logical,
                                     std::span<const PluginOutputBus> additions,std::size_t output,int route){
    if(source.kind!="vst3" || output>=additions.size() || route<0)
        throw std::invalid_argument("Invalid new VST3 output route");
    if(source.vst3OutputIdentities.empty()){
        if(logical.size()!=source.pluginOutputRoutes.size())
            throw std::invalid_argument("VST3 output layout changed");
        for(const auto &port:logical)source.vst3OutputIdentities.push_back(vst3OutputIdentity(port));
    }
    const auto identity=vst3OutputIdentity(additions[output]);
    const auto matches=[&](const auto &port){return vst3OutputIdentity(port)==identity;};
    if(std::count_if(additions.begin(),additions.end(),matches)!=1 ||
       std::any_of(logical.begin(),logical.end(),matches))
        throw std::invalid_argument("Ambiguous VST3 output identity");
    const auto saved=std::find(source.vst3OutputIdentities.begin(),source.vst3OutputIdentities.end(),identity);
    if(saved==source.vst3OutputIdentities.end()){
        if(source.vst3OutputIdentities.size()>=32)
            throw std::invalid_argument("VST3 output routing capacity exceeded");
        source.vst3OutputIdentities.push_back(identity);
        source.pluginOutputRoutes.push_back(route);
    }else source.pluginOutputRoutes[std::size_t(saved-source.vst3OutputIdentities.begin())]=route;
    auto distinct=source.vst3OutputIdentities;
    std::sort(distinct.begin(),distinct.end());
    if(std::adjacent_find(distinct.begin(),distinct.end())!=distinct.end() ||
       std::any_of(distinct.begin(),distinct.end(),[](const auto &port){return port.name.empty() || !port.channels || port.channels>64;}))
        throw std::invalid_argument("VST3 output identities must be unique and named");
    return source;
}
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
