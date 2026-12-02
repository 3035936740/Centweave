// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
void compilePluginProgramDispatch(RenderPlan &,const PlaybackCancellation & = {});
void appendPluginSysExDispatch(RenderPlan &,const PlaybackCancellation &);
void orderPluginSysExDispatch(RenderPlan &,const PlaybackCancellation &);
struct PreparedSysExDispatch {
    std::size_t channel;
    std::uint64_t context;
    MidiSysExView message;
};
std::optional<PreparedSysExDispatch> resolvePreparedSysEx(const RenderPlan &,const RenderPlan::PluginDispatch &) noexcept;
bool dispatchPreparedSysEx(const RenderPlan &,const RenderPlan::PluginDispatch &,std::span<IInstrument *const>);
void validateMappedSysExOrder(const Document &,const RenderPlan &,const PlaybackCancellation &);
// One forward cursor, no allocation. Does not chase skipped frames or reopen
// exhausted instances. Uses original SDK calls in recorded order where valid.
bool dispatchPreparedProgramFrame(std::span<IInstrument *const>,const RenderPlan &,
    std::uint64_t frame,double rate,std::size_t &cursor);
bool dispatchPreparedProgramFrame(std::span<IInstrument *const>,const RenderPlan &,
    std::span<const RenderPlan::PluginDispatch>,std::uint64_t frame,double rate,std::size_t &cursor);
}
