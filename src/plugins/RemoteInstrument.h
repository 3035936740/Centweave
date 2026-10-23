// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "plugins/IsolatedDiagnostics.h"
#include <filesystem>
namespace cw {
std::optional<std::uint32_t> isolatedSchedulingFlags(const IInstrument &); // GUI preparation metadata; null for local sources.
std::optional<IsolatedDiagnostics> isolatedDiagnostics(const IInstrument &);
// Explicit factory until editor/automation transport and DAW recovery are integrated.
std::unique_ptr<IInstrument> makeRemotePlugin(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate,int index,const std::string &state={},std::uint32_t bridgeFrames=512);
void probeRemoteExpressionState(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteOffline(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool automation=true);
void probeRemoteEditor(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteTouch(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteEdits(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteAutomation(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probeRemoteEngine(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false);
void probeRemoteInstrument(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false);
}
