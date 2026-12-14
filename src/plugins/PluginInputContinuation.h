// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramPreset.h"
#include <algorithm>
#include <string_view>
namespace cw {
struct PluginInputDeviceControl {std::uint64_t inputOrder=0;PluginPresetControl control;};
struct PluginInputPedals {std::array<bool,16> damper{},sostenuto{};std::uint16_t channels=0;};
// Control-owner value captured only after ingress and audio processing detach.
// This describes selected sounds for the next phrase, not held notes or DSP tails.
struct PluginInputContinuation {
    static constexpr std::size_t capacity=4096;
    std::string origin;
    std::vector<PluginPresetControl> controls;
    bool failed=false;
    std::vector<std::uint64_t> inputOrders; // Parallel to controls; zero for host edits or legacy untracked controls.
    std::uint64_t deviceSession=0; // Assigned by the control owner; reset/reconnect must change it.
    bool collapsedDevicePrefix=false; // Legacy state-only chase cannot prove which device events are already in origin.
    std::vector<PluginInputDeviceControl> rejectedDeviceControls; // Runtime receipts, never composition data or replay commands.
    std::size_t inheritedControls=0; // Exact accepted prefix inherited from a previous device cohort; has no current-device receipts.
    std::array<double,16> masterPitch{}; // Runtime performance state, not a native preset or composition control history.
    std::optional<PluginInputPedals> pedals;
    std::array<std::optional<double>,16> masterPressure{},masterBrightness{}; // Known runtime manager gestures only.
    bool pristine()const noexcept{
        const auto hasValue=[](const auto &values){
            return std::ranges::any_of(values,[](const auto &value){return bool(value);});
        };
        return !failed && !collapsedDevicePrefix && controls.empty() &&
            rejectedDeviceControls.empty() && (!pedals || !pedals->channels) &&
            !hasValue(masterPitch) && !hasValue(masterPressure) && !hasValue(masterBrightness);
    }
};
struct PluginInputReceiverPlan {
    std::uint16_t channels=0;
    std::optional<std::size_t> selectedProgram;
    // Indices preserve order without duplicating the shared history payload.
    std::vector<std::size_t> controls;
};
// Reproduce the live session's independent Program receivers. A Program creates
// a new receiver from its complete prefix; subsequent non-Program edits reach
// existing receivers, whereas Programs for another channel do not retune them.
std::vector<PluginInputReceiverPlan> planPluginInputContinuation(const PluginInputContinuation &);
std::vector<PluginPresetControl> pluginInputReceiverHistory(const PluginInputContinuation &,const PluginInputReceiverPlan &);
class MidiControlInput;
std::vector<PluginInputDeviceControl> pluginInputDeviceHistory(const MidiControlInput &,std::string_view track={});
// Complete, consistently ordered device history, not an arbitrary suffix. Host
// edits remain in place; only unseen (inputOrder, target channel) pairs append.
PluginInputContinuation mergePluginInputDeviceHistory(const PluginInputContinuation &,std::uint64_t deviceSession,std::span<const PluginInputDeviceControl>);
// Explicit device replacement, after ingress/audio detach. Preserve accepted
// controls in order; retire old receipts rather than aliasing new device IDs.
PluginInputContinuation rebindPluginInputDeviceSession(const PluginInputContinuation &,std::uint64_t newSession);
}
