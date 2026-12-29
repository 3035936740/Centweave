// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "mixer/LatencyDelay.h"
#include "plugins/PluginWorker.h"
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <filesystem>
#include <vector>
#include <utility>
namespace cw {
struct RenderPlan;
struct PlaybackPlanUpdate;
class LoopPlaybackPublication;
struct ProgramRestartEdits;
class PreparedProgramPosition;
struct PreparedProgramOrigin {
    std::array<std::uint8_t,32> outputs{};
    std::vector<LatencyDelay> previewDelays;
    std::vector<std::array<float,512>> compensatedPreview;
    bool separatesOutputs=false;
    std::optional<std::uint32_t> tail;
};
class EngineProgramSourcesUpdate {
    struct Impl;std::unique_ptr<Impl> impl_;
    EngineProgramSourcesUpdate();friend class EngineProgramSources;
public:
    ~EngineProgramSourcesUpdate();
    void reject()noexcept;
};
class EngineProgramLoopUpdate {
    struct Impl;std::unique_ptr<Impl> impl_;
    EngineProgramLoopUpdate();friend class EngineProgramSources;
public:
    ~EngineProgramLoopUpdate();
    // Control owner only, before/after audio publication has been withdrawn.
    void reject()noexcept;
    bool adopted()const noexcept;
    bool rejected()const noexcept;
    // Control owner. The final position has yet to begin preparation.
    std::optional<std::pair<unsigned,unsigned>> unstartedLastPosition()const noexcept;
    std::uint64_t handoffDeferrals()const noexcept; // Diagnostic: boundaries deferred by a control visit.
};
// Independent playback sources; the ordinary instruments remain the editable
// project preset and live input receivers. Lifecycle methods require quiescence.
class EngineProgramSources {
    struct Impl;std::unique_ptr<Impl> impl_;
    void finishNoteUpdate();
public:
    EngineProgramSources(const Document &,const RenderPlan &,std::span<const std::unique_ptr<IInstrument>>,
        const std::filesystem::path &asset,double rate,bool offline,std::atomic<std::uint64_t> &loopMode,
        const std::filesystem::path &worker,
        std::uint32_t bridgeFrames,std::uint32_t directVst3Protection=0,std::uint32_t deferredMirrors=0);
    ~EngineProgramSources();
    std::uint32_t mask()const noexcept;
    IInstrument *source(std::size_t)const noexcept;
    void seek(std::uint64_t);
    void reset();
    void captureRestartEdits(std::size_t channel,std::uint64_t frame,ProgramRestartEdits &) const; // Quiescent only.
    bool restoreRestartEdits(std::size_t channel,const ProgramRestartEdits &) noexcept; // After seek, before starting.
    void syncLoopTransport()noexcept;
    bool loop(std::uint32_t channels=UINT32_MAX)noexcept;
    bool drainingOrdinarySource(std::size_t channel)const noexcept; // Audio owner.
    void setAdditionalOutputRoutes(std::size_t,std::span<const Vst3OutputIdentity>)noexcept; // Audio owner, before rendering.
    void quiesceOrigin(std::size_t)noexcept; // Audio owner, before the control owner captures state.
    bool canAdoptOriginReplacement(std::size_t)const noexcept;
    bool retiringOriginBridge(std::size_t)const noexcept;
    void discardRetiringOriginBridge(std::size_t)noexcept; // Playback stopped.
    bool prepareOriginReplacement(std::size_t,const IInstrument &,std::uint32_t graphBudget,
                                  std::uint32_t graphCapacity,PreparedProgramOrigin &)const;
    void adoptOriginReplacement(std::size_t,IInstrument &,PreparedProgramOrigin &,bool audition)noexcept;
    std::span<const float> compensatedOriginPreview(std::size_t,std::size_t,int frames)const noexcept;
    bool canExtendOriginPreviewLatency(std::uint32_t frames)const noexcept;
    void extendOriginPreviewLatency(std::uint32_t frames,std::uint32_t fade)noexcept; // Audio owner.
    void preview(std::size_t)noexcept;
    void setPreviewDamperHeld(std::size_t,bool)noexcept;
    void clearPreview()noexcept;
    void panic()noexcept;
    bool setAutomationRead(std::size_t,std::uint32_t,bool);
    // Metadata is published on the control owner; clock/values on audio owner.
    void refreshManualMirrors(std::span<const Channel>,std::span<const std::unique_ptr<IInstrument>>,
                              std::uint32_t deferredMirrors=0);
    void swapManualMirror(std::size_t,std::shared_ptr<PreparedProgramPosition> &)noexcept;
    bool inheritOrdinaryRestartMirror(std::size_t,PreparedProgramPosition &,IInstrument &,const RenderPlan &,
                                      std::uint64_t frame) noexcept;
    std::uint64_t manualMirrorEpoch(std::size_t)const noexcept;
    void advanceManualClock(std::uint64_t)noexcept;
    void observeManualParameter(std::size_t,std::uint32_t,double)noexcept;
    bool ordinaryManualActive(std::size_t,std::uint32_t)const noexcept;
    bool ordinaryHasManualHistory(std::size_t)const noexcept;
    std::uint32_t ordinaryReleaseFrames(std::uint32_t)const noexcept;
    bool linearRestartNeedsService()const noexcept; // Control owner.
    bool linearRestartInFlight()const noexcept;
    unsigned restartBoundary(std::uint64_t frame,unsigned frames)const noexcept;
    bool supportsManualParameter(std::size_t,std::uint32_t)const noexcept;
    bool setManualParameter(std::size_t,std::uint32_t,double,bool hold)noexcept;
    bool setManualRead(std::size_t,std::uint32_t,bool enabled)noexcept;
    void postroll()noexcept;
    void mainThreadTick(PluginWorkerAudioClient::Standby *standby=nullptr,
                        const PlaybackPlanUpdate *loopReplacement=nullptr);
    void stopProcessing();
    bool takeProcessingError()noexcept;
    bool takeOutgoingError()noexcept;
    const char *processingErrorReason()const;
    // Control owner stages immutable note data; processing owner checks every
    // active/ready prefix and swaps storage without replacing any DSP object.
    std::shared_ptr<EngineProgramSourcesUpdate> prepareNoteUpdate(std::shared_ptr<const RenderPlan>,std::uint64_t prefixFrames);
    bool canAdoptNoteUpdate(const EngineProgramSourcesUpdate &)const noexcept;
    void adoptNoteUpdate(EngineProgramSourcesUpdate &)noexcept;
    // Full next-loop history: cold SDK construction/pumping stays on the
    // control owner, long replay on position jobs. Does not alter live DSP.
    std::shared_ptr<EngineProgramLoopUpdate> prepareLoopUpdate(std::shared_ptr<const RenderPlan>,std::uint64_t prefixFrames,
        std::span<const Channel> descriptors={},std::span<IInstrument *const> origins={},
        std::span<const std::vector<std::pair<std::uint32_t,bool>>> initialReads={},std::uint32_t replacementMask=0,
        std::optional<std::uint64_t> linearFrame={},std::uint32_t rebuildMask=0,std::uint32_t graphBudget=0,
        bool armFromLinear=false,bool linearTempo=false);
    // For replacement bits, the caller owns the new editable instances through
    // preparation and keeps adopted instances alive for the lifetime of the pool.
    IInstrument *stagedLoopSource(const EngineProgramLoopUpdate &,std::size_t)const noexcept; // Control owner, Ready only.
    bool loopUpdateBlocksReads(std::size_t channel)const noexcept;
    bool loopUpdateDraining()const noexcept;
    bool canKeepCancelledOutgoing(std::size_t channel,const LoopPlaybackPublication &,std::uint64_t frame)const noexcept;
    bool pumpLoopUpdate(EngineProgramLoopUpdate &); // Ready, or still preparing; throws on failure.
    bool tempoReplayOutdated(const EngineProgramLoopUpdate &)const noexcept;
    // Processing owner at the loop boundary, before loop(). False makes no
    // changes (including when the GUI is visiting a source); retry next boundary.
    struct LoopActivation {std::uint64_t token,outgoingFrame;};
    bool tryAdoptLoopUpdate(EngineProgramLoopUpdate &,bool retainRecordingTails=true,
                            std::optional<LoopActivation> activation={})noexcept;
};
}
