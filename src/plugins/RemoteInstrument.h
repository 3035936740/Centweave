// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "plugins/IsolatedDiagnostics.h"
#include "plugins/PluginWorker.h"
#include <filesystem>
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
std::string captureSuspendedProjectPluginState(IInstrument &); // Audio callbacks must be suspended.
bool remoteEditorVisible(const IInstrument &) noexcept; // UI owner only.
void closeLegacyEditorBeforeAudioStops(IInstrument &);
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
