// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "plugins/IsolatedDiagnostics.h"
#include "plugins/PluginWorker.h"
#include <filesystem>
#include <future>
#include <chrono>
namespace cw {
class PluginRenderStandby;
std::optional<std::uint32_t> isolatedSchedulingFlags(const IInstrument &); // GUI preparation metadata; null for local sources.
std::optional<IsolatedDiagnostics> isolatedDiagnostics(const IInstrument &);
std::optional<std::uint64_t> isolatedRestartTransportCut(const IInstrument &) noexcept;
IsolatedStartupTiming isolatedStartupTiming(const IInstrument &) noexcept;
bool confirmRemoteReplayControls(IInstrument &,std::chrono::steady_clock::time_point deadline);
void allowDeferredIsolatedClapRestart(IInstrument &);
bool canRenderDeferredIsolatedClapRestart(const IInstrument &) noexcept;
// Stopped owner. An activation snapshot retains the outgoing bridge audio.
std::string captureRestartingPluginState(IInstrument &,bool preserveBridge=false,bool activateLatency=false);
struct RestartStateCapture {
    IInstrument *source=nullptr;
    std::optional<std::string> state;
};
// Control owner, on distinct suspended sources. Collects all submitted replies.
void captureRestartingPluginStates(std::span<RestartStateCapture>);
// Audio callbacks must be suspended. Only a project save acknowledges each
// receiver's notifications and retains them on the GUI until the file commits.
std::string captureSuspendedProjectPluginState(IInstrument &,bool *capturedDirty=nullptr);
// A stopped graph stays alive and unmodified until its snapshots have been
// collected. Each worker has its own control pipe and can save concurrently.
class StoppedGraphCapture {
    enum class RemoteStage {Local,Draining,Saving,Finished};
    struct Entry {
        IInstrument *source;
        std::optional<std::string> state;
        RemoteStage remote=RemoteStage::Local;
        std::chrono::steady_clock::time_point deadline{};
        std::future<std::string> native;
    };
    static bool pollRemote(Entry &,bool discard);
    std::vector<Entry> entries_;
    std::size_t completed_=0;
public:
    StoppedGraphCapture()=default;
    StoppedGraphCapture(const StoppedGraphCapture &)=delete;
    StoppedGraphCapture &operator=(const StoppedGraphCapture &)=delete;
    ~StoppedGraphCapture();
    void add(IInstrument &);
    bool poll();
    // Terminal poll for an abandoned capture. Never start another SDK call.
    bool drain() noexcept;
    std::string take(IInstrument &);
    std::size_t completed() const {return completed_;}
    std::size_t size() const {return entries_.size();}
};
// Host transport latency only, excluding the plug-in's own DSP latency.
std::uint32_t remoteBridgeLatency(const IInstrument &) noexcept;
bool remoteEditorVisible(const IInstrument &) noexcept; // UI owner only.
void closeLegacyEditorBeforeAudioStops(IInstrument &);
// After joining callbacks, hide a bridge editor without applying pending
// musical/control events to a fabricated audio frame. False for local sources.
bool hideStoppedRemoteEditor(IInstrument &);
void discardStoppedRemoteAudio(IInstrument &) noexcept;
void settleStoppedRemoteAudio(IInstrument &);
// Explicit factory until editor/automation transport and DAW recovery are integrated.
std::unique_ptr<IInstrument> makeRemotePlugin(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate,int index,const std::string &state={},std::uint32_t bridgeFrames=512,PluginWorkerAudioClient::Standby *standby=nullptr,
                                              PluginRenderStandby *renderStandby=nullptr);
void probeRemoteExpressionState(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteOffline(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool automation=true);
void probeRemoteEditor(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteTouch(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteEdits(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteAutomation(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteEngine(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false);
void probeRemoteInstrument(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false);
void probeRemoteRestart(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteInitialLayout(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteLatencyAudio(const std::filesystem::path &executable,const std::filesystem::path &plugin,const std::filesystem::path &output);
void probeRemoteInputs(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool stateChange=false);
void probePluginSidechain(const std::filesystem::path &executable,const std::filesystem::path &plugin,const std::filesystem::path &output);
}
