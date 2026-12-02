// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
struct ProgramClipReplayPlan {
    std::shared_ptr<const RenderPlan> plan;
    std::uint64_t prefixFrames=0;
};
// Private source-only plan. Expands each trimmed repeat back to source zero,
// retaining released notes and controller history, and gates its audible output.
// Project documents and their ordinary playback bindings are never rewritten.
ProgramClipReplayPlan compileProgramClipReplayPlan(const Document &,const RenderPlan &,double,const PlaybackCancellation & = {});
}
