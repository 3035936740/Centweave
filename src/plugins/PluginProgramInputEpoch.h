// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginProgramAdmissionQueue.h"
#include "plugins/DeferredProgramInput.h"
#include <future>
namespace cw {
class DirectPluginPool;
class DirectPluginThread;
// One request/epoch. Construct/start/pump/destroy on the bank's control owner;
// publish to one processing owner before append/process/finish. Detach that
// owner before teardown. The bank outlives all epochs and is rendered by host.
class PluginProgramInputEpoch {
public:
    struct Config {
        std::filesystem::path plugin,worker;
        double rate=48000;
        int index=0;
        std::string origin;
        std::uint32_t bridgeFrames=512;
        std::uint64_t receiverKey=0;
        bool offline=false;
        std::optional<unsigned> projectMidiSource;
        // Only startPrepared may reuse the zone of the restored seed.
        std::optional<MpeOutputConfig> preparedMpe;
        // Borrowed only by the live device control owner for new MIDI sources.
        DirectPluginPool *directPool=nullptr;
        // A VST2 DLL can share a message window across all MIDI instances.
        DirectPluginThread *legacyOwner=nullptr;
    };
    // A spare is never audible until the control owner adopts the matching
    // state. Its preparation time does not belong to the input event clock.
    class Preload {
        const Config config_;
        std::atomic<bool> cancelled_{false};
        std::future<std::unique_ptr<PluginWorkerAudioClient::Standby>> future_;
    public:
        explicit Preload(Config,std::unique_ptr<Preload> retired = {});
        ~Preload();
        void cancel() noexcept { cancelled_.store(true,std::memory_order_release); }
        bool matches(const Config &) const;
        bool ready() const;
        std::unique_ptr<PluginWorkerAudioClient::Standby> take();
    };
    struct Request {DeferredProgramInput::Ticket ticket;MidiControlAddress address;std::optional<unsigned> program;std::uint64_t frame=0;};
    enum class Preparation {Idle,Loading,Submitted,Active,Failed,Cancelled,LatencyRejected};
    enum class Playback {Waiting,Playing,Releasing,Finished,Failed,Cancelled,Retired};
    enum class Error {None,PreparationFailed,AdmissionFailed,InputFailed,InitializationFailed,Cancelled};
    struct ReceiverView {
        IInstrument *instrument=nullptr;MidiCCCapabilities controls;
        std::array<MidiParameterValue,128> parameters{};bool mapped=false,pitch=false,pressure=false,brightness=false;
        std::array<std::array<unsigned char,128>,16> pedalAliases{};
        std::array<std::array<std::uint32_t,2>,16> pedalParameters{};
        std::array<std::array<std::uint32_t,128>,16> mappedParameterIds{};
        std::size_t inputs=0;
    };
    struct Status {Preparation preparation;Playback playback;Error error;std::size_t completed,total;unsigned metadataRefreshes,queued,held;std::uint64_t delayFrames;std::string reason;};
private:
    struct Impl;std::unique_ptr<Impl> impl_;
    std::optional<PluginProgramAdmissionQueue::Completion> pollAdmission()noexcept;
    bool acceptAdmission(const PluginProgramAdmissionQueue::Completion &,std::uint64_t)noexcept;
    void acknowledge(PluginProgramAdmissionQueue::Token)noexcept;
    bool beforeDispatch(std::uint64_t)noexcept;
    void afterDispatch(std::uint64_t)noexcept;
    void abort(Error,std::uint64_t)noexcept;
    DeferredProgramInput &pending()noexcept;
    const ReceiverView &receiver()const noexcept;
public:
    PluginProgramInputEpoch(PluginProgramVoices &,Config,Request);
    ~PluginProgramInputEpoch();
    PluginProgramInputEpoch(const PluginProgramInputEpoch &)=delete;
    PluginProgramInputEpoch &operator=(const PluginProgramInputEpoch &)=delete;
    // History ends at the requested Program, not at later input CC (those are
    // buffered separately). Baseline requests may supply pre-input history.
    bool start(std::span<const PluginPresetControl>,std::unique_ptr<Preload> preload={});
    bool startPrepared(std::unique_ptr<IInstrument>);
    void pump(); // Control owner; SDK callbacks and envelope reclamation.
    void cancel()noexcept; // Atomic request only; no SDK/stop callbacks here.
    Status status()const; // Control owner; published audio counters.
    bool append(const DeferredProgramInput::Event &)noexcept;
    std::optional<std::uint64_t> nextFrame()const noexcept; // Processing owner, for block splitting.
    // The retirement callback must clear every old routing reference before
    // the explicit ack. Initializer restores host-owned gates if needed. Sink
    // routes notes/expressions through the bank and CC to this private source.
    template<class Retire,class Initialize,class Sink,class Reject=std::nullptr_t>
    void process(std::uint64_t frame,Retire &&retire,Initialize &&initialize,Sink &&sink,Reject reject=nullptr)noexcept{
        static_assert(std::is_nothrow_invocable_v<Retire &,std::uint64_t>);
        static_assert(std::is_nothrow_invocable_r_v<bool,Initialize &,const ReceiverView &,std::uint64_t>);
        static_assert(std::is_nothrow_invocable_r_v<bool,Sink &,const DeferredProgramInput::Event &,std::uint64_t,const ReceiverView &,std::uint64_t>);
        const auto key=receiverKey();
        if(auto result=pollAdmission()){
            if(result->retiredKey)retire(*result->retiredKey);
            if(acceptAdmission(*result,frame) && !initialize(receiver(),key))abort(Error::InitializationFailed,frame);
            acknowledge(result->token);
        }
        if(!beforeDispatch(frame))return;
        const auto send=[&](const DeferredProgramInput::Event &event,std::uint64_t at)noexcept{
            return sink(event,at,receiver(),key);
        };
        if constexpr(std::is_same_v<Reject,std::nullptr_t>)pending().dispatchDue(frame,send);
        else{
            static_assert(std::is_nothrow_invocable_r_v<bool,Reject &,const DeferredProgramInput::Event &,const ReceiverView &>);
            pending().dispatchDue(frame,send,DeferredProgramInput::capacity,[&](const auto &event)noexcept{
                return reject(event,receiver());
            });
        }
        afterDispatch(frame);
    }
    // Processing owner. Complete only once all queued/held keys are finished
    // and the host confirms its private pedal/gate state has been released.
    bool finish(std::uint64_t frame,bool controlsReleased)noexcept;
    // Stopped processing owner only, for an untouched initial receiver.
    bool rewindUnused() noexcept;
    bool catchUp(std::uint64_t frame,bool controlsReleased)noexcept;
    // Processing owner retirement callback, before another queue's ack.
    bool retireRouting(std::uint64_t receiverKey)noexcept;
    const ReceiverView *view()const noexcept; // Processing owner only.
    std::uint64_t receiverKey()const noexcept;
    Playback playbackPhase()const noexcept;
    bool latencyRejected()const noexcept;
};
}
