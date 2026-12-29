// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/EngineProgramSources.h"
#include "engine/AudioEngine.h"
#include "engine/ProgramHandoffGate.h"
#include "engine/PluginProgramPosition.h"
#include "engine/ProgramClipReplayPlan.h"
#include "engine/PluginProgramPresetCache.h"
#include "plugins/OutputRouting.h"
#include "plugins/PluginRenderPipeline.h"
#include "instruments/BuiltinFactory.h"
#include "core/Paths.h"
#include "mixer/LatencyDelay.h"
#include "mixer/LatencyLayout.h"
#include <algorithm>
#include <cmath>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <sstream>
namespace cw { namespace {
class TimelineSource final:public IInstrument {
    enum class Phase {Empty,Preparing,Ready,Active,Draining,Missed,Retired};
    struct Slot {
        std::atomic<Phase> phase{Phase::Empty};
        std::unique_ptr<PreparedProgramPosition> position;
        std::unique_ptr<PluginProgramPositionJob> job;
        bool replaceCancelledRefill=false; // Control owner, while Preparing.
        bool replaysManual=false; // Published with the restart slot.
        std::uint64_t confirmedManualBefore=0,manualPass=0;
        std::shared_ptr<const LoopPlaybackPublication> warmRestartPublication;
        std::uint64_t warmRestartRevision=0;
        std::size_t warmRestartEdits=0;
    };
    std::array<Slot,3> slots_;
    std::shared_ptr<const RenderPlan> plan_;Channel descriptor_;std::size_t channel_;
    PluginProgramPresetCache presets_;
    std::filesystem::path root_,worker_;double rate_;bool offline_;std::uint32_t bridge_;
    const std::uint32_t initialLatencyFloor_;
    const std::thread::id owner_=std::this_thread::get_id();
    // Normal GUI callbacks may coexist with process(), but pointer handoff may
    // not coexist with a GUI visit. Neither side waits for this gate.
    mutable ProgramHandoffGate handoffGate_;
    struct ControlVisit {
        ProgramHandoffGate &gate;
        bool held=true;
        void release() noexcept {if(held){held=false;gate.leaveControlVisit();}}
        bool reacquire() noexcept {if(!held)held=gate.tryControlVisit();return held;}
        ~ControlVisit(){release();}
    };
    IInstrument *origin_;std::atomic<std::size_t> current_{0};std::uint64_t generation_=0,frame_=0,prefix_=0;
    std::atomic<std::uint32_t> latency_{0};
    std::atomic<std::uint64_t> preparedTail_{UINT64_MAX}; // UINT64_MAX means the tail length is unknown.
    std::vector<PluginOutputBus> ports_;std::vector<PluginInputBus> inputPorts_;
    bool matchMainOutputByRole_=false;
    std::vector<std::uint32_t> manualParameters_;std::vector<std::array<float,512>> buses_;
    // Current event switches and the immutable historical template of this generation.
    std::vector<std::pair<std::uint32_t,bool>> reads_,replayReads_;
    std::vector<LatencyDelay> previewDelays_;std::optional<std::uint32_t> previewTail_;std::uint64_t previewRemaining_=0;
    bool previewDamperHeld_=false; // Audio owner; physical keys are tracked by the plugin host.
    std::vector<std::array<float,512>> compensatedPreview_;
    int compensatedPreviewFrames_=0;
    unsigned quiescedPreviewFrames_=0,retiringPreviewFrames_=0;
    struct PreviewBridgeDrain {
        IInstrument *source=nullptr;
        unsigned frames=0;
        std::array<std::uint8_t,32> outputs{};
        bool separatesOutputs=false;
    };
    PreviewBridgeDrain quiescedPreviewBridge_,retiringPreviewBridge_;
    std::vector<LatencyDelay> retiringPreviewDelays_;
    std::vector<std::array<float,512>> retiringCompensatedPreview_;
    std::array<std::uint8_t,32> originOutputOrder_{};
    bool originQuiesced_=false,originSeparatesOutputs_=false;
    std::array<float,512> scratch_{};int rendered_=0;
    unsigned additionalSilentPrefix_=0,additionalFadeRemaining_=0;
    std::span<const Vst3OutputIdentity> additionalRoutes_;
    std::array<std::array<float,512>,32> additionalDrainAudio_;
    unsigned additionalDrainPrefix_=0,additionalTailFrames_=0;
    std::array<std::array<float,2>,32> lastAdditionalAudio_{};
    bool mixedAdditionalCover_=false;
    std::optional<unsigned> additionalRestartPrefix_;bool configured_=false,preview_=false,running_=false,updating_=false,staged_=false;
    const std::atomic<std::uint64_t> &loopMode_;
    std::atomic<bool> configuredLooping_{false},failed_{false},error_{false};
    bool loopEnabled() const noexcept {return (loopMode_.load(std::memory_order_acquire)&1)!=0;}
    std::atomic<bool> playbackTailChanged_{false};
    std::atomic<bool> outgoingError_{false};
    std::atomic<std::uint32_t> missingOutputs_{0}, unassignedOutputs_{0};
    void selectPosition(std::size_t index) noexcept{
        current_=index;
        const auto &position=*slots_[index].position;
        missingOutputs_.store(position.missingOutputBusMask(),std::memory_order_release);
        unassignedOutputs_.store(position.unassignedOutputBusMask(),std::memory_order_release);
    }
    enum class Restart {None,AtLoop,WaitForWrap,PreparingLinear,AtFrame,RetryLinear,Rebuild};
    std::atomic<Restart> restart_{Restart::None};
    std::atomic<std::uint64_t> renderedThrough_{0},restartFrame_{0};
    std::atomic<unsigned> widestCommittedSegment_{0};
    std::atomic<std::uint64_t> restartDeadline_{0};
    std::uint64_t restartOrdinaryFrame_=0; // Earlier attempt's fallback, control owner only.
    bool restartUsedShortRetry_=false; // Control owner only.
    struct LinearRestartPreparation {
        std::uint64_t at,target,ordinary,coverDeadline;
        bool followReplay;
    };
    std::optional<LinearRestartPreparation> deferredLoopRestart_; // Control owner.
    std::optional<LinearRestartPreparation> warmRestartFallback_; // Control owner.
    std::atomic<bool> restartRetried_{false};
    std::size_t restartSlot_=SIZE_MAX; // Published with AtFrame.
    bool restartMayContinueOutgoing_=false; // Published with PreparingLinear or AtLoop.
    bool restartLinearInLoop_=false; // Published with PreparingLinear.
    std::atomic<std::size_t> loopRestartSlot_{SIZE_MAX}; // Preferred fresh slot, if ready at the wrap.
    Slot restartCover_; // Continues a spare while the new plugin layout is prepared.
    std::atomic<std::uint64_t> restartCoverFrame_{0};
    enum CoverFault : unsigned { CoverRestartNotice=1u,CoverFailed=2u };
    std::atomic<unsigned> restartCoverFault_{0};
    bool restartCoverMayUseCommittedBoundary_=false; // Control owner.
    bool restartCoverAwaitingBoundary_=false; // Control owner.
    bool restartCoverReplaysManual_=false,restartCoverSelective_=false; // Published with the cover phase.
    bool restartCoverReservedWrap_=false;
    bool restartCoverOpening_=false; // Published with the cover phase.
    std::array<std::uint64_t,2> openingCoverReceiverKeys_{};
    unsigned openingCoverVerifiedReceivers_=0; // Audio owner while Active.
    std::uint64_t restartCoverManualUntil_=0;
    std::size_t restartCoverManualEntries_=0;
    std::uint64_t restartCoverWrapRevision_=0;
    std::uint64_t restartCoverManualPass_=0;
    struct LoopManualConfirmation {
        std::uint64_t pass=0,before=0,deadline=0,checkpoint=0,target=0;
        bool pending=false;
        std::uint64_t probe=0;
    } loopManualConfirmation_; // Control owner.
    bool renderedRestartCover_=false; // Audio owner.
    bool wrapCoverMatchesOutgoing_=false;
    // Baseline before waiting edits reach the verified cover. Reapply those
    // edits once on the next loop, against the same confirmed holds.
    std::array<ProgramRestartOverride,PreparedProgramPosition::manualValueCapacity> restartWrapBaseline_{};
    std::size_t restartWrapBaselineCount_=0;
    std::unique_ptr<ProgramManualHistory> manualHistory_=std::make_unique<ProgramManualHistory>();
    std::unique_ptr<PluginProgramPositionJob> linearSpare_; // Control owner, never rendered directly.
    std::unique_ptr<PluginProgramPositionJob::OpeningAudio> openingAudio_;
    std::unique_ptr<PluginProgramPositionJob> openingAudioJob_; // Destroy before its PCM storage.
    std::uint64_t openingAudioRevision_=0,openingAudioStopAt_=0,openingAudioThrough_=0;
    bool openingAudioMatched_=false,openingAudioRejected_=false,openingAudioPlayed_=false; // Audio owner.
    std::unique_ptr<PluginProgramPositionJob> loopSafeSpare_; // Outside the audible wrap slots.
    struct VerifiedLoopHistory {
        std::uint64_t pass,before;
        bool operator==(const VerifiedLoopHistory &)const=default;
    };
    std::optional<VerifiedLoopHistory> loopSafeSpareHistory_,loopSafeWarmAttempt_; // Control owner.
    std::optional<std::pair<std::uint64_t,std::uint64_t>> queuedTailCoverAttempt_; // Pass and spare revision, control owner.
    std::shared_ptr<const LoopPlaybackPublication> restartCoverQueuedTail_; // Retained on the control owner.
    std::atomic<const LoopPlaybackPublication *> restartCoverQueuedTailView_{nullptr};
    std::atomic<bool> queuedTailCoverageVerified_{false};
    std::atomic<bool> queuedTailRestartDeferred_{false};
    struct WarmLoopTrial {
        std::unique_ptr<PluginProgramPositionJob> job;
        VerifiedLoopHistory history{};
        std::uint64_t revision=0;
        std::size_t borrowedSlot=SIZE_MAX;
    } warmLoopTrial_; // Control owner. One other slot always remains available at loop start.
    struct StagedSafeCover {
        std::unique_ptr<PluginProgramPositionJob> job;
        std::uint64_t pass=0,before=0,revision=0;
        bool parked=false,retiring=false;
    } stagedSafeCover_; // Control owner. Never published before trial rejection.
    std::atomic<std::uint64_t> spareRevision_{0},linearSpareStoppedAt_{UINT64_MAX};
    std::uint64_t loopSafeAttempt_=UINT64_MAX;
    std::uint64_t linearSpareAttempt_=UINT64_MAX,linearSparePrefix_=0,linearSpareEnd_=0;
    std::uint64_t confirmedManualBefore_=0; // Control owner, relative to the current journal.
    std::array<ProgramRestartEdit,256> restartEdits_{};
    std::size_t restartEditCount_=0; // Audio owner.
    bool restartReported_=false; // Control owner.
    const bool traceRestartTiming_=std::getenv("CENTWEAVE_TRACE_PROGRAM_RESTART_TIMING")!=nullptr;
    using RestartClock=std::chrono::steady_clock;
    RestartClock::time_point restartStarted_{},restartConstructed_{};
    unsigned restartRetries_=0;
    // The control owner collects these records. Writing stderr can block
    // even though the audio owner is still advancing the adoption deadline.
    std::ostringstream restartTrace_;
    std::atomic<std::uint64_t> openingCoverVerifiedAt_{UINT64_MAX},openingCoverAudibleAt_{UINT64_MAX};
    std::atomic<std::uint64_t> openingCoverBridgeFrom_{UINT64_MAX},openingCoverBridgeThrough_{0};
    std::atomic<std::uint64_t> warmRestartAudibleAt_{UINT64_MAX};
    std::uint64_t reportedOpeningCoverBridgeThrough_=0; // Control owner, trace only.
    std::atomic<std::uint64_t> queuedTailCoverVerifiedAt_{UINT64_MAX},queuedTailCoverAudibleAt_{UINT64_MAX};
    std::atomic<std::uint64_t> queuedTailCoverHandoffAt_{UINT64_MAX};
    std::atomic<std::uint64_t> openingCoverFadeAt_{0};
    std::atomic<unsigned> openingCoverFadeSkipped_{UINT32_MAX};
    std::uint64_t liveOpeningFadeFirst_=0; // Audio owner, trace only.
    unsigned liveOpeningFadeSkipped_=0;
    std::uint64_t directRestartLead() const noexcept{
        return std::max(std::uint64_t{512},std::uint64_t(rate_*.01));
    }
    std::atomic<const char *> reason_{"Plugin program playback failed."};std::string controlError_;
    std::atomic<bool> renderedAny_{false};
    PreparedProgramPosition *handoffDrain_=nullptr;std::atomic<bool> handoffDrained_{true};
    bool drainingRestartCover_=false; // Audio owner.
    bool keepOutgoingWrapDrain_=false;
    unsigned restartCoverCrossfade_=0;
    struct RecordingTail {
        std::atomic<Phase> phase{Phase::Empty};
        std::unique_ptr<PreparedProgramPosition> position;
        std::uint64_t remaining=0;
        unsigned prefix=0,quietFrames=0;
        bool detectSilence=false,followRelease=false;
    };
    std::array<RecordingTail,2> recordingTails_;
    bool globalReplay_=false;std::size_t draining_=SIZE_MAX;unsigned drainRemaining_=0,originDrainRemaining_=0;std::array<float,512> drainScratch_{},selectiveDrainScratch_{};
    std::optional<std::uint64_t> restartDrainFrame_;
    static constexpr unsigned restartFadeFrames_=64;
    // A render segment is at most 256 frames. Native spares first try the
    // just-submitted boundary. Retries leave time for one more segment.
    static constexpr std::uint64_t linearCoverLead_=512,linearCoverPublishLead_=256;
    unsigned restartFadeRemaining_=0;
    bool verifyOpeningHandoffFade_=false,verifyLiveOpeningHandoffFade_=false;
    enum class RestartFadeOut {Inactive,WaitingForGap,Started};
    RestartFadeOut restartFadeOut_=RestartFadeOut::Inactive;
    std::array<std::array<float,2>,32> lastTimelineBus_{};
    std::array<float,2> lastTimelineOutput_{};
    bool supportsCoveredOutputs(const PreparedProgramPosition &outgoing,const PreparedProgramPosition &cover)const noexcept{
        if(cover.missingOutputBusMask()!=outgoing.missingOutputBusMask())return false;
        if(additionalRoutes_.empty())return !cover.missingOutputBusMask() && !cover.unassignedOutputBusMask();
        return std::all_of(additionalRoutes_.begin(),additionalRoutes_.end(),[&](const auto &route){
            return outgoing.hasAdditionalVst3Output(route) && cover.hasAdditionalVst3Output(route);
        });
    }
    void sumTimelineOutputs(float *out,unsigned frames)const noexcept{
        std::fill_n(out,2*frames,0.f);
        for(const auto &bus:buses_)
            for(unsigned sample=0;sample<2*frames;++sample)out[sample]+=bus[sample];
    }
    bool matchesOpeningAudio(const float *out,std::uint64_t frame,unsigned offset,unsigned count,
                             bool *audible=nullptr) const noexcept {
        auto &audio=*openingAudio_;
        if(!audio.covers(frame,count))return false;
        for(unsigned plane=0;plane<=audio.buses;++plane){
            const auto *active=(plane?buses_[plane-1].data():out)+2*offset;
            const auto *cached=audio.at(plane,frame);
            for(unsigned i=0;i<2*count;++i){
                if(!(std::abs(active[i]-cached[i])<=1e-6f))return false;
                if(audible)*audible|=std::abs(active[i])>1e-6f;
            }
        }
        return true;
    }
    void smoothRestartOutput(float *out,unsigned frames,unsigned outgoingFrames) noexcept {
        if(outgoingFrames){
            for(std::size_t bus=0;bus<buses_.size();++bus)
                std::copy_n(buses_[bus].data()+2*(outgoingFrames-1),2,lastTimelineBus_[bus].data());
            std::copy_n(out+2*(outgoingFrames-1),2,lastTimelineOutput_.data());
            if(mixedAdditionalCover_)
                for(std::size_t route=0;route<additionalRoutes_.size();++route)
                    std::copy_n(additionalDrainAudio_[route].data()+2*(outgoingFrames-1),2,lastAdditionalAudio_[route].data());
        }
        const auto fade=std::min(restartFadeRemaining_,frames-outgoingFrames);
        for(unsigned i=0;i<fade;++i){
            const auto at=2*(outgoingFrames+i);
            const float mix=float(restartFadeFrames_-restartFadeRemaining_+i+1)/restartFadeFrames_;
            for(unsigned c=0;c<2;++c){
                out[at+c]=std::lerp(lastTimelineOutput_[c],out[at+c],mix);
                for(std::size_t bus=0;bus<buses_.size();++bus)
                    buses_[bus][at+c]=std::lerp(lastTimelineBus_[bus][c],buses_[bus][at+c],mix);
                if(mixedAdditionalCover_)
                    for(std::size_t route=0;route<additionalRoutes_.size();++route){
                        auto &sample=additionalDrainAudio_[route][at+c];
                        sample=std::lerp(lastAdditionalAudio_[route][c],sample,mix);
                    }
            }
        }
        restartFadeRemaining_-=fade;
        // Keep the ramp's starting sample fixed across callback boundaries.
        if(!restartFadeRemaining_){
            for(std::size_t bus=0;bus<buses_.size();++bus)
                std::copy_n(buses_[bus].data()+2*(frames-1),2,lastTimelineBus_[bus].data());
            std::copy_n(out+2*(frames-1),2,lastTimelineOutput_.data());
        }
    }
    void beginRestartDrain(std::size_t previous,unsigned frames,std::uint64_t projectFrame,
                           bool canProcessOutgoing) noexcept {
        restartFadeOut_=RestartFadeOut::Inactive;
        restartFadeRemaining_=restartFadeFrames_;
        if(!frames){
            slots_[previous].phase.store(Phase::Retired,std::memory_order_release);
            return;
        }
        draining_=previous;
        drainRemaining_=frames;
        if(canProcessOutgoing){
            // Native plugin delay, unlike a completed bridge reply, still
            // needs DSP calls to deliver the samples before the handoff.
            slots_[previous].position->drainQueuedAudio();
            restartDrainFrame_.reset();
        }else restartDrainFrame_=projectFrame;
        slots_[previous].phase.store(Phase::Draining,std::memory_order_release);
    }
    bool keepsOutgoingDrain() const noexcept {
        return drainingRestartCover_ && (restartCoverSelective_ || keepOutgoingWrapDrain_);
    }
    void finishHandoffDrain() noexcept {
        handoffDrain_=nullptr;
        if(drainingRestartCover_){
            if(keepsOutgoingDrain() && draining_!=SIZE_MAX){
                slots_[draining_].phase.store(Phase::Retired,std::memory_order_release);
                draining_=SIZE_MAX;
            }
            drainingRestartCover_=keepOutgoingWrapDrain_=false;
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
        }
        handoffDrained_.store(true,std::memory_order_release);
    }
    bool beginRestartCoverDrain(std::size_t previous,std::uint64_t outgoingFrame,unsigned pending,bool loopWrap=false,
                               bool verifiedWrapCover=false,bool keepOutgoing=false) noexcept {
        const auto crossfade=loopWrap?0u:restartFadeFrames_;
        const auto phase=restartCover_.phase.load(std::memory_order_acquire);
        // A restart close to the wrap may leave only the old latency prefix
        // to protect. Replaying to the outgoing endpoint primes that prefix
        // without ever replacing the audio rendered before the wrap.
        if((!loopWrap && !restartEditCount_ && !restartCover_.confirmedManualBefore) ||
           !pending || pending>UINT32_MAX-crossfade ||
           drainRemaining_ || (!verifiedWrapCover && (phase!=Phase::Active || !renderedRestartCover_ ||
                                   restartCoverReservedWrap_)) ||
           restartCoverFault_.load(std::memory_order_acquire) ||
           restartCover_.position->frame()!=outgoingFrame ||
           !supportsCoveredOutputs(*slots_[previous].position,*restartCover_.position))return false;
        // A selective cover needs the original healthy receivers. At an
        // ordinary isolated wrap the remote restart can still be in flight.
        beginRestartDrain(previous,(restartCoverSelective_ || keepOutgoing)?pending:0,outgoingFrame,keepOutgoing);
        keepOutgoingWrapDrain_=keepOutgoing;
        auto &cover=*restartCover_.position;
        handoffDrain_=&cover;
        drainingRestartCover_=true;
        handoffDrained_.store(false,std::memory_order_release);
        // Keep its prefix until the replacement's waiting-period edits reach
        // output. Blend live, aligned samples after that prefix.
        drainRemaining_=pending+crossfade;
        restartCoverCrossfade_=crossfade;
        restartFadeRemaining_=0;
        restartDrainFrame_.reset();
        restartCover_.phase.store(Phase::Draining,std::memory_order_release);
        return true;
    }
    void mixRestartDrain(float *out,const float *old,unsigned valid) const noexcept {
        if(!drainingRestartCover_ || !restartCoverCrossfade_){std::copy_n(old,2*valid,out);return;}
        const auto prefix=drainRemaining_>restartCoverCrossfade_?drainRemaining_-restartCoverCrossfade_:0;
        const auto copy=std::min(prefix,valid);
        std::copy_n(old,2*copy,out);
        for(unsigned frame=copy;frame<valid;++frame){
            const auto gain=float(restartCoverCrossfade_-(drainRemaining_-frame)+1)/restartCoverCrossfade_;
            for(unsigned side=0;side<2;++side){
                const auto sample=2*frame+side;
                out[sample]=std::lerp(old[sample],out[sample],gain);
            }
        }
    }
    void control()const{if(std::this_thread::get_id()!=owner_)throw std::logic_error("Program playback lifecycle requires its control owner");}
    void fail(const char *reason=nullptr)noexcept{if(reason)reason_.store(reason);failed_=true;error_=true;rendered_=0;}
    static bool applyRestartEdit(PreparedProgramPosition &position,const ProgramRestartEdit &edit,bool healthyOnly=false) {
        return edit.read?position.setManualRead(edit.id,edit.flag,healthyOnly):
                         position.setManualParameter(edit.id,edit.value,edit.flag,healthyOnly);
    }
    bool canApplyCoverEdit(const ProgramRestartEdit &edit) const noexcept {
        // These are new user gestures. The separate history replay gate still
        // excludes unconfirmed edits from before the restart.
        return (edit.read && edit.id==UINT32_MAX) || supportsManualParameter(edit.id);
    }
    void applyCoverEdit(ProgramRestartEdit edit) noexcept {
        if(restartCoverFault_.load(std::memory_order_acquire))return;
        auto &cover=*restartCover_.position;
        try{if(canApplyCoverEdit(edit) && applyRestartEdit(cover,edit))return;}catch(...){}
        restartCoverFault_.fetch_or(CoverFailed,std::memory_order_release);
    }
    bool queueRestartEdit(ProgramRestartEdit edit) noexcept {
        if(!edit.read && restartEditCount_){
            auto &previous=restartEdits_[restartEditCount_-1];
            // The formal replacement will use only the latest consecutive
            // value. An audible standby gets every event separately.
            if(!previous.read && previous.id==edit.id && previous.flag==edit.flag){
                previous.value=edit.value;
                return true;
            }
        }
        if(restartEditCount_==restartEdits_.size())return false;
        restartEdits_[restartEditCount_++]=edit;
        return true;
    }
    void applyHealthyRestartEdit(PreparedProgramPosition *position,const ProgramRestartEdit &edit) noexcept {
        if(!position || !position->canContinueRestartReceivers() || !canApplyCoverEdit(edit))return;
        try{applyRestartEdit(*position,edit,true);}catch(...){}
    }
    void applyRestartDrainEdit(const ProgramRestartEdit &edit) noexcept {
        if(!drainingRestartCover_ || keepOutgoingWrapDrain_)return;
        applyCoverEdit(edit);
        if(restartCoverSelective_ && draining_!=SIZE_MAX)
            applyHealthyRestartEdit(slots_[draining_].position.get(),edit);
    }
    bool deferRestartEdit(ProgramRestartEdit edit) noexcept {
        if(!queueRestartEdit(edit))return false;
        applyHealthyRestartEdit(slots_[current_].position.get(),edit);
        if(restartCover_.phase.load(std::memory_order_acquire)==Phase::Active){
            // The audible standby advances on this same owner. Its next frame
            // is the preview dispatch boundary, so keep every live value.
            if(restartCoverOpening_ && restartCoverSelective_ && !worker_.empty() &&
               descriptor_.kind=="vst3" && canApplyCoverEdit(edit)){
                // The callback has not rendered the segment after this preview
                // dispatch. Preserve its source time even if the old bank's
                // suspended position no longer advances its own DSP clock.
                const auto frame=renderedThrough_.load(std::memory_order_relaxed)+prefix_;
                manualHistory_->append(frame,edit,true);
            }
            applyCoverEdit(edit);
        }
        return true;
    }
    bool applyRestartEdits(PreparedProgramPosition &position) noexcept {
        try{
            for(std::size_t i=0;i<restartEditCount_;++i)
                if(!applyRestartEdit(position,restartEdits_[i]))return false;
        }catch(...){return false;}
        return true;
    }
    std::optional<std::uint32_t> preparedTail() const noexcept {
        const auto frames=preparedTail_.load(std::memory_order_acquire);
        return frames==UINT64_MAX?std::nullopt:std::optional(std::uint32_t(frames));
    }
    void setPreparedTail(std::optional<std::uint32_t> tail) noexcept {
        preparedTail_.store(tail?std::uint64_t(*tail):UINT64_MAX,std::memory_order_release);
    }
    void validate(PreparedProgramPosition &p,bool allowAuxiliaryChanges=false){
        if(!configured_){manualParameters_=p.manualParameterIds();latency_.store(p.latencyFrames(),std::memory_order_release);setPreparedTail(p.instrument().tailFrames());
            ports_=origin_->outputBusInfo();if(ports_.empty() && origin_->outputBusCount()==1)ports_.push_back({0,"Main",2,true,false});
            inputPorts_=origin_->inputBusInfo();if(inputPorts_.empty() && origin_->inputBusCount()==1)inputPorts_.push_back({0,"Main",2,true,false});
            if(!mapPluginPortOrder(ports_,ports_,originOutputOrder_))
                throw std::runtime_error("Editable program source has too many outputs");
            buses_.resize(ports_.size());configured_=true;
            originSeparatesOutputs_=ports_.size()>1;
            if(origin_->latencyFrames()>latencyFrames())throw std::runtime_error("Editable program source exceeds playback latency budget");
            previewTail_=origin_->tailFrames();previewDelays_.resize(ports_.size());for(auto &delay:previewDelays_)delay.prepare(latencyFrames()-origin_->latencyFrames());
        }
        // Preserve the existing mixer layout across changes to auxiliary outputs.
        if(latencyFrames()!=p.latencyFrames() ||
           !p.mapPorts(inputPorts_,ports_,allowAuxiliaryChanges && !descriptor_.pluginOutputRoutes.empty(),matchMainOutputByRole_))
            throw std::runtime_error("Program playback layout or latency changed during preparation");
        for(const auto &[id,enabled]:reads_)p.setAutomationRead(id,enabled);
        p.setLoopTransport(loopEnabled());
        if(!offline_ && descriptor_.kind=="clap")p.allowDeferredClapRestarts();
    }
    std::vector<std::pair<std::uint32_t,bool>> mappedReads(const RenderPlan &plan)const{
        std::vector<std::pair<std::uint32_t,bool>> result;
        for(const auto &[id,enabled]:reads_)if(std::any_of(plan.pluginAutomation.begin(),plan.pluginAutomation.end(),[&](const auto &a){return !a.isEffect() && a.channel==channel_ && a.parameter==id;}))result.emplace_back(id,enabled);
        return result;
    }
    std::optional<std::uint32_t> preparedLatencyBudget()const noexcept{
        if(!configured_)return {};
        return latencyFrames();
    }
    std::unique_ptr<PreparedProgramPosition> prepare(std::uint64_t frame){
        auto p=preparePluginProgramPosition(plan_,channel_,descriptor_,root_,rate_,frame+prefix_,worker_,bridge_,
            {},nullptr,offline_,loopEnabled(),&presets_,replayReads_,preparedLatencyBudget(),initialLatencyFloor_);
        validate(*p);
        return p;
    }
public:
    struct LoopPatch {
        const RenderPlan *expected=nullptr;std::size_t drainingSlot=SIZE_MAX;
        std::shared_ptr<const RenderPlan> plan;std::uint64_t prefix=0;
        std::vector<std::pair<std::uint32_t,bool>> reads;
        std::array<std::unique_ptr<PreparedProgramPosition>,3> positions;
        std::array<std::unique_ptr<PluginProgramPositionJob>,3> oldJobs;
        std::optional<Channel> replacement;
        IInstrument *replacementOrigin=nullptr;
        bool differentModule=false,matchMainOutputByRole=false;
        std::optional<std::vector<std::uint32_t>> replacementParameters;
        std::optional<std::uint32_t> replacementTail;
        std::uint32_t replacementLatency=0;
        PreparedProgramOrigin replacementPlayback;
        std::optional<std::uint64_t> linearFrame;
        struct ManualReplay {
            std::uint64_t pass,sourceRevision;
            std::size_t entries;
            bool verifyControls;
        };
        std::optional<ManualReplay> manualReplay;
        bool armFromLinear=false,linearTempo=false;
        bool drainCoveredOutgoing=false;
        std::optional<std::uint32_t> outgoingRelease=0;
    };
    bool enterHandoff()noexcept{return handoffGate_.tryHandoff();}
    void cancelHandoffReservation()noexcept{handoffGate_.cancelHandoff();}
    void leaveHandoff()noexcept{handoffGate_.leaveHandoff();}
    LoopPatch loopPatch(std::shared_ptr<const RenderPlan> next,std::uint64_t prefix,
                       std::optional<Channel> replacement={},IInstrument *replacementOrigin=nullptr,
                       std::uint32_t graphBudget=0){
        control();
        PreparedProgramOrigin playback;
        auto &outputOrder=playback.outputs;
        bool differentModule=false,roleMapping=matchMainOutputByRole_;
        auto targetLatency=latencyFrames();
        if(replacement){
            if(!configured_ || !replacementOrigin || replacementOrigin==origin_ || replacement->id!=descriptor_.id ||
               sameInstrumentSource(*replacement,descriptor_) || (!isPluginKind(replacement->kind)))
                throw std::invalid_argument("Loop source replacement needs a distinct prepared plugin");
            auto outputs=replacementOrigin->outputBusInfo();
            if(outputs.empty() && replacementOrigin->outputBusCount()==1)outputs.push_back({0,"Main",2,true,false});
            auto inputs=replacementOrigin->inputBusInfo();
            if(inputs.empty() && replacementOrigin->inputBusCount()==1)inputs.push_back({0,"Main",2,true,false});
            differentModule=replacement->kind!=descriptor_.kind || replacement->asset!=descriptor_.asset ||
                replacement->preset!=descriptor_.preset;
            const auto native=replacementOrigin->latencyFrames();
            targetLatency=std::max(targetLatency,native);
            if(targetLatency>std::max(graphBudget,latencyFrames()))
                throw std::runtime_error("Replacement plugin exceeds the prepared source latency budget");
            playback.tail=replacementOrigin->tailFrames();
            playback.separatesOutputs=outputs.size()>1;
            bool outputsMapped=roleMapping?mapInstrumentMainOutput(ports_,outputs,outputOrder):
                mapPluginPortOrder(ports_,outputs,outputOrder);
            if(!outputsMapped && differentModule && inputPorts_.empty() &&
               descriptor_.pluginOutputRoutes.empty() && replacement->pluginOutputRoutes.empty()){
                outputsMapped=mapInstrumentMainOutput(ports_,outputs,outputOrder);
                roleMapping=outputsMapped;
            }
            std::array<std::uint8_t,32> inputOrder{};
            if(!outputsMapped || !mapPluginPortOrder(inputPorts_,inputs,inputOrder))
                throw std::runtime_error("Loop source replacement changes plugin layout");
            playback.previewDelays.resize(ports_.size());
            for(auto &delay:playback.previewDelays)delay.prepare(targetLatency-native);
            if(!replacement->pluginOutputRoutes.empty() && replacement->pluginOutputIds.empty() &&
               replacement->vst3OutputIdentities.empty())
                for(std::size_t port=0;port<ports_.size();++port)
                    if(outputOrder[port]!=port)
                        throw std::runtime_error("Reordered plugin outputs require routes saved by port identity");
        }
        for(const auto &a:next->pluginAutomation)if(!a.isEffect() && a.channel==channel_){
            if(differentModule)throw std::runtime_error("Reassign the track's plugin automation before replacing the module");
            const bool supported=replacement?replacementOrigin->supportsParameterAutomation(a.parameter):
                configured_?supportsManualParameter(a.parameter):origin_->supportsParameterAutomation(a.parameter);
            if(!supported)throw std::runtime_error("Loop automation parameter is unavailable");
        }
        LoopPatch patch;patch.expected=plan_.get();patch.reads=mappedReads(*next);patch.plan=std::move(next);patch.prefix=prefix;
        patch.replacement=std::move(replacement);patch.replacementOrigin=replacementOrigin;
        patch.differentModule=differentModule;patch.matchMainOutputByRole=roleMapping;
        patch.replacementLatency=targetLatency;patch.replacementPlayback=std::move(playback);
        return patch;
    }
    std::unique_ptr<PluginProgramPositionJob> loopJob(LoopPatch &patch){
        control();const auto &descriptor=patch.replacement?*patch.replacement:descriptor_;
        const auto frame=patch.linearFrame?*patch.linearFrame+patch.prefix:patch.plan->loopStart;
        if(patch.linearTempo){
            const auto revision=spareRevision_.load(std::memory_order_acquire);
            const auto pass=manualHistory_->pass();
            const auto saved=manualHistory_->published(pass);
            const auto entries=saved.entries();
            if(!manualHistory_->complete(pass) || (!entries.empty() && entries.back().frame>=frame))return {};
            const bool verifyControls=std::ranges::any_of(entries,[&](const auto &entry){
                return entry.needsConfirmation && !manualHistory_->discarded(entry);
            });
            patch.manualReplay=LoopPatch::ManualReplay{pass,revision,entries.size(),verifyControls};
        }
        return std::make_unique<PluginProgramPositionJob>(patch.plan,channel_,descriptor,root_,rate_,frame,0,worker_,bridge_,
            std::stop_token{},offline_,patch.armFromLinear || loopEnabled(),&presets_,patch.reads,patch.replacement?std::optional(patch.replacementLatency):
                preparedLatencyBudget(),nullptr,false,false,std::function<std::uint64_t(std::uint64_t)>{},std::nullopt,
                initialLatencyFloor_,patch.manualReplay?manualHistory_.get():nullptr,UINT64_MAX,
                patch.manualReplay?std::optional{patch.manualReplay->pass}:std::nullopt);
    }
    void validateLoopPosition(PreparedProgramPosition &position,LoopPatch &patch){
        control();
        // A private replay of non-lane edits is provisional until every
        // receiver has processed its final input and reported restart state.
        if(patch.manualReplay && patch.manualReplay->verifyControls && !position.confirmReplayControls())
            throw std::runtime_error("The tempo replay could not confirm manual plugin controls");
        if((patch.linearFrame || staged_) && !position.supportsPlannedControls(*patch.plan))
            throw std::runtime_error("Replacement plugin does not support the planned MIDI controllers");
        if(staged_ || (!patch.replacement && !patch.linearFrame)){
            validate(position);
            if(patch.armFromLinear)position.setLoopTransport(true);
            return;
        }
        const auto tail=position.instrument().tailFrames();
        if(position.latencyFrames()!=(patch.replacement?patch.replacementLatency:latencyFrames()) ||
           !position.mapPorts(inputPorts_,ports_,false,patch.matchMainOutputByRole))
            throw std::runtime_error("Replacement plugin playback layout or latency differs");
        auto parameters=position.manualParameterIds();
        if(!patch.differentModule && parameters!=manualParameters_)
            throw std::runtime_error("Replacement plugin parameter capabilities differ");
        if(patch.replacement && !patch.replacementParameters){
            patch.replacementTail=tail;
            patch.replacementParameters=std::move(parameters);
        }else{
            const auto expectedTail=patch.replacement?patch.replacementTail:preparedTail();
            if(tail!=expectedTail || (patch.differentModule && parameters!=*patch.replacementParameters))
                throw std::runtime_error("Replacement plugin tail or parameter capabilities differ between receivers");
        }
        position.setLoopTransport(loopEnabled());
        const auto &source=patch.replacement?*patch.replacement:descriptor_;
        if(!offline_ && source.kind=="clap")position.allowDeferredClapRestarts();
    }
    bool tempoReplayOutdated(const LoopPatch &patch)const noexcept{
        if(!patch.manualReplay)return false;
        const auto &replay=*patch.manualReplay;
        const auto current=manualHistory_->published(replay.pass);
        return manualHistory_->complete(replay.pass) && (current.entries().size()>replay.entries ||
            spareRevision_.load(std::memory_order_acquire)!=replay.sourceRevision);
    }
    bool canHandoff(LoopPatch &patch,bool retainRecordingTails,std::optional<std::uint64_t> outgoingFrame)const noexcept{
        if(patch.armFromLinear!=outgoingFrame.has_value() || (outgoingFrame && *outgoingFrame>UINT64_MAX-prefix_))return false;
        const bool leavingLinear=patch.armFromLinear || patch.linearFrame.has_value();
        if(failed_ || restart_.load(std::memory_order_acquire)!=Restart::None || updating_ || drainRemaining_ || originDrainRemaining_ ||
           !handoffDrained() || loopEnabled()==leavingLinear ||
           patch.expected!=plan_.get() || !patch.plan || !configured_)return false;
        if((patch.replacement || patch.linearFrame) && (preview_ || previewRemaining_ || !canAdoptOriginReplacement()))return false;
        const auto &active=slots_[current_];
        patch.drainCoveredOutgoing=false;
        if(staged_){if(running_ || active.phase.load(std::memory_order_acquire)!=Phase::Empty || active.position)return false;}
        else {
            if(active.phase.load(std::memory_order_acquire)!=Phase::Active || !active.position)return false;
            const auto *tail=restartCoverQueuedTailView_.load(std::memory_order_acquire);
            // The stopped receiver cannot advance its DSP clock. The
            // certified outgoing cover owns it up to this preset boundary.
            patch.drainCoveredOutgoing=patch.replacement && !leavingLinear && !retainRecordingTails &&
                tail && tail->phase()==LoopPlaybackPublication::Phase::Applying && hasVerifiedQueuedTail(*tail) &&
                renderedRestartCover_ && wrapCoverMatchesOutgoing_ &&
                active.position->instrument().processingSuspendedForRestart() &&
                restartCover_.position->frame()==plan_->loopEnd;
            if(!patch.drainCoveredOutgoing && active.position->frame()!=(outgoingFrame?*outgoingFrame+prefix_:
                patch.linearFrame?*patch.linearFrame+prefix_:plan_->loopEnd))return false;
        }
        if(patch.linearTempo){
            // Replay may have read the journal while the live receiver was
            // running. Commit only when that entire history still matches.
            if(!patch.manualReplay)return false;
            const auto &replay=*patch.manualReplay;
            const auto current=manualHistory_->published(replay.pass);
            if(!manualHistory_->complete(replay.pass) ||
               spareRevision_.load(std::memory_order_acquire)!=replay.sourceRevision ||
               current.entries().size()!=replay.entries ||
               (current.empty() && active.position->hasManualHistory()))return false;
        }
        patch.outgoingRelease=retainRecordingTails && !staged_?active.position->releaseTailFrames():std::optional<std::uint32_t>{0};
        if(patch.outgoingRelease.value_or(UINT32_MAX) &&
           std::none_of(recordingTails_.begin(),recordingTails_.end(),[](const auto &tail){
               return tail.phase.load(std::memory_order_acquire)==Phase::Empty;
           }))return false;
        if(patch.linearFrame)return patch.positions[0] && patch.positions[0]->frame()==*patch.linearFrame+patch.prefix;
        return std::all_of(patch.positions.begin(),patch.positions.end(),[](const auto &p){return bool(p);});
    }
    bool inheritLoopManual(LoopPatch &patch,const PreparedProgramPosition *ordinary)noexcept{
        if(patch.replacement || patch.manualReplay)return true; // The candidate already owns its manual state.
        return staged_?(!ordinary || patch.positions[0]->inheritManualState(*ordinary)):patch.positions[0]->inheritManualState(*slots_[current_].position);
    }
    bool handoffDrained()const noexcept{return handoffDrained_.load(std::memory_order_acquire);}
    bool drainingOrdinarySource()const noexcept{return originDrainRemaining_!=0;}
    void cancelHandoffDrain()noexcept{
        if(originDrainRemaining_){originDrainRemaining_=0;handoffDrained_.store(true,std::memory_order_release);}
        if(handoffDrain_){
            handoffDrain_->stopProcessing();
            if(keepsOutgoingDrain() && draining_!=SIZE_MAX)
                slots_[draining_].position->stopProcessing();
            drainRemaining_=0;
            finishHandoffDrain();
        }
        for(auto &tail:recordingTails_)if(tail.position){
            tail.position->stopProcessing();
            tail.position.reset();
            tail.phase.store(Phase::Empty,std::memory_order_release);
        }
        handoffDrained_.store(true,std::memory_order_release);
    }
    void handoffLoop(LoopPatch &patch,bool retainRecordingTails)noexcept{
        if(!patch.linearTempo)manualHistory_->invalidate();
        spareRevision_.fetch_add(1,std::memory_order_release);
        const auto previous=current_.load(std::memory_order_relaxed);const bool replacing=!staged_;
        const auto pending=latencyFrames();
        const bool followOutgoingRelease=descriptor_.kind=="clap";
        plan_.swap(patch.plan);std::swap(prefix_,patch.prefix);replayReads_.swap(patch.reads);
        if(patch.replacement){
            origin_->stopProcessing();
            auto &nextOrigin=*std::exchange(patch.replacementOrigin,origin_);
            adoptOriginReplacement(nextOrigin,patch.replacementPlayback,false);
            latency_.store(patch.replacementLatency,std::memory_order_release);
            setPreparedTail(patch.replacementTail);
            playbackTailChanged_.store(false,std::memory_order_release);
            if(patch.differentModule){
                matchMainOutputByRole_=patch.matchMainOutputByRole;
                manualParameters_.swap(*patch.replacementParameters);
                reads_.clear();
            }
            // Moving an entire Channel constructs two map sentinels on MSVC.
            // Exchange the existing storage without allocating in the audio callback.
            auto &next=*patch.replacement;
            using std::swap;
            swap(descriptor_.id,next.id);
            swap(descriptor_.name,next.name);
            swap(descriptor_.kind,next.kind);
            swap(descriptor_.asset,next.asset);
            swap(descriptor_.bank,next.bank);
            swap(descriptor_.preset,next.preset);
            swap(descriptor_.mixer,next.mixer);
            swap(descriptor_.gain,next.gain);
            swap(descriptor_.pan,next.pan);
            swap(descriptor_.muted,next.muted);
            swap(descriptor_.sampler,next.sampler);
            swap(descriptor_.pluginState,next.pluginState);
            swap(descriptor_.solo,next.solo);
            swap(descriptor_.pluginOutputRoutes,next.pluginOutputRoutes);
            swap(descriptor_.pluginOutputIds,next.pluginOutputIds);
            swap(descriptor_.recordedTakes,next.recordedTakes);
            swap(descriptor_.vst3OutputIdentities,next.vst3OutputIdentities);
            swap(descriptor_.arrangementColor,next.arrangementColor);
            swap(descriptor_.sf2Tone,next.sf2Tone);
            swap(descriptor_.rackGroup,next.rackGroup);
            swap(descriptor_.keyLabels,next.keyLabels);
            swap(descriptor_.tunedKeyLabels,next.tunedKeyLabels);
        }
        globalReplay_=std::any_of(plan_->pluginProgramReceivers.begin(),plan_->pluginProgramReceivers.end(),[&](const auto &r){return r.channel==channel_ && r.globalNotes;});
        for(unsigned i=0;i<slots_.size();++i){
            slots_[i].position.swap(patch.positions[i]);slots_[i].job.swap(patch.oldJobs[i]);
            slots_[i].phase.store(i?(slots_[i].position?Phase::Ready:Phase::Empty):Phase::Active,std::memory_order_release);
        }
        if(patch.armFromLinear)configuredLooping_.store(true,std::memory_order_release);
        selectPosition(0);rendered_=0;loopRestartSlot_=SIZE_MAX;
        const auto tail=patch.outgoingRelease.value_or(UINT32_MAX);
        if(tail){
            // Retire the old score now, but keep its DSP through its declared
            // release. The queued prefix replaces incoming latency; samples
            // after it are mixed over the new pass.
            auto &recording=*std::find_if(recordingTails_.begin(),recordingTails_.end(),[](const auto &slot){
                return slot.phase.load(std::memory_order_acquire)==Phase::Empty;
            });
            recording.position.swap(patch.positions[previous]);
            recording.position->drainQueuedAudio();
            recording.position->endTimeline();
            recording.prefix=pending;
            recording.quietFrames=0;
            recording.detectSilence=!patch.outgoingRelease;
            recording.followRelease=followOutgoingRelease;
            recording.remaining=tail==UINT32_MAX?UINT64_MAX:std::uint64_t(pending)+tail;
            if(pending)handoffDrained_.store(false,std::memory_order_relaxed);
            recording.phase.store(Phase::Active,std::memory_order_release);
        }else if(patch.drainCoveredOutgoing){
            openingAudioRejected_=true;
            queuedTailRestartDeferred_.store(false,std::memory_order_release);
            restartEditCount_=0;
            renderedRestartCover_=false;
            restartFadeRemaining_=0;
            restartFadeOut_=RestartFadeOut::Inactive;
            if(traceRestartTiming_)
                queuedTailCoverHandoffAt_.store(patch.plan->loopEnd-patch.prefix,std::memory_order_release);
            auto &cover=*restartCover_.position;
            cover.drainQueuedAudio();
            handoffDrain_=&cover;
            drainingRestartCover_=true;
            keepOutgoingWrapDrain_=false;
            restartDrainFrame_.reset();
            restartCoverCrossfade_=0;
            drainRemaining_=pending;
            handoffDrained_.store(false,std::memory_order_release);
            restartCover_.phase.store(Phase::Draining,std::memory_order_release);
        }else if(replacing && pending){
            handoffDrained_.store(false,std::memory_order_relaxed);patch.drainingSlot=previous;handoffDrain_=patch.positions[previous].get();drainRemaining_=pending;
            handoffDrain_->drainQueuedAudio();
        }
        if(staged_){
            origin_->releaseAllNotes((std::uint64_t(1)<<62)-1);
            staged_=false;running_=true;
            if(retainRecordingTails)preview();
            else if(pending){
                originDrainRemaining_=pending;
                handoffDrained_.store(false,std::memory_order_relaxed);
            }
        }
    }
    bool applyLoopReads(LoopPatch &patch){
        control();for(auto &position:patch.positions)if(position)for(const auto &[id,enabled]:patch.reads)if(!position->setAutomationRead(id,enabled))return false;return true;
    }
    std::optional<PluginProgramPlanPatch> prepareNotePatch(std::shared_ptr<const RenderPlan> next,std::uint64_t prefix){
        control();if(prefix!=prefix_ || !next)return {};
        auto patch=preparePluginProgramPlanPatch(*plan_,next,channel_,&descriptor_,rate_,root_);
        if(!patch)return {};
        if(plan_->midiEvents!=next->midiEvents)for(const auto &slot:slots_){const auto phase=slot.phase.load(std::memory_order_acquire);
            if((phase==Phase::Active || phase==Phase::Ready) && (!slot.position || !slot.position->supportsPlannedControls(*next)))return {};
        }
        return patch;
    }
    void pendingNoteUpdate(bool enabled){control();updating_=enabled;}
    bool canAdoptNotePatches(const std::array<PluginProgramPlanPatch,3> &patches)const noexcept{
        if(failed_ || restart_.load(std::memory_order_acquire)!=Restart::None ||
           slots_[current_].phase.load(std::memory_order_acquire)!=Phase::Active)return false;
        for(std::size_t i=0;i<slots_.size();++i){const auto phase=slots_[i].phase.load(std::memory_order_acquire);
            if((phase==Phase::Active || phase==Phase::Ready) && (!slots_[i].position || !slots_[i].position->canAdoptNotePlan(patches[i])))return false;
        }return true;
    }
    void adoptNotePatches(std::array<PluginProgramPlanPatch,3> &patches)noexcept{
        spareRevision_.fetch_add(1,std::memory_order_release);
        for(std::size_t i=0;i<slots_.size();++i){const auto phase=slots_[i].phase.load(std::memory_order_acquire);
            if(phase==Phase::Active || phase==Phase::Ready)slots_[i].position->adoptNotePlan(patches[i]);
        }
    }
    void finishNoteUpdate(std::shared_ptr<const RenderPlan> next,bool adopted){
        control();if(adopted){plan_=std::move(next);
            // Background replay still owns its old plan. Cancel on this owner
            // and restart with the new one; never publish a stale ready slot.
            for(auto &slot:slots_)if(slot.phase.load(std::memory_order_acquire)==Phase::Preparing){
                auto cancelled=std::size_t(&slot-slots_.data());
                loopRestartSlot_.compare_exchange_strong(cancelled,SIZE_MAX,std::memory_order_acq_rel);
                slot.job.reset();slot.phase=Phase::Empty;
            }
        }updating_=false;
    }
    TimelineSource(std::shared_ptr<const RenderPlan> plan,std::size_t channel,const Channel &descriptor,IInstrument *origin,
        std::filesystem::path root,double rate,bool offline,const std::atomic<std::uint64_t> &loopMode,
        std::filesystem::path worker,std::uint32_t bridge,std::uint64_t prefix,bool staged=false,std::uint32_t initialLatencyFloor=0):
        plan_(std::move(plan)),descriptor_(descriptor),channel_(channel),root_(std::move(root)),worker_(std::move(worker)),
        rate_(rate),offline_(offline),bridge_(bridge),initialLatencyFloor_(initialLatencyFloor),origin_(origin),loopMode_(loopMode){
        prefix_=prefix;configuredLooping_=loopEnabled();globalReplay_=std::any_of(plan_->pluginProgramReceivers.begin(),plan_->pluginProgramReceivers.end(),[&](const auto &r){return r.channel==channel_ && r.globalNotes;});staged_=staged;if(!staged_)seek(0);
    }
    ~TimelineSource(){
        clear();
        // A failed or cancelled handoff may never reach the ordinary
        // control visit that flushes this diagnostic buffer.
        try{flushRestartTrace();}catch(...){}
    }
    void captureRestartEdits(std::uint64_t frame,ProgramRestartEdits &saved) const {
        if(!processingSuspendedForRestart())return;
        const auto &slot=slots_[current_];
        if(slot.position)slot.position->captureRestartAutomation(frame+prefix_,saved.overrides);
        saved.edits.assign(restartEdits_.begin(),restartEdits_.begin()+restartEditCount_);
    }
    bool restoreRestartEdits(const ProgramRestartEdits &saved) noexcept {
        auto &slot=slots_[current_];
        if(!slot.position || !slot.position->restoreRestartAutomation(saved.overrides))return false;
        if(!saved.overrides.empty() || !saved.edits.empty())manualHistory_->invalidate();
        for(const auto &edit:saved.edits){
            if(!(edit.read?setManualRead(edit.id,edit.flag):setManualParameter(edit.id,edit.value,edit.flag)))return false;
        }
        return true;
    }
    void clear(){control();
        warmRestartFallback_.reset();
        for(auto &slot:slots_)slot.warmRestartPublication.reset();
        queuedTailRestartDeferred_.store(false,std::memory_order_release);
        deferredLoopRestart_.reset();openingAudioJob_.reset();openingAudio_.reset();openingAudioThrough_=0;openingAudioMatched_=openingAudioRejected_=openingAudioPlayed_=false;linearSpare_.reset();loopSafeSpare_.reset();loopSafeSpareHistory_.reset();loopSafeWarmAttempt_.reset();warmLoopTrial_={};spareRevision_.fetch_add(1,std::memory_order_release);linearSpareStoppedAt_=UINT64_MAX;cancelHandoffDrain();clearRestartCover();stagedSafeCover_={};renderedRestartCover_=false;cancelHandoffReservation();draining_=SIZE_MAX;drainRemaining_=0;restartDrainFrame_.reset();restartFadeRemaining_=0;verifyOpeningHandoffFade_=verifyLiveOpeningHandoffFade_=false;restartFadeOut_=RestartFadeOut::Inactive;lastTimelineBus_={};lastTimelineOutput_={};lastAdditionalAudio_={};running_=false;missingOutputs_=0;unassignedOutputs_=0;restart_=Restart::None;restartSlot_=SIZE_MAX;loopRestartSlot_=SIZE_MAX;restartEditCount_=0;restartReported_=false;for(auto &s:slots_){s.job.reset();if(s.position)s.position->stopProcessing();s.position.reset();s.phase=Phase::Empty;}manualHistory_->clear();confirmedManualBefore_=0;renderedAny_=false;rendered_=0;originQuiesced_=false;clearPreview();}
    bool prepareOpeningAudio(std::uint64_t cursor){
        control();
        const bool looping=loopEnabled();
        if(!configured_ || offline_ || (looping && !worker_.empty()) || !canPrepareRestartCover(*plan_,descriptor_) ||
           ports_.empty() || ports_.size()>8 || !replayReads_.empty())return false;
        const auto first=cursor+prefix_;
        const auto end=looping?std::min(plan_->length,plan_->loopEnd):plan_->length;
        if(first>=end)return false;
        try{
            std::vector<std::uint64_t> receivers;
            for(const auto &receiver:plan_->pluginProgramReceivers)
                if(receiver.channel==channel_)receivers.push_back(receiver.key);
            if(receivers.size()>4 || (!worker_.empty() && receivers.size()==1))return false;
            if(receivers.size()==1)receivers.clear(); // The aggregate is sufficient for a single receiver.
            constexpr std::uint64_t maxFrames=32768;
            constexpr auto maxStereoFrames=maxFrames*9;
            const auto planes=1+ports_.size()*(1+receivers.size());
            const auto frames=unsigned(std::min<std::uint64_t>({end-first,std::uint64_t(rate_*.5),maxFrames,maxStereoFrames/planes}));
            if(frames<256)return false;
            auto audio=std::make_unique<PluginProgramPositionJob::OpeningAudio>(first,frames,unsigned(ports_.size()),std::move(receivers));
            const PluginProgramPositionJob::OpeningCapture capture{*audio,inputPorts_,ports_};
            auto job=std::make_unique<PluginProgramPositionJob>(plan_,channel_,descriptor_,root_,rate_,audio->endFrame(),generation_,
                worker_,bridge_,std::stop_token{},false,looping,&presets_,replayReads_,preparedLatencyBudget(),
                nullptr,false,false,std::function<std::uint64_t(std::uint64_t)>{},std::nullopt,initialLatencyFloor_,
                nullptr,UINT64_MAX,std::nullopt,false,capture);
            openingAudioRevision_=spareRevision_.load(std::memory_order_acquire);
            openingAudioStopAt_=cursor+frames;
            openingAudio_=std::move(audio);
            openingAudioJob_=std::move(job);
            return true;
        }catch(...){return false;} // The live standby remains available.
    }
    bool seek(std::uint64_t frame,bool reserveOpening=false){
        control();clear();replayReads_=mappedReads(*plan_);++generation_;failed_=false;error_=false;current_=0;controlError_.clear();reason_="Plugin program playback failed.";
        // Both jobs replay the authored prefix. Start the private one before
        // waiting for the ordinary seek, while the audio owner is stopped.
        const bool reserved=reserveOpening && prepareOpeningAudio(frame);
        slots_[0].position=prepare(frame);slots_[0].phase=Phase::Active;selectPosition(0);
        if(loopEnabled())beginLoopSafeSpare();
        if(loopEnabled())for(unsigned i=1;i<slots_.size();++i){
            slots_[i].position=prepare(plan_->loopStart-prefix_);
            slots_[i].phase=Phase::Ready;
        }
        const bool liveReserved=reserveOpening && reserveOpeningRestartCover(frame);
        renderedThrough_.store(frame,std::memory_order_relaxed);
        running_=true;
        return reserved || liveReserved;
    }
    void syncLoopTransport()noexcept{
        if(std::this_thread::get_id()!=owner_){fail();return;}
        if(configuredLooping_.load(std::memory_order_acquire)==loopEnabled() || !handoffGate_.tryControlVisit())return;
        ControlVisit visit{handoffGate_};
        const bool enabled=loopEnabled();
        if(configuredLooping_.exchange(enabled)==enabled)return;
        ++generation_;
        linearSpare_.reset();
        spareRevision_.fetch_add(1,std::memory_order_release);
        if(!manualHistory_->published().empty())manualHistory_->invalidate();
        loopRestartSlot_.store(SIZE_MAX,std::memory_order_release);
        if(!enabled){
            auto pending=restart_.load(std::memory_order_acquire);
            while((pending==Restart::AtLoop || pending==Restart::WaitForWrap ||
                   (isLinearRestart(pending) && restartLinearInLoop_)) &&
                  !restart_.compare_exchange_weak(pending,Restart::Rebuild)){}
        }else{
            auto pending=restart_.load(std::memory_order_acquire);
            while((pending==Restart::PreparingLinear || pending==Restart::AtFrame || pending==Restart::RetryLinear) &&
                  !restart_.compare_exchange_weak(pending,Restart::Rebuild)){}
        }
        for(auto &s:slots_){const auto phase=s.phase.load(std::memory_order_acquire);
            if(phase==Phase::Active || phase==Phase::Ready)s.position->setLoopTransport(enabled);
            auto ready=Phase::Ready;s.phase.compare_exchange_strong(ready,Phase::Retired,std::memory_order_acq_rel);
            if(phase==Phase::Preparing){s.job.reset();s.phase=Phase::Empty;}
        }
        // Configuration before the first timeline block must work without a
        // GUI pump (including offline callers). Rebuild only quiescent spare
        // slots on this owner; never replace the active processing object.
        if(enabled && !renderedAny_.load(std::memory_order_acquire) && !updating_){
            try{
                for(auto &s:slots_){
                    const auto phase=s.phase.load(std::memory_order_acquire);
                    if(phase!=Phase::Empty && phase!=Phase::Retired)continue;
                    if(s.position)s.position->stopProcessing();
                    s.position.reset();
                    s.position=prepare(plan_->loopStart-prefix_);
                    s.phase.store(Phase::Ready,std::memory_order_release);
                }
            }catch(...){fail();}
        }
    }
    bool loop()noexcept{
        // A seek's cached PCM carries first-pass receiver and transport state.
        // Repeated project frame numbers do not make it valid on a later pass.
        openingAudioRejected_=true;
        auto restart=restart_.load(std::memory_order_acquire);
        if(isLinearRestart(restart)){
            restart=linearRestartFailure();
            restart_.store(restart,std::memory_order_release);
        }
        if(restart==Restart::Rebuild)return true;
        if(failed_)return false;
        const bool deferredRestartAtWrap=queuedTailRestartDeferred_.exchange(false,std::memory_order_acq_rel) &&
            receiverSuspendedForRestart();
        const bool restartAtWrap=restart==Restart::AtLoop || restart==Restart::WaitForWrap || deferredRestartAtWrap;
        const auto coverPhase=restartCover_.phase.load(std::memory_order_acquire);
        const bool keepIsolatedWrapCover=!restartAtWrap && !worker_.empty() && coverPhase==Phase::Active &&
            restartCoverReservedWrap_ && wrapCoverMatchesOutgoing_ && reservedWrapCoverCurrent() && !restartEditCount_;
        if(!restartAtWrap && !keepIsolatedWrapCover &&
           (coverPhase==Phase::Ready || coverPhase==Phase::Active) && restartCoverReservedWrap_)
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
        if(restartAtWrap && !enterHandoff()){
            cancelHandoffReservation();
            restart_=Restart::Rebuild;
            return true;
        }
        struct RestartVisit {
            TimelineSource &source;
            bool held;
            ~RestartVisit(){if(held)source.leaveHandoff();}
        } visit{*this,restartAtWrap};
        if(restart==Restart::WaitForWrap){
            // This candidate was prepared for a position inside the prior
            // pass. Never select it as a loop-start receiver.
            slots_[restartSlot_].phase.store(Phase::Retired,std::memory_order_release);
        }
        bool canProcessOutgoing=false;
        if(restartAtWrap){
            const auto &outgoing=slots_[current_.load(std::memory_order_relaxed)].position;
            canProcessOutgoing=!deferredRestartAtWrap && restartMayContinueOutgoing_ && outgoing->canRenderDeferredClapRestart();
            if(drainRemaining_ || (!deferredRestartAtWrap && restartMayContinueOutgoing_ && !canProcessOutgoing)){
                restart_=Restart::Rebuild;
                return true;
            }
        }
        if(drainRemaining_){fail("Loop is shorter than the pending plugin audio drain window.");return false;}
        const auto preferred=loopRestartSlot_.load(std::memory_order_acquire);
        const auto first=preferred<slots_.size()?preferred:0;
        for(std::size_t offset=0;offset<slots_.size();++offset){
            const auto i=(first+offset)%slots_.size();
            auto ready=Phase::Ready;
            if(slots_[i].phase.compare_exchange_strong(ready,Phase::Active,std::memory_order_acq_rel)){
                const auto previous=current_.load(std::memory_order_acquire);
                // Only an explicit rescan can change the published output
                // layout. A refill can finish concurrently with this wrap.
                // Claim it before looking at its immutable port identities.
                if(!restartAtWrap && i!=preferred && descriptor_.kind=="vst3" &&
                   !slots_[i].position->matchesVst3OutputLayout(*slots_[previous].position)){
                    slots_[i].phase.store(Phase::Retired,std::memory_order_release);
                    continue;
                }
                auto claimed=i;
                loopRestartSlot_.compare_exchange_strong(claimed,SIZE_MAX,std::memory_order_acq_rel);
                if(restartAtWrap){
                    auto &incoming=*slots_[i].position;
                    const auto phase=restartCover_.phase.load(std::memory_order_acquire);
                    const auto *tail=restartCoverQueuedTailView_.load(std::memory_order_acquire);
                    const bool restoredOldTail=tail && tail->keepsOutgoingPlayback() && hasVerifiedQueuedTail(*tail) &&
                        renderedRestartCover_ && wrapCoverMatchesOutgoing_;
                    const bool verifiedWrapCover=(phase==Phase::Ready ||
                         (phase==Phase::Active && wrapCoverMatchesOutgoing_)) &&
                        (!restartCoverReservedWrap_ || (phase==Phase::Active && reservedWrapCoverCurrent())) &&
                        restartCoverReplaysManual_ && manualHistory_->complete(restartCoverManualPass_) &&
                        (!restartEditCount_ || restoredOldTail) &&
                        restartCover_.position->frame()==plan_->loopEnd;
                    const bool verifiedCover=phase==Phase::Active && restartCover_.confirmedManualBefore &&
                        manualHistory_->complete(restartCoverManualPass_) && restartCover_.position->frame()==plan_->loopEnd &&
                        !restartCoverFault_.load(std::memory_order_acquire);
                    bool inherited=false;
                    if(verifiedCover && restartEditCount_){
                        inherited=incoming.restoreRestartAutomation(std::span(restartWrapBaseline_).first(restartWrapBaselineCount_),true);
                    }else if(verifiedCover)inherited=incoming.inheritManualState(*restartCover_.position);
                    else inherited=incoming.inheritRestartAutomation(*slots_[previous].position,plan_->loopEnd);
                    if(!inherited){
                        slots_[i].phase.store(Phase::Retired,std::memory_order_release);
                        restart_=Restart::Rebuild;
                        return true;
                    }
                    beginManualPass(*slots_[i].position);
                    if(!applyRestartEdits(*slots_[i].position)){
                        manualHistory_->invalidate();
                        slots_[i].phase.store(Phase::Retired,std::memory_order_release);
                        restart_=Restart::Rebuild;
                        return true;
                    }
                    selectPosition(i);
                    recordQueuedRestartEdits(*slots_[i].position);
                    restartEditCount_=0;
                    // Audio still queued before the wrap belongs in the
                    // replacement's latency window at the start of the loop.
                    const auto pending=unsigned(std::min<std::uint64_t>(latencyFrames(),plan_->loopEnd-plan_->loopStart));
                    if(!beginRestartCoverDrain(previous,plan_->loopEnd,pending,true,verifiedWrapCover))
                        beginRestartDrain(previous,pending,plan_->loopEnd,canProcessOutgoing);
                    else if(restoredOldTail)restartCover_.position->drainQueuedAudio();
                    rendered_=0;
                    restart_.store(Restart::None,std::memory_order_release);
                    return true;
                }
                if(!slots_[i].position->inheritManualState(*slots_[previous].position)){slots_[i].phase.store(Phase::Retired,std::memory_order_release);fail("Plugin loop manual state could not be inherited.");return false;}
                selectPosition(i);
                beginManualPass(*slots_[i].position);
                // Prepared positions retain their native DSP latency and any
                // IPC output from pre-roll. Manual inheritance cannot change
                // those cached samples. Drain all declared outgoing latency.
                const auto pending=latencyFrames();
                const bool protectedDrain=keepIsolatedWrapCover &&
                    beginRestartCoverDrain(previous,plan_->loopEnd,pending,true,true,true);
                if(!protectedDrain){
                    if(keepIsolatedWrapCover)restartCover_.phase.store(Phase::Retired,std::memory_order_release);
                    if(pending){
                        slots_[previous].position->drainQueuedAudio();draining_=previous;drainRemaining_=pending;
                        slots_[previous].phase.store(Phase::Draining,std::memory_order_release);
                    }else slots_[previous].phase.store(Phase::Retired,std::memory_order_release);
                }
                rendered_=0;return true;
            }
        }
        if(restartAtWrap){restart_=Restart::Rebuild;return true;}
        fail("Plugin loop preparation did not finish before the loop boundary.");return false;
    }
    void quiesceOrigin()noexcept{
        if(preview_ && !previewDelays_.empty()){
            const auto delay=previewDelays_.front().delayFrames();
            quiescedPreviewFrames_=unsigned(std::min<std::uint64_t>(previewRemaining_,delay));
            if(!worker_.empty() && previewRemaining_>delay)
                quiescedPreviewBridge_={origin_,unsigned(std::min<std::uint64_t>(bridge_,previewRemaining_-delay)),
                                        originOutputOrder_,originSeparatesOutputs_};
        }
        originQuiesced_=true;
    }
    bool canAdoptOriginReplacement()const noexcept{return !retiringPreviewFrames_ && !retiringPreviewBridge_.frames;}
    bool retiringOriginBridge()const noexcept{return retiringPreviewBridge_.frames!=0;}
    void discardRetiringOriginBridge()noexcept{retiringPreviewBridge_={};}
    bool prepareOriginReplacement(const IInstrument &candidate,std::uint32_t graphBudget,
                                  std::uint32_t graphCapacity,PreparedProgramOrigin &prepared)const{
        control();
        const auto candidateLatency=candidate.latencyFrames();
        if(!configured_ || candidateLatency>graphBudget || graphBudget>graphCapacity)return false;
        auto outputs=candidate.outputBusInfo(),inputs=candidate.inputBusInfo();
        if(inputs.empty() && candidate.inputBusCount()==1)inputs.push_back({0,"Main",2,true,false});
        std::array<std::uint8_t,32> inputOrder{};
        if(!mapPluginPortOrder(inputPorts_,inputs,inputOrder) ||
           !(matchMainOutputByRole_?mapInstrumentMainOutput(ports_,outputs,prepared.outputs):
             mapPluginPortOrder(ports_,outputs,prepared.outputs,!descriptor_.pluginOutputIds.empty())))return false;
        for(std::size_t i=0;i<inputs.size();++i)if(inputOrder[i]!=i)return false;
        prepared.separatesOutputs=ports_.size()>1 || outputs.size()>1;
        prepared.tail=candidate.tailFrames();
        // Prepare the replacement's empty compensation on the control owner.
        // The audio owner returns the outgoing rings with the old instrument.
        prepared.previewDelays.resize(ports_.size());
        if(candidateLatency>latencyFrames()){
            // The audition receiver cannot fit inside the fixed timeline
            // budget. Align it at the mixer, after the timeline's own delay.
            const auto capacity=graphCapacity-candidateLatency;
            if(std::uint64_t(capacity)*ports_.size()*2*sizeof(float)>primaryHistoryByteBudget/32)return false;
            prepared.compensatedPreview.resize(ports_.size());
            for(auto &delay:prepared.previewDelays)delay.prepare(graphBudget-candidateLatency,capacity);
        }else{
            for(auto &delay:prepared.previewDelays)delay.prepare(latencyFrames()-candidateLatency);
        }
        return true;
    }
    void adoptOriginReplacement(IInstrument &candidate,PreparedProgramOrigin &prepared,bool audition)noexcept{
        origin_=&candidate;
        originOutputOrder_=prepared.outputs;
        originSeparatesOutputs_=prepared.separatesOutputs;
        // Return any empty retired rings to the control owner through prepared.
        // Preserve queued samples even if the replacement arrives mid-drain.
        if(quiescedPreviewFrames_ || quiescedPreviewBridge_.frames){
            retiringPreviewDelays_.swap(previewDelays_);
            retiringCompensatedPreview_.swap(compensatedPreview_);
            retiringPreviewFrames_=quiescedPreviewFrames_;
            quiescedPreviewFrames_=0;
            retiringPreviewBridge_=quiescedPreviewBridge_;
            quiescedPreviewBridge_={};
        }
        previewDelays_.swap(prepared.previewDelays);
        compensatedPreview_.swap(prepared.compensatedPreview);
        compensatedPreviewFrames_=0;
        previewTail_=prepared.tail;
        originQuiesced_=false;
        preview_=false;
        previewRemaining_=0;
        if(audition)preview();
    }
    std::span<const float> compensatedOriginPreview(std::size_t output,int frames)const noexcept{
        const auto &preview=compensatedPreview_.empty()?retiringCompensatedPreview_:compensatedPreview_;
        if(output>=preview.size() || frames!=rendered_ || !compensatedPreviewFrames_)return {};
        return {preview[output].data(),std::size_t(compensatedPreviewFrames_)*2};
    }
    bool canExtendOriginPreviewLatency(std::uint32_t frames)const noexcept{
        const auto fits=[frames](const LatencyDelay &delay){
            return std::uint64_t(delay.delayFrames())+frames<=delay.capacityFrames();
        };
        return (compensatedPreview_.empty() || std::ranges::all_of(previewDelays_,fits)) &&
               (retiringCompensatedPreview_.empty() || std::ranges::all_of(retiringPreviewDelays_,fits));
    }
    void extendOriginPreviewLatency(std::uint32_t frames,std::uint32_t fade)noexcept{
        // Capacity follows the primary input history, which the graph already
        // checks before approving a source latency increase.
        if(!compensatedPreview_.empty()){
            for(auto &delay:previewDelays_)delay.retargetPrepared(delay.delayFrames()+frames,fade);
            if(previewRemaining_ && previewRemaining_!=UINT64_MAX)previewRemaining_+=frames;
            if(quiescedPreviewFrames_)quiescedPreviewFrames_+=frames;
        }
        if(retiringPreviewFrames_ && !retiringCompensatedPreview_.empty()){
            for(auto &delay:retiringPreviewDelays_)delay.retargetPrepared(delay.delayFrames()+frames,fade);
            retiringPreviewFrames_+=frames;
        }
    }
    void preview()noexcept{preview_=true;previewRemaining_=UINT64_MAX;}
    void setPreviewDamperHeld(bool held)noexcept{previewDamperHeld_=held;}
    void clearPreview()noexcept{
        preview_=false;previewDamperHeld_=false;previewRemaining_=0;compensatedPreviewFrames_=0;
        quiescedPreviewFrames_=retiringPreviewFrames_=0;
        quiescedPreviewBridge_=retiringPreviewBridge_={};
        for(auto &d:previewDelays_)d.reset();
    }
    bool mixPreviewBus(float *out,std::size_t bus,int frames,bool afterSourceDelay)noexcept{
        const auto count=2*frames;
        if(afterSourceDelay){
            auto &preview=compensatedPreview_.empty()?retiringCompensatedPreview_:compensatedPreview_;
            auto &destination=preview[bus];
            const auto overlap=std::min(count,2*compensatedPreviewFrames_);
            for(int i=0;i<overlap;++i)destination[i]+=scratch_[i];
            std::copy_n(scratch_.data()+overlap,count-overlap,destination.data()+overlap);
            return std::all_of(destination.begin(),destination.begin()+count,[](float v){return std::isfinite(v);});
        }
        for(int i=0;i<count;++i){
            buses_[bus][i]+=scratch_[i];out[i]+=scratch_[i];
            if(!std::isfinite(buses_[bus][i]))return false;
        }
        return true;
    }
    bool drainPreview(float *out,int frames,std::span<LatencyDelay> delays,
                      unsigned &remaining,PreviewBridgeDrain &bridge,bool afterSourceDelay)noexcept{
        const auto requested=std::min(unsigned(frames),bridge.frames);
        if(!requested && !remaining)return true;
        // This reads completed replies at their original frame positions.
        // The audio owner never submits a process call to the old worker.
        const auto received=requested?bridge.source->takeRestartAudio(drainScratch_.data(),requested):0u;
        if(received)remaining=std::max(remaining,received+delays.front().delayFrames());
        const auto count=int(std::min(unsigned(frames),remaining));
        for(std::size_t bus=0;bus<delays.size();++bus){
            unsigned copied=0;
            if(received && bridge.outputs[bus]!=missingPluginPort){
                if(!bridge.separatesOutputs){
                    std::copy_n(drainScratch_.data(),2*received,scratch_.data());
                    copied=received;
                }else if(bridge.source->copyOutputBus(bridge.outputs[bus],scratch_.data(),int(received)))copied=received;
            }
            std::fill(scratch_.begin()+2*copied,scratch_.begin()+2*count,0.f);
            delays[bus].process(scratch_.data(),count);
            if(!mixPreviewBus(out,bus,count,afterSourceDelay))return false;
        }
        if(afterSourceDelay)compensatedPreviewFrames_=std::max(compensatedPreviewFrames_,count);
        remaining-=unsigned(count);
        bridge.frames=received==requested?bridge.frames-received:0u;
        if(!bridge.frames)bridge={};
        return true;
    }
    bool setAutomationRead(std::uint32_t id,bool enabled){control();
        if(!handoffGate_.tryControlVisit())return false;
        struct Visit {ProgramHandoffGate &gate;~Visit(){gate.leaveControlVisit();}} visit{handoffGate_};
        if(!(configured_?supportsManualParameter(id):origin_->supportsParameterAutomation(id)))return false;
        auto entry=std::find_if(reads_.begin(),reads_.end(),[&](const auto &r){return r.first==id;});
        if((entry==reads_.end()?true:entry->second)!=enabled){
            if(renderedAny_.load(std::memory_order_acquire))manualHistory_->invalidate();
            if(openingAudio_)spareRevision_.fetch_add(1,std::memory_order_release);
        }
        if(entry==reads_.end())reads_.push_back({id,enabled});else entry->second=enabled;
        // Keep already-rendered/prerolled DSP intact. Seek/full-loop rebuild
        // explicitly captures the new switches as the next historical template.
        for(auto &s:slots_)if(s.position)s.position->setAutomationRead(id,enabled);return true;
    }
    void beginManualPass(const PreparedProgramPosition &position) noexcept {
        manualHistory_->beginPass();
        position.recordInheritedManualState(*manualHistory_);
    }
    void rememberManualEdit(const PreparedProgramPosition &position,ProgramRestartEdit edit)noexcept{
        const bool needsConfirmation=!position.hasAutomationLane(edit.id) && !(edit.read && edit.id==UINT32_MAX);
        if(needsConfirmation && !supportsManualParameter(edit.id)){
            manualHistory_->invalidate();
            return;
        }
        manualHistory_->append(position.frame(),edit,needsConfirmation);
    }
    void rememberAdoptedRestartEdits(const Slot &adopted) noexcept {
        if(adopted.replaysManual && restartLinearInLoop_){
            // Match the adopted DSP history before appending live waiting
            // edits. A later restart may still need its verified prefix.
            manualHistory_->discardUnconfirmedFrom(adopted.manualPass,
                std::min(adopted.confirmedManualBefore,adopted.position->frame()));
        }else if((!adopted.replaysManual && !manualHistory_->published().empty()) ||
           manualHistory_->hasUnconfirmed(adopted.confirmedManualBefore)){
            manualHistory_->invalidate();
            return;
        }
        recordQueuedRestartEdits(*adopted.position);
    }
    void recordQueuedRestartEdits(const PreparedProgramPosition &position) noexcept {
        // The standby's intermediate values were audible but were never part
        // of the adopted processor's replay history.
        for(std::size_t i=0;i<restartEditCount_ && manualHistory_->complete();++i)
            rememberManualEdit(position,restartEdits_[i]);
    }
    bool supportsManualParameter(std::uint32_t id)const noexcept{return std::find(manualParameters_.begin(),manualParameters_.end(),id)!=manualParameters_.end();}
    bool supportsControlManualParameter(std::uint32_t id)const noexcept{
        if(!handoffGate_.tryControlVisit())return false;
        ControlVisit visit{handoffGate_};
        return configured_?supportsManualParameter(id):origin_->supportsParameterAutomation(id);
    }
    bool setManualParameter(std::uint32_t id,double value,bool hold)noexcept{
        if(processingSuspendedForRestart() || receiverSuspendedForRestart())
            return deferRestartEdit({id,value,false,hold});
        try{auto &slot=slots_[current_];if(slot.position && slot.position->setManualParameter(id,value,hold)){
            const ProgramRestartEdit edit{id,value,false,hold};
            rememberManualEdit(*slot.position,edit);
            if(restartCover_.phase.load(std::memory_order_acquire)==Phase::Active && restartCoverManualUntil_)
                applyCoverEdit(edit);
            applyRestartDrainEdit(edit);
            return true;
        }}catch(...){}fail("Prepared plugin rejected a live parameter");return false;
    }
    bool setManualRead(std::uint32_t id,bool enabled)noexcept{
        if(processingSuspendedForRestart() || receiverSuspendedForRestart())
            return deferRestartEdit({id,0,true,enabled});
        try{auto &slot=slots_[current_];if(slot.position && slot.position->setManualRead(id,enabled)){
            const ProgramRestartEdit edit{id,0,true,enabled};
            rememberManualEdit(*slot.position,edit);
            if(restartCover_.phase.load(std::memory_order_acquire)==Phase::Active && restartCoverManualUntil_)
                applyCoverEdit(edit);
            applyRestartDrainEdit(edit);
            return true;
        }}catch(...){}fail("Prepared plugin rejected a live read override");return false;
    }
    void abort()noexcept{fail();}
    void postroll(){auto &s=slots_[current_];if(s.position)s.position->endTimeline();}
    void startPriorityLoopReplay(Slot &slot,PluginWorkerAudioClient::Standby *standby){
        slot.replaceCancelledRefill=false;
        if(std::getenv("CENTWEAVE_TRACE_LOOP_RESTART"))
            std::cerr<<"PRIORITY_LOOP_CONSTRUCTION channel="<<channel_<<'\n';
        slot.job=std::make_unique<PluginProgramPositionJob>(plan_,channel_,descriptor_,root_,rate_,plan_->loopStart,
            generation_,worker_,bridge_,std::stop_token{},offline_,true,&presets_,replayReads_,preparedLatencyBudget(),standby,false,true);
    }
    void constructPriorityLoopReplay(Slot &slot,PluginWorkerAudioClient::Standby *standby){
        if(slot.position)slot.position->stopProcessing();
        slot.position.reset();
        startPriorityLoopReplay(slot,standby);
    }
    void discardPriorityLoopReplay(Slot &slot) noexcept {
        auto preferred=std::size_t(&slot-slots_.data());
        loopRestartSlot_.compare_exchange_strong(preferred,SIZE_MAX,std::memory_order_acq_rel);
        slot.job.reset();
        slot.phase.store(Phase::Empty,std::memory_order_release);
    }
    bool restartCancelledRefill(Slot &slot,PluginWorkerAudioClient::Standby *standby,ControlVisit &visit){
        if(!slot.replaceCancelledRefill)return false;
        // pump() joined the old owner before reporting a terminal phase.
        // The slot is still Preparing. Audio can adopt a different slot
        // while the control owner retires this job and creates its successor.
        visit.release();
        slot.job.reset();
        try{startPriorityLoopReplay(slot,standby);}
        catch(...){discardPriorityLoopReplay(slot);}
        return true;
    }
    bool loopReplayPreparing()const noexcept{
        return std::any_of(slots_.begin(),slots_.end(),[](const Slot &slot){return slot.phase.load(std::memory_order_acquire)==Phase::Preparing;});
    }
    bool constructLinearRestart(Slot &candidate,const LinearRestartPreparation &preparation,
                                PluginWorkerAudioClient::Standby *standby,ControlVisit &visit,bool trace){
        const auto at=preparation.at,target=preparation.target,ordinary=preparation.ordinary;
        const bool followReplay=preparation.followReplay;
        const bool hardLoopRestart=restartLinearInLoop_;
        try{
            const auto positionPrefix=prefix_,positionGeneration=generation_;
            const auto playbackPlan=plan_;
            const auto source=descriptor_;
            const auto automationReads=replayReads_;
            const bool hasStandby=!worker_.empty() && standby && standby->available();
            const auto &confirmation=loopManualConfirmation_;
            const bool samePass=hardLoopRestart && confirmation.pass==candidate.manualPass;
            if(samePass)
                candidate.confirmedManualBefore=std::max(candidate.confirmedManualBefore,confirmation.before);
            const bool awaitConfirmation=candidate.replaysManual && samePass && confirmation.pending;
            if(hardLoopRestart)visit.release();
            if(hardLoopRestart && (trace || std::getenv("CENTWEAVE_TRACE_LOOP_RESTART")))
                std::cerr<<"HARD_LOOP_CONSTRUCTION channel="<<channel_<<" frame="<<at
                         <<" cursor="<<renderedThrough_.load(std::memory_order_acquire)<<'\n';
            std::function<std::uint64_t(std::uint64_t)> selectReplayTarget;
            const bool largeWarmBridge=hasStandby && std::uint64_t(bridge_)*4>std::uint64_t(rate_*.064);
            if(largeWarmBridge && !followReplay){
                selectReplayTarget=[this,target,ordinary,positionPrefix](std::uint64_t requested){
                    // Now that the receiver is loaded, budget for replay and
                    // owner publication using the current audio cursor.
                    const auto cursor=renderedThrough_.load(std::memory_order_acquire);
                    const auto replayLead=std::max(std::uint64_t(rate_*.016),std::uint64_t(bridge_)/2)+
                                          (cursor+positionPrefix)/16;
                    if(cursor>=target || replayLead>=target-cursor ||
                       restart_.load(std::memory_order_acquire)!=Restart::PreparingLinear)
                        return requested;
                    const auto earlier=cursor+replayLead;
                    restartOrdinaryFrame_=ordinary;
                    restartFrame_.store(earlier,std::memory_order_relaxed);
                    return earlier+positionPrefix;
                };
            }
            std::optional<PluginProgramPositionJob::RestartCursor> replayCursor;
            if(worker_.empty()){
                // Direct processing can finish replay well before the
                // scheduled boundary. Leave enough time for the owner
                // to publish the position while audio is still running.
                replayCursor.emplace(&renderedThrough_,positionPrefix,directRestartLead(),followReplay);
            }else if(followReplay || (hasStandby && (largeWarmBridge || at+positionPrefix>=std::uint64_t(rate_)))){
                // A completed replay primes the bridge before publication.
                // With short history, margin is for stopping and handing
                // off that ready queue, rather than another bridge fill.
                const bool shortHistory=at+positionPrefix<std::uint64_t(rate_);
                const auto publishLead=shortHistory
                    ? std::max(std::uint64_t(rate_*.016),std::uint64_t(bridge_)/2)
                    : std::max<std::uint64_t>(1024,bridge_);
                replayCursor.emplace(&renderedThrough_,positionPrefix,publishLead,followReplay);
            }
            auto job=std::make_unique<PluginProgramPositionJob>(playbackPlan,channel_,source,root_,rate_,target+positionPrefix,
                positionGeneration,worker_,bridge_,std::stop_token{},offline_,hardLoopRestart,&presets_,automationReads,
                preparedLatencyBudget(),standby,traceRestartTiming_,true,selectReplayTarget,replayCursor,0u,
                candidate.replaysManual?manualHistory_.get():nullptr,candidate.confirmedManualBefore,candidate.manualPass,
                awaitConfirmation);
            if(hardLoopRestart && (!visit.reacquire() ||
               !isLinearRestart(restart_.load(std::memory_order_acquire)) ||
               candidate.phase.load(std::memory_order_acquire)!=Phase::Preparing)){
                visit.release();
                abandonLinearRestart();
                return false;
            }
            candidate.job=std::move(job);
            if(traceRestartTiming_)restartConstructed_=RestartClock::now();
            return true;
        }catch(const std::exception &error){
            if(trace)restartTrace_<<"PROGRAM_RESTART_CREATE failed: "<<error.what()<<'\n';
        }catch(...){}
        if(!hardLoopRestart)candidate.phase=Phase::Retired;
        abandonLinearRestart();
        return false;
    }
    bool retryRestartWithoutManual(Slot &candidate){
        if(!candidate.replaysManual)return false;
        candidate.replaysManual=false;
        const auto deadline=restartDeadline_.load(std::memory_order_relaxed);
        if(renderedThrough_.load(std::memory_order_acquire)>=deadline)return false;
        auto state=restart_.load(std::memory_order_acquire);
        if(state!=Restart::PreparingLinear && state!=Restart::RetryLinear)return false;
        candidate.position.reset();
        candidate.job.reset();
        restartFrame_.store(deadline,std::memory_order_relaxed);
        restartRetried_.store(true,std::memory_order_relaxed);
        if(state==Restart::RetryLinear &&
           !restart_.compare_exchange_strong(state,Restart::PreparingLinear,std::memory_order_acq_rel))return false;
        candidate.job=std::make_unique<PluginProgramPositionJob>(plan_,channel_,descriptor_,root_,rate_,
            deadline+prefix_,generation_,worker_,bridge_,std::stop_token{},offline_,restartLinearInLoop_,&presets_,replayReads_,
            preparedLatencyBudget(),nullptr,traceRestartTiming_,true);
        return true;
    }
    bool beginWarmLoopRestart(Slot &slot,std::unique_ptr<PreparedProgramPosition> &position,
                              const LinearRestartPreparation &cold,
                              const std::shared_ptr<LoopPlaybackPublication> &publication) {
        if(!publication || publication->phase()!=LoopPlaybackPublication::Phase::Queued ||
           worker_.empty() || descriptor_.kind!="vst3" || !restartCoverOpening_ || !restartCoverSelective_ ||
           restartCover_.phase.load(std::memory_order_acquire)!=Phase::Active) return false;
        const auto trial=cold.at+bridge_;
        if(trial>=cold.target || trial<=renderedThrough_.load(std::memory_order_acquire) ||
           !manualHistory_->complete(slot.manualPass))return false;
        try {
            slot.job=std::make_unique<PluginProgramPositionJob>(std::move(position),trial+prefix_,generation_,
                false,manualHistory_.get(),slot.manualPass);
        } catch(...) {return false;}
        slot.warmRestartPublication=publication;
        slot.warmRestartRevision=spareRevision_.load(std::memory_order_acquire);
        warmRestartFallback_=cold;
        restartFrame_.store(trial,std::memory_order_relaxed);
        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_REUSE_OLD_LOOP start="<<cold.at<<" target="<<trial<<'\n';
        return true;
    }
    bool serviceWarmLoopRestart(PluginWorkerAudioClient::Standby *standby) {
        if(!warmRestartFallback_)return false;
        const auto restart=restart_.load(std::memory_order_acquire);
        if(!isLinearRestart(restart)){
            warmRestartFallback_.reset();
            return false;
        }
        if(restart==Restart::AtFrame)return true;
        auto &slot=slots_[restartSlot_];
        if(restart==Restart::PreparingLinear && slot.phase.load(std::memory_order_acquire)==Phase::Preparing &&
           slot.warmRestartPublication->phase()==LoopPlaybackPublication::Phase::Queued &&
           slot.warmRestartRevision==spareRevision_.load(std::memory_order_acquire) &&
           manualHistory_->complete(slot.manualPass)){
            try{
                slot.job->pump();
                if(slot.job->status().phase==PluginProgramPositionJob::Phase::Replaying)return true;
                auto position=slot.job->take(generation_);
                if(position && position->confirmReplayControls()){
                    validate(*position,true);
                    const auto prepared=position->frame()-prefix_;
                    if(prepared>=renderedThrough_.load(std::memory_order_acquire) &&
                       restart_.load(std::memory_order_acquire)==Restart::PreparingLinear &&
                       position->prepareRestartReceiverProof(openingCoverReceiverKeys_)){
                        slot.warmRestartEdits=slot.job->replayedManualEntries();
                        slot.position=std::move(position);
                        slot.phase.store(Phase::Ready,std::memory_order_release);
                        auto preparing=Restart::PreparingLinear;
                        if(restart_.compare_exchange_strong(preparing,Restart::AtFrame,std::memory_order_release)){
                            if(traceRestartTiming_){
                                const auto history=manualHistory_->published(slot.manualPass);
                                restartTrace_<<"PROGRAM_RESTART_REUSE_OLD_LOOP_READY frame="<<prepared<<" replayed="
                                    <<slot.warmRestartEdits;
                                for(const auto &entry:history.entries())restartTrace_<<" controlAt="<<entry.frame;
                                restartTrace_<<'\n';
                            }
                            return true;
                        }
                    }
                }
            }catch(...){}
        }
        if(!handoffGate_.tryControlVisit())return true;
        ControlVisit visit{handoffGate_};
        auto cold=*std::exchange(warmRestartFallback_,std::nullopt);
        slot.phase.store(Phase::Preparing,std::memory_order_release);
        visit.release();
        if(slot.job)slot.job->cancel();
        slot.job.reset();
        slot.position.reset();
        slot.warmRestartPublication.reset();
        slot.replaysManual=manualHistory_->complete(slot.manualPass) && !manualHistory_->published(slot.manualPass).empty();
        const auto cursor=renderedThrough_.load(std::memory_order_acquire);
        const auto deadline=restartDeadline_.load(std::memory_order_relaxed);
        const auto lead=std::uint64_t(bridge_)*2+256;
        if(cursor>=deadline || deadline-cursor<=lead){
            slot.phase.store(Phase::Retired,std::memory_order_release);
            abandonLinearRestart();
            return true;
        }
        cold.target=std::max(cold.target,cursor+lead);
        restartFrame_.store(cold.target,std::memory_order_relaxed);
        restart_.store(Restart::PreparingLinear,std::memory_order_release);
        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_REUSE_OLD_LOOP_FALLBACK frame="<<cursor<<'\n';
        constructLinearRestart(slot,cold,standby,visit,traceRestartTiming_);
        return true;
    }
    void serviceLinearRestart(Slot &candidate,bool trace) {
        try{
            if(candidate.replaysManual && !manualHistory_->complete(candidate.manualPass))
                throw std::runtime_error("Manual control history changed while preparing the plugin restart");
            if(candidate.job->status().phase==PluginProgramPositionJob::Phase::AwaitingManualConfirmation){
                auto &confirmation=loopManualConfirmation_;
                const bool samePass=confirmation.pass==candidate.manualPass;
                if(samePass && confirmation.pending){
                    if(renderedThrough_.load(std::memory_order_acquire)<confirmation.deadline)return;
                    // Do not let the trial become audible after the formal
                    // replacement has committed to the unconfirmed fallback.
                    confirmation.pending=false;
                    if(restartCover_.job)restartCover_.job->cancel();
                    if(!startSafeRestartCover(confirmation))restartCoverFault_.fetch_or(CoverFailed,std::memory_order_release);
                }
                if(samePass)candidate.confirmedManualBefore=std::max(candidate.confirmedManualBefore,confirmation.before);
                candidate.job->startWithConfirmedManualBefore(candidate.confirmedManualBefore);
            }
            candidate.job->pump();
            const auto status=candidate.job->status();
            if(status.phase==PluginProgramPositionJob::Phase::Replaying)return;
            auto position=candidate.job->take(generation_);
            if(!position)throw std::runtime_error(status.error.empty()?
                "Plugin restart position could not be prepared":status.error);
            validate(*position,true);
            const auto planned=restartFrame_.load(std::memory_order_relaxed);
            const auto prepared=position->frame()-prefix_;
            const auto cursor=renderedThrough_.load(std::memory_order_acquire);
            const auto phase=restart_.load(std::memory_order_acquire);
            // Keep the ready receiver if the callback already requested a
            // retry, or if this exact position passed during preparation.
            if(phase==Restart::RetryLinear || (phase==Restart::PreparingLinear && prepared>=planned && prepared<cursor)){
                candidate.position=std::move(position);
                auto preparing=Restart::PreparingLinear;
                if(restart_.compare_exchange_strong(preparing,Restart::RetryLinear,std::memory_order_acq_rel))
                    notifyPluginRestartOwner();
                return;
            }
            if(phase!=Restart::PreparingLinear){
                candidate.phase.store(Phase::Retired,std::memory_order_release);
                return;
            }
            if(prepared<planned){
                if(prepared<=cursor+256){
                    // The earlier checkpoint missed its publication window.
                    // Direct replay can continue from this position in time
                    // for another short attempt, with the original target as fallback.
                    auto target=planned;
                    if(worker_.empty() && !restartUsedShortRetry_ && cursor<planned){
                        target=cursor+std::min(directRestartLead(),planned-cursor);
                        if(target<planned){
                            restartOrdinaryFrame_=std::max(restartOrdinaryFrame_,planned);
                            restartFrame_.store(target,std::memory_order_relaxed);
                            restartUsedShortRetry_=true;
                            if(trace)restartTrace_<<"PROGRAM_RESTART_REPLAY_CONTINUE frame="<<target<<'\n';
                        }
                    }
                    if(!candidate.job->resume(position,target+prefix_))
                        throw std::runtime_error("Could not resume the planned plugin restart");
                    return;
                }
                restartOrdinaryFrame_=std::max(restartOrdinaryFrame_,planned);
                restartRetried_.store(false,std::memory_order_relaxed);
                restartFrame_.store(prepared,std::memory_order_relaxed);
            }
            // Keep the consumed job until adoption so a missed boundary
            // can resume its unadopted position.
            candidate.position=std::move(position);
            candidate.phase.store(Phase::Ready,std::memory_order_release);
            auto preparing=Restart::PreparingLinear;
            const bool published=restart_.compare_exchange_strong(preparing,Restart::AtFrame,std::memory_order_release);
            if(traceRestartTiming_){
                const auto now=RestartClock::now();
                const auto timing=candidate.job->replayTiming();
                const auto ms=[](auto end,auto start){return std::chrono::duration<double,std::milli>(end-start).count();};
                const auto target=restartFrame_.load(std::memory_order_relaxed);
                const auto reached=renderedThrough_.load(std::memory_order_acquire);
                restartTrace_<<"PROGRAM_RESTART_TIMING channel="<<channel_<<" retries="<<restartRetries_
                         <<" shortRetry="<<restartUsedShortRetry_
                         <<" constructMs="<<ms(restartConstructed_,restartStarted_)
                         <<" finalRenderMs="<<ms(timing.rendered,timing.started)
                         <<" finalStopMs="<<ms(timing.stopped,timing.rendered)
                         <<" publishMs="<<ms(now,timing.stopped)
                         <<" totalMs="<<ms(now,restartStarted_)<<" published="<<published
                         <<" targetFrame="<<target<<" renderedThrough="<<reached<<'\n';
            }
            if(trace)restartTrace_<<"PROGRAM_RESTART_READY frame="<<restartFrame_.load(std::memory_order_relaxed)
                              <<" published="<<published<<'\n';
        }catch(const std::exception &error){
            if(trace)restartTrace_<<"PROGRAM_RESTART_PREPARE failed: "<<error.what()<<'\n';
            try{if(retryRestartWithoutManual(candidate))return;}catch(...){}
            candidate.job.reset();candidate.phase=Phase::Retired;abandonLinearRestart();
        }catch(...){
            try{if(retryRestartWithoutManual(candidate))return;}catch(...){}
            candidate.job.reset();candidate.phase=Phase::Retired;abandonLinearRestart();
        }
    }
    Restart linearRestartFailure() const noexcept {
        return restartLinearInLoop_?Restart::WaitForWrap:Restart::Rebuild;
    }
    void abandonLinearRestart() noexcept {
        auto state=restart_.load(std::memory_order_acquire);
        while(isLinearRestart(state) && !restart_.compare_exchange_weak(state,linearRestartFailure())){}
    }
    static bool isLinearRestart(Restart state) noexcept {
        return state==Restart::PreparingLinear || state==Restart::AtFrame || state==Restart::RetryLinear;
    }
    bool tickDeferredRestartOutgoing(){
        auto &outgoing=*slots_[current_.load(std::memory_order_relaxed)].position;
        outgoing.instrument().mainThreadTick();
        outgoing.instrument().takeRestartRequest();
        return outgoing.canRenderDeferredClapRestart();
    }
    void serviceDeferredRestartOutgoing() {
        if(!handoffGate_.tryControlVisit())return;
        struct Visit {ProgramHandoffGate &gate;~Visit(){gate.leaveControlVisit();}} visit{handoffGate_};
        auto state=restart_.load(std::memory_order_acquire);
        if(!isLinearRestart(state))return;

        if(tickDeferredRestartOutgoing())return;

        // A new invalidation makes the already-started replay obsolete.
        while(isLinearRestart(state) &&
              !restart_.compare_exchange_weak(state,Restart::Rebuild,std::memory_order_acq_rel)){}
    }
    void clearRestartCover(){
        if(restartCoverOpening_ && !loopSafeSpare_)loopSafeAttempt_=UINT64_MAX;
        loopManualConfirmation_.pending=false;
        if(stagedSafeCover_.job){
            stagedSafeCover_.retiring=true;
            stagedSafeCover_.job->cancel();
        }
        restartCover_.job.reset();
        if(restartCover_.position)try{restartCover_.position->stopProcessing();}catch(...){}
        restartCover_.position.reset();
        restartCover_.confirmedManualBefore=0;
        restartCoverMayUseCommittedBoundary_=false;
        restartCoverAwaitingBoundary_=false;
        restartCoverReplaysManual_=false;
        restartCoverSelective_=false;
        restartCoverReservedWrap_=false;
        restartCoverOpening_=false;
        restartCoverQueuedTailView_.store(nullptr,std::memory_order_release);
        restartCoverQueuedTail_.reset();
        queuedTailCoverageVerified_.store(false,std::memory_order_relaxed);
        restartCoverManualUntil_=0;
        restartCoverManualEntries_=0;
        restartCoverFault_.store(0,std::memory_order_relaxed);
        restartCover_.phase.store(Phase::Empty,std::memory_order_release);
    }
    bool canPrepareRestartCover(const RenderPlan &plan,const Channel &descriptor) const noexcept{
        return descriptor.kind=="vst3" && restartCoverReceiverCount(plan)!=0;
    }
    static bool canRunRestartCover(Restart phase) noexcept{
        return isLinearRestart(phase) || phase==Restart::WaitForWrap || phase==Restart::AtLoop;
    }
    std::uint64_t restartCoverStop(Restart phase)const noexcept{
        if(phase==Restart::WaitForWrap || phase==Restart::AtLoop)return plan_->loopEnd-prefix_;
        return (phase==Restart::RetryLinear?restartDeadline_:restartFrame_).load(std::memory_order_relaxed);
    }
    std::size_t restartCoverReceiverCount(const RenderPlan &plan)const noexcept{
        return std::count_if(plan.pluginProgramReceivers.begin(),plan.pluginProgramReceivers.end(),
            [&](const auto &receiver){return receiver.channel==channel_;});
    }
    void beginLoopSafeSpare(ControlVisit *visit=nullptr)noexcept{
        const auto revision=spareRevision_.load(std::memory_order_acquire);
        if(offline_ || !loopEnabled() || loopSafeSpare_ || loopSafeAttempt_==revision ||
           (restartCoverQueuedTail_ && restart_.load(std::memory_order_acquire)==Restart::None) ||
           !canPrepareRestartCover(*plan_,descriptor_))return;
        loopSafeAttempt_=revision;
        try{
            const auto plan=plan_;const auto descriptor=descriptor_;const auto reads=replayReads_;
            const auto generation=generation_;const auto latency=preparedLatencyBudget();
            // Keep the normal wrap positions untouched. A clean spare is
            // optional and may be loaded while the other positions play.
            if(visit)visit->release();
            loopSafeSpare_=std::make_unique<PluginProgramPositionJob>(plan,channel_,descriptor,root_,rate_,
                plan->loopStart,generation,worker_,bridge_,std::stop_token{},false,true,&presets_,reads,latency,
                nullptr,false,true);
        }catch(...){}
    }
    bool matchesVerifiedLoopSpare(std::uint64_t pass,std::uint64_t before)const noexcept{
        return loopSafeSpareHistory_ && loopSafeSpareHistory_->pass==pass && loopSafeSpareHistory_->before==before;
    }
    std::optional<std::uint64_t> firstUnverifiedLoopControl(VerifiedLoopHistory history)const noexcept{
        const auto snapshot=manualHistory_->published(history.pass);
        const auto entries=snapshot.entries();
        const auto pending=std::find_if(entries.begin(),entries.end(),[&](const auto &entry){
            return entry.frame>=history.before && entry.needsConfirmation && !manualHistory_->discarded(entry);
        });
        return pending==entries.end()?std::nullopt:std::optional{pending->frame};
    }
    std::uint64_t verifiedLoopReplayTarget(VerifiedLoopHistory history)const noexcept{
        // The committed cursor includes a segment that may still be processing.
        // Stay before it and before any control that has yet to pass verification.
        const auto committed=renderedThrough_.load(std::memory_order_acquire);
        const auto segment=widestCommittedSegment_.load(std::memory_order_relaxed);
        const auto completed=committed>segment?std::min(plan_->loopEnd,committed-segment+prefix_):0;
        const auto target=std::max(history.before,completed);
        const auto pending=firstUnverifiedLoopControl(history);
        return pending?std::min(target,*pending):target;
    }
    bool matchesWarmLoopTrial(VerifiedLoopHistory history)const noexcept{
        return warmLoopTrial_.job && warmLoopTrial_.history==history &&
            warmLoopTrial_.revision==spareRevision_.load(std::memory_order_acquire) && manualHistory_->complete(history.pass);
    }
    void serviceWarmLoopTrial()noexcept{
        if(!warmLoopTrial_.job)return;
        auto &job=*warmLoopTrial_.job;
        const auto pass=manualHistory_->pass();
        const bool current=loopEnabled() && !updating_ && matchesWarmLoopTrial({pass,manualHistory_->confirmedBefore(pass)});
        if(!current)job.cancel();
        try{
            job.pump();
            const auto status=job.status();
            if(status.phase==PluginProgramPositionJob::Phase::Replaying)return;
            if(current && status.phase==PluginProgramPositionJob::Phase::Ready){
                if(restart_.load(std::memory_order_acquire)==Restart::None){
                    const auto target=verifiedLoopReplayTarget(warmLoopTrial_.history);
                    if(target>status.target && target-status.target>=4096)job.extend(target);
                }
                return;
            }
        }catch(...){job.cancel();return;}
        warmLoopTrial_={};
    }
    void reserveWarmLoopTrial()noexcept{
        if(warmLoopTrial_.job || !worker_.empty() || !loopSafeSpare_ || !loopEnabled() || !running_ ||
           restart_.load(std::memory_order_acquire)!=Restart::None ||
           restartCover_.phase.load(std::memory_order_acquire)!=Phase::Empty)return;
        const auto revision=spareRevision_.load(std::memory_order_acquire);
        const auto pass=manualHistory_->pass();
        const VerifiedLoopHistory history{pass,manualHistory_->confirmedBefore(pass)};
        if(!history.before || !matchesVerifiedLoopSpare(pass,history.before) || loopSafeAttempt_!=revision)return;
        const auto cursor=renderedThrough_.load(std::memory_order_acquire)+prefix_;
        if(cursor>=plan_->loopEnd || plan_->loopEnd-cursor<std::uint64_t(rate_*.25))return;
        const auto target=verifiedLoopReplayTarget(history);
        if(!manualHistory_->complete(pass) || target<=plan_->loopStart)return;
        const auto fallback=std::find_if(slots_.begin(),slots_.end(),[](const Slot &slot){
            return slot.phase.load(std::memory_order_acquire)==Phase::Ready;
        });
        if(fallback==slots_.end())return;
        const auto spare=std::find_if(fallback+1,slots_.end(),[](const Slot &slot){
            return slot.phase.load(std::memory_order_acquire)==Phase::Ready;
        });
        if(spare==slots_.end() || std::size_t(spare-slots_.begin())==loopRestartSlot_.load(std::memory_order_acquire))return;
        auto ready=Phase::Ready;
        if(!spare->phase.compare_exchange_strong(ready,Phase::Empty,std::memory_order_acq_rel))return;
        if(!spare->position || spare->position->frame()!=plan_->loopStart || !manualHistory_->complete(pass)){
            spare->phase.store(Phase::Ready,std::memory_order_release);
            return;
        }
        try{
            auto job=std::make_unique<PluginProgramPositionJob>(std::move(spare->position),target,
                generation_,true,manualHistory_.get(),pass,history.before);
            warmLoopTrial_={std::move(job),history,revision,std::size_t(spare-slots_.begin())};
            if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_TRIAL_WARM frame="<<target<<" confirmedBefore="<<history.before<<'\n';
        }catch(...){/* The other ready position still serves the loop boundary. */}
    }
    std::unique_ptr<PluginProgramPositionJob> takeWarmLoopTrial(
            VerifiedLoopHistory history,std::uint64_t target,std::optional<std::uint64_t> probeFrame){
        if(!matchesWarmLoopTrial(history))return {};
        const auto first=firstUnverifiedLoopControl(history);
        if(!first)return {};
        auto &job=*warmLoopTrial_.job;
        job.pump();
        const auto status=job.status();
        if(!job.startDirectRestartTrial(target,*first,probeFrame))return {};
        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_TRIAL_USE frame="<<status.frame
            <<" firstUnverified="<<*first<<'\n';
        auto result=std::move(warmLoopTrial_.job);
        warmLoopTrial_={};
        return result;
    }
    void serviceLoopSafeSpare()noexcept{
        if(!loopSafeSpare_)return;
        const auto revision=spareRevision_.load(std::memory_order_acquire);
        const auto pass=manualHistory_->pass();
        const auto before=manualHistory_->confirmedBefore(pass);
        const bool stale=loopSafeAttempt_!=revision ||
            (loopSafeSpareHistory_ && (!loopEnabled() || !matchesVerifiedLoopSpare(pass,before)));
        if(stale)loopSafeSpare_->cancel();
        try{
            loopSafeSpare_->pump();
            const auto phase=loopSafeSpare_->status().phase;
            if(phase==PluginProgramPositionJob::Phase::Replaying)return;
            if(!stale && phase==PluginProgramPositionJob::Phase::Ready){
                const VerifiedLoopHistory history{pass,before};
                if(worker_.empty() && !loopSafeSpareHistory_ && loopSafeWarmAttempt_!=history &&
                   loopEnabled() && !updating_ && before>plan_->loopStart && before<plan_->loopEnd &&
                   restart_.load(std::memory_order_acquire)==Restart::None){
                    const auto target=verifiedLoopReplayTarget({pass,before});
                    // Keep the clean fallback after a failed warm replay.
                    loopSafeWarmAttempt_=history;
                    if(auto job=prepareSafeRestartCover({pass,before},revision,target)){
                        loopSafeSpare_=std::move(job);
                        loopSafeAttempt_=revision;
                        loopSafeSpareHistory_=history;
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_WARM_HISTORY frame="<<target<<" confirmedBefore="<<before<<'\n';
                    }
                }
                return;
            }
        }catch(...){}
        loopSafeSpare_.reset();
        if(loopSafeSpareHistory_)loopSafeAttempt_=UINT64_MAX;
        loopSafeSpareHistory_.reset();
    }
    struct LoopManualCheckpoints {std::uint64_t first=0,last=0,single=0;};
    LoopManualCheckpoints loopManualCheckpoints(std::uint64_t pass,std::uint64_t before,
            std::uint64_t start,std::uint64_t target) const noexcept{
        const auto snapshot=manualHistory_->published(pass);
        const auto entries=snapshot.entries();
        const auto unconfirmed=[&](const auto &entry){
            return entry.frame>=before && entry.needsConfirmation && !manualHistory_->discarded(entry);
        };
        const auto last=std::find_if(entries.rbegin(),entries.rend(),unconfirmed);
        if(last==entries.rend() || last->frame<=start || last->frame>=target)return {};
        const auto first=std::find_if(entries.begin(),entries.end(),unconfirmed);
        // Same-frame writes may share an SDK batch and must stay together.
        if(first->frame==last->frame)return {0,0,last->frame};
        return {first->frame>start?first->frame:0,last->frame};
    }
    void startLoopRestartTrial(std::unique_ptr<PluginProgramPositionJob> job,LoopManualConfirmation confirmation,
            bool completeLoopHistory,bool warmDirectSpare,LoopManualCheckpoints checkpoints){
        restartCover_.job=std::move(job);
        loopManualConfirmation_=confirmation;
        if(traceRestartTiming_ && confirmation.probe)
            restartTrace_<<"PROGRAM_RESTART_COVER_PROBE frame="<<confirmation.probe-prefix_<<'\n';
        restartCoverReplaysManual_=completeLoopHistory;
        restartCover_.confirmedManualBefore=confirmation.before;
        restartCoverManualPass_=confirmation.pass;
        restartCoverSelective_=restartCoverReceiverCount(*plan_)>1;
        restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
        if(confirmation.pending && (!checkpoints.last || checkpoints.first)){
            stageSafeRestartCover(loopManualConfirmation_,checkpoints.first);
            if(warmDirectSpare && !loopSafeSpareHistory_ && stagedSafeCover_.job)
                restartCoverMayUseCommittedBoundary_=true;
        }
    }
    std::uint64_t safeRestartCoverTarget(std::uint64_t lead)const noexcept{
        const auto state=restart_.load(std::memory_order_acquire);
        if(!canRunRestartCover(state))return 0;
        const auto cursor=renderedThrough_.load(std::memory_order_acquire);
        const auto stop=restartCoverStop(state);
        return stop>cursor && stop-cursor>lead?cursor+lead+prefix_:0;
    }
    std::unique_ptr<PluginProgramPositionJob> prepareSafeRestartCover(
            const LoopManualConfirmation &confirmation,std::uint64_t revision,std::uint64_t target,bool park=false){
        if(!target || !loopSafeSpare_ || loopSafeAttempt_!=revision)return {};
        if(loopSafeSpareHistory_){
            if(park || !matchesVerifiedLoopSpare(confirmation.pass,confirmation.before))return {};
            const auto ceiling=safeRestartCoverTarget(linearCoverLead_);
            const bool track=ceiling>target && loopSafeSpare_->status().phase==PluginProgramPositionJob::Phase::Ready;
            if(track){
                // Let the ready native DSP offer the first committed boundary
                // it reaches. The original publication checks still apply.
                if(!loopSafeSpare_->extend(ceiling,std::nullopt,PluginProgramPositionJob::RestartCursor{
                    &renderedThrough_,prefix_,0,false,true}))return {};
            }else if(!loopSafeSpare_->extend(target))return {};
            loopSafeSpareHistory_.reset();
            loopSafeWarmAttempt_.reset();
            loopSafeAttempt_=UINT64_MAX;
            return std::move(loopSafeSpare_);
        }
        auto spare=loopSafeSpare_->take(generation_);
        if(!spare)return {};
        loopSafeSpare_.reset();
        loopSafeAttempt_=UINT64_MAX;
        return std::make_unique<PluginProgramPositionJob>(std::move(spare),target,
            generation_,worker_.empty(),manualHistory_.get(),confirmation.pass,confirmation.before,park);
    }
    std::uint64_t stagedSafeCoverTarget()const noexcept{
        return safeRestartCoverTarget(worker_.empty()?linearCoverPublishLead_:linearCoverLead_);
    }
    bool matchesStagedSafeCover(const LoopManualConfirmation &confirmation,std::uint64_t revision)const noexcept{
        const auto &staged=stagedSafeCover_;
        return staged.job && !staged.retiring && staged.revision==revision && staged.pass==confirmation.pass;
    }
    bool advanceStagedSafeCover(const LoopManualConfirmation &confirmation,std::uint64_t target){
        auto &staged=stagedSafeCover_;
        if(!target || confirmation.before<staged.before ||
           !staged.job->extend(target,confirmation.before))return false;
        staged.before=confirmation.before;
        staged.parked=false;
        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_SAFE_RESUME frame="<<target-prefix_
            <<" confirmedBefore="<<confirmation.before<<'\n';
        return true;
    }
    void stageSafeRestartCover(const LoopManualConfirmation &confirmation,std::uint64_t parkAt=0)noexcept{
        if(!manualHistory_->complete(confirmation.pass))return;
        try{
            const auto revision=spareRevision_.load(std::memory_order_acquire);
            if(stagedSafeCover_.job){
                if(!parkAt && stagedSafeCover_.parked && matchesStagedSafeCover(confirmation,revision))
                    advanceStagedSafeCover(confirmation,stagedSafeCoverTarget());
                return;
            }
            const auto target=parkAt?parkAt:stagedSafeCoverTarget();
            auto job=prepareSafeRestartCover(confirmation,revision,target,parkAt!=0);
            if(!job)return;
            if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_SAFE_STAGE replayFrame="<<target
                <<" confirmedBefore="<<confirmation.before<<" parked="<<(parkAt!=0)<<'\n';
            stagedSafeCover_={std::move(job),confirmation.pass,confirmation.before,revision,parkAt!=0};
        }catch(...){}
    }
    bool useVerifiedPrefixForSafeCover(std::unique_ptr<PreparedProgramPosition> &position,
                                      LoopManualConfirmation &confirmation,std::uint64_t trialTarget){
        auto &staged=stagedSafeCover_;
        if(!worker_.empty() || !staged.parked || !matchesStagedSafeCover(confirmation,
               spareRevision_.load(std::memory_order_acquire)))return false;
        const auto target=stagedSafeCoverTarget();
        if(target<=confirmation.before)return false;
        // The original trial is already verified through this frame. Keep
        // its processing state for the safe cover and let the parked job
        // test the remaining controls without delaying that cover.
        if(!restartCover_.job->resume(position,target,std::nullopt,confirmation.before))return false;
        if(!staged.job->extend(trialTarget,UINT64_MAX,std::nullopt,confirmation.before)){
            confirmation.pending=false;
            restartCover_.confirmedManualBefore=confirmation.before;
            return true;
        }
        std::swap(staged.job,restartCover_.job);
        staged.before=confirmation.before;
        staged.parked=false;
        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_REUSE_PREFIX frame="<<confirmation.before
            <<" target="<<target-prefix_<<std::endl;
        return true;
    }
    void catchUpStagedDirectCover(){
        auto &staged=stagedSafeCover_;
        if(!worker_.empty() || !restartCoverMayUseCommittedBoundary_ || staged.parked || staged.retiring)return;
        const auto target=safeRestartCoverTarget(0);
        const auto previous=staged.job->status().target;
        if(target>previous && staged.job->extend(target) && traceRestartTiming_)
            restartTrace_<<"PROGRAM_RESTART_COVER_STAGE_FOLLOW frame="<<target-prefix_<<'\n';
    }
    void serviceStagedSafeCover(){
        auto &staged=stagedSafeCover_;
        if(!staged.job)return;
        if(!loopManualConfirmation_.pending || staged.revision!=spareRevision_.load(std::memory_order_acquire)){
            staged.retiring=true;
            staged.job->cancel();
        }
        try{
            catchUpStagedDirectCover();
            staged.job->pump();
            const auto phase=staged.job->status().phase;
            if(phase==PluginProgramPositionJob::Phase::Replaying)return;
            if(!staged.retiring && phase==PluginProgramPositionJob::Phase::Ready)return;
        }catch(...){staged.job->cancel();return;}
        staged={};
    }
    bool startSafeRestartCover(const LoopManualConfirmation &confirmation,
                               std::optional<std::uint64_t> cleanSpareLead=std::nullopt)noexcept{
        if(!manualHistory_->complete(confirmation.pass) ||
           !canRunRestartCover(restart_.load(std::memory_order_acquire)))return false;
        try{
            const auto revision=spareRevision_.load(std::memory_order_acquire);
            auto &staged=stagedSafeCover_;
            const bool useStaged=matchesStagedSafeCover(confirmation,revision) &&
                (staged.parked?advanceStagedSafeCover(confirmation,stagedSafeCoverTarget()):
                    staged.before==confirmation.before);
            if(useStaged){
                catchUpStagedDirectCover();
                // A timeout can leave the rejected trial processing on its
                // worker. Reap it on a later owner tick without joining here.
                std::swap(staged.job,restartCover_.job);
                staged.retiring=true;
                if(staged.job)staged.job->cancel();
            }else{
                const auto lead=cleanSpareLead.value_or(std::max<std::uint64_t>(1024,std::uint64_t(bridge_)+512));
                auto job=prepareSafeRestartCover(confirmation,revision,safeRestartCoverTarget(lead));
                if(!job)return false;
                restartCover_.job=std::move(job);
            }
            restartCover_.confirmedManualBefore=confirmation.before;
            if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_SAFE_REPLAY frame="<<restartCover_.job->status().target-prefix_
                <<" confirmedBefore="<<confirmation.before<<" staged="<<useStaged<<'\n';
            return true;
        }catch(...){return false;}
    }
    static bool queuedTailPublicationCurrent(const LoopPlaybackPublication &publication)noexcept{
        const auto phase=publication.phase();
        return phase==LoopPlaybackPublication::Phase::Queued || phase==LoopPlaybackPublication::Phase::Applying ||
               phase==LoopPlaybackPublication::Phase::Adopted || publication.keepsOutgoingPlayback();
    }
    bool hasVerifiedQueuedTail(const LoopPlaybackPublication &publication)const noexcept{
        return restartCover_.phase.load(std::memory_order_acquire)==Phase::Active &&
            restartCoverQueuedTailView_.load(std::memory_order_acquire)==&publication &&
            queuedTailCoverageVerified_.load(std::memory_order_acquire) &&
            !restartCoverSelective_ && additionalRoutes_.empty() && latencyFrames() &&
            !restartCoverFault_.load(std::memory_order_acquire) && reservedWrapCoverCurrent();
    }
    bool canKeepCancelledOutgoing(const LoopPlaybackPublication &publication,std::uint64_t frame)const noexcept{
        return hasVerifiedQueuedTail(publication) && renderedRestartCover_ && wrapCoverMatchesOutgoing_ &&
            receiverSuspendedForRestart() && restartCover_.position->frame()==frame+prefix_;
    }
    bool reservedWrapCoverCurrent()const noexcept{
        if(!loopEnabled() || restartCoverWrapRevision_!=spareRevision_.load(std::memory_order_acquire) ||
           !manualHistory_->complete(restartCoverManualPass_))return false;
        const auto *tail=restartCoverQueuedTailView_.load(std::memory_order_acquire);
        if(tail && (!restartCoverOpening_ || queuedTailCoverageVerified_.load(std::memory_order_acquire)) &&
           !queuedTailPublicationCurrent(*tail))return false;
        const auto history=manualHistory_->published(restartCoverManualPass_);
        if(!restartCoverManualUntil_)return history.empty();
        return restartCover_.phase.load(std::memory_order_acquire)==Phase::Active ||
            history.entries().size()==restartCoverManualEntries_;
    }
    bool reserveOpeningRestartCover(std::uint64_t frame)noexcept{
        // A direct VST3 without a latency reserve can lose its entire output on reload.
        // Its warmed loop receiver can follow the opening without adding device latency.
        if(worker_.empty() && (descriptor_.kind!="vst3" || initialLatencyFloor_!=0))return false;
        if(offline_ || !loopEnabled() || !loopSafeSpare_ ||
           frame+prefix_!=plan_->loopStart)return false;
        const auto receivers=restartCoverReceiverCount(*plan_);
        if(!receivers || receivers>openingCoverReceiverKeys_.size())return false;
        const auto end=std::min(plan_->loopEnd,plan_->loopStart+std::uint64_t(rate_));
        if(end<=plan_->loopStart || end-plan_->loopStart<=latencyFrames())return false;

        // The stopped seek already prepared this receiver at the same frame.
        // Let it follow normal dispatch for a bounded opening window, without
        // a private catch-up job competing with a live preset preparation.
        serviceLoopSafeSpare();
        if(!loopSafeSpare_)return false;
        try{
            auto spare=loopSafeSpare_->take(generation_);
            if(!spare)return false;
            loopSafeSpare_.reset();
            validate(*spare,true);
            if(!supportsCoveredOutputs(*slots_[0].position,*spare)){
                loopSafeAttempt_=UINT64_MAX;
                return false;
            }
            const bool selective=receivers==openingCoverReceiverKeys_.size();
            if(selective){
                std::size_t i=0;
                for(const auto &receiver:plan_->pluginProgramReceivers)
                    if(receiver.channel==channel_)openingCoverReceiverKeys_[i++]=receiver.key;
                if(!spare->prepareRestartReceiverProof(openingCoverReceiverKeys_) ||
                   !slots_[0].position->prepareRestartReceiverProof(openingCoverReceiverKeys_)){
                    loopSafeAttempt_=UINT64_MAX;
                    return false;
                }
            }
            restartCover_.position=std::move(spare);
            restartCoverOpening_=true;
            restartCoverSelective_=selective;
            restartCoverReservedWrap_=true;
            restartCoverReplaysManual_=true;
            restartCoverManualPass_=manualHistory_->pass();
            restartCoverWrapRevision_=spareRevision_.load(std::memory_order_acquire);
            restartCoverManualUntil_=end;
            wrapCoverMatchesOutgoing_=false;
            openingCoverVerifiedReceivers_=0;
            openingCoverVerifiedAt_.store(UINT64_MAX,std::memory_order_relaxed);
            openingCoverAudibleAt_.store(UINT64_MAX,std::memory_order_relaxed);
            openingCoverBridgeFrom_.store(UINT64_MAX,std::memory_order_relaxed);
            openingCoverBridgeThrough_.store(0,std::memory_order_relaxed);
            reportedOpeningCoverBridgeThrough_=0;
            restartCover_.phase.store(Phase::Active,std::memory_order_release);
        }catch(...){
            loopSafeAttempt_=UINT64_MAX;
            return false;
        }
        if(traceRestartTiming_)try{
            restartTrace_<<"PROGRAM_RESTART_OPENING_COVER frame="<<frame<<" through="<<end-prefix_
                         <<" receivers="<<receivers<<'\n';
        }catch(...){}
        return true;
    }
    void reuseOpeningCoverForQueuedTail(const std::shared_ptr<LoopPlaybackPublication> &replacement)noexcept{
        if(worker_.empty() || restartCoverQueuedTail_ || restartCover_.phase.load(std::memory_order_acquire)!=Phase::Active ||
           !restartCoverOpening_ || restartCoverSelective_ || !reservedWrapCoverCurrent())return;
        const auto end=restartCoverManualUntil_;
        const auto window=std::uint64_t(rate_*.25);
        if(!end || end>=plan_->loopEnd || plan_->loopEnd-end>window)return;
        // The requested publication's tail meets the existing standby.
        // Pass its identity without stopping the DSP or making another worker.
        // The audio owner requires verified PCM at the old deadline.
        restartCoverQueuedTail_=replacement;
        restartCoverQueuedTailView_.store(replacement.get(),std::memory_order_release);
        if(traceRestartTiming_)try{
            restartTrace_<<"PROGRAM_RESTART_QUEUED_TAIL_COVER_REUSE frame="<<end-prefix_
                         <<" through="<<plan_->loopEnd-prefix_<<'\n';
        }catch(...){}
    }
    void reserveQueuedWrapCover(const std::shared_ptr<LoopPlaybackPublication> &replacement={})noexcept{
        if(!loopEnabled() || restart_.load(std::memory_order_acquire)!=Restart::None || !loopSafeSpare_ ||
           restartCover_.phase.load(std::memory_order_acquire)!=Phase::Empty)return;
        const auto receivers=restartCoverReceiverCount(*plan_);
        if(!receivers)return;
        const auto pass=manualHistory_->pass();
        if(!manualHistory_->complete(pass))return;
        const auto history=manualHistory_->published(pass);
        if(replacement?receivers!=1:!history.empty())return;
        const auto span=plan_->loopEnd-plan_->loopStart;
        // A selective standby must match the full outgoing mix before any
        // receiver suspends. Leave a proof window ahead of the isolated bridge.
        const auto verifyLead=std::uint64_t(bridge_)+(!worker_.empty() && receivers>1?1024:0);
        const auto overlap=std::min(span/3,std::clamp<std::uint64_t>(verifyLead,1280,4096));
        if(overlap<256 || plan_->loopEnd<=overlap+prefix_)return;
        const auto cursor=renderedThrough_.load(std::memory_order_acquire);
        const auto projectFrame=cursor+prefix_;
        const auto window=std::uint64_t(rate_*.25);
        const auto revision=spareRevision_.load(std::memory_order_acquire);
        const auto attempt=std::pair{pass,revision};
        auto target=plan_->loopEnd-overlap-prefix_;
        std::uint64_t until=0;
        bool queuedTail=false;
        if(replacement){
            // A queued replacement with a recent live gesture gets a bounded
            // shadow of the outgoing receiver. It can receive later gestures
            // at the normal audio dispatch frame while the old instance restarts.
            const auto last=history.empty()?0:history.entries().back().frame;
            if(!history.empty() && projectFrame<last)return;
            const bool recent=!history.empty() && projectFrame-last<window;
            queuedTail=!recent && !worker_.empty() && queuedTailCoverAttempt_!=attempt &&
                projectFrame>=plan_->loopStart+std::uint64_t(rate_) && projectFrame<plan_->loopEnd &&
                plan_->loopEnd-projectFrame<=window;
            if(queuedTail){
                // The queued preset gives us a reason to ready the outgoing
                // spare before the first gesture. Keep it only in this tail.
                until=plan_->loopEnd;
            }else{
                if(!recent)return;
                until=std::min(plan_->loopEnd,last+2*window);
            }
            target=std::min(target,cursor+std::max<std::uint64_t>(2048,std::uint64_t(bridge_)*2));
        }
        if(cursor>=target || target-cursor>window)return;
        if(queuedTail && target-cursor<linearCoverPublishLead_+widestCommittedSegment_.load(std::memory_order_relaxed))return;
        try{
            // This is a speculative replay. It cannot supply audible output
            // until its live overlap matches the outgoing receiver.
            auto job=prepareSafeRestartCover({pass,replacement?UINT64_MAX:0},revision,target+prefix_);
            if(!job)return;
            if(queuedTail){
                queuedTailCoverAttempt_=attempt;
                restartCoverQueuedTail_=replacement;
                restartCoverQueuedTailView_.store(replacement.get(),std::memory_order_release);
            }
            loopManualConfirmation_={pass,0};
            restartCover_.job=std::move(job);
            restartCover_.confirmedManualBefore=0;
            restartCoverMayUseCommittedBoundary_=true;
            restartCoverReplaysManual_=true;
            restartCoverManualPass_=pass;
            restartCoverSelective_=receivers>1;
            restartCoverManualUntil_=until;
            restartCoverManualEntries_=history.entries().size();
            restartCoverReservedWrap_=true;
            restartCoverWrapRevision_=revision;
            restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
            if(traceRestartTiming_ && queuedTail)
                restartTrace_<<"PROGRAM_RESTART_QUEUED_TAIL_COVER cursor="<<cursor<<" target="<<target
                             <<" through="<<until-prefix_<<'\n';
        }catch(...){}
    }
    bool beginWrapRestartCover() noexcept {
        if(!loopSafeSpare_ || restartCover_.phase.load(std::memory_order_acquire)!=Phase::Empty)return false;
        const auto pass=manualHistory_->pass();
        const auto confirmed=manualHistory_->confirmedBefore(pass);
        if(!manualHistory_->complete(pass) || manualHistory_->hasUnconfirmed(confirmed))return false;
        const LoopManualConfirmation confirmation{pass,confirmed};
        loopManualConfirmation_=confirmation;
        if(!startSafeRestartCover(confirmation)){
            const auto cursor=renderedThrough_.load(std::memory_order_acquire);
            if(!latencyFrames() || cursor>=plan_->loopEnd-prefix_)return false;
            try{
                const auto revision=spareRevision_.load(std::memory_order_acquire);
                const auto lead=linearCoverPublishLead_+widestCommittedSegment_.load(std::memory_order_relaxed);
                const auto early=worker_.empty()?0:safeRestartCoverTarget(lead);
                // An isolated receiver can exhaust a reply just before the
                // wrap. Aim for one healthy segment of overlap when there
                // is time; otherwise prepare only the post-wrap drain.
                auto job=prepareSafeRestartCover(confirmation,revision,early?early:plan_->loopEnd);
                if(!job)return false;
                restartCover_.job=std::move(job);
                restartCover_.confirmedManualBefore=confirmed;
                restartCoverMayUseCommittedBoundary_=early!=0;
            }catch(...){return false;}
        }
        restartCoverReplaysManual_=true;
        restartCoverManualPass_=pass;
        restartCoverSelective_=restartCoverReceiverCount(*plan_)>1;
        restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
        return true;
    }
    void useLinearSpare(std::uint64_t cursor,std::uint64_t replacement){
        if(replacement<=cursor || !linearSpare_ || !manualHistory_->complete() ||
           linearSpareAttempt_!=spareRevision_.load(std::memory_order_acquire) ||
           restartCover_.phase.load(std::memory_order_acquire)!=Phase::Empty)return;
        // Join any finished opening replay before extending it. If the GUI
        // has not ticked since seek, this starts catch-up before the formal
        // replacement performs any cold SDK initialization.
        linearSpare_->pump();
        const auto status=linearSpare_->status();
        if(status.phase==PluginProgramPositionJob::Phase::Ready)
            confirmedManualBefore_=std::max(confirmedManualBefore_,status.frame);
        // A control without an authored lane may itself request a restart.
        // Promote only a spare whose speculative control history was verified.
        if(manualHistory_->hasUnconfirmed(confirmedManualBefore_))return;
        // For short opening histories, a direct spare still catching up can
        // target the next segment. An aligned spare can publish immediately.
        const auto live=cursor+linearSparePrefix_;
        const bool shortCatchUp=live<std::uint64_t(rate_) && status.frame<live;
        // Short event splits must not reduce the lead for a wider audio block.
        const auto committed=widestCommittedSegment_.load(std::memory_order_relaxed);
        const auto directLead=committed ? std::max(128u,committed) : linearCoverPublishLead_;
        const auto lead=worker_.empty()?(shortCatchUp?directLead:0):linearCoverLead_;
        if(replacement-cursor<=lead)return;
        const auto preparedTarget=live+lead;
        if((status.target==preparedTarget && (status.phase==PluginProgramPositionJob::Phase::Ready ||
                                              status.phase==PluginProgramPositionJob::Phase::Replaying)) ||
           linearSpare_->extend(preparedTarget)){
            if(traceRestartTiming_)
                restartTrace_<<"PROGRAM_RESTART_COVER_BEGIN committed="<<cursor<<" replayFrame="<<status.frame
                             <<" target="<<preparedTarget-linearSparePrefix_<<std::endl;
            restartCover_.job=std::move(linearSpare_);
            restartCoverReplaysManual_=true;
            restartCoverManualPass_=manualHistory_->pass();
            restartCoverSelective_=restartCoverReceiverCount(*plan_)>1;
            restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
        }
    }
    bool serviceLinearSpare(bool mayStart,bool advance,bool beforePlayback=false){
        const auto revision=spareRevision_.load(std::memory_order_acquire);
        const auto cursor=renderedThrough_.load(std::memory_order_acquire);
        if(linearSpare_){
            if(revision!=linearSpareAttempt_ || !manualHistory_->complete() || loopEnabled() || updating_ ||
               failed_ || restart_.load(std::memory_order_acquire)!=Restart::None){
                linearSpare_.reset();
                return false;
            }
            try{
                linearSpare_->pump();
                const auto status=linearSpare_->status();
                if(status.phase==PluginProgramPositionJob::Phase::Ready)
                    confirmedManualBefore_=std::max(confirmedManualBefore_,status.frame);
                if(status.phase==PluginProgramPositionJob::Phase::Replaying ||
                   status.phase==PluginProgramPositionJob::Phase::Ready){
                    // Follow completed project time in batches. There is no
                    // additional plugin processing on the audio callback.
                    const auto end=std::min(cursor+linearSparePrefix_,linearSpareEnd_);
                    if(advance && end>status.target && end-status.target>=std::uint64_t(rate_*.125))
                        linearSpare_->extend(end);
                    return true;
                }
            }catch(...){}
            linearSpare_.reset();
            return false;
        }
        if(!mayStart || offline_ || loopEnabled() || failed_ || updating_ || !manualHistory_->complete() ||
           restart_.load(std::memory_order_acquire)!=Restart::None ||
           (!beforePlayback && !renderedAny_.load(std::memory_order_acquire)) ||
           cursor==linearSpareStoppedAt_.load(std::memory_order_acquire) ||
           revision==linearSpareAttempt_ || !handoffGate_.tryControlVisit())return false;
        ControlVisit visit{handoffGate_};
        if(!running_ || cursor+prefix_>=plan_->length)return false;
        linearSpareAttempt_=revision;
        const auto &active=slots_[current_.load(std::memory_order_acquire)];
        if(active.phase.load(std::memory_order_acquire)!=Phase::Active || !active.position ||
           active.position->instrument().processingSuspendedForRestart() ||
           !canPrepareRestartCover(*plan_,descriptor_))return false;
        try{
            const auto plan=plan_;const auto descriptor=descriptor_;const auto reads=replayReads_;
            const auto generation=generation_;const auto latency=preparedLatencyBudget();
            linearSparePrefix_=prefix_;linearSpareEnd_=plan->length;
            // Module creation can run vendor code on the control owner. No
            // score or audio handoff waits behind that call.
            visit.release();
            std::optional<PluginProgramPositionJob::RestartCursor> replayCursor;
            if(worker_.empty() && descriptor.kind=="vst3")
                replayCursor.emplace(&renderedThrough_,linearSparePrefix_,0,false,true);
            linearSpare_=std::make_unique<PluginProgramPositionJob>(plan,channel_,descriptor,root_,rate_,
                cursor+linearSparePrefix_,generation,worker_,bridge_,std::stop_token{},false,false,&presets_,reads,latency,
                nullptr,false,true,std::function<std::uint64_t(std::uint64_t)>{},replayCursor,0u,manualHistory_.get());
        }catch(...){return false;}
        return true;
    }
    void serviceRestartCover(){
        const auto phase=restartCover_.phase.load(std::memory_order_acquire);
        if(phase==Phase::Retired){clearRestartCover();return;}
        if(phase==Phase::Empty)return;
        // Once published, only the audio owner can retire this position or
        // return a position that was never processed after publication.
        if(phase!=Phase::Preparing && phase!=Phase::Missed){
            try{
                auto &instrument=restartCover_.position->instrument();
                instrument.mainThreadTick();
                if(instrument.takeRestartRequest())restartCoverFault_.fetch_or(CoverRestartNotice,std::memory_order_release);
            }catch(...){restartCoverFault_.fetch_or(CoverFailed,std::memory_order_release);}
            return;
        }
        const bool reserved=restartCoverReservedWrap_ && reservedWrapCoverCurrent();
        if(restartCoverFault_.load(std::memory_order_acquire) ||
           (restartCoverReservedWrap_ && !reserved) ||
           (restartCoverReplaysManual_ && !manualHistory_->complete(restartCoverManualPass_)) ||
           (!reserved && !canRunRestartCover(restart_.load(std::memory_order_acquire)))){
            clearRestartCover();
            return;
        }
        try{
            auto &job=*restartCover_.job;
            std::unique_ptr<PreparedProgramPosition> ready;
            if(phase==Phase::Missed){
                ready=std::move(restartCover_.position);
                if(traceRestartTiming_)
                    restartTrace_<<"PROGRAM_RESTART_COVER_MISSED frame="<<restartCoverFrame_.load(std::memory_order_relaxed)<<'\n';
            }
            else{
                auto &confirmation=loopManualConfirmation_;
                // A failed speculative receiver may still be in the SDK stop
                // callback. Adopt the separate verified replay without pumping it.
                if(confirmation.pending && job.replayRestartDetected() &&
                   matchesStagedSafeCover(confirmation,spareRevision_.load(std::memory_order_acquire)) &&
                   startSafeRestartCover(confirmation)){
                    confirmation.pending=false;
                    confirmation.probe=0;
                    if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_PROBE_REJECT_DSP\n";
                    serviceRestartCover();
                    return;
                }
                job.pump();
                const auto status=job.status();
                if(status.phase==PluginProgramPositionJob::Phase::Replaying){
                    // A rejected short trial may still be closing its DSP
                    // session. The verified spare is independent of that job.
                    if(worker_.empty() && confirmation.pending &&
                       !status.error.empty() && matchesStagedSafeCover(confirmation,
                           spareRevision_.load(std::memory_order_acquire)) && startSafeRestartCover(confirmation)){
                        confirmation.pending=false;
                        confirmation.probe=0;
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_PROBE_REJECT_EARLY\n";
                        serviceRestartCover();
                    }
                    return;
                }
                ready=job.take(generation_);
                if(traceRestartTiming_ && !ready && !confirmation.pending)
                    restartTrace_<<"PROGRAM_RESTART_COVER_UNAVAILABLE "<<status.error<<'\n';
                if(confirmation.pending){
                    if(const auto probe=std::exchange(confirmation.probe,0);probe){
                        // A short probe can reject the remaining controls.
                        // A successful probe must continue with the same DSP
                        // and bridge state through the original verification target.
                        if(ready && ready->frame()==probe && manualHistory_->complete(confirmation.pass) &&
                           job.resume(ready,confirmation.target))return;
                        ready.reset();
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_PROBE_REJECT frame="
                            <<probe-prefix_<<'\n';
                    }
                    // Only a complete private replay, including its final
                    // SDK notification check, can authorize these controls.
                    bool confirmed=false;
                    try{confirmed=ready && manualHistory_->complete(confirmation.pass) && ready->confirmReplayControls();}
                    catch(...){/* An unavailable verifier authorizes no controls. */}
                    if(confirmed && confirmation.checkpoint && ready->frame()==confirmation.checkpoint){
                        confirmation.before=confirmation.checkpoint;
                        confirmation.checkpoint=0;
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_PREFIX frame="<<confirmation.before<<'\n';
                        // The direct processor wakes the control owner after
                        // the first block of the unverified group. It can
                        // keep replaying when no restart is reported.
                        const auto remaining=confirmation.target-confirmation.before;
                        const auto target=!worker_.empty() && remaining>256
                            ?confirmation.before+256:confirmation.target;
                        const auto directProbe=worker_.empty()?std::optional{confirmation.before}:std::nullopt;
                        if(useVerifiedPrefixForSafeCover(ready,confirmation,target))return;
                        if(job.resume(ready,target,directProbe)){
                            if(target!=confirmation.target)confirmation.probe=target;
                            stageSafeRestartCover(confirmation);
                            return;
                        }
                        confirmed=false;
                    }
                    confirmation.pending=false;
                    if(confirmed && !confirmation.checkpoint){
                        confirmation.before=ready->frame();
                        restartCover_.confirmedManualBefore=confirmation.before;
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_CONFIRM frame="<<confirmation.before<<'\n';
                    }else{
                        if(traceRestartTiming_)restartTrace_<<"PROGRAM_RESTART_COVER_REJECT "<<
                            (ready?"The replay worker did not confirm stable controls":status.error)<<'\n';
                        if(startSafeRestartCover(confirmation)){
                            // The staged result may already be ready and its
                            // completion notification already handled.
                            serviceRestartCover();
                            return;
                        }
                        ready.reset();
                    }
                }
            }
            if(ready && ready->frame()>=prefix_){
                const auto frame=ready->frame()-prefix_;
                const auto cursor=renderedThrough_.load(std::memory_order_acquire);
                const auto transition=restart_.load(std::memory_order_acquire);
                const auto replacement=reserved?plan_->loopEnd-prefix_:restartCoverStop(transition);
                const bool direct=worker_.empty();
                const auto lead=direct?0:linearCoverPublishLead_;
                // This verified spare can publish at the exact end of the
                // committed segment. The audio owner still checks the boundary.
                const bool atCommittedBoundary=restartCoverMayUseCommittedBoundary_ && frame==cursor;
                const bool atWrap=(reserved || transition==Restart::AtLoop) && frame==replacement;
                const bool wrapCatchUp=reserved || (transition==Restart::AtLoop && restartCoverMayUseCommittedBoundary_);
                if(phase!=Phase::Missed && frame>=cursor &&
                   (atWrap || ((wrapCatchUp || atCommittedBoundary || frame-cursor>=lead) && frame<replacement))){
                    validate(*ready,true);
                    restartCover_.position=std::move(ready);
                    restartCoverAwaitingBoundary_=atCommittedBoundary;
                    // Keep the consumed job until adoption. A missed boundary
                    // can resume this same DSP and isolated bridge history.
                    restartCoverFrame_.store(frame,std::memory_order_relaxed);
                    restartCover_.phase.store(Phase::Ready,std::memory_order_release);
                    if(traceRestartTiming_)
                        restartTrace_<<"PROGRAM_RESTART_COVER_READY frame="<<frame<<" cursor="<<cursor<<'\n';
                    return;
                }
                // If replay finished too late to publish, keep its already
                // rendered DSP and bridge state and advance to the next safe point.
                const auto retryLead=direct?linearCoverPublishLead_:linearCoverLead_;
                if(frame<replacement && replacement>cursor && (wrapCatchUp || replacement-cursor>retryLead)){
                    auto next=wrapCatchUp?replacement:cursor+retryLead;
                    if(reserved && restartCoverManualUntil_){
                        // This short-lived mirror needs a healthy overlap near
                        // the cursor. Preparing it at the wrap is too late.
                        const auto near=cursor+std::max<std::uint64_t>(1024,bridge_);
                        next=transition==Restart::None && near<replacement &&
                            near+prefix_<restartCoverManualUntil_?near:0;
                    }
                    if(next && job.resume(ready,next+prefix_)){
                        restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
                        if(traceRestartTiming_)
                            restartTrace_<<"PROGRAM_RESTART_COVER_ADVANCE frame="<<frame<<" next="<<next<<'\n';
                        return;
                    }
                }
            }
        }catch(...){}
        clearRestartCover();
    }
    void mainThreadTick()override{serviceMainThread(nullptr);}
    void serviceMainThread(PluginWorkerAudioClient::Standby *standby,
                           const std::shared_ptr<LoopPlaybackPublication> &loopReplacement={},bool reserveUnchangedWrap=false){
        control();
        syncLoopTransport();
        serviceLoopSafeSpare();
        serviceWarmLoopTrial();
        if(reserveUnchangedWrap)reserveQueuedWrapCover();
        else if(loopReplacement && loopReplacement->phase()==LoopPlaybackPublication::Phase::Queued){
            reuseOpeningCoverForQueuedTail(loopReplacement);
            reserveQueuedWrapCover(loopReplacement);
        }
        serviceRestartCover();
        serviceStagedSafeCover();
        for(auto &tail:recordingTails_){
            const auto phase=tail.phase.load(std::memory_order_acquire);
            if(phase==Phase::Active)tail.position->instrument().mainThreadTick();
            if(phase==Phase::Retired){
                tail.position->stopProcessing();
                tail.position.reset();
                tail.phase.store(Phase::Empty,std::memory_order_release);
            }
        }
        const bool trace=std::getenv("CENTWEAVE_TRACE_LOOP_PREPARATION")!=nullptr;
        const bool traceLoopRestart=trace || std::getenv("CENTWEAVE_TRACE_LOOP_RESTART")!=nullptr;
        if(serviceWarmLoopRestart(standby))return;
        auto restarting=restart_.load(std::memory_order_acquire);
        if(restartMayContinueOutgoing_ && isLinearRestart(restarting)){
            serviceDeferredRestartOutgoing();
            restarting=restart_.load(std::memory_order_acquire);
        }
        if(restarting!=Restart::PreparingLinear)deferredLoopRestart_.reset();
        if((restarting==Restart::Rebuild || restarting==Restart::WaitForWrap) && restartSlot_!=SIZE_MAX){
            auto &candidate=slots_[restartSlot_];
            if(candidate.job)candidate.job->cancel();
            return;
        }
        if(restarting==Restart::RetryLinear){
            auto &candidate=slots_[restartSlot_];
            const auto deadline=restartDeadline_.load(std::memory_order_relaxed);
            const auto cursor=renderedThrough_.load(std::memory_order_acquire);
            auto retry=Restart::RetryLinear;
            if(cursor>=deadline){
                restart_.compare_exchange_strong(retry,linearRestartFailure());
                return;
            }
            // A candidate that finished before this control visit may already
            // be at an upcoming sample. Publish that exact position directly.
            if(candidate.position){
                const auto prepared=candidate.position->frame()-prefix_;
                if(prepared>cursor && prepared<=deadline && (prepared-cursor>256 || prepared==deadline)){
                    restartFrame_.store(prepared,std::memory_order_relaxed);
                    restartRetried_.store(prepared==deadline,std::memory_order_relaxed);
                    candidate.phase.store(Phase::Ready,std::memory_order_release);
                    restart_.compare_exchange_strong(retry,Restart::AtFrame,std::memory_order_release);
                    return;
                }
            }
            const auto ordinary=restartOrdinaryFrame_;
            restartOrdinaryFrame_=0;
            const bool useOrdinary=ordinary>cursor && (!candidate.position || ordinary+prefix_>candidate.position->frame());
            try{
                // Give a replay that reached its previous target one shorter retry.
                // Slower replays keep the full lead and all retries share the deadline.
                const auto previous=restartFrame_.load(std::memory_order_relaxed);
                const bool shortRetry=!useOrdinary && !worker_.empty() && !restartUsedShortRetry_ && candidate.job &&
                                      candidate.job->status().frame>=previous+prefix_;
                const auto lead=shortRetry?std::max(std::uint64_t(rate_*.016),std::uint64_t(bridge_)):
                                           std::max(std::uint64_t(rate_*.06),std::uint64_t(bridge_)*4);
                const auto target=useOrdinary?ordinary:cursor+std::min(lead,deadline-cursor);
                if(trace && useOrdinary)
                    restartTrace_<<"PROGRAM_RESTART_RETRY ordinaryFrame="<<target<<'\n';
                candidate.phase.store(Phase::Preparing,std::memory_order_release);
                restartFrame_.store(target,std::memory_order_relaxed);
                restartRetried_.store(target==deadline,std::memory_order_relaxed);
                if(!restart_.compare_exchange_strong(retry,Restart::PreparingLinear,std::memory_order_release))return;
                restartUsedShortRetry_|=shortRetry;
                if(traceRestartTiming_)++restartRetries_;
                if(!candidate.job || !(candidate.position?candidate.job->resume(candidate.position,target+prefix_):
                                                          candidate.job->extend(target+prefix_)))
                    throw std::runtime_error("Could not extend plugin restart replay");
            }catch(const std::exception &error){
                if(trace)restartTrace_<<"PROGRAM_RESTART_EXTEND failed: "<<error.what()<<'\n';
                candidate.phase=Phase::Retired;abandonLinearRestart();return;
            }catch(...){candidate.phase=Phase::Retired;abandonLinearRestart();return;}
            // Give the continued replay a control visit immediately, even
            // when the UI is about to block on rendering or event polling.
            restarting=restart_.load(std::memory_order_acquire);
            if(restarting!=Restart::PreparingLinear)return;
        }
        if(restarting==Restart::PreparingLinear){
            auto &candidate=slots_[restartSlot_];
            if(deferredLoopRestart_){
                const auto phase=restartCover_.phase.load(std::memory_order_acquire);
                // Give the audio owner a chance to claim an exact boundary
                // before starting the synchronous SDK construction.
                const bool waitingOnCover=phase==Phase::Preparing || phase==Phase::Missed ||
                    (phase==Phase::Ready && restartCoverAwaitingBoundary_);
                if(waitingOnCover &&
                   renderedThrough_.load(std::memory_order_acquire)<deferredLoopRestart_->coverDeadline)return;
                if(!handoffGate_.tryControlVisit())return;
                ControlVisit visit{handoffGate_};
                if(restart_.load(std::memory_order_acquire)!=Restart::PreparingLinear)return;
                const auto preparation=*std::exchange(deferredLoopRestart_,std::nullopt);
                if(traceRestartTiming_ && waitingOnCover)
                    restartTrace_<<"PROGRAM_RESTART_COVER_CONSTRUCTION_DEADLINE cursor="
                        <<renderedThrough_.load(std::memory_order_acquire)<<" deadline="<<preparation.coverDeadline
                        <<" confirmedBefore="<<loopManualConfirmation_.before<<" pending="<<loopManualConfirmation_.pending<<'\n';
                if(!constructLinearRestart(candidate,preparation,standby,visit,trace) ||
                   restart_.load(std::memory_order_acquire)!=Restart::PreparingLinear)return;
            }
            serviceLinearRestart(candidate,trace);
            if(restartLinearInLoop_ && !loopSafeSpare_ &&
               restartCover_.phase.load(std::memory_order_acquire)==Phase::Active && handoffGate_.tryControlVisit()){
                ControlVisit visit{handoffGate_};
                beginLoopSafeSpare(&visit);
            }
            return;
        }
        if(restarting==Restart::AtLoop){
            if(!handoffGate_.tryControlVisit())return;
            ControlVisit visit{handoffGate_};
            if(restart_.load(std::memory_order_acquire)!=Restart::AtLoop)return;
            auto index=loopRestartSlot_.load(std::memory_order_acquire);
            if(restartMayContinueOutgoing_ && !tickDeferredRestartOutgoing()){
                if(index<slots_.size() && slots_[index].job)slots_[index].job->cancel();
                restart_.store(Restart::Rebuild,std::memory_order_release);
                return;
            }
            if(index>=slots_.size())return;
            if(slots_[index].phase.load(std::memory_order_acquire)==Phase::Ready){
                // Keep the old fallback until the preferred receiver can
                // cover the first wrap. Now use the remaining pre-wrap time
                // to prepare the *next* wrap with the same physical outputs.
                // Never wait for this replay or change the preferred index.
                if(descriptor_.kind!="vst3" || updating_)return;
                const auto &layout=*slots_[index].position;
                for(std::size_t i=0;i<slots_.size();++i){
                    if(i==index)continue;
                    auto &spare=slots_[i];
                    auto phase=spare.phase.load(std::memory_order_acquire);
                    if(phase==Phase::Ready){
                        if(spare.position->matchesVst3OutputLayout(layout))return;
                        if(!spare.phase.compare_exchange_strong(phase,Phase::Preparing,std::memory_order_acq_rel))return;
                        spare.replaceCancelledRefill=false;
                    }else if(phase!=Phase::Preparing)continue;
                    index=i;
                    break;
                }
            }
            auto &candidate=slots_[index];
            if(candidate.phase.load(std::memory_order_acquire)!=Phase::Preparing)return;
            // Only the control owner can access this candidate until Ready
            // is published. Let the prewarmed spare cover an intervening wrap.
            const auto coverPhase=restartCover_.phase.load(std::memory_order_acquire);
            if((!candidate.job || candidate.replaceCancelledRefill) &&
               (coverPhase==Phase::Preparing || coverPhase==Phase::Missed))return;
            visit.release();
            try{
                if(!candidate.job){
                    constructPriorityLoopReplay(candidate,standby);
                    return;
                }
                candidate.job->pump();
                if(candidate.job->status().phase==PluginProgramPositionJob::Phase::Replaying)return;
                if(restartCancelledRefill(candidate,standby,visit))return;
                auto position=candidate.job->take(generation_);
                if(!position){
                    const auto state=candidate.job->status();
                    throw std::runtime_error(state.error.empty()?"Plugin restart loop position could not be prepared":state.error);
                }
                validate(*position,true);
                candidate.job.reset();candidate.position=std::move(position);
                candidate.phase.store(Phase::Ready,std::memory_order_release);
                if(traceLoopRestart)std::cerr<<"LOOP_RESTART_READY channel="<<channel_<<" slot="<<index
                                  <<" frame="<<renderedThrough_.load(std::memory_order_acquire)<<'\n';
            }catch(const std::exception &error){
                if(traceLoopRestart)std::cerr<<"LOOP_RESTART_FAILED channel="<<channel_<<" slot="<<index
                                  <<" reason="<<error.what()<<'\n';
                discardPriorityLoopReplay(candidate);
            }catch(...){discardPriorityLoopReplay(candidate);}
            return;
        }
        if(restarting!=Restart::None)return;
        if(failed_ || !running_){if(trace && failed_)for(unsigned i=0;i<slots_.size();++i){const auto &s=slots_[i];std::cerr<<"LOOP_PREP_FAILED channel="<<channel_<<" slot="<<i<<" phase="<<int(s.phase.load(std::memory_order_acquire));if(s.job){const auto status=s.job->status();std::cerr<<" job="<<int(status.phase)<<" frame="<<status.frame<<" target="<<status.target;}std::cerr<<'\n';}return;}
        auto timed=[&](const char *stage,auto &&operation){if(!trace){operation();return;}const auto start=std::chrono::steady_clock::now();operation();std::cerr<<"LOOP_PREP channel="<<channel_<<" stage="<<stage<<" milliseconds="<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()<<'\n';};
        if(!handoffGate_.tryControlVisit())return;
        ControlVisit visit{handoffGate_};
        auto pump=[&](Slot &s){
            if(!s.job){
                // The loop used the warm fallback while construction was
                // deferred. Keep preparing the preferred slot for the next wrap.
                visit.release();
                try{constructPriorityLoopReplay(s,standby);}
                catch(...){discardPriorityLoopReplay(s);}
                return;
            }
            s.job->pump();const auto state=s.job->status();
            if(state.phase==PluginProgramPositionJob::Phase::Replaying || restartCancelledRefill(s,standby,visit))return;
            if(state.phase==PluginProgramPositionJob::Phase::Ready){auto p=s.job->take(generation_);if(!p)throw std::runtime_error("Program loop preparation expired");validate(*p,true);s.position=std::move(p);s.job.reset();s.phase.store(Phase::Ready,std::memory_order_release);}
            else throw std::runtime_error(state.error.empty()?"Program loop preparation failed":state.error);
        };
        try{
            // Publish completed replay before any cold SDK creation/destruction
            // can occupy the control owner. Slot index must not set priority.
            for(auto &s:slots_){const auto phase=s.phase.load(std::memory_order_acquire);
                if(phase==Phase::Preparing){
                    // A note-plan transaction owns a fixed slot/patch set.
                    // Service its replay callbacks but do not add a newly Ready
                    // slot until that transaction is adopted or rejected.
                    if(updating_){if(s.job)s.job->pump();}else pump(s);
                    if(!visit.held)return;
                }
                else if(phase==Phase::Active || phase==Phase::Ready || phase==Phase::Draining){
                    if(phase==Phase::Active)s.job.reset(); // An adopted restart no longer needs its replay job.
                    auto &p=s.position->instrument();p.mainThreadTick();
                    // Keep the request on the outgoing receiver when an
                    // already queued replacement can finish the old pass.
                    // Undo can explicitly keep the installed old pass.
                    // Other cancellations or a failed cover restore normal service.
                    const bool replacementQueued=phase==Phase::Active && loopReplacement &&
                        loopReplacement->phase()==LoopPlaybackPublication::Phase::Queued;
                    const auto *tail=phase==Phase::Active?
                        restartCoverQueuedTailView_.load(std::memory_order_acquire):nullptr;
                    const bool coverRestart=(replacementQueued && hasVerifiedQueuedTail(*loopReplacement)) ||
                        (tail && tail->keepsOutgoingPlayback() && hasVerifiedQueuedTail(*tail));
                    if(phase==Phase::Active)
                        queuedTailRestartDeferred_.store(coverRestart && p.processingSuspendedForRestart(),
                                                         std::memory_order_release);
                    const bool deferRestart=coverRestart ||
                        (replacementQueued && s.position->canRenderDeferredClapRestart());
                    if(!deferRestart && p.takeRestartRequest()){
                        auto ready=Phase::Ready;
                        // The audio owner may already have claimed this spare.
                        // Only retire it here if the claim has not happened.
                        if(phase==Phase::Ready && s.phase.compare_exchange_strong(ready,Phase::Retired,std::memory_order_acq_rel))
                        {
                            auto retired=std::size_t(&s-slots_.data());
                            loopRestartSlot_.compare_exchange_strong(retired,SIZE_MAX,std::memory_order_acq_rel);
                            continue;
                        }
                        if(phase==Phase::Draining){
                            outgoingError_.store(true,std::memory_order_release);
                            continue;
                        }
                        const bool looping=loopEnabled();
                        const auto fallback=std::find_if(slots_.begin(),slots_.end(),[](const Slot &slot){
                            return slot.phase.load(std::memory_order_acquire)==Phase::Ready;
                        });
                        const bool hardLoopRestart=looping && fallback!=slots_.end() &&
                            s.position->instrument().processingSuspendedForRestart();
                        if((!looping || hardLoopRestart) && !updating_ && !offline_){
                            const auto at=renderedThrough_.load(std::memory_order_acquire);
                            // Early positions have little history to replay.
                            // Reserve the full window once the history grows.
                            const auto minimum=std::uint64_t(rate_*.04);
                            const auto maximum=std::uint64_t(rate_*.25);
                            const auto historyAllowance=std::min(maximum-minimum,(at+prefix_)/8);
                            const auto bridgeLead=std::uint64_t(bridge_)*4;
                            const auto ordinaryLead=std::min(maximum,std::max(minimum+historyAllowance,bridgeLead));
                            // A spare removes process creation from the first attempt.
                            // The spare can replay without real-time pacing, including the audio
                            // already queued for its bridge. Budget two bridge latencies and
                            // one replay block, retaining the 64 ms floor for the early attempt.
                            const bool hasStandby=!worker_.empty() && standby && standby->available();
                            const auto standbyBridgeLead=std::min(bridgeLead,std::max(
                                std::uint64_t(rate_*.064),std::uint64_t(bridge_)*2+256));
                            const auto lead=hasStandby?std::min(maximum,
                                std::max(std::uint64_t(rate_*.025)+historyAllowance,standbyBridgeLead)):ordinaryLead;
                            const auto drainGuard=std::uint64_t(latencyFrames())+restartFadeFrames_+512;
                            const auto limit=hardLoopRestart && plan_->loopEnd>drainGuard
                                ? plan_->loopEnd-drainGuard
                                : hardLoopRestart?0:plan_->length;
                            const auto end=limit>prefix_?limit-prefix_:0;
                            if(at<end && end-at>1 && (!hardLoopRestart || end-at>=maximum)){
                                const auto available=end-at-1;
                                const auto ordinary=at+std::min(ordinaryLead,available);
                                const auto replayBudget=std::clamp((at+prefix_)/24,maximum,std::uint64_t(rate_));
                                const auto deadline=at+std::min(replayBudget,available);
                                // For long history, replay until it overtakes the live cursor.
                                // An expired intermediate target can stop replay and require
                                // another control visit before it can advance.
                                const bool followReplay=deadline-at>maximum;
                                const auto target=followReplay?deadline:at+std::min(lead,available);
                                const auto manualPass=manualHistory_->pass();
                                const auto confirmedBefore=hardLoopRestart?manualHistory_->confirmedBefore(manualPass):confirmedManualBefore_;
                                // A new layout may need the slot being refilled. Keep
                                // its separate wrap fallback and use the verified spare.
                                const bool warmDirectSpare=matchesVerifiedLoopSpare(manualPass,confirmedBefore);
                                const bool verifiedSpare=hardLoopRestart && confirmedBefore && loopSafeSpare_ &&
                                    loopSafeAttempt_==spareRevision_.load(std::memory_order_acquire) &&
                                    (warmDirectSpare || (!loopSafeSpareHistory_ &&
                                        loopSafeSpare_->status().phase==PluginProgramPositionJob::Phase::Ready)) &&
                                    restartCover_.phase.load(std::memory_order_acquire)==Phase::Empty;
                                const bool warmTrial=verifiedSpare && warmDirectSpare &&
                                    matchesWarmLoopTrial({manualPass,confirmedBefore});
                                auto slot=warmTrial?slots_.begin()+warmLoopTrial_.borrowedSlot:slots_.end();
                                if(slot==slots_.end() || slot->phase.load(std::memory_order_acquire)!=Phase::Empty)
                                    slot=std::find_if(slots_.begin(),slots_.end(),[&](const Slot &candidate){
                                        const auto phase=candidate.phase.load(std::memory_order_acquire);
                                        if(hardLoopRestart && &candidate==&*fallback)return false;
                                        return phase==Phase::Empty || phase==Phase::Retired || phase==Phase::Ready ||
                                            (verifiedSpare && phase==Phase::Preparing);
                                    });
                                if(slot!=slots_.end()){
                                    restartSlot_=std::size_t(slot-slots_.begin());
                                    auto &candidate=*slot;
                                    const bool reusableSpare=candidate.phase.load(std::memory_order_acquire)==Phase::Ready;
                                    candidate.replaceCancelledRefill=false;
                                    candidate.replaysManual=false;
                                    candidate.warmRestartPublication.reset();
                                    candidate.phase.store(Phase::Preparing,std::memory_order_release);
                                    restartDeadline_.store(deadline,std::memory_order_relaxed);
                                    restartOrdinaryFrame_=target<ordinary?ordinary:0;
                                    restartUsedShortRetry_=false;
                                    if(trace && restartOrdinaryFrame_)
                                        restartTrace_<<"PROGRAM_RESTART_WINDOW earlyFrame="<<target<<" ordinaryFrame="<<ordinary<<'\n';
                                    restartRetried_.store(false,std::memory_order_relaxed);
                                    restartFrame_.store(target,std::memory_order_relaxed);
                                    restartMayContinueOutgoing_=s.position->canRenderDeferredClapRestart();
                                    restartLinearInLoop_=hardLoopRestart;
                                    restart_.store(Restart::PreparingLinear,std::memory_order_release);
                                    if(traceRestartTiming_){restartStarted_=RestartClock::now();restartRetries_=0;}
                                    try{
                                        const auto playbackPlan=plan_;
                                        const auto positionPrefix=prefix_;
                                        const auto positionGeneration=generation_;
                                        std::optional<Channel> descriptor;
                                        const bool hasManualHistory=s.position->hasManualHistory();
                                        const bool completeLoopHistory=hardLoopRestart && manualHistory_->complete(manualPass);
                                        if(hardLoopRestart){
                                            loopManualConfirmation_={manualPass,confirmedBefore};
                                            descriptor=descriptor_;
                                            if(traceRestartTiming_)
                                                restartTrace_<<"PROGRAM_RESTART_COVER_INPUT cursor="<<at<<" target="<<target
                                                    <<" reusable="<<reusableSpare<<" confirmedBefore="<<confirmedBefore
                                                    <<" complete="<<completeLoopHistory<<" hasSafeSpare="<<bool(loopSafeSpare_)<<'\n';
                                        }
                                        auto retiredPosition=std::move(candidate.position);
                                        auto retiredJob=std::move(candidate.job);
                                        // This slot cannot be adopted until a new
                                        // position is published. Let the audio owner
                                        // wrap into its already prepared fallback
                                        // while the SDK creates or destroys instances.
                                        if(hardLoopRestart)visit.release();
                                        if(!hardLoopRestart){
                                            try{useLinearSpare(at,target);}catch(...){linearSpare_.reset();}
                                        }
                                        const bool reusablePosition=reusableSpare && retiredPosition &&
                                            retiredPosition->frame()==playbackPlan->loopStart;
                                        if(hardLoopRestart && reusablePosition && completeLoopHistory){
                                            candidate.confirmedManualBefore=confirmedBefore;
                                            candidate.manualPass=manualPass;
                                            candidate.replaysManual=true;
                                            if(beginWarmLoopRestart(candidate,retiredPosition,
                                                {at,target,ordinary,at,followReplay},loopReplacement))return;
                                        }
                                        if(hardLoopRestart && (reusablePosition || warmTrial) &&
                                           (!hasManualHistory || completeLoopHistory) &&
                                           restartCover_.phase.load(std::memory_order_acquire)==Phase::Empty &&
                                           canPrepareRestartCover(*playbackPlan,*descriptor)){
                                            auto coverLead=std::max<std::uint64_t>(1024,std::uint64_t(bridge_)+512);
                                            if(reusablePosition && !worker_.empty() && bridge_>=linearCoverLead_){
                                                // The outgoing bridge can run out while a completed spare is waiting
                                                // for its target. Manual controls still require replay confirmation.
                                                coverLead=bridge_;
                                            }
                                            const auto coverAt=std::min(target,at+coverLead);
                                            // The already primed position will fill only missing audio.
                                            // The fresh position still negotiates the new layout.
                                            if(coverAt<target && coverAt+positionPrefix>playbackPlan->loopStart){
                                                try{
                                                    const auto coverFrame=coverAt+positionPrefix;
                                                    const bool trial=completeLoopHistory && manualHistory_->hasUnconfirmed(confirmedBefore);
                                                    const auto checkpoints=trial
                                                        ?loopManualCheckpoints(manualPass,confirmedBefore,playbackPlan->loopStart,coverFrame)
                                                        :LoopManualCheckpoints{};
                                                    // With a warmed fallback and one unverified group, first
                                                    // process just one block after that group's sample.
                                                    const auto probe=warmDirectSpare && checkpoints.single &&
                                                        coverFrame-checkpoints.single>256?checkpoints.single+256:0;
                                                    const auto trialTarget=checkpoints.last?checkpoints.last:(probe?probe:coverFrame);
                                                    auto job=warmTrial
                                                        ?takeWarmLoopTrial({manualPass,confirmedBefore},trialTarget,
                                                            probe?std::optional{checkpoints.single}:std::nullopt)
                                                        :nullptr;
                                                    if(!job && reusablePosition)
                                                        job=std::make_unique<PluginProgramPositionJob>(std::move(retiredPosition),
                                                            trialTarget,positionGeneration,worker_.empty(),
                                                            completeLoopHistory?manualHistory_.get():nullptr,manualPass,
                                                            UINT64_MAX,false,probe?std::optional{checkpoints.single}:std::nullopt);
                                                    if(job){
                                                        auto confirmation=loopManualConfirmation_;
                                                        if(trial){
                                                            const auto window=std::max(std::uint64_t(rate_*.05),std::uint64_t(bridge_)*3);
                                                            confirmation={manualPass,confirmedBefore,at+std::min((target-at)/3,window),
                                                                checkpoints.last,coverFrame,true,probe};
                                                        }
                                                        startLoopRestartTrial(std::move(job),confirmation,completeLoopHistory,
                                                            warmDirectSpare,checkpoints);
                                                    }
                                                }catch(...){/* The normal replacement remains authoritative. */}
                                            }
                                        }
                                        if(verifiedSpare && restartCover_.phase.load(std::memory_order_acquire)==Phase::Empty &&
                                           startSafeRestartCover(loopManualConfirmation_,
                                            // Start the confirmed spare before the outgoing prefix runs out.
                                            // The notification can arrive after a bridge packet was committed
                                            // and another render segment has already consumed part of that prefix.
                                            warmDirectSpare?linearCoverPublishLead_:
                                                std::max<std::uint64_t>(1024,bridge_-std::min(bridge_,512u)))){
                                            restartCoverMayUseCommittedBoundary_=warmDirectSpare || !worker_.empty();
                                            restartCoverReplaysManual_=true;
                                            restartCoverManualPass_=manualPass;
                                            restartCoverSelective_=restartCoverReceiverCount(*playbackPlan)>1;
                                            restartCover_.phase.store(Phase::Preparing,std::memory_order_release);
                                        }
                                        retiredJob.reset();
                                        if(retiredPosition)retiredPosition->stopProcessing();
                                        retiredPosition.reset();
                                        if(hardLoopRestart && !isLinearRestart(restart_.load(std::memory_order_acquire)))return;
                                        candidate.confirmedManualBefore=confirmedBefore;
                                        candidate.manualPass=manualPass;
                                        candidate.replaysManual=descriptor_.kind=="vst3" && manualHistory_->complete(manualPass) &&
                                            !manualHistory_->published(manualPass).empty();
                                        LinearRestartPreparation preparation{at,target,ordinary,at,followReplay};
                                        if(hardLoopRestart && (!worker_.empty() || restartCoverMayUseCommittedBoundary_) &&
                                           restartCover_.phase.load(std::memory_order_acquire)==Phase::Preparing &&
                                           (loopManualConfirmation_.pending || restartCover_.confirmedManualBefore)){
                                            // A confirmed standby still needs a control visit to publish its
                                            // replay. Give it a bounded window before opening the new receivers.
                                            const auto coverBudget=std::min((target-at)/4,std::uint64_t(bridge_)+1024);
                                            preparation.coverDeadline=at+coverBudget;
                                            deferredLoopRestart_=preparation;
                                            serviceRestartCover();
                                            return;
                                        }
                                        if(!constructLinearRestart(candidate,preparation,standby,visit,trace))return;
                                    }catch(const std::exception &error){
                                        if(trace)restartTrace_<<"PROGRAM_RESTART_CREATE failed: "<<error.what()<<'\n';
                                        if(!hardLoopRestart)candidate.phase=Phase::Retired;
                                        abandonLinearRestart();return;
                                    }catch(...){
                                        if(!hardLoopRestart)candidate.phase=Phase::Retired;
                                        abandonLinearRestart();return;
                                    }
                                    // The GUI can block before its next tick. Service the
                                    // new replay while we still own this control visit.
                                    if((!hardLoopRestart && worker_.empty()) || loopManualConfirmation_.pending)serviceRestartCover();
                                    if(restart_.load(std::memory_order_acquire)==Restart::PreparingLinear)
                                        serviceLinearRestart(candidate,trace);
                                    return;
                                }
                            }
                        }
                        const bool spareReady=std::any_of(slots_.begin(),slots_.end(),[](const auto &slot){
                            return slot.phase.load(std::memory_order_acquire)==Phase::Ready;
                        });
                        restartMayContinueOutgoing_=s.position->canRenderDeferredClapRestart();
                        const auto preferred=loopRestartSlot_.load(std::memory_order_acquire);
                        // A fallback adopted at the previous wrap can report
                        // the same device/layout change while its replacement
                        // is still preparing. It can keep rendering until
                        // that replacement is ready at the next wrap.
                        const bool continuingPriority=restartMayContinueOutgoing_ && preferred<slots_.size() &&
                            slots_[preferred].phase.load(std::memory_order_acquire)==Phase::Preparing;
                        if(loopEnabled() && !updating_ && spareReady){
                            // Keep a prewarmed fallback for short loops. Use the
                            // other inactive slot to negotiate the current ports.
                            const auto fallback=std::find_if(slots_.begin(),slots_.end(),[](const auto &slot){
                                return slot.phase.load(std::memory_order_acquire)==Phase::Ready;
                            });
                            const auto candidate=std::find_if(slots_.begin(),slots_.end(),[&](const auto &slot){
                                const auto phase=slot.phase.load(std::memory_order_acquire);
                                return fallback!=slots_.end() && &slot!=&*fallback && &slot!=&s &&
                                       (phase==Phase::Empty || phase==Phase::Retired || phase==Phase::Ready || phase==Phase::Preparing);
                            });
                            if(candidate!=slots_.end()){
                                const auto index=std::size_t(candidate-slots_.begin());
                                auto idle=candidate->phase.load(std::memory_order_acquire);
                                if(idle==Phase::Preparing){
                                    if(loopRestartSlot_.load(std::memory_order_acquire)!=index){
                                        // An ordinary refill opened before the
                                        // restart can still use the old layout.
                                        candidate->replaceCancelledRefill=true;
                                        if(candidate->job)candidate->job->cancel();
                                        loopRestartSlot_.store(index,std::memory_order_release);
                                        if(traceLoopRestart)std::cerr<<"LOOP_RESTART_PREEMPT_REFILL channel="<<channel_
                                            <<" slot="<<index<<" frame="<<renderedThrough_.load(std::memory_order_acquire)<<'\n';
                                    }
                                    restart_.store(Restart::AtLoop,std::memory_order_release);
                                    if(hardLoopRestart)beginWrapRestartCover();
                                    return;
                                }
                                if((idle==Phase::Empty || idle==Phase::Retired || idle==Phase::Ready) &&
                                   candidate->phase.compare_exchange_strong(idle,Phase::Preparing,std::memory_order_acq_rel)){
                                    loopRestartSlot_.store(index,std::memory_order_release);
                                    restart_.store(Restart::AtLoop,std::memory_order_release);
                                    visit.release();
                                    if(hardLoopRestart && beginWrapRestartCover())return;
                                    if(traceLoopRestart)std::cerr<<"LOOP_RESTART_START channel="<<channel_<<" slot="<<(candidate-slots_.begin())
                                                      <<" frame="<<renderedThrough_.load(std::memory_order_acquire)<<'\n';
                                    try{constructPriorityLoopReplay(*candidate,standby);}
                                    catch(...){discardPriorityLoopReplay(*candidate);}
                                    return;
                                }
                            }
                        }
                        if(traceLoopRestart && loopEnabled())
                            std::cerr<<"LOOP_RESTART_FALLBACK channel="<<channel_<<" ready="<<spareReady
                                     <<" preparing="<<loopReplayPreparing()<<" updating="<<updating_
                                     <<" frame="<<renderedThrough_.load(std::memory_order_acquire)<<'\n';
                        restart_.store(loopEnabled() && !updating_ && (spareReady || continuingPriority)?Restart::AtLoop:Restart::Rebuild,
                                       std::memory_order_release);
                        return;
                    }
                    if(p.takeTailChange())playbackTailChanged_.store(true,std::memory_order_release);
                }
            }
            if(updating_)return;
            // Finish an in-flight replay before starting another cold load.
            // Audio can keep using this newly published spare during that load.
            if(loopReplayPreparing())return;
            if(loopEnabled() && descriptor_.kind=="vst3"){
                // A delayed priority replay can complete after a warm spare
                // covered the first wrap. Preserve that incoming layout even
                // while the old one is still audible.
                const auto preferred=loopRestartSlot_.load(std::memory_order_acquire);
                const auto active=current_.load(std::memory_order_acquire);
                const bool preferredReady=preferred<slots_.size() &&
                    slots_[preferred].phase.load(std::memory_order_acquire)==Phase::Ready;
                const auto &layout=*slots_[preferredReady?preferred:active].position;
                const auto matchesLayout=[&](const Slot &slot){
                    return slot.position->matchesVst3OutputLayout(layout);
                };
                const bool replacementReady=std::any_of(slots_.begin(),slots_.end(),[&](const Slot &slot){
                    return slot.phase.load(std::memory_order_acquire)==Phase::Ready && matchesLayout(slot);
                });
                if(replacementReady && current_.load(std::memory_order_acquire)==active){
                    // A rescan can leave a spare from the old bus layout in
                    // front of a matching spare. Refill it before the next wrap.
                    for(auto &slot:slots_){
                        auto ready=Phase::Ready;
                        if(slot.phase.load(std::memory_order_acquire)==ready && !matchesLayout(slot) &&
                           slot.phase.compare_exchange_strong(ready,Phase::Retired,std::memory_order_acq_rel)){
                            auto retired=std::size_t(&slot-slots_.data());
                            loopRestartSlot_.compare_exchange_strong(retired,SIZE_MAX,std::memory_order_acq_rel);
                        }
                    }
                }
            }
            for(auto &s:slots_){const auto phase=s.phase.load(std::memory_order_acquire);
                if(phase==Phase::Retired){timed("retire",[&]{s.job.reset();if(s.position)s.position->stopProcessing();s.position.reset();});s.phase=Phase::Empty;}
                if(s.phase.load(std::memory_order_acquire)==Phase::Empty && loopEnabled() &&
                   std::size_t(&s-slots_.data())!=warmLoopTrial_.borrowedSlot){
                    s.replaceCancelledRefill=false;
                    timed("construct",[&]{
                        const auto shortLoop=plan_->loopEnd-plan_->loopStart<rate_*.5;
                        s.job=std::make_unique<PluginProgramPositionJob>(plan_,channel_,descriptor_,root_,rate_,
                            plan_->loopStart,generation_,worker_,bridge_,std::stop_token{},offline_,loopEnabled(),&presets_,replayReads_,
                            preparedLatencyBudget(),shortLoop?standby:nullptr);
                    });s.phase=Phase::Preparing;
                    pump(s);return; // At most one blocking cold construction per visit.
                }
            }
            reserveWarmLoopTrial();
            beginLoopSafeSpare(&visit);
        }catch(const std::exception &e){controlError_=e.what();fail("Plugin source preparation failed.");}catch(...){fail();}
    }
    bool noteOn(std::uint64_t,double,double)override{return false;}
    void noteOff(std::uint64_t)override{}
    void releaseAllNotes(std::uint64_t through=UINT64_MAX)override{auto &s=slots_[current_];if(s.position)s.position->instrument().releaseAllNotes(through);}
    std::size_t logicalVoices()const override{const auto &s=slots_[current_];return s.position?s.position->instrument().logicalVoices():0;}
    void silence()override{postroll();}
    void stopProcessing()override{
        auto &s=slots_[current_];if(s.position)s.position->stopProcessing();
        linearSpareStoppedAt_.store(renderedThrough_.load(std::memory_order_relaxed),std::memory_order_release);
        spareRevision_.fetch_add(1,std::memory_order_release);
        if(std::this_thread::get_id()==owner_){
            linearSpare_.reset();
            if(!drainingRestartCover_)clearRestartCover();
        }
        else{
            const auto phase=restartCover_.phase.load(std::memory_order_acquire);
            if(phase==Phase::Active)restartCover_.position->stopProcessing();
            if(phase==Phase::Active || phase==Phase::Ready)
                restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            else if(phase==Phase::Preparing || phase==Phase::Missed)
                restartCoverFault_.fetch_or(CoverFailed,std::memory_order_release);
        }
        renderedRestartCover_=false;
        // Pausing detaches processing owners, but retains queued audio and its
        // storage. Seek/reset/clear explicitly cancel it under quiescence.
        if(handoffDrain_)handoffDrain_->stopProcessing();
        if((!handoffDrain_ || keepsOutgoingDrain()) &&
           draining_!=SIZE_MAX && slots_[draining_].position)slots_[draining_].position->stopProcessing();
        for(auto &tail:recordingTails_)if(tail.phase.load(std::memory_order_acquire)==Phase::Active)
            tail.position->stopProcessing();
    }
    bool usesPreparedProgramReceivers()const override{return true;}
    std::uint32_t latencyFrames()const override{return latency_.load(std::memory_order_acquire);}
    std::optional<std::uint32_t> tailFrames()const override{
        return playbackTailChanged_.load(std::memory_order_acquire)?std::nullopt:preparedTail();
    }
    std::size_t outputBusCount()const override{return ports_.size();}
    std::vector<PluginOutputBus> outputBusInfo()const override{return ports_;}
    std::uint32_t missingOutputBusMask() const noexcept override{return missingOutputs_.load(std::memory_order_acquire);}
    std::uint32_t unassignedOutputBusMask() const noexcept override{return unassignedOutputs_.load(std::memory_order_acquire);}
    std::vector<PluginOutputBus> unassignedOutputBusInfo() const override{
        control();
        if(!handoffGate_.tryControlVisit())return {};
        struct Visit {ProgramHandoffGate &gate;~Visit(){gate.leaveControlVisit();}} visit{handoffGate_};
        const auto &slot=slots_[current_.load(std::memory_order_acquire)];
        return slot.position?slot.position->unassignedOutputBusInfo():std::vector<PluginOutputBus>{};
    }
    bool supportsParameterAutomation(std::uint32_t id)const override{return supportsControlManualParameter(id);}
    bool takeProcessingError()override{return error_.exchange(false);}
    bool processingSuspendedForRestart() const noexcept override {
        return restart_.load(std::memory_order_acquire)!=Restart::None ||
            queuedTailRestartDeferred_.load(std::memory_order_acquire);
    }
    bool receiverSuspendedForRestart() const noexcept {
        const auto &slot=slots_[current_];
        return slot.position && slot.position->instrument().processingSuspendedForRestart();
    }
    bool takeRestartRequest()override{
        if(restartReported_ || restart_.load(std::memory_order_acquire)!=Restart::Rebuild)return false;
        restartReported_=true;return true;
    }
    bool takeOutgoingError()noexcept{return outgoingError_.exchange(false);}
    const char *processingErrorReason()const override{return std::this_thread::get_id()==owner_ && !controlError_.empty()?controlError_.c_str():reason_.load();}
    bool failed()const noexcept{return failed_.load();}
    void setEventProjectFrame(std::int64_t frame)override{frame_=frame<0?UINT64_MAX:std::uint64_t(frame);}
    bool linearRestartInFlight()const noexcept{
        return isLinearRestart(restart_.load(std::memory_order_acquire));
    }
    void collectFinishedOpeningAudio(){
        if(!openingAudioJob_)return;
        if(openingAudioJob_->finished())openingAudioJob_.reset();
        else if(openingAudioRevision_!=spareRevision_.load(std::memory_order_acquire) ||
                renderedThrough_.load(std::memory_order_acquire)>=openingAudioStopAt_)openingAudioJob_->cancel();
    }
    void flushRestartTrace(){
        if(traceRestartTiming_){
            const auto verified=openingCoverVerifiedAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            const auto audible=openingCoverAudibleAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            if(verified!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_OPENING_COVER_VERIFIED frame="<<verified<<'\n';
            if(audible!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_OPENING_COVER_AUDIBLE frame="<<audible<<'\n';
            const auto warm=warmRestartAudibleAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            if(warm!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_REUSE_OLD_LOOP_AUDIBLE frame="<<warm<<'\n';
            const auto bridgeThrough=openingCoverBridgeThrough_.load(std::memory_order_acquire);
            if(bridgeThrough>reportedOpeningCoverBridgeThrough_){
                reportedOpeningCoverBridgeThrough_=bridgeThrough;
                restartTrace_<<"PROGRAM_RESTART_OPENING_COVER_BRIDGE_TAIL from="
                    <<openingCoverBridgeFrom_.load(std::memory_order_relaxed)<<" through="<<bridgeThrough<<'\n';
            }
            const auto tailVerified=queuedTailCoverVerifiedAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            const auto tailAudible=queuedTailCoverAudibleAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            const auto tailHandoff=queuedTailCoverHandoffAt_.exchange(UINT64_MAX,std::memory_order_acq_rel);
            if(tailVerified!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_QUEUED_TAIL_COVER_VERIFIED frame="<<tailVerified<<'\n';
            if(tailAudible!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_QUEUED_TAIL_COVER_AUDIBLE frame="<<tailAudible<<'\n';
            if(tailHandoff!=UINT64_MAX)restartTrace_<<"PROGRAM_RESTART_QUEUED_TAIL_COVER_HANDOFF frame="<<tailHandoff<<'\n';
            const auto skipped=openingCoverFadeSkipped_.exchange(UINT32_MAX,std::memory_order_acq_rel);
            if(skipped!=UINT32_MAX)restartTrace_<<"PROGRAM_RESTART_OPENING_COVER_FADE frame="
                <<openingCoverFadeAt_.load(std::memory_order_relaxed)<<" skipped="<<skipped<<'\n';
        }
        if(restartTrace_.view().empty())return;
        std::cerr<<restartTrace_.view();
        restartTrace_.str({});
    }
    bool linearRestartNeedsService()const noexcept{
        const auto state=restart_.load(std::memory_order_acquire);
        return state==Restart::PreparingLinear || state==Restart::RetryLinear;
    }
    unsigned restartBoundary(std::uint64_t frame,unsigned frames)const noexcept{
        const auto state=restart_.load(std::memory_order_acquire);
        const auto phase=restartCover_.phase.load(std::memory_order_acquire);
        const bool reserved=phase==Phase::Ready && restartCoverReservedWrap_;
        if(!reserved && !canRunRestartCover(state))return frames;
        auto target=reserved?plan_->loopEnd-prefix_:restartCoverStop(state);
        if(phase==Phase::Ready){
            const auto coverAt=restartCoverFrame_.load(std::memory_order_relaxed);
            if(frame<coverAt)target=std::min(target,coverAt);
        }
        return frame<target?unsigned(std::min<std::uint64_t>(frames,target-frame)):frames;
    }
    unsigned renderOpeningAudio(const PreparedProgramPosition &outgoing,float *out,unsigned frames,
                            unsigned valid,bool suspended)noexcept{
        auto *audio=openingAudio_.get();
        const auto first=frame_+prefix_;
        // Only use an unchanged authored timeline with a verified, contiguous outgoing prefix.
        if(!audio || openingAudioRejected_ || first<audio->firstFrame ||
           openingAudioRevision_!=spareRevision_.load(std::memory_order_acquire) ||
           drainRemaining_ || originDrainRemaining_ || !additionalRoutes_.empty() ||
           outgoing.missingOutputBusMask() || outgoing.unassignedOutputBusMask() || audio->buses!=buses_.size() ||
           restartEditCount_ || !manualHistory_->complete() || !manualHistory_->published().empty() || outgoing.hasManualHistory())return 0;
        // Keep the published prefix when the private replay stops inside
        // this render block. The suffix still follows normal restart recovery.
        const auto through=audio->readyThrough.load(std::memory_order_acquire);
        if(first>=through)return 0;
        frames=unsigned(std::min<std::uint64_t>(frames,through-first));
        valid=std::min(valid,frames);
        // The old bank may still have a full block from its healthy receivers.
        // Only compare the aggregate up to the first per-receiver hole.
        std::array<unsigned,4> missing{};
        if(suspended && !audio->receiverKeys.empty()){
            for(unsigned i=0;i<audio->receiverKeys.size();++i){
                const auto at=outgoing.restartMissingFrame(audio->receiverKeys[i],first);
                missing[i]=at<=first?0u:unsigned(std::min<std::uint64_t>(frames,at-first));
                valid=std::min(valid,missing[i]);
            }
        }
        if(valid){
            bool audible=false;
            if(!matchesOpeningAudio(out,first,0,valid,&audible)){
                openingAudioRejected_=true;
                return 0;
            }
            openingAudioMatched_=audible || (openingAudioMatched_ && openingAudioThrough_==first);
            openingAudioThrough_=first+valid;
        }
        if(!suspended || valid==frames || !openingAudioMatched_ || openingAudioThrough_!=first+valid)return 0;
        if(audio->receiverKeys.empty()){
            for(unsigned plane=0;plane<=audio->buses;++plane){
                auto *output=plane?buses_[plane-1].data():out;
                std::copy_n(audio->at(plane,first+valid),2*(frames-valid),output+2*valid);
            }
        }else{
            bool restored=false;
            for(unsigned i=0;i<audio->receiverKeys.size();++i){
                const auto from=missing[i];
                if(from==frames)continue;
                for(unsigned bus=0;bus<audio->buses;++bus){
                    const auto *cached=audio->receiverAt(i,bus,first+from);
                    auto *output=buses_[bus].data()+2*from;
                    auto *sum=out+2*from;
                    for(unsigned sample=0;sample<2*(frames-from);++sample){
                        output[sample]+=cached[sample];
                        sum[sample]+=cached[sample];
                    }
                }
                restored=true;
            }
            if(!restored)return 0;
        }
        openingAudioThrough_=first+frames;
        openingAudioPlayed_=true;
        restartFadeRemaining_=0;
        restartFadeOut_=RestartFadeOut::Inactive;
        return frames;
    }
    unsigned renderOpeningCoverBridgeTail(PreparedProgramPosition &cover,const PreparedProgramPosition &outgoing,
                                          std::uint64_t receiver,float *out,int frames) noexcept {
        const auto first=frame_+prefix_;
        const auto end=first+unsigned(frames);
        for(const auto key:openingCoverReceiverKeys_){
            if(key!=receiver && outgoing.restartMissingFrame(key,first)<end){
                restartCover_.phase.store(Phase::Retired,std::memory_order_release);
                return 0;
            }
        }
        // This also consumes overlap with the original bridge. Both queues
        // must stay on the same clock until the original receiver runs out.
        const auto valid=cover.drainSuspendedRestartReceiverAudio(drainScratch_.data(),frames,receiver);
        const auto missingAt=std::max(first,outgoing.restartMissingFrame(receiver,first));
        if(restartCoverFault_.load(std::memory_order_acquire)&CoverFailed){
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            return 0;
        }
        if(missingAt<first+valid){
            const auto offset=unsigned(missingAt-first);
            for(std::size_t bus=0;bus<buses_.size();++bus){
                cover.copyOutputBus(bus,scratch_.data(),frames);
                auto *destination=buses_[bus].data();
                std::transform(scratch_.data()+2*offset,scratch_.data()+2*valid,destination+2*offset,
                               destination+2*offset,std::plus<>{});
            }
            sumTimelineOutputs(out,valid);
            if(traceRestartTiming_){
                std::uint64_t unset=UINT64_MAX;
                openingCoverBridgeFrom_.compare_exchange_strong(unset,frame_+offset,std::memory_order_relaxed);
                openingCoverBridgeThrough_.store(frame_+valid,std::memory_order_release);
                if(!renderedRestartCover_)openingCoverAudibleAt_.store(frame_+offset,std::memory_order_release);
            }
            renderedRestartCover_=true;
            restartFadeRemaining_=0;
            restartFadeOut_=RestartFadeOut::Inactive;
        }
        if(valid!=unsigned(frames))restartCover_.phase.store(Phase::Retired,std::memory_order_release);
        return missingAt<first+valid?valid:0;
    }
    unsigned renderRestartCover(PreparedProgramPosition &outgoing,Restart transition,float *out,int frames,
                            unsigned outgoingFrames,bool suspended,bool &liveOpeningMatches) noexcept{
        auto phase=restartCover_.phase.load(std::memory_order_acquire);
        if(phase!=Phase::Ready && phase!=Phase::Active)return 0;
        const auto requested=restartCoverFrame_.load(std::memory_order_relaxed);
        const bool reserved=restartCoverReservedWrap_ && reservedWrapCoverCurrent();
        const bool shadow=reserved && !suspended;
        const bool selectiveOpening=restartCoverOpening_ && restartCoverSelective_;
        const auto *tail=restartCoverQueuedTailView_.load(std::memory_order_acquire);
        const bool openingExpired=restartCoverOpening_ && restartCoverManualUntil_ &&
            frame_+prefix_>=restartCoverManualUntil_;
        const bool queuedTail=tail && (!restartCoverOpening_ || openingExpired) && queuedTailPublicationCurrent(*tail);
        const bool continuedTail=queuedTail && openingExpired && wrapCoverMatchesOutgoing_;
        // After the handoff the new receiver is already rendering into out.
        // Its opening cover can compare that audio while the old bridge drains.
        const bool verifyHandoff=shadow && verifyLiveOpeningHandoffFade_ && restartCoverOpening_;
        if(reserved && shadow)outgoingFrames=unsigned(frames);
        const auto fault=restartCoverFault_.load(std::memory_order_acquire);
        const bool canDrainOpening=phase==Phase::Active && reserved && selectiveOpening &&
            wrapCoverMatchesOutgoing_ && !worker_.empty() && descriptor_.kind=="vst3" &&
            !(fault&CoverFailed) && !verifyHandoff;
        const auto usable=(reserved || (suspended && canRunRestartCover(transition))) &&
            (!restartCoverReservedWrap_ || reserved) && (!drainRemaining_ || verifyHandoff) &&
            (!restartCoverManualUntil_ || suspended || frame_+prefix_<restartCoverManualUntil_ || continuedTail) &&
            (!selectiveOpening || additionalRoutes_.empty()) &&
            supportsCoveredOutputs(outgoing,*restartCover_.position) &&
            (restartCoverReplaysManual_?manualHistory_->complete(restartCoverManualPass_):!outgoing.hasManualHistory()) &&
            (!fault || canDrainOpening);
        if(usable && phase==Phase::Ready){
            if(frame_<requested)return 0;
            if(frame_>requested){
                restartCover_.phase.store(Phase::Missed,std::memory_order_release);
                notifyPluginRestartOwner();
                return 0;
            }
        }
        auto &cover=*restartCover_.position;
        if(!usable || cover.frame()!=frame_+prefix_){
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            return 0;
        }
        if(canDrainOpening && cover.instrument().processingSuspendedForRestart()){
            restartCoverFault_.fetch_or(CoverRestartNotice,std::memory_order_release);
            if(const auto receiver=cover.suspendedRestartReceiver(openingCoverReceiverKeys_))
                return renderOpeningCoverBridgeTail(cover,outgoing,*receiver,out,frames);
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            return 0;
        }
        if(fault){
            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            return 0;
        }
        if(phase==Phase::Ready){
            wrapCoverMatchesOutgoing_=false;
            restartWrapBaselineCount_=0;
            if((restartLinearInLoop_ || transition==Restart::AtLoop) && restartCover_.confirmedManualBefore)
                restartWrapBaselineCount_=cover.captureVerifiedRestartAutomation(plan_->loopEnd,restartWrapBaseline_);
            const std::span pending(restartEdits_.data(),restartEditCount_);
            if(!std::all_of(pending.begin(),pending.end(),[&](const auto &edit){return canApplyCoverEdit(edit);}) ||
               !applyRestartEdits(cover)){
                restartCover_.phase.store(Phase::Retired,std::memory_order_release);
                return 0;
            }
            restartCover_.phase.store(Phase::Active,std::memory_order_release);
        }
        try{
            const bool missingOnly=restartCoverSelective_ && !shadow;
            const bool rendered=missingOnly?cover.renderMissingReceiverAudio(drainScratch_.data(),frames,outgoing):
                cover.render(drainScratch_.data(),frames,{},false,selectiveOpening && shadow && !verifyHandoff);
            if(rendered){
                const auto valid=cover.restartRenderPrefix();
                if(valid){
                    const auto overlap=std::min(valid,outgoingFrames);
                    const bool verifyWrap=!missingOnly && (reserved ||
                        (transition==Restart::AtLoop && restartCoverMayUseCommittedBoundary_ && additionalRoutes_.empty()));
                    const auto matches=[overlap](const float *source,const float *output){
                        return std::equal(source,source+2*overlap,output);
                    };
                    bool aligned=verifyWrap && overlap && matches(drainScratch_.data(),out);
                    const auto restore=[&](const float *source,float *output){
                        if(restartCoverSelective_)
                            std::transform(source,source+2*valid,output,output,std::plus<>{});
                        else if(outgoingFrames<valid)
                            std::copy_n(source+2*outgoingFrames,2*(valid-outgoingFrames),output+2*outgoingFrames);
                    };
                    if(reserved){
                        // Check all buses before replacing any samples from
                        // the live receiver. Quiet overlap alone is not proof.
                        for(std::size_t bus=0;aligned && bus<buses_.size();++bus)
                            aligned=cover.copyOutputBus(bus,scratch_.data(),frames) &&
                                matches(scratch_.data(),buses_[bus].data());
                        for(const auto &identity:additionalRoutes_){
                            if(!aligned)break;
                            outgoing.copyAdditionalVst3Output(identity,selectiveDrainScratch_.data(),frames);
                            cover.copyAdditionalVst3Output(identity,scratch_.data(),frames);
                            aligned=matches(scratch_.data(),selectiveDrainScratch_.data());
                        }
                        if(aligned && selectiveOpening && !verifyHandoff){
                            const auto receiverProof=outgoing.compareRestartReceiverProof(cover,frames);
                            aligned=receiverProof.has_value();
                            if(receiverProof)openingCoverVerifiedReceivers_|=*receiverProof;
                        }
                        const bool consistent=missingOnly || !overlap?wrapCoverMatchesOutgoing_:aligned;
                        const bool coverSuspended=cover.instrument().processingSuspendedForRestart();
                        const auto start=frame_+prefix_;
                        if(consistent && valid==unsigned(frames) && coverSuspended && canDrainOpening &&
                           cover.suspendedRestartReceiver(openingCoverReceiverKeys_) &&
                           std::all_of(openingCoverReceiverKeys_.begin(),openingCoverReceiverKeys_.end(),
                               [&](std::uint64_t key){return outgoing.restartMissingFrame(key,start)>=start+valid;})){
                            restartCoverFault_.fetch_or(CoverRestartNotice,std::memory_order_release);
                            return 0; // The reply arrived while rendering an overlap already supplied by the original.
                        }
                        // Speculative DSP work may overlap host cancellation.
                        // Recheck the bound receipt before copying any PCM.
                        if(!consistent || valid!=unsigned(frames) || coverSuspended ||
                           (queuedTail && !queuedTailPublicationCurrent(*tail))){
                            restartCover_.phase.store(Phase::Retired,std::memory_order_release);
                            return 0;
                        }
                        const auto allReceivers=(1u<<openingCoverReceiverKeys_.size())-1;
                        if(!wrapCoverMatchesOutgoing_ && aligned && (selectiveOpening?
                           openingCoverVerifiedReceivers_==allReceivers:
                           std::any_of(out,out+2*overlap,[](float sample){return std::abs(sample)>1e-6f;}))){
                            wrapCoverMatchesOutgoing_=true;
                            if(traceRestartTiming_ && restartCoverOpening_)
                                openingCoverVerifiedAt_.store(frame_,std::memory_order_release);
                        }
                        if(queuedTail && aligned && wrapCoverMatchesOutgoing_ &&
                           !queuedTailCoverageVerified_.exchange(true,std::memory_order_acq_rel)){
                            if(traceRestartTiming_)queuedTailCoverVerifiedAt_.store(frame_,std::memory_order_release);
                        }
                        if(shadow || !wrapCoverMatchesOutgoing_){
                            liveOpeningMatches=verifyHandoff && aligned;
                            return 0;
                        }
                    }
                    for(std::size_t bus=0;bus<buses_.size();++bus){
                        cover.copyOutputBus(bus,scratch_.data(),frames);
                        if(!reserved)aligned=aligned && matches(scratch_.data(),buses_[bus].data());
                        restore(scratch_.data(),buses_[bus].data());
                    }
                    if(selectiveOpening)sumTimelineOutputs(out,valid);
                    else restore(drainScratch_.data(),out);
                    for(std::size_t route=0;route<additionalRoutes_.size();++route){
                        const auto &identity=additionalRoutes_[route];
                        auto &output=additionalDrainAudio_[route];
                        outgoing.copyAdditionalVst3Output(identity,output.data(),frames);
                        cover.copyAdditionalVst3Output(identity,scratch_.data(),frames);
                        restore(scratch_.data(),output.data());
                    }
                    if(!additionalRoutes_.empty()){
                        mixedAdditionalCover_=true;
                        additionalDrainPrefix_=valid;
                    }
                    // Preserve the last matching prefix when the next segment
                    // contains only missing audio from the outgoing receiver.
                    if(overlap && !reserved)wrapCoverMatchesOutgoing_=aligned;
                    if(!renderedRestartCover_){
                        auto firstMissing=outgoingFrames;
                        if(selectiveOpening){
                            const auto start=frame_+prefix_;
                            auto missingAt=start+valid;
                            for(const auto key:openingCoverReceiverKeys_)
                                missingAt=std::min(missingAt,outgoing.restartMissingFrame(key,start));
                            firstMissing=unsigned(std::max(start,missingAt)-start);
                        }
                        if(firstMissing<valid){
                            if(traceRestartTiming_ && restartCoverOpening_)
                                openingCoverAudibleAt_.store(frame_+firstMissing,std::memory_order_release);
                            if(traceRestartTiming_ && queuedTail)
                                queuedTailCoverAudibleAt_.store(frame_+firstMissing,std::memory_order_release);
                            restartFadeRemaining_=(reserved || verifyWrap) && wrapCoverMatchesOutgoing_?0:restartFadeFrames_;
                            restartFadeOut_=RestartFadeOut::Inactive;
                        }
                        renderedRestartCover_=firstMissing<valid || (restartCoverSelective_ && !selectiveOpening);
                    }
                    // A new restart can leave a valid prefix in every bus.
                    // Return those samples before retiring this processor.
                    if(valid!=unsigned(frames) || cover.instrument().processingSuspendedForRestart())
                        restartCover_.phase.store(Phase::Retired,std::memory_order_release);
                    return valid;
                }
            }
        }catch(...){}
        restartCover_.phase.store(Phase::Retired,std::memory_order_release);
        return 0;
    }
    bool copyOutputBus(std::size_t bus,float *out,int frames)const override{if(!out || bus>=buses_.size() || frames<1 || frames!=rendered_)return false;std::copy_n(buses_[bus].data(),frames*2,out);return true;}
    void setAdditionalOutputRoutes(std::span<const Vst3OutputIdentity> routes)noexcept{
        if(routes.data()!=additionalRoutes_.data() || routes.size()!=additionalRoutes_.size())
            lastAdditionalAudio_={};
        additionalRoutes_=routes;
    }
    std::optional<unsigned> additionalOutputRestartPrefix(int frames)const noexcept override{
        if(rendered_!=frames || !additionalRestartPrefix_)return std::nullopt;
        return std::max(*additionalRestartPrefix_,additionalDrainPrefix_);
    }
    bool hasMixedAdditionalRestartOutput()const noexcept override{return mixedAdditionalCover_;}
    void copyAdditionalVst3Output(const Vst3OutputIdentity &identity,float *out,int frames)const noexcept override{
        const auto &slot=slots_[current_.load(std::memory_order_relaxed)];
        if(rendered_!=frames || !slot.position){
            std::fill_n(out,frames*2,0.f);
            return;
        }
        if(mixedAdditionalCover_){
            const auto route=std::find(additionalRoutes_.begin(),additionalRoutes_.end(),identity);
            if(route!=additionalRoutes_.end()){
                std::copy_n(additionalDrainAudio_[route-additionalRoutes_.begin()].data(),2*frames,out);
                return;
            }
        }
        slot.position->copyAdditionalVst3Output(identity,out,frames);
        if(additionalRestartPrefix_){
            const auto prefix=2*(*additionalRestartPrefix_);
            std::fill_n(out+prefix,2*unsigned(frames)-prefix,0.f);
        }else{
            std::fill_n(out,2*additionalSilentPrefix_,0.f);
            const auto fade=std::min(additionalFadeRemaining_,unsigned(frames)-additionalSilentPrefix_);
            for(unsigned i=0;i<fade;++i){
                const float gain=float(restartFadeFrames_-additionalFadeRemaining_+i+1)/restartFadeFrames_;
                const auto at=2*(additionalSilentPrefix_+i);
                out[at]*=gain;
                out[at+1]*=gain;
            }
        }
        if(additionalDrainPrefix_ || additionalTailFrames_){
            const auto route=std::find(additionalRoutes_.begin(),additionalRoutes_.end(),identity);
            if(route!=additionalRoutes_.end()){
                const auto &audio=additionalDrainAudio_[route-additionalRoutes_.begin()];
                std::copy_n(audio.data(),2*additionalDrainPrefix_,out);
                for(unsigned i=2*additionalDrainPrefix_;i<2*additionalTailFrames_;++i)out[i]+=audio[i];
            }
        }
    }
    bool renderWarmRestartOverlap(Slot &candidate,const PreparedProgramPosition &outgoing,
                                  float *out,unsigned frames,unsigned coverPrefix)noexcept {
        auto restart=Restart::AtFrame;
        const auto first=frame_+prefix_;
        const auto publication=candidate.warmRestartPublication.get();
        const auto attempt=[&]() -> bool {
            if(frame_!=restartFrame_.load(std::memory_order_relaxed) || !publication ||
               publication->phase()!=LoopPlaybackPublication::Phase::Queued ||
               candidate.warmRestartRevision!=spareRevision_.load(std::memory_order_acquire) ||
               !manualHistory_->complete(candidate.manualPass) || !additionalRoutes_.empty() ||
               drainRemaining_ || originDrainRemaining_ || !candidate.position ||
               candidate.position->frame()!=first || !supportsCoveredOutputs(outgoing,*candidate.position))return false;
            const auto history=manualHistory_->published(candidate.manualPass);
            const auto entries=history.entries();
            if(entries.size()!=candidate.warmRestartEdits ||
               (!entries.empty() && entries.back().frame>=first))return false;
            const auto overlap=coverPrefix;
            // A confirmed SDK call alone only proves acceptance. Observe
            // matching output after the final replayed gesture's latency.
            if(!overlap || (!entries.empty() && first+overlap<=entries.back().frame+latencyFrames()) ||
               !std::any_of(out,out+2*overlap,[](float value){return std::abs(value)>1e-6f;}))return false;
            const auto complete=[&](std::uint64_t key){return outgoing.restartMissingFrame(key,first)>=first+overlap;};
            auto healthy=openingCoverReceiverKeys_[0],lost=openingCoverReceiverKeys_[1];
            if(!complete(healthy))std::swap(healthy,lost);
            // Here the original bank contains only its healthy receiver.
            // Check it separately, then check the recovered mix on each bus.
            if(!complete(healthy) || outgoing.restartMissingFrame(lost,first)>first)return false;
            auto &next=*candidate.position;
            if(!next.render(drainScratch_.data(),int(frames),{},false,true) || next.restartRenderPrefix()!=frames ||
               next.instrument().processingSuspendedForRestart() ||
               !std::equal(out,out+2*overlap,drainScratch_.data()))return false;
            for(std::size_t bus=0;bus<buses_.size();++bus)
                if(!outgoing.copyOutputBus(bus,selectiveDrainScratch_.data(),int(frames)) ||
                   !next.matchesRestartReceiverOutput(healthy,bus,{selectiveDrainScratch_.data(),2*overlap}) ||
                   !next.copyOutputBus(bus,scratch_.data(),int(frames)) ||
                   !std::equal(buses_[bus].data(),buses_[bus].data()+2*overlap,scratch_.data()))return false;
            if(publication->phase()!=LoopPlaybackPublication::Phase::Queued ||
               !restart_.compare_exchange_strong(restart,Restart::None,std::memory_order_acq_rel))return false;
            std::copy_n(drainScratch_.data(),2*frames,out);
            for(std::size_t bus=0;bus<buses_.size();++bus)
                next.copyOutputBus(bus,buses_[bus].data(),int(frames));
            return true;
        };
        if(!enterHandoff()){
            cancelHandoffReservation();
            if(restart_.compare_exchange_strong(restart,Restart::RetryLinear,std::memory_order_acq_rel))
                notifyPluginRestartOwner();
            return false;
        }
        auto phase=Phase::Ready;
        const bool claimed=candidate.phase.compare_exchange_strong(phase,Phase::Active,std::memory_order_acq_rel);
        bool used=false;
        try{if(claimed)used=attempt();}catch(...){}
        if(used){
            const auto previous=current_.load(std::memory_order_relaxed);
            selectPosition(restartSlot_);
            slots_[previous].phase.store(Phase::Retired,std::memory_order_release);
            if(restartCover_.phase.load(std::memory_order_acquire)==Phase::Active)
                restartCover_.phase.store(Phase::Retired,std::memory_order_release);
            manualHistory_->discardUnconfirmedFrom(candidate.manualPass,first+frames);
            restartEditCount_=0;
            restartFadeRemaining_=0;
            restartFadeOut_=RestartFadeOut::Inactive;
            if(traceRestartTiming_)warmRestartAudibleAt_.store(frame_,std::memory_order_release);
        }else{
            if(claimed)candidate.phase.store(Phase::Retired,std::memory_order_release);
            if(restart_.compare_exchange_strong(restart,Restart::RetryLinear,std::memory_order_acq_rel))
                notifyPluginRestartOwner();
        }
        leaveHandoff();
        return used;
    }
    void render(float *out,int frames)override{
        additionalDrainPrefix_=0;
        additionalTailFrames_=0;
        mixedAdditionalCover_=false;
        rendered_=compensatedPreviewFrames_=0;if(!out || frames<1 || frames>256){fail();return;}std::fill_n(out,frames*2,0.f);
        renderedAny_.store(true,std::memory_order_release);
        auto restarting=restart_.load(std::memory_order_acquire);
        const auto missedRestart=[&](bool mayRetry) noexcept{
            return mayRetry && !restartRetried_.load(std::memory_order_relaxed) &&
                frame_<restartDeadline_.load(std::memory_order_relaxed)?Restart::RetryLinear:linearRestartFailure();
        };
        if(restarting==Restart::RetryLinear && frame_>=restartDeadline_.load(std::memory_order_relaxed)){
            restart_.compare_exchange_strong(restarting,linearRestartFailure());
        }
        if(restarting==Restart::PreparingLinear && frame_>=restartFrame_.load(std::memory_order_relaxed)){
            // A concurrent publication wins this exchange. In that case
            // examine AtFrame below so an on-time receiver can still be adopted.
            const auto missed=missedRestart(true);
            if(restart_.compare_exchange_strong(restarting,missed,std::memory_order_acq_rel))
                restarting=missed;
        }
        const bool warmRestart=restarting==Restart::AtFrame && frame_>=restartFrame_.load(std::memory_order_relaxed) &&
            slots_[restartSlot_].warmRestartPublication;
        if(restarting==Restart::AtFrame && frame_>=restartFrame_.load(std::memory_order_relaxed) && !warmRestart){
            auto ready=Restart::AtFrame;
            const bool visit=frame_==restartFrame_.load(std::memory_order_relaxed) && enterHandoff();
            auto readySlot=Phase::Ready;
            const bool claimed=visit && slots_[restartSlot_].phase.compare_exchange_strong(readySlot,Phase::Active,std::memory_order_acq_rel);
            const auto previous=current_.load(std::memory_order_relaxed);
            if(claimed && restart_.load(std::memory_order_acquire)==Restart::AtFrame &&
               (!restartMayContinueOutgoing_ || slots_[previous].position->canRenderDeferredClapRestart()) &&
               (slots_[restartSlot_].replaysManual?manualHistory_->complete(slots_[restartSlot_].manualPass):
                slots_[restartSlot_].position->inheritRestartAutomation(*slots_[previous].position,frame_+prefix_)) &&
               applyRestartEdits(*slots_[restartSlot_].position) &&
               restart_.compare_exchange_strong(ready,Restart::None,std::memory_order_acq_rel)){
                const bool verifiedManualCover=restartCover_.phase.load(std::memory_order_acquire)==Phase::Active &&
                    restartCoverManualUntil_ && wrapCoverMatchesOutgoing_ && reservedWrapCoverCurrent();
                selectPosition(restartSlot_);
                rememberAdoptedRestartEdits(slots_[restartSlot_]);
                verifyOpeningHandoffFade_=!restartLinearInLoop_ && openingAudioMatched_ && !openingAudioRejected_ &&
                    openingAudioRevision_==spareRevision_.load(std::memory_order_acquire) &&
                    !restartFadeRemaining_ && restartFadeOut_==RestartFadeOut::Inactive && !restartEditCount_ &&
                    manualHistory_->published().empty();
                verifyLiveOpeningHandoffFade_=verifiedManualCover && restartCoverOpening_ &&
                    renderedRestartCover_ && !restartEditCount_ && manualHistory_->published().empty();
                if(traceRestartTiming_ && verifyLiveOpeningHandoffFade_)liveOpeningFadeSkipped_=0;
                if(!restartLinearInLoop_)spareRevision_.fetch_add(1,std::memory_order_release);
                // An earlier handoff may still own the drain slot.
                if(!beginRestartCoverDrain(previous,frame_+prefix_,latencyFrames(),false,verifiedManualCover))
                    beginRestartDrain(previous,drainRemaining_?0:latencyFrames(),frame_+prefix_,restartMayContinueOutgoing_);
                else verifyOpeningHandoffFade_=verifyLiveOpeningHandoffFade_=false;
                restartEditCount_=0;
                leaveHandoff();
            }else{
                if(claimed)slots_[restartSlot_].phase.store(Phase::Retired,std::memory_order_release);
                if(visit)leaveHandoff();
                else cancelHandoffReservation();
                ready=Restart::AtFrame;
                restart_.compare_exchange_strong(ready,missedRestart(!claimed),std::memory_order_acq_rel);
            }
        }
        const auto segment=unsigned(frames);
        if(segment>widestCommittedSegment_.load(std::memory_order_relaxed))
            widestCommittedSegment_.store(segment,std::memory_order_relaxed);
        renderedThrough_.store(frame_+segment,std::memory_order_release);
        auto &s=slots_[current_];
        const auto transition=restart_.load(std::memory_order_acquire);
        const bool continueOld=(transition==Restart::AtLoop || isLinearRestart(transition)) &&
            s.position && s.position->canRenderDeferredClapRestart();
        bool suspended=receiverSuspendedForRestart() || (transition!=Restart::None && !continueOld);
        unsigned outgoingFrames=0;
        if(suspended){
            outgoingFrames=s.position->drainRestartAudio(out,frames,frame_+prefix_,true);
            for(std::size_t b=0;b<buses_.size();++b)
                if(!s.position->copyOutputBus(b,buses_[b].data(),frames))
                    std::fill_n(buses_[b].data(),frames*2,0.f);
        }else{
            if(failed_ || s.phase.load(std::memory_order_acquire)!=Phase::Active || !s.position || s.position->frame()!=frame_+prefix_){fail();return;}
            s.position->setLoopTransport(loopEnabled());
            const bool captureReceiverProof=restartCover_.phase.load(std::memory_order_acquire)==Phase::Active &&
                restartCoverOpening_ && restartCoverSelective_ && !verifyLiveOpeningHandoffFade_;
            if(!s.position->render(out,frames,{},true,captureReceiverProof)){fail(s.position->instrument().processingErrorReason());std::fill_n(out,frames*2,0.f);return;}
            for(std::size_t b=0;b<buses_.size();++b)if(!s.position->copyOutputBus(b,buses_[b].data(),frames)){fail();std::fill_n(out,frames*2,0.f);return;}
            suspended=receiverSuspendedForRestart();
            if(suspended)outgoingFrames=s.position->restartRenderPrefix();
        }
        // While suspended, additional ports still belong to the current
        // receiver. Preserve its own valid prefix, before any other receiver
        // contributes a prefix to the mapped outputs.
        additionalRestartPrefix_=suspended?std::optional(outgoingFrames):std::nullopt;
        const bool previousOpeningAudio=std::exchange(openingAudioPlayed_,false);
        bool liveOpeningMatches=false;
        const auto livePrefix=renderRestartCover(*s.position,transition,out,frames,outgoingFrames,suspended,liveOpeningMatches);
        if(warmRestart && renderWarmRestartOverlap(slots_[restartSlot_],*s.position,out,segment,livePrefix)){
            suspended=false;
            outgoingFrames=segment;
            additionalRestartPrefix_.reset();
        }
        if(!livePrefix)renderedRestartCover_=false;
        else if(livePrefix==segment && previousOpeningAudio && openingAudioThrough_==frame_+prefix_){
            // When the live standby matches the next reserved block, keep the sample-aligned seam.
            renderOpeningAudio(*s.position,out,segment,segment,false);
            if(openingAudioThrough_==frame_+prefix_+segment)restartFadeRemaining_=0;
        }
        const auto openingPrefix=livePrefix?0u:renderOpeningAudio(*s.position,out,segment,
                                                                 suspended?outgoingFrames:segment,suspended);
        const auto coverPrefix=std::max(livePrefix,openingPrefix);
        if(coverPrefix<segment)outgoingFrames=std::max(outgoingFrames,coverPrefix);
        const bool covered=coverPrefix==segment;
        if(drainRemaining_){
            const auto count=int(std::min<unsigned>(unsigned(frames),drainRemaining_));auto &old=handoffDrain_?*handoffDrain_:*slots_[draining_].position;
            bool drained=true;
            unsigned prefix=0;
            auto *drainAudio=&old;
            PreparedProgramPosition *healthy=nullptr;
            if(keepOutgoingWrapDrain_){
                auto &outgoing=*slots_[draining_].position;
                if(outgoing.instrument().processingSuspendedForRestart())
                    prefix=outgoing.drainRestartAudio(selectiveDrainScratch_.data(),count,old.frame(),true);
                else if((drained=outgoing.render(selectiveDrainScratch_.data(),count,{},true)))
                    prefix=outgoing.restartRenderPrefix();
                bool supplemented=false;
                if(drained && !restartCoverFault_.load(std::memory_order_acquire)){
                    try{
                        supplemented=old.renderMissingReceiverAudio(drainScratch_.data(),count,outgoing) &&
                            !old.instrument().processingSuspendedForRestart() && old.restartRenderPrefix()==unsigned(count);
                    }catch(...){}
                }
                if(supplemented){
                    healthy=&outgoing;
                    prefix=unsigned(count);
                    std::transform(drainScratch_.data(),drainScratch_.data()+2*prefix,selectiveDrainScratch_.data(),
                                   drainScratch_.data(),std::plus<>{});
                }else{
                    drainAudio=&outgoing;
                    std::copy_n(selectiveDrainScratch_.data(),2*prefix,drainScratch_.data());
                    restartCoverFault_.fetch_or(CoverFailed,std::memory_order_release);
                }
            }else if(drainingRestartCover_ && restartCoverFault_.load(std::memory_order_acquire))drained=false;
            else if(drainingRestartCover_ && restartCoverSelective_){
                healthy=slots_[draining_].position.get();
                healthy->drainRestartAudio(selectiveDrainScratch_.data(),count,old.frame(),true);
                try{
                    drained=old.renderMissingReceiverAudio(drainScratch_.data(),count,*healthy) &&
                        !old.instrument().processingSuspendedForRestart();
                    if(drained){
                        prefix=old.restartRenderPrefix();
                        std::transform(drainScratch_.data(),drainScratch_.data()+2*prefix,selectiveDrainScratch_.data(),
                                       drainScratch_.data(),std::plus<>{});
                    }
                }catch(...){drained=false;}
            }
            else if(restartDrainFrame_)prefix=old.drainRestartAudio(drainScratch_.data(),count,*restartDrainFrame_);
            else if((drained=old.render(drainScratch_.data(),count)))prefix=old.restartRenderPrefix();
            if(restartDrainFrame_)*restartDrainFrame_+=unsigned(count);
            if(drained){
                for(std::size_t b=0;prefix && b<buses_.size();++b){
                    if(drainingRestartCover_ || prefix<unsigned(count)){
                        if(!drainAudio->copyOutputBus(b,scratch_.data(),count)){drained=false;break;}
                        if(healthy){
                            if(!healthy->copyOutputBus(b,selectiveDrainScratch_.data(),count)){drained=false;break;}
                            std::transform(scratch_.data(),scratch_.data()+2*prefix,selectiveDrainScratch_.data(),
                                           scratch_.data(),std::plus<>{});
                        }
                        mixRestartDrain(buses_[b].data(),scratch_.data(),prefix);
                    }else if(!drainAudio->copyOutputBus(b,buses_[b].data(),count)){drained=false;break;}
                }
                if(drained){
                    if(drainingRestartCover_ && restartCoverOpening_ && restartCoverSelective_)
                        sumTimelineOutputs(out,prefix);
                    else mixRestartDrain(out,drainScratch_.data(),prefix);
                    outgoingFrames=std::max(outgoingFrames,prefix);
                    // Mapped buses already carry this outgoing prefix. Keep
                    // assigned additional outputs on the same receiver even
                    // if the successor has requested another restart.
                    if(prefix && !additionalRoutes_.empty()){
                        additionalDrainPrefix_=prefix;
                        for(std::size_t route=0;route<additionalRoutes_.size();++route){
                            const auto &identity=additionalRoutes_[route];
                            auto &output=additionalDrainAudio_[route];
                            if(drainingRestartCover_){
                                s.position->copyAdditionalVst3Output(identity,output.data(),frames);
                                if(additionalRestartPrefix_)
                                    std::fill(output.begin()+2*(*additionalRestartPrefix_),output.begin()+2*frames,0.f);
                                drainAudio->copyAdditionalVst3Output(identity,scratch_.data(),count);
                                if(healthy){
                                    healthy->copyAdditionalVst3Output(identity,selectiveDrainScratch_.data(),count);
                                    std::transform(scratch_.data(),scratch_.data()+2*prefix,selectiveDrainScratch_.data(),
                                                   scratch_.data(),std::plus<>{});
                                }
                                mixRestartDrain(output.data(),scratch_.data(),prefix);
                            }else drainAudio->copyAdditionalVst3Output(identity,output.data(),count);
                        }
                        mixedAdditionalCover_=drainingRestartCover_;
                    }
                }
                else for(std::size_t b=0;b<buses_.size();++b){
                    s.position->copyOutputBus(b,buses_[b].data(),frames);
                }
            }
            if(drainingRestartCover_ && (!drained || prefix<unsigned(count)))restartFadeRemaining_=restartFadeFrames_;
            if(!drained){
                // The incoming position already rendered successfully. Retire
                // the failed outgoing instance and keep the incoming audio.
                outgoingError_.store(true,std::memory_order_release);
                drainRemaining_=0;
            }else if(prefix<unsigned(count))drainRemaining_=0;
            else drainRemaining_-=count;
            if(!drainRemaining_){
                restartDrainFrame_.reset();
                if(handoffDrain_)finishHandoffDrain();
                else{slots_[draining_].phase.store(Phase::Retired,std::memory_order_release);draining_=SIZE_MAX;}
            }
        }
        const auto renderTail=[&](RecordingTail &tail){
            auto &old=*tail.position;
            // CLAP can publish a longer release while processing this block.
            // Its receiver bank owns the actual trim, including its PDC.
            const auto count=tail.followRelease?unsigned(frames):
                unsigned(std::min<std::uint64_t>(unsigned(frames),tail.remaining));
            const bool indefinite=tail.remaining==UINT64_MAX;
            const bool ownsPrefix=tail.prefix!=0;
            const bool ready=old.render(drainScratch_.data(),int(count));
            if(ready){
                const auto valid=old.restartRenderPrefix();
                const auto prefix=std::min(valid,tail.prefix);
                if(tail.followRelease){
                    const auto remaining=old.remainingReleaseFrames();
                    tail.remaining=std::max<std::uint64_t>(tail.prefix-prefix,remaining.value_or(UINT64_MAX));
                    tail.detectSilence=!remaining;
                }
                std::array<bool,256> audible{};
                // Without a declared stop frame, listen for 100 ms below
                // -90 dBFS on every routed output after the latency prefix.
                auto measure=[&](const float *data){
                    if(tail.detectSilence)for(unsigned i=prefix;i<valid;++i)
                        audible[i]|=std::max(std::abs(data[2*i]),std::abs(data[2*i+1]))>=0.0000316228f;
                };
                auto mix=[&](float *destination,const float *data){
                    std::copy_n(data,2*prefix,destination);
                    for(unsigned i=2*prefix;i<2*valid;++i)destination[i]+=data[i];
                };
                mix(out,drainScratch_.data());
                for(std::size_t bus=0;bus<buses_.size();++bus){
                    if(old.copyOutputBus(bus,scratch_.data(),int(count))){
                        measure(scratch_.data());
                        mix(buses_[bus].data(),scratch_.data());
                    }
                    else outgoingError_.store(true,std::memory_order_release);
                }
                if(!suspended || mixedAdditionalCover_){
                    const auto savedFrames=std::max(additionalDrainPrefix_,additionalTailFrames_);
                    for(std::size_t route=0;route<additionalRoutes_.size();++route){
                        old.copyAdditionalVst3Output(additionalRoutes_[route],scratch_.data(),int(count));
                        measure(scratch_.data());
                        auto &saved=additionalDrainAudio_[route];
                        if(mixedAdditionalCover_)mix(saved.data(),scratch_.data());
                        else for(unsigned i=0;i<2*valid;++i)saved[i]=i<2*savedFrames?saved[i]+scratch_[i]:scratch_[i];
                    }
                    additionalDrainPrefix_=std::max(additionalDrainPrefix_,prefix);
                    additionalTailFrames_=std::max(additionalTailFrames_,valid);
                }
                outgoingFrames=std::max(outgoingFrames,prefix);
                tail.prefix-=prefix;
                if(valid!=count)tail.remaining=0;
                else if(tail.detectSilence){
                    for(unsigned i=prefix;i<valid;++i)tail.quietFrames=audible[i]?0:tail.quietFrames+1;
                    if(tail.quietFrames>=unsigned(rate_/10))tail.remaining=0;
                }else{
                    tail.quietFrames=0;
                    if(!tail.followRelease && !indefinite)tail.remaining-=count;
                }
            }else{
                outgoingError_.store(true,std::memory_order_release);
                tail.remaining=0;
            }
            if(ownsPrefix && (!tail.prefix || !tail.remaining))
                handoffDrained_.store(true,std::memory_order_release);
            if(!tail.remaining)tail.phase.store(Phase::Retired,std::memory_order_release);
        };
        // Replace the new receiver's latency prefix before summing older tails.
        RecordingTail *prefixTail=nullptr;
        for(auto &tail:recordingTails_)if(tail.phase.load(std::memory_order_acquire)==Phase::Active && tail.prefix){
            prefixTail=&tail;
            renderTail(tail);
            break;
        }
        for(auto &tail:recordingTails_)if(&tail!=prefixTail && tail.phase.load(std::memory_order_acquire)==Phase::Active)
            renderTail(tail);
        if(suspended && !covered){
            if(restartFadeOut_==RestartFadeOut::Inactive){
                restartFadeRemaining_=0;
                restartFadeOut_=RestartFadeOut::WaitingForGap;
            }
            if(restartFadeOut_==RestartFadeOut::WaitingForGap && outgoingFrames<unsigned(frames)){
                restartFadeRemaining_=restartFadeFrames_;
                restartFadeOut_=RestartFadeOut::Started;
            }
        }
        // Fade assigned auxiliary outputs with the mapped buses during a
        // gap. Keep the real restart prefix for routing and gap accounting.
        if(additionalRestartPrefix_ && !mixedAdditionalCover_ && !additionalDrainPrefix_ &&
           !additionalTailFrames_ && restartFadeRemaining_ && outgoingFrames<unsigned(frames)){
            for(std::size_t route=0;route<additionalRoutes_.size();++route){
                auto &output=additionalDrainAudio_[route];
                s.position->copyAdditionalVst3Output(additionalRoutes_[route],output.data(),frames);
                std::fill(output.begin()+2*(*additionalRestartPrefix_),output.begin()+2*frames,0.f);
            }
            mixedAdditionalCover_=!additionalRoutes_.empty();
        }
        // The replacement's actual samples can preserve an authored step
        // that a fade from the previous sample would otherwise round off.
        unsigned verifiedFade=0;
        const bool checkingLiveOpeningFade=verifyLiveOpeningHandoffFade_;
        if(verifyOpeningHandoffFade_ || verifyLiveOpeningHandoffFade_){
            const auto count=std::min(restartFadeRemaining_,unsigned(frames)-outgoingFrames);
            if(suspended || restartEditCount_ || !manualHistory_->complete() || !manualHistory_->published().empty() ||
               !additionalRoutes_.empty())verifyOpeningHandoffFade_=verifyLiveOpeningHandoffFade_=false;
            else if(count){
                const bool matches=verifyLiveOpeningHandoffFade_?liveOpeningMatches:
                    matchesOpeningAudio(out,frame_+prefix_+outgoingFrames,outgoingFrames,count);
                if(matches)
                    verifiedFade=count;
                else verifyOpeningHandoffFade_=verifyLiveOpeningHandoffFade_=false;
            }
            restartFadeRemaining_-=verifiedFade;
            if(!restartFadeRemaining_)verifyOpeningHandoffFade_=verifyLiveOpeningHandoffFade_=false;
        }
        if(checkingLiveOpeningFade){
            if(traceRestartTiming_){
                if(!liveOpeningFadeSkipped_)liveOpeningFadeFirst_=frame_+outgoingFrames;
                liveOpeningFadeSkipped_+=verifiedFade;
                if(!verifyLiveOpeningHandoffFade_){
                    openingCoverFadeAt_.store(liveOpeningFadeFirst_,std::memory_order_relaxed);
                    openingCoverFadeSkipped_.store(liveOpeningFadeSkipped_,std::memory_order_release);
                }
            }
            if(!verifyLiveOpeningHandoffFade_ && restartCover_.phase.load(std::memory_order_acquire)==Phase::Active)
                restartCover_.phase.store(Phase::Retired,std::memory_order_release);
        }
        // Ports without an outgoing sample use the same incoming ramp.
        const auto incomingFade=restartFadeRemaining_;
        smoothRestartOutput(out,unsigned(frames),outgoingFrames+verifiedFade);
        additionalSilentPrefix_=std::max(outgoingFrames,
            std::min(unsigned(frames),originDrainRemaining_));
        const auto skipped=additionalSilentPrefix_-outgoingFrames;
        additionalFadeRemaining_=incomingFade-std::min(incomingFade,skipped);
        if(originDrainRemaining_){
            // The fresh pool starts at the wrap. Replace its initial prefix
            // with audio already submitted to the ordinary receiver.
            const auto count=std::min(unsigned(frames),originDrainRemaining_);
            origin_->render(drainScratch_.data(),frames);
            if(origin_->takeProcessingError()){fail(origin_->processingErrorReason());std::fill_n(out,frames*2,0.f);return;}
            std::copy_n(drainScratch_.data(),count*2,out);
            for(std::size_t b=0;b<buses_.size();++b){
                if(!origin_->copyOutputBus(originOutputOrder_[b],drainScratch_.data(),frames)){fail();std::fill_n(out,frames*2,0.f);return;}
                std::copy_n(drainScratch_.data(),count*2,buses_[b].data());
            }
            originDrainRemaining_-=count;
            if(!originDrainRemaining_)handoffDrained_.store(true,std::memory_order_release);
        }else if(originQuiesced_){
            if(!drainPreview(out,frames,previewDelays_,quiescedPreviewFrames_,quiescedPreviewBridge_,!compensatedPreview_.empty())){
                fail();std::fill_n(out,frames*2,0.f);return;
            }
        }else if(preview_){
            if(previewDamperHeld_ || origin_->logicalVoices())previewRemaining_=UINT64_MAX;
            else if(previewRemaining_==UINT64_MAX && previewTail_ && *previewTail_!=UINT32_MAX){
                const auto delay=compensatedPreview_.empty()?latencyFrames():origin_->latencyFrames()+previewDelays_.front().delayFrames();
                previewRemaining_=std::uint64_t(*previewTail_)+delay;
            }
            const int count=int(std::min<std::uint64_t>(frames,previewRemaining_));
            if(count){origin_->render(scratch_.data(),count);if(origin_->takeProcessingError()){fail();std::fill_n(out,frames*2,0.f);return;}
                for(std::size_t b=0;b<buses_.size();++b){
                    if(originOutputOrder_[b]==missingPluginPort)std::fill_n(scratch_.data(),count*2,0.f);
                    else if(originSeparatesOutputs_ && !origin_->copyOutputBus(originOutputOrder_[b],scratch_.data(),count)){
                        fail();std::fill_n(out,frames*2,0.f);return;
                    }
                    previewDelays_[b].process(scratch_.data(),count);
                    if(!mixPreviewBus(out,b,count,!compensatedPreview_.empty())){
                        fail();std::fill_n(out,frames*2,0.f);return;
                    }
                }
                if(!compensatedPreview_.empty())compensatedPreviewFrames_=count;
            }
            if(previewRemaining_!=UINT64_MAX){previewRemaining_-=count;if(!previewRemaining_)preview_=false;}
        }else if(!originQuiesced_ && (descriptor_.kind=="clap" || origin_->requiresIdleEventProcessing())){
            // CLAP needs its audio-owner flush/process pump. An isolated VST3
            // editor also returns native GUI feedback through audio replies;
            // a dormant original instance otherwise never publishes its edits.
            // Only explicit preview output is audible.
            origin_->render(scratch_.data(),frames);
            if(origin_->takeProcessingError()){fail(origin_->processingErrorReason());std::fill_n(out,frames*2,0.f);return;}
        }
        if(!drainPreview(out,frames,retiringPreviewDelays_,retiringPreviewFrames_,retiringPreviewBridge_,!retiringCompensatedPreview_.empty())){
            fail();std::fill_n(out,frames*2,0.f);return;
        }
        for(int n=0;n<frames*2;++n)if(!std::isfinite(out[n])){fail();std::fill_n(out,frames*2,0.f);return;}rendered_=frames;
        const auto last=restartFadeRemaining_?outgoingFrames:unsigned(frames);
        if(last)for(std::size_t route=0;route<additionalRoutes_.size();++route){
            copyAdditionalVst3Output(additionalRoutes_[route],scratch_.data(),frames);
            std::copy_n(scratch_.data()+2*(last-1),2,lastAdditionalAudio_[route].data());
        }
    }
};
}
struct EngineProgramSourcesUpdate::Impl {
    enum class Phase {Queued,Adopted,Rejected};
    std::atomic<Phase> phase{Phase::Queued};
    std::shared_ptr<const RenderPlan> plan;std::uint32_t mask=0;
    std::array<std::array<PluginProgramPlanPatch,3>,32> patches;
};
EngineProgramSourcesUpdate::EngineProgramSourcesUpdate():impl_(std::make_unique<Impl>()){}
EngineProgramSourcesUpdate::~EngineProgramSourcesUpdate()=default;
void EngineProgramSourcesUpdate::reject()noexcept{auto expected=Impl::Phase::Queued;impl_->phase.compare_exchange_strong(expected,Impl::Phase::Rejected,std::memory_order_acq_rel);}
struct EngineProgramLoopUpdate::Impl {
    enum class Phase {Preparing,Ready,Adopted,Rejected};
    std::atomic<Phase> phase{Phase::Preparing};
    std::uint32_t mask=0,baseMask=0,patchMask=0;std::size_t channel=0,position=0,positionsPerSource=3;
    std::atomic<std::uint64_t> handoffDeferrals{0};std::uint64_t reserveDeferrals=0;
    std::shared_ptr<const unsigned> owner;
    std::array<TimelineSource::LoopPatch,32> patches;
    std::array<std::unique_ptr<TimelineSource>,32> created;
    std::unique_ptr<PluginProgramPositionJob> job;
};
EngineProgramLoopUpdate::EngineProgramLoopUpdate():impl_(std::make_unique<Impl>()){}
EngineProgramLoopUpdate::~EngineProgramLoopUpdate()=default;
std::uint64_t EngineProgramLoopUpdate::handoffDeferrals()const noexcept{return impl_->handoffDeferrals.load(std::memory_order_relaxed);}
bool EngineProgramLoopUpdate::adopted()const noexcept{return impl_->phase.load(std::memory_order_acquire)==Impl::Phase::Adopted;}
bool EngineProgramLoopUpdate::rejected()const noexcept{return impl_->phase.load(std::memory_order_acquire)==Impl::Phase::Rejected;}
std::optional<std::pair<unsigned,unsigned>> EngineProgramLoopUpdate::unstartedLastPosition()const noexcept{
    const auto &u=*impl_;
    if(u.phase.load(std::memory_order_acquire)!=Impl::Phase::Preparing || u.job ||
       u.positionsPerSource<2 || u.position+1!=u.positionsPerSource)return {};
    return std::pair{unsigned(u.position),unsigned(u.positionsPerSource)};
}
void EngineProgramLoopUpdate::reject()noexcept{
    auto phase=impl_->phase.load(std::memory_order_acquire);
    while((phase==Impl::Phase::Preparing || phase==Impl::Phase::Ready) && !impl_->phase.compare_exchange_weak(phase,Impl::Phase::Rejected,std::memory_order_acq_rel)){}
    if(impl_->job)impl_->job->cancel();
}
static_assert(std::atomic<TimelineSource *>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free && std::atomic<std::size_t>::is_always_lock_free, "Program source publication must not use hidden locks");
struct EngineProgramSources::Impl {
    std::array<std::shared_ptr<PreparedProgramPosition>,32> mirrors;
    std::array<std::atomic<PreparedProgramPosition *>,32> mirrorViews{};
    std::array<std::unique_ptr<TimelineSource>,32> sources; // Control-owner lifetime storage.
    std::array<std::atomic<TimelineSource *>,32> published{};std::atomic<std::uint32_t> mask{0};
    std::filesystem::path root,overrideFile,worker;std::string overrideKind,overrideAsset;double rate=48000;bool offline=false;std::uint32_t bridge=512;
    std::shared_ptr<const unsigned> loopIdentity=std::make_shared<const unsigned>(0);
    std::shared_ptr<EngineProgramLoopUpdate> loopPending; // Control owner; audio only borrows the published update.
    std::shared_ptr<EngineProgramSourcesUpdate> pending; // Control owner only.
    bool traceStandbyConsumed=false; // Deferred until linear handoffs settle.
    std::uint32_t directVst3Protection=0;
    std::atomic<std::uint64_t> *loopMode=nullptr;
};
static std::uint32_t protectedProgramLatency(const RenderPlan &plan,const Channel &channel,
                                             std::uint32_t native,std::uint32_t floor) noexcept {
    if(channel.kind!="vst3" || floor<=native)return 0;
    const auto span=plan.loopEnd>plan.loopStart?plan.loopEnd-plan.loopStart:0;
    // The prepared loop must still have room to drain before its next wrap.
    return span && floor>=span?0:floor;
}
void EngineProgramSources::finishNoteUpdate(){
    if(impl_->loopPending){const auto phase=impl_->loopPending->impl_->phase.load(std::memory_order_acquire);
        if(phase==EngineProgramLoopUpdate::Impl::Phase::Adopted){
            bool draining=false;for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire);source && !source->handoffDrained())draining=true;
            if(draining){
                for(auto &patch:impl_->loopPending->impl_->patches)if(patch.drainingSlot<patch.positions.size() && patch.positions[patch.drainingSlot])patch.positions[patch.drainingSlot]->instrument().mainThreadTick();
                return;
            }
        }
        if(phase==EngineProgramLoopUpdate::Impl::Phase::Adopted || phase==EngineProgramLoopUpdate::Impl::Phase::Rejected){
            // Replay jobs borrow this source's preset cache. Join them before
            // releasing our handle: callers may retain old positions longer
            // than the source owner itself, but may not retain cache borrowers.
            for(std::size_t i=0;i<impl_->published.size();++i)if(impl_->loopPending->impl_->patchMask&(std::uint32_t(1)<<i)){
                auto *source=impl_->loopPending->impl_->created[i]?impl_->loopPending->impl_->created[i].get():impl_->published[i].load(std::memory_order_acquire);
                if(source)source->cancelHandoffReservation();
            }
            for(auto &patch:impl_->loopPending->impl_->patches)for(auto &position:patch.positions)if(position)position->stopProcessing();
            impl_->loopPending->impl_->job.reset();
            for(auto &patch:impl_->loopPending->impl_->patches)for(auto &job:patch.oldJobs)job.reset();
            auto &created=impl_->loopPending->impl_->created;
            if(phase==EngineProgramLoopUpdate::Impl::Phase::Adopted)for(std::size_t i=0;i<created.size();++i)if(created[i])impl_->sources[i]=std::move(created[i]);
            impl_->loopPending.reset();
        }}
    if(!impl_->pending)return;const auto phase=impl_->pending->impl_->phase.load(std::memory_order_acquire);
    if(phase==EngineProgramSourcesUpdate::Impl::Phase::Queued)return;
    const bool adopted=phase==EngineProgramSourcesUpdate::Impl::Phase::Adopted;
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire))source->finishNoteUpdate(impl_->pending->impl_->plan,adopted);
    impl_->pending.reset();
}
std::shared_ptr<EngineProgramSourcesUpdate> EngineProgramSources::prepareNoteUpdate(std::shared_ptr<const RenderPlan> next,std::uint64_t prefix){
    finishNoteUpdate();if(impl_->pending || impl_->loopPending || !next)return {};
    std::uint32_t mask=0;for(const auto &r:next->pluginProgramReceivers){if(r.channel>=32)return {};mask|=std::uint32_t(1)<<r.channel;}
    if(mask!=impl_->mask)return {};
    auto update=std::shared_ptr<EngineProgramSourcesUpdate>(new EngineProgramSourcesUpdate);update->impl_->plan=next;update->impl_->mask=mask;
    for(std::size_t i=0;i<impl_->published.size();++i)if(auto *source=impl_->published[i].load(std::memory_order_acquire)){
        auto patch=source->prepareNotePatch(next,prefix);if(!patch)return {};
        for(auto &slot:update->impl_->patches[i])slot=*patch;
    }
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire))source->pendingNoteUpdate(true);
    impl_->pending=update;return update;
}
bool EngineProgramSources::canAdoptNoteUpdate(const EngineProgramSourcesUpdate &update)const noexcept{
    if(update.impl_->phase.load(std::memory_order_acquire)!=EngineProgramSourcesUpdate::Impl::Phase::Queued || update.impl_->mask!=impl_->mask)return false;
    for(std::size_t i=0;i<impl_->published.size();++i)if(auto *source=impl_->published[i].load(std::memory_order_acquire);source && !source->canAdoptNotePatches(update.impl_->patches[i]))return false;
    return true;
}
void EngineProgramSources::adoptNoteUpdate(EngineProgramSourcesUpdate &update)noexcept{
    for(std::size_t i=0;i<impl_->published.size();++i)if(auto *source=impl_->published[i].load(std::memory_order_acquire))source->adoptNotePatches(update.impl_->patches[i]);
    update.impl_->phase.store(EngineProgramSourcesUpdate::Impl::Phase::Adopted,std::memory_order_release);
}
std::shared_ptr<EngineProgramLoopUpdate> EngineProgramSources::prepareLoopUpdate(std::shared_ptr<const RenderPlan> next,std::uint64_t prefix,
    std::span<const Channel> descriptors,std::span<IInstrument *const> origins,
    std::span<const std::vector<std::pair<std::uint32_t,bool>>> initialReads,std::uint32_t replacementMask,
    std::optional<std::uint64_t> linearFrame,std::uint32_t rebuildMask,std::uint32_t graphBudget,bool armFromLinear,bool linearTempo){
    finishNoteUpdate();
    if(impl_->pending || impl_->loopPending || !next || next->loopStart<prefix)return {};
    std::uint32_t mask=0;for(const auto &r:next->pluginProgramReceivers){if(r.channel>=32)return {};mask|=std::uint32_t(1)<<r.channel;}
    const auto base=impl_->mask.load(std::memory_order_acquire);if(!mask || (base&~mask) || (replacementMask&~base))return {};
    if(rebuildMask && ((rebuildMask&~mask) || ((replacementMask|(mask&~base))&~rebuildMask)))return {};
    if(armFromLinear && (linearFrame || replacementMask || mask!=base || (rebuildMask && rebuildMask!=base)))return {};
    if(linearTempo && (!linearFrame || replacementMask || mask!=base))return {};
    if(linearFrame && (!(replacementMask|rebuildMask) || ((mask&~base)&~rebuildMask) ||
        *linearFrame>UINT64_MAX-prefix))return {};
    auto update=std::shared_ptr<EngineProgramLoopUpdate>(new EngineProgramLoopUpdate);auto &u=*update->impl_;u.mask=mask;u.baseMask=base;u.owner=impl_->loopIdentity;
    u.patchMask=rebuildMask?rebuildMask:linearFrame?replacementMask:mask;
    if(linearFrame)u.positionsPerSource=1;
    for(std::size_t i=0;i<impl_->published.size();++i)if(u.patchMask&(std::uint32_t(1)<<i)){
        auto *source=impl_->published[i].load(std::memory_order_acquire);
        const bool replacing=(replacementMask&(std::uint32_t(1)<<i))!=0;
        if(!source || replacing){
            if(i>=descriptors.size() || i>=origins.size() || !origins[i] || (!isPluginKind(descriptors[i].kind)))return {};
            auto descriptor=descriptors[i];if(!impl_->overrideFile.empty() && descriptor.kind==impl_->overrideKind && descriptor.asset==impl_->overrideAsset)descriptor.asset=pathToUtf8(impl_->overrideFile);
            if(replacing){
                if(!source)return {};
                u.patches[i]=source->loopPatch(next,prefix,std::move(descriptor),origins[i],graphBudget);
                u.patches[i].linearFrame=linearFrame;
                continue;
            }
            const auto protection=protectedProgramLatency(*next,descriptor,origins[i]->latencyFrames(),
                                                           std::min(graphBudget,impl_->directVst3Protection));
            u.created[i]=std::make_unique<TimelineSource>(next,i,descriptor,origins[i],impl_->root,impl_->rate,
                impl_->offline,*impl_->loopMode,impl_->worker,impl_->bridge,prefix,true,protection);
            source=u.created[i].get();
            if(i<initialReads.size())for(const auto &[id,enabled]:initialReads[i])if(!source->setAutomationRead(id,enabled))throw std::invalid_argument("Initial program read policy target is unavailable");
        }
        u.patches[i]=source->loopPatch(next,prefix);
        u.patches[i].linearFrame=linearFrame;
        u.patches[i].armFromLinear=armFromLinear;
        u.patches[i].linearTempo=linearTempo;
    }
    impl_->loopPending=update;return update;
}
IInstrument *EngineProgramSources::stagedLoopSource(const EngineProgramLoopUpdate &update,std::size_t channel)const noexcept{
    const auto &u=*update.impl_;if(channel>=32 || u.owner.get()!=impl_->loopIdentity.get() || u.phase.load(std::memory_order_acquire)!=EngineProgramLoopUpdate::Impl::Phase::Ready)return nullptr;
    return u.created[channel]?u.created[channel].get():impl_->published[channel].load(std::memory_order_acquire);
}
bool EngineProgramSources::loopUpdateBlocksReads(std::size_t channel)const noexcept{
    if(!impl_->loopPending || channel>=32)return false;
    const auto &update=*impl_->loopPending->impl_;
    if(!(update.patchMask&(std::uint32_t(1)<<channel)))return false;
    const auto phase=update.phase.load(std::memory_order_acquire);
    return phase==EngineProgramLoopUpdate::Impl::Phase::Preparing || phase==EngineProgramLoopUpdate::Impl::Phase::Ready;
}
bool EngineProgramSources::loopUpdateDraining()const noexcept{
    if(!impl_->loopPending || impl_->loopPending->impl_->phase.load(std::memory_order_acquire)!=EngineProgramLoopUpdate::Impl::Phase::Adopted)return false;
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire);source && !source->handoffDrained())return true;
    return false;
}
bool EngineProgramSources::canKeepCancelledOutgoing(std::size_t channel,const LoopPlaybackPublication &publication,
                                                     std::uint64_t frame)const noexcept{
    const auto *timeline=static_cast<const TimelineSource *>(source(channel));
    return timeline && timeline->canKeepCancelledOutgoing(publication,frame);
}
bool EngineProgramSources::pumpLoopUpdate(EngineProgramLoopUpdate &update){
    using Phase=EngineProgramLoopUpdate::Impl::Phase;auto &u=*update.impl_;
    if(impl_->loopPending.get()!=&update)return false;
    const auto phase=u.phase.load(std::memory_order_acquire);if(phase==Phase::Ready)return true;if(phase!=Phase::Preparing)return false;
    try{
        while(u.channel<impl_->published.size() && !(u.patchMask&(std::uint32_t(1)<<u.channel)))++u.channel;
        if(u.channel==impl_->published.size()){
            for(std::size_t i=0;i<impl_->published.size();++i){auto *source=u.created[i]?u.created[i].get():impl_->published[i].load(std::memory_order_acquire);if(source && !source->applyLoopReads(u.patches[i]))throw std::runtime_error("Loop update automation read state changed");}
            u.phase.store(Phase::Ready,std::memory_order_release);return true;
        }
        auto &source=*(u.created[u.channel]?u.created[u.channel].get():impl_->published[u.channel].load(std::memory_order_acquire));auto &patch=u.patches[u.channel];
        if(!u.job){
            // Candidate cold loads share the control owner with live refill.
            // Do not postpone a completed/current replay behind another load.
            for(const auto &view:impl_->published)if(auto *active=view.load(std::memory_order_acquire);active && active->loopReplayPreparing()){++u.reserveDeferrals;return false;}
            if(u.reserveDeferrals && std::getenv("CENTWEAVE_TRACE_LOOP_PREPARATION"))std::cerr<<"LOOP_UPDATE_RESERVE deferredPumps="<<u.reserveDeferrals<<'\n';
            u.reserveDeferrals=0;
            u.job=source.loopJob(patch);
            if(!u.job)u.phase.store(Phase::Rejected,std::memory_order_release);
            return false;
        }
        u.job->pump();const auto status=u.job->status();
        if(status.phase==PluginProgramPositionJob::Phase::Ready){auto position=u.job->take(0);if(!position)throw std::runtime_error("Loop update position expired");source.validateLoopPosition(*position,patch);patch.positions[u.position++]=std::move(position);u.job.reset();if(u.position==u.positionsPerSource){u.position=0;++u.channel;}}
        else if(status.phase!=PluginProgramPositionJob::Phase::Replaying)throw std::runtime_error(status.error.empty()?"Loop update preparation failed":status.error);
        return false;
    }catch(...){u.phase.store(Phase::Rejected,std::memory_order_release);throw;}
}
bool EngineProgramSources::tempoReplayOutdated(const EngineProgramLoopUpdate &update)const noexcept{
    const auto &candidate=*update.impl_;
    for(auto bits=candidate.patchMask;bits;bits&=bits-1){
        const auto channel=std::countr_zero(bits);
        if(const auto *source=impl_->published[channel].load(std::memory_order_acquire);
           source && source->tempoReplayOutdated(candidate.patches[channel]))return true;
    }
    return false;
}
bool EngineProgramSources::tryAdoptLoopUpdate(EngineProgramLoopUpdate &update,bool retainRecordingTails,
    std::optional<LoopActivation> activation)noexcept{
    using Phase=EngineProgramLoopUpdate::Impl::Phase;auto &u=*update.impl_;
    if(u.phase.load(std::memory_order_acquire)!=Phase::Ready || u.baseMask!=impl_->mask.load(std::memory_order_acquire) || u.owner.get()!=impl_->loopIdentity.get())return false;
    std::array<TimelineSource *,32> sources{};std::uint32_t locked=0;
    auto release=[&]{for(std::size_t i=0;i<sources.size();++i)if(locked&(std::uint32_t(1)<<i))sources[i]->leaveHandoff();};
    for(std::size_t i=0;i<sources.size();++i)if(u.patchMask&(std::uint32_t(1)<<i)){
        auto *source=u.created[i]?u.created[i].get():impl_->published[i].load(std::memory_order_acquire);sources[i]=source;
        if(!source || !source->enterHandoff()){u.handoffDeferrals.fetch_add(1,std::memory_order_relaxed);release();return false;}locked|=std::uint32_t(1)<<i;
    }
    for(std::size_t i=0;i<sources.size();++i)if(sources[i] && !sources[i]->canHandoff(u.patches[i],retainRecordingTails,
        activation?std::optional{activation->outgoingFrame}:std::nullopt)){release();return false;}
    // Mutate only unpublished candidate DSP. No live source changes unless all succeed.
    for(std::size_t i=0;i<sources.size();++i)if(sources[i] && !sources[i]->inheritLoopManual(u.patches[i],impl_->mirrorViews[i].load(std::memory_order_acquire))){u.phase.store(Phase::Rejected,std::memory_order_release);release();return false;}
    if(activation){
        auto token=activation->token;
        if((token&1) || !impl_->loopMode->compare_exchange_strong(token,token|1,std::memory_order_acq_rel)){
            u.phase.store(Phase::Rejected,std::memory_order_release);release();return false;
        }
    }
    for(std::size_t i=0;i<sources.size();++i)if(sources[i])sources[i]->handoffLoop(u.patches[i],retainRecordingTails);
    for(std::size_t i=0;i<sources.size();++i)if(u.created[i])impl_->published[i].store(sources[i],std::memory_order_release);
    impl_->mask.store(u.mask,std::memory_order_release);u.phase.store(Phase::Adopted,std::memory_order_release);release();return true;
}
EngineProgramSources::EngineProgramSources(const Document &d,const RenderPlan &plan,std::span<const std::unique_ptr<IInstrument>> origins,
        const std::filesystem::path &asset,double rate,bool offline,std::atomic<std::uint64_t> &loopMode,
        const std::filesystem::path &worker,std::uint32_t bridge,std::uint32_t directVst3Protection,
        std::uint32_t deferredMirrors):impl_(std::make_unique<Impl>()){
    impl_->loopMode=&loopMode;
    const auto replay=compileProgramClipReplayPlan(d,plan,rate);auto owned=replay.plan;const bool file=!std::filesystem::is_directory(asset);
    impl_->root=file?std::filesystem::absolute(asset).parent_path():std::filesystem::absolute(asset);if(file){impl_->overrideFile=std::filesystem::absolute(asset);impl_->overrideKind=d.channels[0].kind;impl_->overrideAsset=d.channels[0].asset;}
    impl_->rate=rate;impl_->offline=offline;impl_->worker=worker;impl_->bridge=bridge;
    if(!offline && worker.empty())impl_->directVst3Protection=directVst3Protection;
    refreshManualMirrors(d.channels,origins,deferredMirrors);
    std::uint32_t mask=0;for(const auto &r:plan.pluginProgramReceivers)mask|=std::uint32_t(1)<<r.channel;
    std::uint32_t existingBudget=0;
    if(!offline)for(const auto &origin:origins)existingBudget=std::max(existingBudget,origin->latencyFrames());
    std::array<unsigned,32> receiverCounts{};
    for(const auto &receiver:owned->pluginProgramReceivers)++receiverCounts[receiver.channel];
    const auto loopFrames=plan.loopEnd>plan.loopStart?plan.loopEnd-plan.loopStart:0;
    for(std::size_t i=0;i<d.channels.size();++i)if(mask&(std::uint32_t(1)<<i)){
        auto c=d.channels[i];
        if(file)c.asset=pathToUtf8(impl_->overrideFile);
        const auto native=origins[i]->latencyFrames();
        // Move a bounded amount of already-paid mixer compensation inside
        // the independent receiver. Its replacement can then use that delay
        // without resizing the playing graph or delaying parallel tracks.
        // Each receiver owns its own delay line, so divide the optional
        // padding across the group rather than reserving it for every voice.
        const auto reserve=primaryHistoryReserveFrames/std::max(1u,receiverCounts[i]);
        const auto floor=static_cast<std::uint32_t>(std::min<std::uint64_t>(existingBudget,
            std::uint64_t(native)+reserve));
        const auto share=floor>native && (!loopFrames || floor<loopFrames)?floor:0;
        const auto protection=protectedProgramLatency(plan,c,native,impl_->directVst3Protection);
        impl_->sources[i]=std::make_unique<TimelineSource>(owned,i,c,origins[i].get(),impl_->root,rate,
            offline,loopMode,worker,bridge,replay.prefixFrames,false,std::max(share,protection));
        impl_->published[i].store(impl_->sources[i].get(),std::memory_order_release);
    }
    impl_->mask.store(mask,std::memory_order_release);
}
EngineProgramSources::~EngineProgramSources(){
    // Impl destroys loopPending before sources. Remove every borrowed pointer
    // while the retained update still owns its outgoing positions.
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire))source->cancelHandoffDrain();
    if(impl_->loopPending){impl_->loopPending->reject();impl_->loopPending->impl_->job.reset();
        for(auto &patch:impl_->loopPending->impl_->patches)for(auto &job:patch.oldJobs)job.reset();}
}
std::uint32_t EngineProgramSources::mask()const noexcept{return impl_->mask.load(std::memory_order_acquire);}
IInstrument *EngineProgramSources::source(std::size_t i)const noexcept{return i<32?impl_->published[i].load(std::memory_order_acquire):nullptr;}
void EngineProgramSources::seek(std::uint64_t frame){
    for(auto &view:impl_->published)
        if(auto *source=view.load(std::memory_order_acquire))source->cancelHandoffDrain();
    if(impl_->loopPending)impl_->loopPending->reject();
    if(impl_->pending)impl_->pending->reject();
    finishNoteUpdate();
    bool reserved=false;
    for(auto &view:impl_->published)
        if(auto *source=view.load(std::memory_order_acquire))
            reserved=source->seek(frame,!reserved) || reserved;
    // Initialize at most one live standby independently of the immutable reserve.
    // Its worker can catch up after manual edits make reserved samples obsolete.
    if(!impl_->offline)for(auto &view:impl_->published)
        if(auto *source=view.load(std::memory_order_acquire);source &&
           source->serviceLinearSpare(true,false,true))break;
}
void EngineProgramSources::reset(){for(auto &view:impl_->mirrorViews)if(auto *p=view.load(std::memory_order_acquire))p->clearMirroredManualState(true);for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->cancelHandoffDrain();if(impl_->loopPending)impl_->loopPending->reject();if(impl_->pending)impl_->pending->reject();finishNoteUpdate();for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->clear();}
void EngineProgramSources::syncLoopTransport()noexcept{for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->syncLoopTransport();}
bool EngineProgramSources::loop(std::uint32_t channels)noexcept{
    bool result=true;
    for(std::size_t i=0;i<impl_->published.size();++i)if(channels&(std::uint32_t(1)<<i))
        if(auto *source=impl_->published[i].load(std::memory_order_acquire);source && !source->loop())result=false;
    return result;
}
bool EngineProgramSources::drainingOrdinarySource(std::size_t channel)const noexcept{
    const auto *source=impl_->published[channel].load(std::memory_order_acquire);
    return source && source->drainingOrdinarySource();
}
void EngineProgramSources::setAdditionalOutputRoutes(std::size_t i,std::span<const Vst3OutputIdentity> routes)noexcept{
    if(auto *s=static_cast<TimelineSource *>(source(i)))s->setAdditionalOutputRoutes(routes);
}
void EngineProgramSources::quiesceOrigin(std::size_t i)noexcept{
    static_cast<TimelineSource *>(source(i))->quiesceOrigin();
}
bool EngineProgramSources::canAdoptOriginReplacement(std::size_t i)const noexcept{
    const auto *timeline=static_cast<const TimelineSource *>(source(i));
    return !timeline || timeline->canAdoptOriginReplacement();
}
bool EngineProgramSources::retiringOriginBridge(std::size_t i)const noexcept{
    const auto *timeline=static_cast<const TimelineSource *>(source(i));
    return timeline && timeline->retiringOriginBridge();
}
void EngineProgramSources::discardRetiringOriginBridge(std::size_t i)noexcept{
    if(auto *timeline=static_cast<TimelineSource *>(source(i)))timeline->discardRetiringOriginBridge();
}
bool EngineProgramSources::prepareOriginReplacement(std::size_t i,const IInstrument &candidate,
        std::uint32_t graphBudget,std::uint32_t graphCapacity,PreparedProgramOrigin &prepared)const{
    const auto *s=static_cast<const TimelineSource *>(source(i));
    return s && s->prepareOriginReplacement(candidate,graphBudget,graphCapacity,prepared);
}
void EngineProgramSources::adoptOriginReplacement(std::size_t i,IInstrument &candidate,
                                                  PreparedProgramOrigin &prepared,bool audition)noexcept{
    static_cast<TimelineSource *>(source(i))->adoptOriginReplacement(candidate,prepared,audition);
}
std::span<const float> EngineProgramSources::compensatedOriginPreview(std::size_t i,std::size_t output,int frames)const noexcept{
    const auto *s=static_cast<const TimelineSource *>(source(i));
    return s?s->compensatedOriginPreview(output,frames):std::span<const float>{};
}
bool EngineProgramSources::canExtendOriginPreviewLatency(std::uint32_t frames)const noexcept{
    for(const auto &view:impl_->published)
        if(const auto *s=view.load(std::memory_order_acquire);s && !s->canExtendOriginPreviewLatency(frames))return false;
    return true;
}
void EngineProgramSources::extendOriginPreviewLatency(std::uint32_t frames,std::uint32_t fade)noexcept{
    for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->extendOriginPreviewLatency(frames,fade);
}
void EngineProgramSources::preview(std::size_t i)noexcept{if(auto *s=static_cast<TimelineSource *>(source(i)))s->preview();}
void EngineProgramSources::setPreviewDamperHeld(std::size_t i,bool held)noexcept{
    if(auto *s=static_cast<TimelineSource *>(source(i)))s->setPreviewDamperHeld(held);
}
void EngineProgramSources::clearPreview()noexcept{for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->clearPreview();}
void EngineProgramSources::captureRestartEdits(std::size_t channel,std::uint64_t frame,ProgramRestartEdits &saved) const {
    if(const auto *s=static_cast<const TimelineSource *>(source(channel)))s->captureRestartEdits(frame,saved);
}
bool EngineProgramSources::restoreRestartEdits(std::size_t channel,const ProgramRestartEdits &saved) noexcept {
    auto *s=static_cast<TimelineSource *>(source(channel));
    return s && s->restoreRestartEdits(saved);
}
void EngineProgramSources::panic()noexcept{for(auto &view:impl_->mirrorViews)if(auto *p=view.load(std::memory_order_acquire))p->clearMirroredManualState();for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->abort();}
bool EngineProgramSources::setAutomationRead(std::size_t i,std::uint32_t id,bool enabled){
    // Candidate replay captures the read policy of the sources it will adopt.
    if(loopUpdateBlocksReads(i))return false;
    finishNoteUpdate();auto *s=static_cast<TimelineSource *>(source(i));return s && s->setAutomationRead(id,enabled);
}
void EngineProgramSources::refreshManualMirrors(std::span<const Channel> channels,
        std::span<const std::unique_ptr<IInstrument>> origins,std::uint32_t deferredMirrors){
    // Stopped device/control owner only. Build first, then publish atomically.
    std::array<std::shared_ptr<PreparedProgramPosition>,32> next;
    for(std::size_t i=0;i<std::min<std::size_t>({32,channels.size(),origins.size()});++i)
        if(!(deferredMirrors&(1u<<i)) && isPluginKind(channels[i].kind))
            next[i]=PreparedProgramPosition::manualMirror(i,*origins[i],impl_->rate);
    for(std::size_t i=0;i<32;++i)swapManualMirror(i,next[i]);
}
void EngineProgramSources::swapManualMirror(std::size_t channel,std::shared_ptr<PreparedProgramPosition> &next)noexcept{
    if(channel>=32)return;impl_->mirrors[channel].swap(next);impl_->mirrorViews[channel].store(impl_->mirrors[channel].get(),std::memory_order_release);
}
bool EngineProgramSources::inheritOrdinaryRestartMirror(std::size_t channel,PreparedProgramPosition &next,
        IInstrument &receiver,const RenderPlan &plan,std::uint64_t frame) noexcept {
    const auto *old=impl_->mirrors[channel].get();
    return !old || next.inheritOrdinaryRestartMirror(*old,receiver,plan,frame);
}
std::uint64_t EngineProgramSources::manualMirrorEpoch(std::size_t channel)const noexcept{
    auto *p=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;return p?p->mirrorEpoch():0;
}
void EngineProgramSources::advanceManualClock(std::uint64_t frame)noexcept{
    for(auto &view:impl_->mirrorViews)if(auto *p=view.load(std::memory_order_acquire))p->advanceManualClock(frame);
}
void EngineProgramSources::observeManualParameter(std::size_t channel,std::uint32_t id,double value)noexcept{
    if(channel<32)if(auto *p=impl_->mirrorViews[channel].load(std::memory_order_acquire))p->observeManualParameter(id,value);
}
bool EngineProgramSources::ordinaryManualActive(std::size_t channel,std::uint32_t id)const noexcept{
    if(source(channel))return false;
    auto *p=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;return p && p->mirroredManualActive(id);
}
bool EngineProgramSources::ordinaryHasManualHistory(std::size_t channel)const noexcept{
    const auto *mirror=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;
    return mirror && mirror->hasManualHistory();
}
std::uint32_t EngineProgramSources::ordinaryReleaseFrames(std::uint32_t frames)const noexcept{
    for(std::size_t i=0;i<32;++i)if(!source(i))if(auto *p=impl_->mirrorViews[i].load(std::memory_order_acquire))frames=p->mirroredReleaseFrames(frames);return frames;
}
bool EngineProgramSources::linearRestartInFlight()const noexcept{
    for(const auto &view:impl_->published)
        if(const auto *source=view.load(std::memory_order_acquire);source && source->linearRestartInFlight())return true;
    return false;
}
bool EngineProgramSources::linearRestartNeedsService()const noexcept{
    for(const auto &view:impl_->published)
        if(auto *source=view.load(std::memory_order_acquire);source && source->linearRestartNeedsService())return true;
    return false;
}
unsigned EngineProgramSources::restartBoundary(std::uint64_t frame,unsigned frames)const noexcept{
    for(const auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire))
        frames=source->restartBoundary(frame,frames);
    return frames;
}
bool EngineProgramSources::supportsManualParameter(std::size_t channel,std::uint32_t id)const noexcept{
    if(auto *s=static_cast<TimelineSource *>(source(channel)))return s->supportsControlManualParameter(id);
    auto *p=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;return p && p->supportsMirroredParameter(id);
}
bool EngineProgramSources::setManualParameter(std::size_t channel,std::uint32_t id,double value,bool hold)noexcept{
    if(auto *s=static_cast<TimelineSource *>(source(channel)))return s->setManualParameter(id,value,hold);
    auto *p=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;return p && p->setManualParameter(id,value,hold);
}
bool EngineProgramSources::setManualRead(std::size_t channel,std::uint32_t id,bool enabled)noexcept{
    // The audio owner sees the active receiver's cached IDs, including after a handoff.
    if(auto *s=static_cast<TimelineSource *>(source(channel))) {
        if(id!=UINT32_MAX && !s->supportsManualParameter(id))return true;
        return s->setManualRead(id,enabled);
    }
    auto *p=channel<32?impl_->mirrorViews[channel].load(std::memory_order_acquire):nullptr;
    if(!p || (id!=UINT32_MAX && !p->supportsMirroredParameter(id)))return true;
    return p->setManualRead(id,enabled);
}
void EngineProgramSources::postroll()noexcept{for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))try{s->postroll();}catch(...){s->abort();}}
void EngineProgramSources::mainThreadTick(PluginWorkerAudioClient::Standby *standby,
                                          const PlaybackPlanUpdate *loopReplacement){
    finishNoteUpdate();
    const bool hadStandby=standby && standby->available();
    bool linearRestartInFlight=false;
    for(std::size_t i=0;i<impl_->published.size();++i)if(auto *source=impl_->published[i].load(std::memory_order_acquire)){
        const auto publication=loopReplacement && (loopReplacement->programSourceReplacementMask&(std::uint32_t(1)<<i))?
            loopReplacement->loopPublication:std::shared_ptr<LoopPlaybackPublication>{};
        const bool protectUnchanged=loopReplacement && (loopReplacement->unchangedLoopProgramMask&(std::uint32_t(1)<<i)) &&
            loopReplacement->loopPublication && loopReplacement->loopPublication->phase()==LoopPlaybackPublication::Phase::Queued;
        source->serviceMainThread(standby,publication,protectUnchanged);
        linearRestartInFlight|=source->linearRestartInFlight();
    }
    bool hasLinearSpare=false;
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire))
        hasLinearSpare|=source->serviceLinearSpare(false,!linearRestartInFlight);
    if(!linearRestartInFlight && !hasLinearSpare)
        for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire);source &&
           source->serviceLinearSpare(true,true))break;
    if(hadStandby && !standby->available() && std::getenv("CENTWEAVE_TRACE_LOOP_PREPARATION"))
        impl_->traceStandbyConsumed=true;
    if(linearRestartInFlight)return;
    // Releasing a private SDK instance must not delay an active handoff.
    for(auto &view:impl_->published)if(auto *source=view.load(std::memory_order_acquire)){
        source->collectFinishedOpeningAudio();
        source->flushRestartTrace();
    }
    if(impl_->traceStandbyConsumed){
        impl_->traceStandbyConsumed=false;
        std::cerr<<"PROGRAM_RESTART_STANDBY consumed=1\n";
    }
}
void EngineProgramSources::stopProcessing(){for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))s->stopProcessing();}
bool EngineProgramSources::takeProcessingError()noexcept{bool error=false;for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))error=s->takeProcessingError() || error;return error;}
bool EngineProgramSources::takeOutgoingError()noexcept{
    bool error=false;
    for(auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire))error=s->takeOutgoingError() || error;
    return error;
}
const char *EngineProgramSources::processingErrorReason()const{for(const auto &view:impl_->published)if(auto *s=view.load(std::memory_order_acquire);s && s->failed())return s->processingErrorReason();return "Plugin program playback failed.";}
}
