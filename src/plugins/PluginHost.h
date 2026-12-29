// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
namespace cw {
inline constexpr char globalPitchBendOnlyStatus[]="CLAP MIDI notes only: this build uses global pitch bend";
inline constexpr char rasterToneLegacyPitchStatus[]="RasterTone VST3 0.1.22 uses MIDI key pitch. For independent tuning, update to 0.1.23 or use Centweave's built-in RasterTone.";
inline std::optional<int> standardMidiKeyForPitch(double semitones) noexcept {
    const auto key=std::round(semitones);
    if(!(key>=0 && key<=127) || std::abs(semitones-key)>1e-7)return std::nullopt;
    return static_cast<int>(key);
}
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &, double sampleRate,int index);
struct ClapNotePortScan {
    struct Input {
        std::uint32_t index,id;
        std::string name;
        std::uint32_t supportedDialects,preferredDialect;
    };
    struct SelectedInput {std::uint32_t index,id,dialect;};
    std::string descriptorId,descriptorVersion;
    bool hasNotePorts=false;
    std::vector<Input> inputs;
    std::optional<SelectedInput> selectedInput;
};
// Capture declarations from the stopped layout scan during default-state construction.
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &,double sampleRate,int index,ClapNotePortScan &);
std::unique_ptr<IInstrument> makeVst3(const std::filesystem::path &, double sampleRate,int index);
std::unique_ptr<IInstrument> makeVst2(const std::filesystem::path &, double sampleRate,int index);
std::unique_ptr<IInstrument> makeVst2FromState(const std::filesystem::path &,double sampleRate,int index,
                                                const std::string &state,bool unbentKeys=false);
void silencePluginAfterTransportStop(IInstrument &);
std::filesystem::path pluginWorkerExecutableFor(const std::filesystem::path &host,const std::filesystem::path &plugin);
// Immutable after activation. Keep the native processing cadence of sources
// whose modulation depends on process call boundaries.
bool needsDirectVst3ControlGrid(const IInstrument &) noexcept;
// Inspect only while playback is stopped, before handing the DSP to the device.
bool needsDirectVst3Prefill(const IInstrument &) noexcept;
bool canShareDirectVst2Transport(const IInstrument &) noexcept;
bool canShareDirectVst3Transport(const IInstrument &) noexcept;
// Query the native VST3 controller on its metadata thread. A declaration
// alone does not establish that the processor applies pitch bend per channel.
std::array<std::optional<std::uint32_t>,16> vst3PitchBendAssignments(const IInstrument &);
struct Vst3RestartPreparationTiming {
    double moduleMs=0,objectsMs=0,stateMs=0,activationMs=0,metadataMs=0,restoreMs=0;
    double parameterFlushMs=0,flushBuffersMs=0,flushRoundTripMs=0,flushProcessMs=0;
    double compatibilityMs=0;
    unsigned constructionAttempts=0,compatibilityFallbacks=0;
};
std::unique_ptr<IInstrument> makeVst3ForLatencyRestart(const std::filesystem::path &,double sampleRate,int index,
                                                      const std::string &state,Vst3RestartPreparationTiming *timing=nullptr);
// Keep the inactive receiver private on its creating metadata thread. Discard it if restoration fails.
std::unique_ptr<IInstrument> makeInactiveDirectVst3RestartReceiver(const std::filesystem::path &,double sampleRate,int index);
void reserveInactiveDirectVst3RestartParameters(IInstrument &receiver,const IInstrument &origin);
void restoreInactiveDirectVst3RestartReceiver(IInstrument &,const std::string &,Vst3RestartPreparationTiming *timing=nullptr);
void restoreVst3RestartState(IInstrument &,const std::string &,Vst3RestartPreparationTiming &);
void warmVst3ParameterFlushThread() noexcept;
std::unique_ptr<IInstrument> makePlugin(const std::filesystem::path &,double sampleRate,int index,const std::string &state);
// Automatic x86 bridging needs the same latency budget as explicit isolation.
std::unique_ptr<IInstrument> makePlaybackPlugin(const std::filesystem::path &,double sampleRate,int index,
                                                const std::string &state,std::uint32_t bridgeFrames,
                                                const std::atomic<bool> *stop=nullptr);
std::string capturePluginState(IInstrument &);
// Capture native state and pending edits after a plugin has closed its audio gate.
std::string capturePluginRestartState(IInstrument &,bool activateLatency=false);
std::optional<std::vector<std::uint8_t>> captureSuspendedVst3State(IInstrument &,std::vector<std::uint32_t> &pending);
bool activateSuspendedVst3LatencyForSnapshot(IInstrument &);
struct DirectVst3ShadowState {
    std::uint64_t editRevision=0;
    bool latencyRestart=false;
};
std::optional<DirectVst3ShadowState> directVst3ShadowState(const IInstrument &) noexcept;
// Control owner with the device stopped. The snapshot is private to the replay.
std::optional<std::string> captureStoppedDirectVst3ShadowState(IInstrument &);
std::optional<std::vector<std::uint8_t>> captureStoppedDirectVst3ShadowNativeState(IInstrument &);
std::optional<std::uint64_t> directVst3RestartTransportCut(const IInstrument &) noexcept;
// Metadata owner. Copy before rescanning or releasing the receiver.
std::optional<std::span<const std::uint32_t>> directVst3RestartAutomationIds(const IInstrument &) noexcept;
bool directVst3CanDeferRestartRetirement(const IInstrument &) noexcept; // Stopped metadata owner.
std::optional<std::uint64_t> directVst3ProjectEditWatermark(const IInstrument &) noexcept; // Metadata owner.
struct Vst3RestartEditRoute {
    IInstrument *incoming=nullptr; // Published by audio after adoption.
    std::uint64_t forwardedThrough=0; // Control owner only after publication.
};
void publishDirectVst3RestartEditRoute(IInstrument &outgoing,IInstrument &incoming,Vst3RestartEditRoute &) noexcept;
void clearDirectVst3RestartEditRoute(IInstrument &outgoing,Vst3RestartEditRoute &) noexcept;
bool forwardDirectVst3RestartEdits(const IInstrument &outgoing,IInstrument &incoming,std::uint64_t &watermark);
std::uint64_t directVst3ProjectEditSerial(const IInstrument &,std::uint32_t parameter) noexcept;
bool directVst3ProcessedProjectEdit(const IInstrument &,std::uint32_t parameter,std::uint64_t serial) noexcept;
void deactivateClapForRestartCapture(IInstrument &); // Stopped CLAP instance being replaced.
// Private receivers may keep their current CLAP activation until a prepared replacement is ready.
void allowDeferredClapRestart(IInstrument &) noexcept;
bool canRenderDeferredClapRestart(const IInstrument &) noexcept;
// Explicit preset preparation: capture actual receiver values, not project CC defaults.
std::string capturePluginActualState(IInstrument &,const std::vector<std::uint8_t> &native);
void restorePluginState(IInstrument &,const std::string &);
bool pluginStateHasParameterSnapshot(std::string_view) noexcept;
std::optional<MpeOutputConfig> pluginMpeOutputState(const std::string &); // Host snapshot, never native bytes.
std::string pluginStateWithoutMpeOutput(const std::string &);
std::string pluginStateWithAudioConfiguration(const std::string &,std::uint32_t);
void scanPluginIsolated(const std::filesystem::path &,const std::filesystem::path &cache,
                        const std::atomic<bool> *cancel=nullptr);
std::string encodePluginState(const std::vector<std::uint8_t> &);
std::vector<std::uint8_t> decodePluginState(const std::string &);
}
