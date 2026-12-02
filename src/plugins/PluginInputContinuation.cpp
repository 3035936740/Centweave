// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputContinuation.h"
#include <stdexcept>
#include <map>
#include <tuple>
#include "core/MidiControlInput.h"
namespace cw {
namespace {
using DeviceKey=std::pair<std::uint64_t,unsigned>;
using DeviceValue=std::tuple<unsigned,unsigned,unsigned>;
std::pair<unsigned,DeviceValue> rawIdentity(const PluginPresetControl &event);
void validate(const PluginInputContinuation &snapshot){
    for(double cents:snapshot.masterPitch)if(!std::isfinite(cents) || cents < -12800 || cents > 12800)throw std::invalid_argument("Invalid input continuation master pitch");
    for(const auto *values:{&snapshot.masterPressure,&snapshot.masterBrightness})for(auto value:*values)if(value && (!std::isfinite(*value) || *value<0 || *value>1))throw std::invalid_argument("Invalid input continuation manager expression");
    if(snapshot.failed)throw std::invalid_argument("Failed input history requires repair before continuation");
    if(snapshot.controls.size()>PluginInputContinuation::capacity)throw std::invalid_argument("Input continuation history exceeds capacity");
    if(snapshot.rejectedDeviceControls.size()>PluginInputContinuation::capacity-snapshot.controls.size())throw std::invalid_argument("Input continuation receipts exceed capacity");
    for(const auto &event:snapshot.rejectedDeviceControls){
        if(!event.inputOrder || !snapshot.deviceSession || !std::visit([](const auto &value){using T=std::decay_t<decltype(value)>;if constexpr(std::is_same_v<T,MidiCCMessage> || std::is_same_v<T,MidiProgramMessage>)return value.valid();else return false;},event.control))
            throw std::invalid_argument("Invalid rejected device receipt");
    }
    if(!snapshot.inputOrders.empty() && snapshot.inputOrders.size()!=snapshot.controls.size())throw std::invalid_argument("Input continuation provenance length differs from controls");
    if(snapshot.inheritedControls>snapshot.controls.size() || (snapshot.inheritedControls && (!snapshot.deviceSession || snapshot.inputOrders.size()!=snapshot.controls.size())))throw std::invalid_argument("Invalid inherited input prefix");
    for(std::size_t i=0;i<snapshot.inheritedControls;++i)if(snapshot.inputOrders[i])throw std::invalid_argument("Inherited input prefix has current device receipts");
    if(!snapshot.inputOrders.empty())for(std::size_t i=0;i<snapshot.controls.size();++i)if(snapshot.inputOrders[i] && std::holds_alternative<PluginPresetParameter>(snapshot.controls[i]))throw std::invalid_argument("Host parameter has a device event identity");
    for(const auto &event:snapshot.controls){
        if(std::holds_alternative<PluginPresetSysEx>(event))throw std::invalid_argument("Live input SysEx continuation is not supported");
        if(!std::visit([](const auto &value){return value.valid();},event))throw std::invalid_argument("Invalid input continuation control");
    }
    if(!snapshot.rejectedDeviceControls.empty()){
        std::map<DeviceKey,DeviceValue> receipts;std::map<std::uint64_t,DeviceValue> messages;
        const auto add=[&](std::uint64_t order,const PluginPresetControl &control){
            if(!order)throw std::invalid_argument("Device history has no event identity");const auto [channel,value]=rawIdentity(control);
            if(!receipts.emplace(DeviceKey{order,channel},value).second)throw std::invalid_argument("Duplicate device event target");
            const auto [at,inserted]=messages.emplace(order,value);if(!inserted && at->second!=value)throw std::invalid_argument("Device event identity has conflicting payloads");
        };
        for(std::size_t i=snapshot.inheritedControls;i<snapshot.controls.size();++i)if(!std::holds_alternative<PluginPresetParameter>(snapshot.controls[i]))add(snapshot.inputOrders.empty()?0:snapshot.inputOrders[i],snapshot.controls[i]);
        for(const auto &event:snapshot.rejectedDeviceControls)add(event.inputOrder,event.control);
    }
}
std::pair<unsigned,DeviceValue> rawIdentity(const PluginPresetControl &event){
    if(const auto *cc=std::get_if<MidiCCMessage>(&event);cc && cc->valid())return {cc->channel,{0,cc->controller,cc->value}};
    if(const auto *program=std::get_if<MidiProgramMessage>(&event);program && program->valid())return {program->channel,{1,program->program,0}};
    throw std::invalid_argument("Device history requires valid CC or Program controls");
}
}
std::vector<PluginInputDeviceControl> pluginInputDeviceHistory(const MidiControlInput &input,std::string_view track){
    std::vector<PluginInputDeviceControl> result;MidiPerformance performance;
    for(const auto &entry:input.history()){
        const auto &message=entry.message;
        if(!entry.consumed && matchesMidiControlOwner(entry.track,track)){const auto targets=entry.targets?entry.targets:performance.controllerTargets(message.status&15);
            for(unsigned channel=0;channel<16;++channel)if(targets&(1u<<channel)){
                if((message.status&240)==192)result.push_back({entry.inputOrder,MidiProgramMessage{channel,message.key}});
                else result.push_back({entry.inputOrder,MidiCCMessage{channel,message.key,message.value}});
            }
        }
        performance.dispatch(message,[](MidiAction){});
    }
    return result;
}
PluginInputContinuation mergePluginInputDeviceHistory(const PluginInputContinuation &snapshot,std::uint64_t deviceSession,std::span<const PluginInputDeviceControl> device){
    validate(snapshot);if(!deviceSession || snapshot.deviceSession!=deviceSession)throw std::invalid_argument("Input continuation device session differs from history");
    if(snapshot.collapsedDevicePrefix)throw std::invalid_argument("Collapsed device prefix has no replay provenance");
    if(device.size()>PluginInputContinuation::capacity)throw std::invalid_argument("Device history exceeds continuation capacity");
    std::map<DeviceKey,DeviceValue> applied,observed;std::map<std::uint64_t,DeviceValue> messages;
    auto insert=[&](auto &entries,std::uint64_t order,const PluginPresetControl &control){
        if(!order)throw std::invalid_argument("Device history has no event identity");const auto [channel,value]=rawIdentity(control);
        if(!entries.emplace(DeviceKey{order,channel},value).second)throw std::invalid_argument("Duplicate device event target");
        const auto [at,added]=messages.emplace(order,value);if(!added && at->second!=value)throw std::invalid_argument("Device event identity has conflicting payloads");
    };
    for(std::size_t i=snapshot.inheritedControls;i<snapshot.controls.size();++i)if(!std::holds_alternative<PluginPresetParameter>(snapshot.controls[i]))insert(applied,snapshot.inputOrders.empty()?0:snapshot.inputOrders[i],snapshot.controls[i]);
    for(const auto &event:snapshot.rejectedDeviceControls)insert(applied,event.inputOrder,event.control);
    for(const auto &event:device)insert(observed,event.inputOrder,event.control);
    for(const auto &[key,value]:applied){const auto at=observed.find(key);if(at==observed.end() || at->second!=value)throw std::invalid_argument("Complete device history no longer contains an applied event");}
    std::size_t additions=0;for(const auto &[key,value]:observed)if(!applied.contains(key))++additions;
    if(additions>PluginInputContinuation::capacity-snapshot.controls.size()-snapshot.rejectedDeviceControls.size())throw std::invalid_argument("Merged input continuation exceeds capacity");
    auto result=snapshot;if(result.inputOrders.empty())result.inputOrders.resize(result.controls.size(),0);
    result.controls.reserve(result.controls.size()+additions);result.inputOrders.reserve(result.inputOrders.size()+additions);
    for(const auto &event:device){const auto [channel,value]=rawIdentity(event.control);if(!applied.contains({event.inputOrder,channel})){result.controls.push_back(event.control);result.inputOrders.push_back(event.inputOrder);}}
    return result;
}
PluginInputContinuation rebindPluginInputDeviceSession(const PluginInputContinuation &snapshot,std::uint64_t newSession){
    if(!newSession || newSession==snapshot.deviceSession)throw std::invalid_argument("Device replacement requires a different nonzero session");
    std::vector<PluginInputDeviceControl> observed=snapshot.rejectedDeviceControls;
    for(std::size_t i=snapshot.inheritedControls;i<snapshot.controls.size();++i)if(!std::holds_alternative<PluginPresetParameter>(snapshot.controls[i]))observed.push_back({snapshot.inputOrders.size()==snapshot.controls.size()?snapshot.inputOrders[i]:0,snapshot.controls[i]});
    (void)mergePluginInputDeviceHistory(snapshot,snapshot.deviceSession,observed); // Reject ambiguous/faulted roots before retiring receipts.
    auto result=snapshot;result.deviceSession=newSession;result.inputOrders.assign(result.controls.size(),0);
    result.inheritedControls=result.controls.size();result.rejectedDeviceControls.clear();return result;
}
std::vector<PluginInputReceiverPlan> planPluginInputContinuation(const PluginInputContinuation &snapshot){
    validate(snapshot);
    const auto &history=snapshot.controls;std::array<std::size_t,16> last;last.fill(SIZE_MAX);
    for(std::size_t i=0;i<history.size();++i)if(const auto *program=std::get_if<MidiProgramMessage>(&history[i]))last[program->channel]=i;
    std::vector<PluginInputReceiverPlan> plans;plans.reserve(17);
    std::uint16_t baseline=0;for(unsigned ch=0;ch<16;++ch)if(last[ch]==SIZE_MAX)baseline|=std::uint16_t(1u<<ch);
    if(baseline){auto &plan=plans.emplace_back();plan.channels=baseline;plan.controls.reserve(history.size());
        for(std::size_t i=0;i<history.size();++i)if(!std::holds_alternative<MidiProgramMessage>(history[i]))plan.controls.push_back(i);
    }
    for(std::size_t i=0;i<history.size();++i){const auto *program=std::get_if<MidiProgramMessage>(&history[i]);if(!program || last[program->channel]!=i)continue;
        auto &plan=plans.emplace_back();plan.channels=std::uint16_t(1u<<program->channel);plan.selectedProgram=i;plan.controls.reserve(history.size());
        for(std::size_t j=0;j<history.size();++j)if(j<=i || !std::holds_alternative<MidiProgramMessage>(history[j]))plan.controls.push_back(j);
    }
    return plans;
}
std::vector<PluginPresetControl> pluginInputReceiverHistory(const PluginInputContinuation &snapshot,const PluginInputReceiverPlan &plan){
    validate(snapshot);if(!plan.channels)throw std::invalid_argument("Input continuation receiver has no channels");
    std::vector<PluginPresetControl> result;result.reserve(plan.controls.size());std::size_t previous=SIZE_MAX;
    for(auto index:plan.controls){if(index>=snapshot.controls.size() || (previous!=SIZE_MAX && index<=previous))throw std::invalid_argument("Invalid input continuation history indices");result.push_back(snapshot.controls[index]);previous=index;}
    return result;
}
}
