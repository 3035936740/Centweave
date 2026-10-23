// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorker.h"
#include "plugins/IsolatedDiagnostics.h"
namespace cw {
// One audio-thread owner. Client and pipeline are prepared/destroyed off that thread.
// Coalesces compatible small blocks to at most 256 frames, preserving event offsets.
// Device callback never waits; a dispatcher advances queued RPCs between callbacks.
// Delay is fixed per prepared instance, included in PDC; missed deadlines latch failure.
class PluginRenderPipeline {
public:
    enum class Failure {None,InvalidBlock,QueueOverflow,WorkerFailure,DeadlineMiss,DrainTimeout};
    explicit PluginRenderPipeline(PluginWorkerAudioClient &,std::uint32_t latency=512);
    ~PluginRenderPipeline();
    // Constructor thread only, after external audio suspension. May wait; preserves queued events.
    bool drainAndReset(std::uint32_t timeoutMs=5000);
    bool process(const worker::Wire &,float *stereo);
    bool copyOutputBus(std::size_t,float *,int) const;
    Failure failureReason() const;
    std::uint32_t latencyFrames() const;
    std::uint64_t completedJobs() const; // Atomic diagnostics, not an audio wait primitive.
    IsolatedDiagnostics diagnostics() const; // GUI reads atomic live counters and latched failure snapshot.
    static constexpr std::uint32_t bridgeLatencyFrames=512;
    static std::uint32_t latencyForDevice(std::uint32_t requestedFrames,std::uint32_t nativeFrames,double nativeRate,double engineRate);
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
void probePluginRenderPipeline(const std::filesystem::path &,const std::filesystem::path &,const std::filesystem::path &hangPlugin);
}
