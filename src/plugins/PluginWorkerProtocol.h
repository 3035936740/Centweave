// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEditEvents.h"
#include "plugins/PluginHost.h"
#include "plugins/HostPitch.h"
#include "instruments/MidiCC.h"
#include "instruments/MidiSysExTransport.h"
#include <array>
#include <cstdint>
#include <type_traits>
namespace cw::worker {
inline constexpr std::uint32_t protocolVersion=85; // Editor dirty notifications while the transport is stopped.
constexpr bool validReadGuard(std::uint32_t guard) noexcept {return guard<=1 || isLatchGuard(guard);}
inline constexpr std::uint64_t fixedPitchSource=16; // Type 10 serial. Ordinary MIDI channels remain 0..15.
inline constexpr std::uint32_t activatedLatencySnapshot=2;
inline constexpr std::int64_t unsetTransportSample=INT64_MIN;
constexpr std::int64_t transportSampleAt(std::int64_t start,unsigned offset) noexcept {
    return start==unsetTransportSample ? unsetTransportSample : start+offset;
}
inline constexpr std::uint32_t mpeDamperMembersFlag=64, mpeDeferredPedalsFlag=128;
inline constexpr std::uint32_t mpeSostenutoMembersFlag=256, globalPitchBendOnlyFlag=512,
                               sharedMidiPitchBendFlag=1024, rasterToneLegacyPitchFlag=2048,
                               notePanFlag=4096, pedalPitchReserveFlag=8192,
                               midi2NotePitchFlag=16384, allExpressionFlags=32767;
inline constexpr std::uint32_t notePanEvent=17; // Normalized balance in hz, addressed by note ID.
inline constexpr std::uint32_t restoreHostGateEvent=18; // Released and sostenuto-captured flags.
inline constexpr std::uint32_t restoreInlineState=24,enableDeferredClapRestart=25,confirmReplayControls=26,deferEditorParameter=29;
inline constexpr std::uint32_t refreshStoppedKeepingPorts=28;
inline constexpr std::uint32_t preparePedalPitchReserve=30;
inline constexpr std::uint32_t preparePitchOffline=31;
enum class RestartNotification : std::uint32_t {None, Suspend, KeepPlaying};
enum class EditorOpenState : std::uint32_t {Idle,Requested,Opening,Opened,Failed,Cancelled,CloseRequested};
inline constexpr std::size_t maxOutputBuses=32;
// Types: 1 On, 2 Off, 3 Pitch, 4 Panic, 5 automation, 6 pressure, 7 brightness,
// 8 GUI parameter (id/value in id/hz, serial>0),
// 9 raw CC (packed MidiCCMessage in id, remaining events in this batch in serial),
// 10 explicit-channel Note On (source channel 0..15 in serial),
// 11 normalized mapped MIDI parameter (ParamID/value in id/hz),
// 12 raw Program Change (packed MidiProgramMessage in id),
// 13 SysEx (payload offset in low 32 id bits, byte count in high 32 bits),
// 14 additive MPE zone master pitch (cents in hz, id/velocity/serial zero).
// 15/16 manager pressure/brightness (normalized value in hz, id/velocity/serial zero).
inline constexpr std::uint64_t stoppedTransportPanic=1;
// An insert can already have a full packet of parameter updates on seek.
// Types 5 and 8 carry the value in hz. Reserve their unused velocity field
// for a reset before the parameter, without consuming an event or GUI serial.
inline constexpr double resetBeforeParameter=-1;
struct NoteEvent {std::uint64_t id=0;std::uint32_t type=0,offset=0;double hz=440,velocity=.8;std::uint64_t serial=0;};
struct Parameter {std::uint32_t id=0;double value=0,defaultValue=-1;std::array<char,256> name{};std::uint32_t automation=0;}; // Bits 0-3: automatable, program selector, hidden, read-only.
struct ParameterPresentation {
    std::uint64_t epoch=0;
    std::uint32_t id=0,hidden=0;
    double sampledValue=-1; // -1 carries a name/visibility change.
    std::array<char,256> name{};
};
struct OutputBus {std::uint32_t id=0,channels=0,main=0,stableId=0;std::array<char,512> name{};};
struct AudioConfiguration {
    std::uint32_t id=0,inputs=0,outputs=0;
    std::array<char,256> name{};
};
struct PortNames {
    std::uint64_t epoch=0;
    std::uint32_t inputCount=0,outputCount=0;
    std::array<OutputBus,16> inputs{};
    std::array<OutputBus,maxOutputBuses> outputs{};
};
// The parent's queued audio jobs need only a render request, without IPC
// presentation metadata, state chunks or reply buffers.
struct RenderRequest {
    std::uint32_t frames=0,eventCount=0;
    std::array<NoteEvent,1024> events{};
    MidiSysExBuffer sysex{};
    std::array<float,512> input{};
    std::array<std::array<float,512>,15> auxiliaryInputs{};
    double rate=48000,bpm=120,beat=0,tempoIncrement=0,loopBegin=0,loopEnd=0;
    std::int64_t projectFrame=0,transportSample=unsetTransportSample,clockFrame=-1;
    std::uint32_t numerator=4,denominator=4,playing=0,looping=0,touchGuard=0,clockFrames=0;
    std::uint64_t clockStamp=0;
    double clockRate=48000;
};
struct Wire {
    std::uint32_t magic=0x43575731,version=protocolVersion,bytes=sizeof(Wire),parent=0,command=0,status=0;
    std::uint32_t editorOpened=0,offlineMode=0,expressionMask=0,audioScheduling=0,directAudio=0; // Bits: member pressure, member brightness, live pitch, manager pitch/pressure/brightness, damper-held members.
    std::uint64_t editorOwner=0; // Win32 HWND value, never dereferenced; must belong to the captured parent PID.
    std::uint32_t renderedFrames=0;
    // Two event-free preparation blocks may share the request and reply wake.
    // If the first block has feedback, it returns as a normal single reply.
    std::uint32_t pairedReplay=0, replayBlocks=0;
    double replayNextBeat=0;
    std::array<float,512> replayFirstOutput{};
    std::array<std::array<float,512>,maxOutputBuses> replayFirstBuses{};
    std::uint64_t startupPluginNs=0,startupSetupNs=0;
    std::uint32_t metadataRefreshed=0,tailChanged=0; // Command 21 acknowledges stopped same-instance metadata refresh.
    MidiCCCapabilities midiCC{};
    std::uint32_t mpeOutput=0; // Zero: unsupported. Otherwise MpeOutputConfig::packed().
    std::uint32_t midiSysEx=0; // SDK transport only; no claim of command support.
    MidiProgramCapabilities midiPrograms{};
    std::uint32_t midiParameterModel=0; // 0 unsupported, 1 static normalized mapping.
    MidiParameterMap midiParameters{};
    std::uint32_t midiNoteChannels=0; // Explicit receiver channels, low 16 bits; zero means automatic routing.
    std::uint32_t frames=256,index=0,processingPhase=0;
    double rate=48000;
    double bpm=123,beat=8,tempoIncrement=.001,loopBegin=4,loopEnd=12;
    std::int64_t projectFrame=96000,transportSample=unsetTransportSample;
    std::uint32_t numerator=7,denominator=8,playing=1,looping=1,touchGuard=0;
    std::uint32_t eventCount=0,activeNotes=0;
    HostPitchStats pitchStats{};
    HostPitchVoices pitchVoices{};
    std::uint32_t pitchReserve=0;
    std::array<NoteEvent,1024> events{};
    MidiSysExBuffer sysex{}; // Bytes, never process-local pointers.
    std::array<std::uint64_t,16> parameterApplied{}; // Acknowledged parameter events; no synthetic plugin-edit feedback.
    std::int64_t clockFrame=-1;std::uint64_t clockStamp=0;std::uint32_t clockFrames=0;double clockRate=48000;
    std::uint32_t editCount=0,editOverflow=0,stateDirty=0,gestureSnapshot=0,gestureCount=0,restartRequested=0;
    std::array<PluginEditEvent,256> edits{};
    std::array<std::uint32_t,512> gestures{};
    std::uint32_t parameterCount=0,parameterId=0;double parameterValue=0;
    std::array<Parameter,pluginParameterCapacity> parameters{};
    // Worker GUI producer -> parent GUI consumer. Never reset with audio replies.
    // Heads use atomic_ref acquire/release; slots are immutable until consumed.
    std::uint64_t presentationEpoch=0;
    alignas(4) std::uint32_t presentationWrite=0,presentationRead=0,displayRefreshRequested=0;
    std::array<ParameterPresentation,128> presentation{};
    // Independent GUI-only SPSC snapshots. The audio transport never touches these slots.
    std::uint64_t portNameEpoch=0;
    alignas(4) std::uint32_t portNameWrite=0,portNameRead=0;
    std::array<PortNames,2> portNames{};
    // Parent GUI and worker GUI only. A release-store of Requested publishes
    // the HWND before the worker claims the request. Audio never reads this.
    alignas(4) EditorOpenState editorOpenState=EditorOpenState::Idle;
    // Independent of touchGuard, which belongs to a queued audio packet.
    // The parent publishes the current take directly to SDK edit callbacks.
    alignas(4) std::uint32_t editorReadGuard=0;
    // Per receiver. Independent of render replies and the automation event queue.
    alignas(4) std::uint32_t editorStateDirty=0;
    std::uint64_t asyncEditorOwner=0;
    alignas(4) std::uint32_t editorPresetMenu=0;
    alignas(4) std::uint32_t editorAppearancePending=0;
    PluginEditorAppearance editorAppearance{};
    std::array<char,256> editorOpenError{};
    std::uint32_t stateBytes=0,stateOffset=0,chunkBytes=0,initialState=0,restartSnapshot=0;
    std::uint32_t announcedRestartLatency=UINT32_MAX;
    std::array<char,65536> stateChunk{};
    std::array<char,4096> path{};
    std::array<char,1024> error{};
    std::array<float,512> input{},output{};
    std::array<std::array<float,512>,15> auxiliaryInputs{};
    std::uint32_t inputBusCount=0;
    std::array<OutputBus,16> inputBuses{};
    std::uint32_t latency=0,tail=0,tailKnown=0,busCount=0;
    std::array<OutputBus,maxOutputBuses> buses{};
    std::array<std::array<float,512>,maxOutputBuses> busAudio{};
    std::uint32_t audioConfiguration=UINT32_MAX,audioConfigurationCount=0;
    std::array<AudioConfiguration,pluginAudioConfigurationCapacity> audioConfigurations{};
};
static_assert(std::is_standard_layout_v<Wire> && std::is_trivially_copyable_v<Wire>);
static_assert(sizeof(NoteEvent)==40 && sizeof(Parameter)==288);
static_assert(sizeof(RenderRequest)<sizeof(Wire)/4);
template<class Block>
inline MidiSysExView sysExView(const Block &w,const NoteEvent &event) noexcept {
    const auto offset=std::uint32_t(event.id),size=std::uint32_t(event.id>>32);
    if(w.sysex.size>w.sysex.data.size() || offset>w.sysex.size || size>w.sysex.size-offset)return {};
    return {{w.sysex.data.data()+offset,size}};
}
template<class Block>
inline bool appendSysEx(Block &w,MidiSysExView message,std::uint32_t offset=0) noexcept {
    if(w.eventCount>=w.events.size() || !w.sysex.canAppend({&message,1}))return false;
    const auto start=w.sysex.size;w.sysex.appendValidated(message);
    w.events[w.eventCount++]={std::uint64_t(start)|(std::uint64_t(message.bytes.size())<<32),13,offset,0,0};return true;
}
template<class Block>
inline bool validSysExPayload(const Block &w) noexcept {
    if(w.eventCount>w.events.size() || w.sysex.size>w.sysex.data.size() || w.sysex.messages>maxMidiSysExBatchMessages)return false;
    unsigned bytes=0,count=0;
    for(unsigned i=0;i<w.eventCount;++i)if(w.events[i].type==13){
        const auto &e=w.events[i];const auto m=sysExView(w,e);
        if(std::uint32_t(e.id)!=bytes || !m.valid() || e.hz!=0 || e.velocity!=0 || e.serial!=0)return false;
        bytes+=unsigned(m.bytes.size());++count;
    }
    return bytes==w.sysex.size && count==w.sysex.messages;
}
} // namespace cw::worker

static_assert(std::is_trivially_copyable_v<cw::PluginEditEvent> && sizeof(cw::PluginEditEvent)==56);
