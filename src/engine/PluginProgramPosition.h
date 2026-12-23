// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PluginProgramPreparation.h"
#include <chrono>
#include <functional>
#include <thread>
#include <utility>
namespace cw {
class PreparedProgramInstrument;
struct ProgramRestartOverride;
// One audio writer. Published entries remain immutable while a reader holds a snapshot.
class ProgramManualHistory {
public:
    struct Entry {
        std::uint64_t frame;
        ProgramRestartEdit edit;
        bool needsConfirmation;
        std::optional<ProgramRestartOverride> inherited;
        bool inheritedAtBoundary=false;
    };
private:
    static constexpr std::size_t capacity=2048, wordBits=64;
    static constexpr std::uint32_t recyclingBit=1u<<31;
    mutable std::atomic<std::uint32_t> readers_{0};
    void releaseSnapshot() const noexcept {readers_.fetch_sub(1,std::memory_order_release);}
    std::array<Entry,capacity> entries_{};
    // The audio owner can retire rejected writes without mutating entries
    // that a finishing replay job still references.
    std::array<std::atomic<std::uint64_t>,capacity/wordBits> discarded_{};
    std::atomic<std::size_t> size_{0};
    std::atomic<std::uint64_t> pass_{0}; // High bits are the pass, low bits its first entry.
    std::atomic<std::uint64_t> confirmedBefore_{0};
    std::atomic<bool> complete_{true};
    void append(Entry) noexcept;
public:
    // A reader pins storage only while it inspects the current entries.
    // Its view must not outlive the snapshot.
    class Snapshot {
        friend class ProgramManualHistory;
        const ProgramManualHistory *owner_=nullptr;
        std::span<const Entry> entries_{};
        Snapshot()=default;
        Snapshot(const ProgramManualHistory *owner,std::span<const Entry> entries) noexcept
            :owner_(owner),entries_(entries){}
    public:
        Snapshot(const Snapshot &)=delete;
        Snapshot &operator=(const Snapshot &)=delete;
        ~Snapshot(){if(owner_)owner_->releaseSnapshot();}
        bool empty() const noexcept{return entries_.empty();}
        std::span<const Entry> entries() const & noexcept{return entries_;}
        std::span<const Entry> entries() const && =delete;
    };
    std::uint64_t pass()const noexcept{return pass_.load(std::memory_order_acquire);}
    bool complete()const noexcept{return complete_.load(std::memory_order_acquire);}
    bool complete(std::uint64_t expected)const noexcept{
        return complete() && pass()==expected && !(readers_.load(std::memory_order_acquire)&recyclingBit);
    }
    Snapshot published(std::uint64_t expected)const noexcept;
    Snapshot published()const noexcept{return published(pass());}
    void invalidate()noexcept{complete_.store(false,std::memory_order_release);}
    void clear()noexcept;
    void beginPass()noexcept;
    bool discarded(const Entry &) const noexcept;
    std::uint64_t confirmedBefore(std::uint64_t expectedPass) const noexcept;
    void discardUnconfirmedFrom(std::uint64_t expectedPass,std::uint64_t confirmedBefore) noexcept;
    bool hasUnconfirmed(std::uint64_t confirmedBefore)const noexcept;
    void append(std::uint64_t frame,ProgramRestartEdit edit,bool needsConfirmation)noexcept;
    void appendInherited(std::uint64_t frame,ProgramRestartOverride,bool needsConfirmation,bool atBoundary)noexcept;
};
struct PluginProgramPlanPatch {
    const RenderPlan *expected=nullptr;
    std::shared_ptr<const RenderPlan> plan;
    std::shared_ptr<const std::vector<RenderPlan::PluginDispatch>> dispatch;
    std::uint64_t safeUntil=UINT64_MAX;
    bool automationChanged=false;
};
// Non-real-time: checks all source-control and receiver-lifetime metadata and
// finds the first changed source event. SDK/DSP state is never rebuilt here.
std::optional<PluginProgramPlanPatch> preparePluginProgramPlanPatch(const RenderPlan &,std::shared_ptr<const RenderPlan>,std::size_t,
    const Channel *source=nullptr,double rate=48000,const std::filesystem::path &root={});
// An immutable plan and fresh source stay owned together. One render owner;
// construct/destroy on the SDK control owner, stop before thread handoff.
class PreparedProgramPosition {
public:
    static constexpr std::size_t manualValueCapacity=512;
private:
    friend class PluginProgramPositionJob;
    std::shared_ptr<const RenderPlan> plan_;
    std::shared_ptr<const RenderPlan> eventPlan_;
    std::unique_ptr<IInstrument> source_;
    PreparedProgramInstrument *program_=nullptr; // Validated once on the preparation owner.
    std::shared_ptr<const std::vector<RenderPlan::PluginDispatch>> dispatch_;
    std::vector<std::array<float,512>> buses_;
    struct RestartReceiverProof {
        std::array<std::uint64_t,2> keys;
        std::vector<std::array<float,512>> samples;
        std::uint64_t start=0;
        unsigned frames=0;
        bool valid=false;
        void capture(std::uint64_t key,unsigned bus,std::uint64_t at,std::span<const float> pcm)noexcept;
    };
    std::unique_ptr<RestartReceiverProof> restartReceiverProof_;
    std::array<std::uint8_t,32> inputOrder_{},outputOrder_{};
    bool mappedPorts_=false;
    bool sumMappedOutputs_=false;
    std::size_t mappedOutputCount_=0;
    std::uint32_t missingOutputs_=0, unassignedOutputs_=0;
    std::vector<PluginOutputBus> unassignedOutputInfo_;
    struct AdditionalOutput {Vst3OutputIdentity identity;std::size_t physical;};
    std::vector<AdditionalOutput> additionalOutputs_;
    void sumMappedOutputs(float *,int) const noexcept;
    std::size_t channel_=0,cursor_=0;std::uint64_t frame_=0;double rate_=48000;
    unsigned restartRenderPrefix_=0;
    int rendered_=0;bool failed_=false,postroll_=false,draining_=false;
    bool automationEnabled_=false,automationApplied_=false;std::uint64_t automationFrame_=0;
    std::atomic<bool> manualHistory_{false}; // Set by the processing owner and read during recovery.
    // Fixed parameter identities for Read/Touch. The render owner reads
    // values from the corresponding, validated index in eventPlan_.
    std::vector<const RenderPlan::PluginCurve *> automationLanes_;
    std::unique_ptr<std::atomic<bool>[]> automationReads_;
    struct ManualRead {bool held=false;std::uint64_t valueFrame=UINT64_MAX,releaseFrame=UINT64_MAX;};
    std::unique_ptr<ManualRead[]> manualReads_; // Prepared once, processing owner only.
    struct ManualValue {
        std::uint32_t id=0;
        double value=0;
        bool hasValue=false;
        std::uint64_t valueFrame=UINT64_MAX,releaseFrame=UINT64_MAX;
        bool verifiedNonLane=false;
        bool transferableAt(std::uint64_t frame)const noexcept{return releaseFrame>frame || verifiedNonLane;}
        std::uint64_t remainingAt(std::uint64_t frame)const noexcept{
            if(releaseFrame==UINT64_MAX)return UINT64_MAX;
            return releaseFrame>frame?releaseFrame-frame:0;
        }
    };
    std::unique_ptr<std::array<ManualValue,manualValueCapacity>> manualValues_=
        std::make_unique<std::array<ManualValue,manualValueCapacity>>();
    std::size_t manualValueCount_=0;
    // Metadata is immutable after control-owner construction; only the audio
    // owner updates cached values. A mirror never retains or calls an SDK.
    struct MirrorParameter {std::uint32_t id;double value;bool known;};
    bool mirrorOnly_=false;std::uint64_t mirrorEpoch_=0;
    std::vector<MirrorParameter> mirrorParameters_;
    bool lastManualValue(std::uint32_t,double &)const noexcept;
    ManualValue *manualValue(std::uint32_t)noexcept;
    void expireManualValues()noexcept;
    bool applyAutomationAt(std::uint64_t controlFrame,bool healthyOnly=false);
    const RenderPlan::MidiEvent *restartMidiEvent(const RenderPlan::PluginDispatch &) const noexcept;
    bool dispatchRestartMidi(const RenderPlan::MidiEvent &);
    unsigned restartContinuationFrames(std::uint64_t projectFrame,unsigned frames) const noexcept;
    bool renderBlock(float *,int,std::span<const float *const>,bool keepOtherReceivers=false,
                     bool continueHealthyDuringRestart=false,const PreparedProgramPosition *recoverFrom=nullptr);
    std::uint64_t skipIdleReplay(std::uint64_t limit);
    bool restoreRestartOverride(const ProgramRestartOverride &,bool verifiedNonLane=false);
    bool applyManualHistoryEntry(const ProgramManualHistory::Entry &,bool verified);
    std::atomic<bool> looping_{false};
    PreparedProgramPosition()=default;
public:
    // Control owner, before publication. Ordinary instruments have no replay
    // position yet; this audio-owned mirror can carry their Touch/Write state
    // into a first prepared position without reading the editable SDK there.
    static std::unique_ptr<PreparedProgramPosition> manualMirror(std::size_t,IInstrument &,double rate);
    std::uint64_t mirrorEpoch()const noexcept{return mirrorEpoch_;}
    bool supportsMirroredParameter(std::uint32_t)const noexcept;
    bool observeManualParameter(std::uint32_t,double)noexcept;
    // Monotonic rendered clock, independent of a wrapped musical position.
    bool advanceManualClock(std::uint64_t)noexcept;
    void clearMirroredManualState(bool resetClock=false)noexcept;
    bool mirroredManualActive(std::uint32_t)const noexcept; // Audio owner only.
    bool inheritOrdinaryRestartMirror(const PreparedProgramPosition &,IInstrument &,const RenderPlan &,
                                      std::uint64_t frame) noexcept;
    std::uint32_t mirroredReleaseFrames(std::uint32_t)const noexcept;
    // Audio owner or externally quiescent readers only. Not a GUI clock.
    std::uint64_t frame()const noexcept{return frame_;}
    bool hasManualHistory() const noexcept{return manualHistory_.load(std::memory_order_relaxed);}
    bool hasAutomationLane(std::uint32_t id)const noexcept;
    std::uint32_t latencyFrames()const{return source_->latencyFrames();}
    IInstrument &instrument(){return *source_;}
    // Non-real-time cached metadata only; never calls a plugin SDK interface.
    bool supportsPlannedControls(const RenderPlan &) const;
    bool render(float *,int,std::span<const float *const> inputs={},bool keepOtherReceivers=false,bool captureRestartProof=false);
    // Preallocate the proof for two stable receiver keys and an unchanged port layout.
    bool prepareRestartReceiverProof(std::array<std::uint64_t,2> keys);
    // The supplied mask identifies receivers with individually verified audible PCM.
    std::optional<unsigned> compareRestartReceiverProof(const PreparedProgramPosition &,int frames)const noexcept;
    bool matchesRestartReceiverOutput(std::uint64_t key,std::size_t bus,std::span<const float> pcm)const noexcept;
    // Render all receiver state but expose only contributions the outgoing bank lost.
    bool renderMissingReceiverAudio(float *,int,const PreparedProgramPosition &outgoing);
    std::uint64_t restartMissingFrame(std::uint64_t key,std::uint64_t frame)const noexcept;
    bool copyOutputBus(std::size_t,float *,int)const;
    bool mapPorts(std::span<const PluginInputBus>,std::span<const PluginOutputBus>,
                  bool allowAuxiliaryChanges=false,bool matchMainOutputByRole=false);
    std::uint32_t missingOutputBusMask() const noexcept{return missingOutputs_;}
    // Physical outputs that were absent from the existing logical graph.
    std::uint32_t unassignedOutputBusMask() const noexcept{return unassignedOutputs_;}
    const std::vector<PluginOutputBus> &unassignedOutputBusInfo() const noexcept{return unassignedOutputInfo_;}
    bool hasAdditionalVst3Output(const Vst3OutputIdentity &) const noexcept;
    bool matchesVst3OutputLayout(const PreparedProgramPosition &) const noexcept;
    void copyAdditionalVst3Output(const Vst3OutputIdentity &,float *,int) const noexcept;
    unsigned restartRenderPrefix() const noexcept{return restartRenderPrefix_;}
    unsigned drainRestartAudio(float *,int,std::uint64_t,bool keepOtherReceivers=false) noexcept;
    std::optional<std::uint64_t> suspendedRestartReceiver(std::span<const std::uint64_t> keys) const noexcept;
    unsigned drainSuspendedRestartReceiverAudio(float *,int,std::uint64_t key) noexcept;
    bool canAdoptNotePlan(const PluginProgramPlanPatch &)const noexcept;
    // Processing owner, after canAdoptNotePlan; swaps old storage into patch so
    // the control owner, rather than the audio callback, reclaims it.
    void adoptNotePlan(PluginProgramPlanPatch &)noexcept;
    void endTimeline(); // Processing owner: release scopes, retain tails, suppress future events.
    std::optional<std::uint32_t> releaseTailFrames() const noexcept;
    std::optional<std::uint64_t> remainingReleaseFrames() const noexcept;
    void drainQueuedAudio() noexcept {draining_=true;} // Keep transport and DSP state until queued samples leave.
    void allowDeferredClapRestarts();
    bool canRenderDeferredClapRestart()const noexcept;
    bool setAutomationRead(std::uint32_t,bool)noexcept;
    std::vector<std::uint32_t> manualParameterIds()const; // Preparation owner only.
    bool inheritManualState(const PreparedProgramPosition &)noexcept;
    void recordInheritedManualState(ProgramManualHistory &) const noexcept; // Audio owner, fresh incoming position.
    bool inheritRestartAutomation(const PreparedProgramPosition &,std::uint64_t outgoingFrame) noexcept;
    void captureRestartAutomation(std::uint64_t outgoingFrame,std::vector<ProgramRestartOverride> &) const;
    std::size_t captureVerifiedRestartAutomation(std::uint64_t outgoingFrame,
        std::span<ProgramRestartOverride,manualValueCapacity>) const noexcept;
    bool restoreRestartAutomation(std::span<const ProgramRestartOverride>,bool verifiedNonLane=false) noexcept;
    bool setManualParameter(std::uint32_t,double,bool hold,bool healthyOnly=false,bool verifiedNonLane=false);
    bool canContinueRestartReceivers() const noexcept;
    bool confirmReplayControls();
    bool setManualRead(std::uint32_t,bool enabled,bool healthyOnly=false); // UINT32_MAX enables every transient override.
    void setLoopTransport(bool enabled)noexcept{looping_.store(enabled,std::memory_order_relaxed);}
    void stopProcessing(){source_->stopProcessing();}
};
// SDK objects are created, pumped, taken and destroyed on this control owner.
// Long DSP replay runs separately. Construction still loads the cold presets;
// no task may be claimed until its processing owner has stopped and joined.
// Read settings are captured before replay starts; they never undo performed DSP history.
class PluginProgramPositionJob {
    struct Impl;std::unique_ptr<Impl> impl_;
    void startReplay();
public:
    // Written by one private replay. Published samples are immutable.
    struct OpeningAudio {
        const std::uint64_t firstFrame;
        const unsigned frames, buses;
        const std::vector<std::uint64_t> receiverKeys;
        std::atomic<std::uint64_t> readyThrough{0};
        std::vector<float> samples;
        std::array<unsigned,8> logicalBus{};
        bool receiverLayoutValid=true; // Written by the private replay only.
        OpeningAudio(std::uint64_t firstFrame,unsigned frames,unsigned buses,std::vector<std::uint64_t> keys)
            :firstFrame(firstFrame),frames(frames),buses(buses),receiverKeys(std::move(keys)),
             samples(2*std::size_t(frames)*(1+buses*(1+receiverKeys.size()))){}
        std::uint64_t endFrame()const noexcept {return firstFrame+frames;}
        bool covers(std::uint64_t first,unsigned count)const noexcept {
            const auto through=readyThrough.load(std::memory_order_acquire);
            return first>=firstFrame && first<through && count<=through-first;
        }
        float *at(unsigned plane,std::uint64_t frame) noexcept {
            return samples.data()+2*(plane*std::size_t(frames)+std::size_t(frame-firstFrame));
        }
        const float *at(unsigned plane,std::uint64_t frame) const noexcept {
            return samples.data()+2*(plane*std::size_t(frames)+std::size_t(frame-firstFrame));
        }
        float *receiverAt(unsigned i,unsigned bus,std::uint64_t frame) noexcept {return at(1+buses*(1+i)+bus,frame);}
        void captureReceiver(std::uint64_t key,unsigned bus,std::uint64_t frame,std::span<const float> pcm)noexcept;
    };
    struct OpeningCapture {
        OpeningAudio &audio;
        std::span<const PluginInputBus> inputs;
        std::span<const PluginOutputBus> outputs;
    };
    enum class Phase {AwaitingManualConfirmation,Replaying,Ready,Failed,Cancelled,Consumed};
    struct Status {Phase phase;std::uint64_t frame,target,generation;std::string error;};
    struct ReplayTiming {
        std::uint64_t idleFramesSkipped=0;
        std::chrono::steady_clock::time_point started,rendered,stopped;
    };
    // Optional audio cursor for advancing a restart once replay catches up.
    struct RestartCursor {
        const std::atomic<std::uint64_t> *published=nullptr;
        std::uint64_t prefix=0,lead=0;
        bool offerAfterRetry=false;
        bool tryCommittedBoundary=false; // A standby with a later target can offer the current boundary first.
    };
    PluginProgramPositionJob(std::shared_ptr<const RenderPlan>,std::size_t channel,const Channel &,
        const std::filesystem::path &root,double rate,std::uint64_t frame,std::uint64_t generation,
        const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,std::stop_token cancel={},bool offline=false,bool looping=false,PluginProgramPresetCache *cache=nullptr,
        std::span<const std::pair<std::uint32_t,bool>> reads={},std::optional<std::uint32_t> fixedLatency={},
        PluginWorkerAudioClient::Standby *standby=nullptr,bool traceTiming=false,bool notifyRestartOwner=false,
        const std::function<std::uint64_t(std::uint64_t)> &selectReplayTarget={},
        std::optional<RestartCursor> restartCursor=std::nullopt,std::uint32_t initialLatencyFloor=0,
        const ProgramManualHistory *manualHistory=nullptr,std::uint64_t confirmedManualBefore=UINT64_MAX,
        std::optional<std::uint64_t> manualPass=std::nullopt,bool awaitManualConfirmation=false,
        std::optional<OpeningCapture> opening=std::nullopt);
    PluginProgramPositionJob(std::unique_ptr<PreparedProgramPosition>,std::uint64_t frame,
        std::uint64_t generation,bool directVst3,const ProgramManualHistory *manualHistory=nullptr,
        std::optional<std::uint64_t> manualPass=std::nullopt,std::uint64_t confirmedManualBefore=UINT64_MAX,
        bool parkForConfirmation=false,std::optional<std::uint64_t> directRestartProbeFrame=std::nullopt);
    ~PluginProgramPositionJob();
    PluginProgramPositionJob(const PluginProgramPositionJob &)=delete;
    PluginProgramPositionJob &operator=(const PluginProgramPositionJob &)=delete;
    void pump(); // Control owner; services callbacks while replay continues.
    bool finished()const noexcept;
    bool replayRestartDetected()const noexcept;
    // Continue a verified prefix without replaying its manual edits again.
    bool startDirectRestartTrial(std::uint64_t frame,std::uint64_t firstUnverified,
                                 std::optional<std::uint64_t> probeFrame={});
    void startWithConfirmedManualBefore(std::uint64_t frame);
    // A parked replay may widen its verified history only if it has not
    // passed any newly authorized control. The caller proves that boundary.
    bool extend(std::uint64_t frame,std::optional<std::uint64_t> confirmedBefore=std::nullopt,
                std::optional<RestartCursor> cursor=std::nullopt,
                std::optional<std::uint64_t> probeFrame=std::nullopt);
    // Reclaim an unadopted result. This can continue probing, or restrict a
    // verified prefix to the controls that preceded its current position.
    bool resume(std::unique_ptr<PreparedProgramPosition> &,std::uint64_t frame,
                std::optional<std::uint64_t> probeFrame=std::nullopt,
                std::optional<std::uint64_t> confirmedBefore=std::nullopt);
    void cancel() noexcept; // Thread safe; destruction still requires the control owner.
    Status status()const; // Control owner. Progress itself is atomic.
    ReplayTiming replayTiming()const; // Control owner, once the replay has been joined.
    std::size_t replayedManualEntries()const; // Control owner, after take().
    std::unique_ptr<PreparedProgramPosition> take(std::uint64_t expectedGeneration);
};
// A private ordinary VST3 replay owns DSP processing. Its metadata owner
// joins replay before releasing the component; published PCM can live longer.
class OrdinaryVst3RestartOpening {
    std::unique_ptr<IInstrument> instrument_;
    const std::uint64_t firstFrame_;
    const unsigned capacity_,buses_;
    std::vector<float> samples_;
    std::atomic<std::uint64_t> readyThrough_,consumedThrough_;
    std::atomic<bool> abandoned_{false};
    std::atomic<bool> prefixComplete_{false};
    std::atomic<bool> finished_{false};
    std::jthread replay_;

    OrdinaryVst3RestartOpening(std::unique_ptr<IInstrument>,std::uint64_t,unsigned,unsigned);
    void write(unsigned plane,std::uint64_t frame,const float *input,unsigned frames) noexcept;
    void signalPrefix() noexcept;
    friend std::unique_ptr<OrdinaryVst3RestartOpening> prepareOrdinaryVst3RestartOpeningAudio(
        const Channel &,std::shared_ptr<const RenderPlan>,std::size_t,const IInstrument &,
        const std::filesystem::path &,double,bool,std::uint64_t,bool);
public:
    ~OrdinaryVst3RestartOpening();
    unsigned buses()const noexcept {return buses_;}
    unsigned capacity()const noexcept {return capacity_;}
    bool covers(std::uint64_t first,unsigned frames)const noexcept;
    // The consumer keeps the covered range until all of its reads finish.
    void copy(unsigned plane,std::uint64_t frame,float *out,unsigned frames)const noexcept;
    void consumeThrough(std::uint64_t frame) noexcept;
    void abandon() noexcept {abandoned_.store(true,std::memory_order_release);}
    void reclaimFinished() noexcept; // Metadata owner; PCM remains available.
};
// Control owner, before cold playback from startFrame. The immutable plan
// supplies the score and MIDI chase state. Capture uses unfolded transport frames.
// Verify live PCM before using this reserve. Use covers() before reading plane
// zero (aggregate) or plane 1 + the origin's output ordinal (before graph PDC).
std::unique_ptr<OrdinaryVst3RestartOpening> prepareOrdinaryVst3RestartOpeningAudio(
    const Channel &source,std::shared_ptr<const RenderPlan>,std::size_t channel,const IInstrument &origin,
    const std::filesystem::path &assetRoot,double rate,bool looping,std::uint64_t startFrame,bool extend);
// Replays [0, frame) without changing plugin mode or clearing bridge history.
// Plan must have been compiled at rate. Automation parameters must be supported
// by every prepared epoch; historical audio inputs are zero.
std::unique_ptr<PreparedProgramPosition> preparePluginProgramPosition(std::shared_ptr<const RenderPlan>,std::size_t channel,
    const Channel &,const std::filesystem::path &root,double rate,std::uint64_t frame,
    const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,std::stop_token cancel={},std::atomic<std::uint64_t> *progress=nullptr,bool offline=false,bool looping=false,PluginProgramPresetCache *cache=nullptr,
        std::span<const std::pair<std::uint32_t,bool>> reads={},std::optional<std::uint32_t> fixedLatency={},
        std::uint32_t initialLatencyFloor=0);
}
