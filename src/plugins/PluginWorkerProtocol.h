// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEditEvents.h"
#include <array>
#include <cstdint>
#include <type_traits>
namespace cw::worker {
inline constexpr std::uint32_t protocolVersion=19;
// Types: 1 On, 2 Off, 3 Pitch, 4 Panic, 5 automation, 6 pressure, 7 brightness, 8 GUI parameter (id/value in id/hz, serial>0).
struct NoteEvent {std::uint64_t id=0;std::uint32_t type=0,offset=0;double hz=440,velocity=.8;std::uint64_t serial=0;};
struct Parameter {std::uint32_t id=0;double value=0;std::array<char,256> name{};std::uint32_t automation=0;};
struct OutputBus {std::uint32_t id=0,channels=0,main=0,stableId=0;std::array<char,256> name{};};
struct Wire {
    std::uint32_t magic=0x43575731,version=protocolVersion,bytes=sizeof(Wire),parent=0,command=0,status=0;
    std::uint32_t editorOpened=0,offlineMode=0,expressionMask=0,audioScheduling=0,directAudio=0; // Bit 0 pressure, bit 1 brightness, bit 2 live pitch.
    std::uint32_t frames=256,index=0,processingPhase=0;
    double rate=48000;
    double bpm=123,beat=8,tempoIncrement=.001,loopBegin=4,loopEnd=12;
    std::int64_t projectFrame=96000;
    std::uint32_t numerator=7,denominator=8,playing=1,looping=1,touchGuard=0;
    std::uint32_t eventCount=0,activeNotes=0;
    std::array<NoteEvent,1024> events{};
    std::array<std::uint64_t,16> parameterApplied{}; // Acknowledged parameter events; no synthetic plugin-edit feedback.
    std::int64_t clockFrame=-1;std::uint64_t clockStamp=0;std::uint32_t clockFrames=0;double clockRate=48000;
    std::uint32_t editCount=0,editOverflow=0,stateDirty=0,gestureSnapshot=0,gestureCount=0;
    std::array<PluginEditEvent,256> edits{};
    std::array<std::uint32_t,512> gestures{};
    std::uint32_t parameterCount=0,parameterId=0;double parameterValue=0;
    std::array<Parameter,512> parameters{};
    std::uint32_t stateBytes=0,stateOffset=0,chunkBytes=0;
    std::array<char,65536> stateChunk{};
    std::array<char,4096> path{};
    std::array<char,1024> error{};
    std::array<float,512> input{},output{};
    std::uint32_t latency=0,tail=0,tailKnown=0,busCount=0;
    std::array<OutputBus,16> buses{};
    std::array<std::array<float,512>,16> busAudio{};
};
static_assert(std::is_standard_layout_v<Wire> && std::is_trivially_copyable_v<Wire>);
static_assert(sizeof(NoteEvent)==40 && sizeof(Parameter)==280);
} // namespace cw::worker

static_assert(std::is_trivially_copyable_v<cw::PluginEditEvent> && sizeof(cw::PluginEditEvent)==56);
