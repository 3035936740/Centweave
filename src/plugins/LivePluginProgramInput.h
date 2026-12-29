// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramInputEpoch.h"
namespace cw {
struct PluginInputContinuation;
// Raw MPE retains its logical source. A native single-channel instrument
// receives supported SDK note IDs for every MPE member.
unsigned mpeInputNoteChannel(const IInstrument &,unsigned source,bool mpeMember) noexcept;
// One input track, 16 MIDI sources. Control construction/pump/destruction;
// one processing owner for input/process/render. Detach it before destruction.
// The editable project source is NOT owned or mutated by this session.
class LivePluginProgramInput {
    struct Impl;std::unique_ptr<Impl> impl_;
public:
    static constexpr unsigned capacity=64;
    struct Status {unsigned preparing,active;std::uint64_t delayFrames;bool failed;std::string reason;std::uint64_t preparationDelayFrames=0,readyRequestKey=0,readyFrame=0;std::optional<PluginProgramVoices::ReceiverFailure> processingFailure;};
    LivePluginProgramInput(PluginProgramInputEpoch::Config,std::unique_ptr<IInstrument> budgetSource,std::optional<std::uint32_t> fixedLatency={});
    // Automatic live input may copy metadata from the stopped project source.
    // It is never stored or used as the private MIDI receiver.
    LivePluginProgramInput(PluginProgramInputEpoch::Config,IInstrument &prototype,std::uint32_t fixedLatency);
    ~LivePluginProgramInput();
    void prime(std::uint64_t frame); // Control owner, stopped/new session; config origin is already restored.
    void prime(const PluginInputContinuation &,std::uint64_t frame,
               std::unique_ptr<PluginProgramInputEpoch::Preload> preload={}); // New session only. Live origins may queue input while loading.
    void invalidateHistory(const char *reason); // Control owner; missing native edits cannot be replayed.
    void pump(); // Control owner: consumes ordered CC/Program journal, prepares and reclaims.
    PluginInputContinuation captureContinuation(); // Control owner, ingress/audio detached; allocates a value snapshot.
    Status status()const; // Control owner.
    bool supportsPrograms()const noexcept;
    bool supportsController(unsigned midiChannel,unsigned cc)const noexcept; // Immutable preparation metadata.
    bool supportsParameter(std::uint32_t id)const noexcept; // Initial automatable metadata; no SDK calls on audio.
    bool program(unsigned channel,unsigned program,std::uint64_t frame,std::uint64_t inputOrder=0)noexcept;
    bool controller(unsigned channel,unsigned cc,unsigned value,std::uint64_t frame,std::uint64_t inputOrder=0,bool journal=true)noexcept;
    bool parameter(std::uint32_t id,double value,std::uint64_t frame)noexcept; // Processing owner, same causal stream as notes/Program.
    // Input Hz includes the manager component. Dispatch splits it only for an
    // actual MIDI-MPE receiver; native expression keeps the full target Hz.
    bool noteOn(std::uint64_t id,unsigned channel,double hz,double velocity,std::uint64_t frame,bool mpeMember=false)noexcept;
    bool noteOff(std::uint64_t id,std::uint64_t frame)noexcept;
    bool expression(std::uint64_t id,unsigned type,double value,std::uint64_t frame,double memberValue=-1)noexcept;
    bool masterExpression(unsigned source,std::optional<double> value,bool brightness,std::uint64_t frame)noexcept;
    bool masterPitch(unsigned source,double cents,std::uint64_t frame)noexcept;
    bool physicalRelease(std::uint64_t id,std::uint64_t frame)noexcept;
    bool owns(std::uint64_t id)const noexcept;
    bool selected(unsigned channel)const noexcept;
    unsigned takeRejectedNotes() noexcept; // Processing owner only.
    bool canAuditionOnOrigin()const noexcept; // Processing owner only.
    void process(std::uint64_t frame)noexcept;
    std::optional<std::uint64_t> nextFrame()const noexcept;
    bool render(float *,int frames)noexcept;
    bool copyOutputBus(std::size_t,float *,int)const noexcept;
    void setTransport(double bpm,double beat,int numerator,int denominator,bool playing,bool loop,double start,double end,double increment,std::int64_t samplePosition)noexcept;
    // Control owner after audio has detached. Never recycle a performance.
    bool rewindUnused(std::uint64_t deviceSession, const std::string &origin);
    void cancel()noexcept; // Processing owner; scoped to this session, closes further requests.
    void stopProcessing(); // Processing owner, outside callback.
    bool failed()const noexcept;
    bool accepting()const noexcept; // May be queried by the control owner after processing detaches.
    std::uint32_t latencyFrames()const noexcept;
    const std::vector<PluginOutputBus> &outputBusInfo() const noexcept;
};
}
