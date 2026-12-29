// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorker.h"
#include "plugins/IsolatedDiagnostics.h"
#include <chrono>
#include <stop_token>
namespace cw {
// Optional process-local UI notification. Its callback must be audio-thread safe.
void setPluginRestartWakeup(void (*wake)() noexcept) noexcept;
void notifyPluginRestartOwner() noexcept;

// Prepare one isolated audio queue before a restart; it has no DSP or port layout.
class PluginRenderStandby {
public:
    PluginRenderStandby();
    ~PluginRenderStandby();
private:
    friend class PluginRenderPipeline;
    struct Storage;
    std::unique_ptr<Storage> storage_;
};
// One audio-thread owner. Client and pipeline are prepared/destroyed off that thread.
// Coalesces compatible small blocks to at most 256 frames, preserving event offsets.
// Device callback never waits; a dispatcher advances queued RPCs between callbacks.
// Delay is fixed per prepared instance, included in PDC; missed deadlines latch failure.
class PluginRenderPipeline {
public:
    enum class Failure {None,InvalidBlock,QueueOverflow,WorkerFailure,DeadlineMiss,DrainTimeout,PreparationTimeout,PreparationCancelled,PreparationSuspended};
    explicit PluginRenderPipeline(PluginWorkerAudioClient &,std::uint32_t latency=512,
                                  PluginRenderStandby *standby=nullptr);
    ~PluginRenderPipeline();
    // Constructor thread only, after external audio suspension. May wait; preserves queued events.
    bool drainAndReset(std::uint32_t timeoutMs=5000);
    // The device is stopped. Keep DSP and queued MIDI, but discard PCM
    // rendered for the preceding transport position.
    void discardStoppedOutput() noexcept;
    // Same suspended owner contract. Retain output already due after resume.
    bool drainForSnapshot(std::uint32_t timeoutMs=5000);
    // Poll from the suspended owner with the same deadline until terminal.
    enum class DrainStatus {Pending,Ready,Failed};
    DrainStatus pollSnapshotDrain(std::chrono::steady_clock::time_point deadline);
    // Audio owner has stopped submitting. Wait for RPCs only; it may still
    // consume already published output from the ring.
    bool waitForRestartSnapshot(std::uint32_t timeoutMs=5000);
    unsigned takeRestartAudio(float *stereo,unsigned frames) noexcept;
    unsigned lastRenderPrefix() const noexcept;
    bool processingSuspendedForRestart() const noexcept;
    // First unfolded transport frame outside the last valid DSP reply. Available only
    // for a suspension reported with a render reply on the transport clock.
    std::optional<std::uint64_t> restartTransportCut() const noexcept;
    bool process(const worker::Wire &,float *stereo,std::uint64_t loopOffset=0);
    // Non-realtime processing owner only, externally exclusive. Waits for
    // submitted work, preserving partial packets, clock and every delay bus.
    // Switching back to process() never resets DSP or changes plugin mode.
    bool processPreparing(const worker::Wire &,float *stereo,std::stop_token = {},std::uint32_t timeoutMs=5000,
                          bool replayAhead=false,std::uint64_t loopOffset=0);
    // Called by the exclusive replay owner before handing the bridge to device audio.
    bool finishPreparingReplay(std::stop_token);
    bool copyOutputBus(std::size_t,float *,int) const;
    Failure failureReason() const;
    std::uint32_t latencyFrames() const;
    std::uint64_t completedJobs() const; // Atomic diagnostics, not an audio wait primitive.
    IsolatedDiagnostics diagnostics() const; // GUI reads atomic live counters and latched failure snapshot.
    double setupMs() const noexcept {return setupMs_;}
    bool usedStandby() const noexcept {return usedStandby_;}
    static constexpr std::uint32_t bridgeLatencyFrames=512;
    static std::uint32_t latencyForDevice(std::uint32_t requestedFrames,std::uint32_t nativeFrames,double nativeRate,double engineRate);
private:
    bool processImpl(const worker::Wire &,float *,std::uint32_t,std::stop_token,bool replayAhead,std::uint64_t loopOffset);
    enum class DrainMode {Reset,Snapshot,PollSnapshot};
    DrainStatus advanceDrain(DrainMode,std::chrono::steady_clock::time_point deadline);
    struct Impl;std::unique_ptr<Impl> impl_;
    double setupMs_=0;
    bool usedStandby_=false;
};
void probePluginRenderPipeline(const std::filesystem::path &,const std::filesystem::path &,const std::filesystem::path &hangPlugin);
}
