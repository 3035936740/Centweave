// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <memory>
#include "instruments/IInstrument.h"
#include "plugins/PluginWorkerProtocol.h"
namespace cw {
// Construct/destroy on a non-audio thread. One request may be in flight.
// submit/poll have no waits or heap allocation; caller is the sole render owner.
class PluginWorkerAudioClient {
 public:
    enum class Result {Pending,Ready,Failed};
    enum class Failure {None,ProcessExit,TransportError,PluginError,Timeout};
    PluginWorkerAudioClient(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate=48000,int index=0,std::uint32_t timeoutMs=5000);
    ~PluginWorkerAudioClient();
    PluginWorkerAudioClient(const PluginWorkerAudioClient &)=delete;
    bool submit(const worker::Wire &request);
    Result poll(float *stereo,std::uint32_t &activeNotes);
    // Dedicated bridge thread only; bounded wait, never call from device callback.
    Result wait(float *stereo,std::uint32_t &activeNotes,std::uint32_t waitMs);
    Failure failureReason() const; // Render-owner thread or while externally quiescent.
    std::uint32_t audioSchedulingFlags() const; // Immutable initialization metadata.
    std::uint32_t workerProcessId() const; // Diagnostics; child created by this client.
    // Owner thread only, with rendering externally suspended; may wait and allocate.
    std::vector<PluginParameter> parameters();
    void setParameter(std::uint32_t id,double normalized);
    std::vector<PluginParameter> parameterSnapshot() const; // GUI; cached atomics only, no IPC.
    bool requestParameter(std::uint32_t,double,std::uint64_t serial); // GUI; publishes optimistic value until acknowledged.
    std::string saveProjectState();
    void loadProjectState(const std::string &state);
    void stopRemoteProcessing();
    void setOfflineRender(bool); // Owner thread, rendering externally suspended.
    bool showEditor(); // Owner thread, rendering externally suspended.
    void hideEditor();
    bool popPluginEdit(PluginEditEvent &); // Main-thread consumer.
    bool takePluginEditOverflow();
    bool takeStateDirty();
    bool parameterGestureActive(std::uint32_t id) const; // Render-owner thread.
    bool supportsParameterAutomation(std::uint32_t id) const; // Immutable preparation metadata.
    bool supportsLivePitch() const;
    bool supportsPressure() const;
    bool supportsBrightness() const;
    std::uint32_t latencyFrames() const;
    std::optional<std::uint32_t> tailFrames() const;
    const std::vector<PluginOutputBus> &outputBusInfo() const; // Immutable preparation metadata.
    bool copyOutputBus(std::size_t bus,float *stereo,int frames) const; // Last successful result, no rendering.

 private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
void probePluginWorkerExpressionBurst(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probePluginWorkerMainStall(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probePluginWorkerAsync(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false,bool verifyBuses=false,bool verifyControls=false);
void probePluginWorkerRoundTrip(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool exact=false,int noteKey=69);
void probePluginWorkerTimeout(const std::filesystem::path &executable,const std::filesystem::path &plugin);
int runPluginWorkerParentWait(const std::filesystem::path &event);
void probePluginWorkerOrphan(const std::filesystem::path &executable,const std::filesystem::path &plugin);
int runPluginWorker(const std::filesystem::path &mapping);
void probePluginWorker(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false,bool verifyParameters=false,bool verifyState=false);
}
