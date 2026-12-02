// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
struct SourceLoopWindowMiss {
    PlaybackCursorSnapshot cursor;
};
std::uint64_t linearProgramPreparationLead(const PlaybackCursorSnapshot &) noexcept;
bool belongsToSourceSwap(const PlaybackPlanUpdate &,const PlaybackPlanUpdate::Delta &) noexcept;
// Worker only. Uses immutable documents and the shared clock, never a live
// instrument pointer. Unsupported update shapes retain the ordinary path.
void prepareBuiltinSourceReplacement(PlaybackPlanUpdate &,const Document &before,const PlaybackCompileContext &,const PlaybackCancellation & = {});
bool prepareAutomaticSf2Restore(PlaybackPlanUpdate &,const Document &before,const Document &after,const PlaybackCompileContext &,const PlaybackCancellation & = {});
}
