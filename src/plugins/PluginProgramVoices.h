// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "mixer/LatencyDelay.h"
#include "plugins/IsolatedDiagnostics.h"
#include <array>
#include <atomic>
#include <memory>
#include <thread>
namespace cw {
class PluginProgramAdmissionQueue;
class DirectSourceRender;
class DirectPluginPool;
// Audio kernel for separately prepared preset receivers. The scheduler owns
// preset/context selection and pedal retention; this class never loads state.
// Receivers have fixed prepared bus/latency/tail metadata. The enclosing host
// must stop/rebuild the group if a plugin invalidates that metadata.
class PluginProgramVoices {
public:
    static constexpr unsigned maxReceivers=64,maxVoices=4096,maxMonitorWorkers=3;
    using ReceiverOutputTap=void(*)(void *,std::uint64_t,unsigned,std::uint64_t,std::span<const float>)noexcept;
    struct ReceiverFailure {
        std::uint64_t receiverKey=0;
        std::array<char,256> reason{};
        std::optional<IsolatedDiagnostics> isolated;
    };
    struct Receiver {std::uint64_t key;std::unique_ptr<IInstrument> instrument;std::uint64_t audibleAt=0;bool unknownTail=false,discardPreparationAudio=false,followTailChanges=false;};
    class PreparedReceiver;
private:
    struct Slot {
        std::uint64_t key=0;std::unique_ptr<IInstrument> instrument;
        std::vector<LatencyDelay> delays;
        std::array<std::uint8_t,32> outputOrder{};
        std::optional<std::uint32_t> tail;
        std::uint64_t remaining=0,audibleAt=0,tailRendered=0;
        std::uint32_t preparationFrames=0;
        unsigned held=0;
        bool active=false,retired=false,retained=false,finished=false,tailStarted=false;
        bool restartQueueEnded=false,followTailChanges=false;
        unsigned restartMissingFrames=0;
        std::uint64_t restartMissingAt=UINT64_MAX;
    };
    struct Voice {std::uint64_t id=0;std::size_t slot=0;};
    std::vector<Slot> slots_;
    std::vector<PluginOutputBus> outputs_;
    std::vector<std::array<float,512>> mixed_;
    std::array<Voice,maxVoices> voices_{};
    std::array<float,512> scratch_{};
    ReceiverOutputTap receiverOutputTap_=nullptr;
    void *receiverOutputTapState_=nullptr;
    std::thread::id owner_=std::this_thread::get_id();
    std::uint64_t identity_;
    std::uint32_t latency_=0;
    unsigned restartRenderPrefix_=0;
    bool restartDrainEnded_=false;
    bool restartContinuityLost_=false;
    int rendered_=0;bool stopped_=true,failed_=false;
    std::atomic<bool> error_{false};
    bool tailChanged_=false; // Processing owner only.
    ReceiverFailure failure_{};
    std::atomic<bool> failurePublished_{false};
    void recordFailure(std::uint64_t,const char *,std::optional<IsolatedDiagnostics> = {})noexcept;
    std::size_t find(std::uint64_t key) const noexcept;
    Voice *voice(std::uint64_t id) noexcept;
    void beginTail(Slot &) noexcept;
    void refreshTail(Slot &) noexcept;
    bool fail(float *,int) noexcept;
public:
    // Prepared on the creating control owner, transferred to the processing
    // owner, then returned after acknowledgement. Never destroy it in render().
    // A successful adoption swaps any finished SDK object into this envelope;
    // only its control owner may stop/reclaim that object after acknowledgement.
    class PreparedReceiver {
        friend class PluginProgramVoices;
        friend class PluginProgramAdmissionQueue;
        Slot slot_;
        std::uint64_t identity_;
        std::thread::id owner_;
        bool adopted_=false;
        std::uint64_t receiverKey_=0;
        std::optional<std::uint64_t> retiredKey_;
#ifdef _WIN64
        DirectPluginPool *retirementPool_=nullptr;
#endif
        explicit PreparedReceiver(std::uint64_t identity):identity_(identity),owner_(std::this_thread::get_id()){}
    public:
        PreparedReceiver(const PreparedReceiver &)=delete;
        PreparedReceiver &operator=(const PreparedReceiver &)=delete;
#ifdef _WIN64
        // Live input only. The pool outlives the epoch and its admission queue.
        void deferUnadoptedClose(DirectPluginPool &pool) noexcept {retirementPool_=&pool;}
        ~PreparedReceiver();
#endif
        std::unique_ptr<IInstrument> takeRetired();
        std::uint64_t receiverKey()const noexcept{return receiverKey_;}
        // Processing owner after adoption, or control owner after acknowledgement.
        std::optional<std::uint64_t> retiredKey()const noexcept{return retiredKey_;}
    };
    // Scheduling and mutable queries have one processing owner. extractFinished
    // requires group quiescence; envelope reclaim requires an ownership ack.
    // prepareReceiver reads only immutable group metadata and may overlap audio.
    explicit PluginProgramVoices(std::vector<Receiver>,std::optional<std::uint32_t> fixedLatency={});
    explicit PluginProgramVoices(const IInstrument &prototype,std::optional<std::uint32_t> fixedLatency);
    PluginProgramVoices(const PluginProgramVoices &)=delete;
    PluginProgramVoices &operator=(const PluginProgramVoices &)=delete;
    std::uint32_t latencyFrames() const noexcept{return latency_;}
    // Processing owner, after render. Coalesces receiver notifications for this group.
    bool takeTailChange() noexcept {const bool changed=tailChanged_;tailChanged_=false;return changed;}
    const std::vector<PluginOutputBus> &outputBusInfo()const noexcept{return outputs_;}
    // The fixed output layout/latency budget is immutable, so preparation may
    // overlap rendering. New latency must fit the existing PDC budget. Input
    // routing and SDK metadata-change notifications remain the host's contract.
    std::unique_ptr<PreparedReceiver> prepareReceiver(Receiver &&,bool discardPreparationAudio=false) const;
    // Processing owner, between render blocks. No allocation, destruction or
    // SDK call. Refusal leaves the running group and the envelope unchanged.
    // Finished slots can be reused; held, pedal-retained and unknown-tail
    // receivers are never stolen. Caller returns the envelope to its owner.
    bool adoptReceiver(PreparedReceiver &) noexcept;
    bool activate(std::uint64_t key) noexcept;
    bool retire(std::uint64_t key) noexcept;
    // Explicit scoped cancellation/failure: stop including this receiver and
    // forget its note IDs without calling or destroying SDK objects on audio.
    // A future adoption/owner teardown reclaims it. Never automatic voice theft.
    bool abandonReceiver(std::uint64_t key)noexcept;
    // Retain old receivers for pedal/other controller state not visible through
    // noteOff. Unknown/infinite plugin tails also remain alive until explicit Stop.
    bool retain(std::uint64_t key,bool enabled) noexcept;
    // Audio owner: an opaque command invalidates the cached pre-command tail.
    // Never shorten it again without an authoritative re-preparation/rebuild.
    bool markTailUnknown(std::uint64_t key) noexcept;
    bool noteOn(std::uint64_t key,std::uint64_t id,double hz,double velocity,MidiControlAddress address={});
    bool noteOff(std::uint64_t id);
    bool setPitch(std::uint64_t id,double hz);
    std::optional<std::uint64_t> noteReceiver(std::uint64_t id) noexcept;
    bool setExpression(std::uint64_t id,unsigned type,double value);
    // Same host contract as IInstrument: render all buses summed; copy each
    // independently for explicit routing. Bus zero is never the aggregate.
    // Pass the source-plan frame when using audibleAt; zero keeps the legacy
    // ungated receiver API unchanged. Muting never skips DSP or delay processing.
    // The device monitor may offer idle lanes for independent, private
    // receivers. Only DSP is delegated. Routing and summation stay in slot order.
    using MonitorWorkers=std::span<const std::unique_ptr<DirectSourceRender>>;
    bool render(float *output,int frames,std::uint64_t projectFrame=0,bool keepOtherReceivers=false,
                bool continueHealthyDuringRestart=false,const PluginProgramVoices *recoverFrom=nullptr,
                MonitorWorkers workers={});
    // Private replay only. The tap receives the post-compensation contribution of each bus.
    void setReceiverOutputTap(ReceiverOutputTap tap,void *state) noexcept {
        receiverOutputTap_=tap;
        receiverOutputTapState_=state;
    }
    std::uint64_t restartMissingFrame(std::uint64_t key,std::uint64_t projectFrame,std::size_t hint=SIZE_MAX) const noexcept;
    // Audio owner: this receiver was intentionally left to the prepared replacement.
    bool markInactiveRestartReceiverMissing(std::uint64_t key,std::uint64_t frame) noexcept;
    bool hasContinuousRestartReceiver() const noexcept;
    unsigned restartRenderPrefix() const noexcept{return restartRenderPrefix_;}
    std::optional<std::uint64_t> suspendedRestartReceiver(std::span<const std::uint64_t> keys) const noexcept;
    unsigned drainRestartAudio(float *output,int frames,std::uint64_t projectFrame,bool keepOtherReceivers=false,
                               std::optional<std::uint64_t> suspendedReceiver={}) noexcept;
    bool copyOutputBus(std::size_t bus,float *output,int frames)const noexcept;
    bool finished(std::uint64_t key)const noexcept;
    // Processing owner only. Slots with an incomplete audible tail are not returned.
    std::uint64_t completedReceiverMask()const noexcept;
    bool hasActiveRenderers() const noexcept;
    // Processing owner. Null means an unknown finish, UINT64_MAX an explicit infinite tail.
    std::optional<std::uint64_t> remainingReleaseFrames() const noexcept;
    bool takeProcessingError()noexcept{return error_.exchange(false);}
    // One immutable audio-owner snapshot; safe for control reads after publication.
    // Immutable latched storage stays owned with this receiver bank.
    const char *receiverFailureReason()const noexcept{return failurePublished_.load(std::memory_order_acquire)?failure_.reason.data():nullptr;}
    std::optional<ReceiverFailure> receiverFailure()const noexcept{return failurePublished_.load(std::memory_order_acquire)?std::optional(failure_):std::nullopt;}
    std::size_t heldVoices()const noexcept;
    bool isNoteHeld(std::uint64_t id)const noexcept;
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX);
    void releaseReceiverNotes(std::uint64_t key);
    void forgetReceiverNotes(std::uint64_t key) noexcept; // After an accepted native CC120; send no duplicate Note Off.
    void forgetReleasedReceiverNotes(std::uint64_t key) noexcept;
    void silence(); // Audio owner; does not destroy instances.
    void stopProcessing(); // Processing owner after the last render, outside the callback.
    // Quiescent creating control owner only; never reclaims from render().
    std::unique_ptr<IInstrument> extractFinished(std::uint64_t key);
#ifdef _WIN64
    // Final, stopped MIDI monitor teardown. Never used by arrangement or export.
    void retireDirectInputs(DirectPluginPool &) noexcept;
#endif
};
}
