// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "plugins/PluginInputContinuation.h"
namespace cw {
// Persist composition history, never device receipts, generations or held DSP.
inline Pattern::PluginInputState savePluginInputState(const Channel &source,const PluginInputContinuation &snapshot){
    if(snapshot.collapsedDevicePrefix)throw std::invalid_argument("Saving an exact plugin input history requires its original, uncollapsed root");
    (void)planPluginInputContinuation(snapshot);
    if((source.kind!="clap" && source.kind!="vst3") || source.id.empty() || source.asset.empty() || source.asset.size()>32768 || source.preset<0 || snapshot.origin.size()>16*1024*1024)
        throw std::runtime_error("Invalid plugin input state source");
    Pattern::PluginInputState result{source.id,source.kind,source.asset,source.preset,snapshot.origin};
    for(const auto &control:snapshot.controls)std::visit([&](const auto &c){
        using T=std::decay_t<decltype(c)>;using Kind=Pattern::PluginInputControl::Kind;
        if constexpr(std::is_same_v<T,MidiCCMessage>)result.controls.push_back({Kind::Controller,c.channel,c.controller,double(c.value)});
        else if constexpr(std::is_same_v<T,MidiProgramMessage>)result.controls.push_back({Kind::Program,c.channel,c.program,0});
        else if constexpr(std::is_same_v<T,PluginPresetParameter>)result.controls.push_back({Kind::Parameter,0,c.id,c.value});
        else throw std::runtime_error("Live SysEx initial history is not supported");
    },control);
    return result;
}
inline PluginInputContinuation loadPluginInputState(const Channel &source,const Pattern::PluginInputState &saved){
    if(source.id!=saved.channelId || source.kind!=saved.sourceKind || source.asset!=saved.sourceAsset || source.preset!=saved.sourceIndex)
        throw std::runtime_error("Plugin input initial state belongs to a different instrument");
    if((source.kind!="clap" && source.kind!="vst3") || source.id.empty() || source.asset.empty() || source.asset.size()>32768 || source.preset<0 || saved.controls.size()>PluginInputContinuation::capacity || saved.origin.size()>16*1024*1024)
        throw std::runtime_error("Invalid persisted plugin input source");
    PluginInputContinuation result;result.origin=saved.origin;
    using Kind=Pattern::PluginInputControl::Kind;
    for(const auto &c:saved.controls){
        if(c.kind==Kind::Controller && c.channel<16 && c.number<128 && std::isfinite(c.value) && c.value>=0 && c.value<=127 && c.value==std::floor(c.value))result.controls.emplace_back(MidiCCMessage{c.channel,c.number,unsigned(c.value)});
        else if(c.kind==Kind::Program && c.channel<16 && c.number<128 && c.value==0)result.controls.emplace_back(MidiProgramMessage{c.channel,c.number});
        else if(c.kind==Kind::Parameter && c.channel==0 && PluginPresetParameter{c.number,c.value}.valid())result.controls.emplace_back(PluginPresetParameter{c.number,c.value});
        else throw std::runtime_error("Invalid persisted plugin input control");
    }
    (void)planPluginInputContinuation(result);return result;
}
} // namespace cw
