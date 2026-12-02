// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorker.h"
#include <filesystem>
#include <variant>
#include <stop_token>
#include <exception>
#include <memory>
#include <optional>
namespace cw {
struct PreparedPluginProgram {
    std::string state;
    std::vector<PluginOutputBus> outputs;
    std::vector<PluginInputBus> inputs;
    MidiProgramCapabilities programs;
    std::uint32_t latency=0;
    std::vector<PluginOutputBus> initialOutputs;
};
struct PreparedPluginPresetReceiver {
    PreparedPluginProgram preset;
    std::unique_ptr<IInstrument> instrument;
};
struct PluginPresetSysEx {
    std::vector<std::uint8_t> bytes;
    bool valid()const noexcept{return validMidiSysExData(bytes);}
    bool operator==(const PluginPresetSysEx &)const=default;
};
struct PluginPresetParameter {
    std::uint32_t id=UINT32_MAX;double value=0;
    bool valid()const noexcept{return id!=UINT32_MAX && std::isfinite(value) && value>=0 && value<=1;}
    bool operator==(const PluginPresetParameter &)const=default;
};
using PluginPresetControl=std::variant<MidiCCMessage,MidiProgramMessage,PluginPresetSysEx,PluginPresetParameter>;
class PluginPresetPreparationCancelled final:public std::exception {
public:const char *what()const noexcept override{return "Plugin preset preparation cancelled";}
};
// SDK creation/state/metadata stay on this creating control owner. Each DSP
// message runs separately on the worker; pump() services callbacks and refreshes
// changed mappings only after that worker has stopped at a checkpoint.
class PluginPresetPreparationJob {
    struct Impl;std::unique_ptr<Impl> impl_;
public:
    enum class Phase {Running,Ready,Failed,Cancelled,Consumed};
    enum class UnavailablePolicy {Fail,Skip};
    // PreserveControls transfers the processed, stopped instance, including
    // controls omitted by its native preset (e.g. sustain). The caller must
    // mask preparation audio for one latency period after activation.
    enum class ReceiverMode {ReloadPreset,PreserveControls,PreserveProgramMapping};
    struct Status {Phase phase;std::size_t completed,total;std::uint64_t generation;unsigned metadataRefreshes;std::string error;unsigned settlingMs=0;};
    PluginPresetPreparationJob(const std::filesystem::path &,double rate,int index,
        const std::string &origin,std::span<const PluginPresetControl>,std::uint64_t generation,
        const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,std::stop_token external={},UnavailablePolicy unavailable=UnavailablePolicy::Fail,ReceiverMode receiverMode=ReceiverMode::ReloadPreset,bool preparationOffline=true,std::optional<unsigned> projectMidiSource={},bool allDialects=false,
        PluginWorkerAudioClient::Standby *standby=nullptr);
    ~PluginPresetPreparationJob();
    PluginPresetPreparationJob(const PluginPresetPreparationJob &)=delete;
    PluginPresetPreparationJob &operator=(const PluginPresetPreparationJob &)=delete;
    void pump(); // Control owner; never waits for an executing DSP message.
    void cancel()noexcept; // Cooperative; cannot preempt a hung native SDK call.
    Status status()const; // Control owner.
    std::vector<std::uint8_t> acceptedHistory()const; // Ready/Consumed only; immutable after worker join.
    std::optional<PreparedPluginProgram> take(std::uint64_t expectedGeneration);
    std::optional<PreparedPluginPresetReceiver> takeReceiver(std::uint64_t expectedGeneration);
};
// Ordered, note-free control history, replayed on a private receiver. Each
// message reaches process() before the next one: Program may reset CC state.
// This captures restorable preset state, not held voices/pedal gate history.
PreparedPluginProgram preparePluginProgramHistory(const std::filesystem::path &plugin,double rate,int index,
    const std::string &origin,std::span<const PluginPresetControl> history,
    const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,std::stop_token cancel={},std::optional<unsigned> projectMidiSource={});
// Capture the authoritative processor state of a stopped VST3 receiver.
std::string captureVst3ProgramComponentState(IInstrument &);
// Control owner only. Uses fresh receivers; never changes a live instrument.
// Program is the SDK's zero-based number, not a plugin class/preset index or bank.
PreparedPluginProgram preparePluginProgramPreset(const std::filesystem::path &plugin,double rate,int index,
    const std::string &origin,MidiProgramMessage program,const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512);
}
