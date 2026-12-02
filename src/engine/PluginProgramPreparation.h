// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PluginProgramSchedule.h"
#include "plugins/PluginProgramPreset.h"
namespace cw {
class PluginProgramPresetCache;
// Owned, immutable job input. No references into a mutable Document or plan.
struct PluginProgramPreparation {
    std::uint64_t key=0;
    std::string channelId,kind,origin;
    std::filesystem::path plugin,worker;
    int index=0;double rate=48000;std::uint32_t bridgeFrames=512;
    unsigned midiSourceChannel=0;
    std::vector<PluginPresetControl> controls;
    // Exact input equality, separate from the stable playback binding key.
    // This is not an on-disk binary fingerprint or permission to reuse instances.
    bool samePresetInput(const PluginProgramPreparation &)const;
    PreparedPluginProgram prepare(std::stop_token cancel={})const;
};
bool retainsPluginProgramControls(std::string_view kind,const RenderPlan::PluginProgramHistory &,bool hasProgram);
PluginProgramPreparation compilePluginProgramPreparation(const RenderPlan &,std::size_t receiver,
    const Channel &source,const std::filesystem::path &assetRoot,double rate,
    const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512);
// One forward pass; not a general seek/loop/CC-chase source yet.
std::unique_ptr<IInstrument> prepareForwardPluginProgramInstrument(const RenderPlan &,std::size_t channel,
    const Channel &source,const std::filesystem::path &assetRoot,double rate,
    const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,bool offline=false,std::stop_token cancel={},PluginProgramPresetCache *cache=nullptr,PluginWorkerAudioClient::Standby *standby=nullptr,
    std::optional<std::uint32_t> fixedLatency={},std::uint32_t initialLatencyFloor=0);
}
