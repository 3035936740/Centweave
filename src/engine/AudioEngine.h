// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/MidiRecordingClock.h"
#include "core/WavEncoding.h"
#include "engine/ClickTrack.h"
#include "instruments/IInstrument.h"
#include "plugins/NativeSourceStaging.h"
#include "mixer/BusEffects.h"
#include "mixer/LatencyDelay.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <span>
namespace cw {
class MainThreadTasks;
struct PlaybackEvent {
    std::uint64_t frame, id;
    double hz, velocity;
    bool on;
    std::size_t channel = 0;
    bool pitch = false;
    double elapsedSeconds = 0;
    unsigned expression=0; // 1 pressure, 2 brightness.
    double expressionValue=0,pressure=-1,brightness=-1; // Negative held values mean absent.
    bool hasPitchHistory=false;
    std::int64_t pitchOriginFrame=0;
    std::uint64_t pitchAnchorFrame=0;
    double frequencySeconds=0;
    NotePlaybackHistory historyAt(std::uint64_t at,double rate) const noexcept {
        if(!hasPitchHistory){const auto age=elapsedSeconds+double(at-frame)/rate;return {age,hz*age};}
        return {(double(at)-double(pitchOriginFrame))/rate,frequencySeconds+hz*(double(at)-double(pitchAnchorFrame))/rate};
    }
    bool operator==(const PlaybackEvent &) const = default;
};
struct CompiledAutomation {
    struct Point {
        double frame, value;
    };
    bool step = false;
    double musicalSampleRate = 0;
    TempoMap musicalTempo;
    std::vector<Point> points;
    double valueAt(double frame, double fallback) const noexcept;
};
struct RenderPlan {
    std::vector<PlaybackEvent> events;
    std::array<std::array<CompiledAutomation, 2>, 32> automation;
    CompiledAutomation masterAutomation;
    struct PluginCurve {std::size_t channel;std::uint32_t parameter;CompiledAutomation curve;std::size_t bus=SIZE_MAX,slot=SIZE_MAX;std::uint32_t latencyOffset=0;bool isEffect() const {return bus!=SIZE_MAX;}};
    std::vector<PluginCurve> pluginAutomation;
    struct EqCurve {EqAutomationTarget target;CompiledAutomation curve;std::uint32_t latencyOffset=0;};
    std::vector<EqCurve> eqAutomation;
    std::vector<std::uint64_t> pluginAutomationFrames; // Sorted unique point boundaries.
    std::uint64_t length = 0;
    double gain = .7, bpm = 120;
    TempoMap tempo;
    std::vector<std::uint64_t> tempoFrames;
    std::vector<Marker> meters;
    std::uint64_t loopStart = 0, loopEnd = 0;
    std::size_t loopEvent = 0;
    std::vector<PlaybackEvent> loopHeld;
    std::vector<std::pair<double, double>> channels;
};
class PlaybackCompileCancelled final : public std::exception {
public: const char *what() const noexcept override {return "Playback compilation cancelled";}
};
struct PlaybackCancellation {
    const std::atomic<std::uint64_t> *revision=nullptr;
    std::uint64_t expected=0;
    void check() const {if(revision && revision->load(std::memory_order_acquire)!=expected)throw PlaybackCompileCancelled{};}
};
struct PlaybackBindings {
    struct Plugin {std::size_t channel,bus,slot;std::uint32_t parameter,latency;};
    struct Eq {EqAutomationTarget target;std::uint32_t latency;};
    std::vector<Plugin> plugins;
    std::vector<Eq> eq;
};
struct PlaybackCompileContext {
    double rate=48000;
    std::uint64_t generation=0;
    std::shared_ptr<const PlaybackBindings> bindings;
    std::filesystem::path sourceRoot,sourceOverride;
    bool offline=false;
    std::uint64_t frame=0;
    std::string overrideKind,overrideAsset;
    std::uint32_t sourceLatencyBudget=0;
    std::filesystem::path workerExecutable;
    std::array<std::shared_ptr<PreparedPluginSource>,32> nativeSources;
    bool allowNative=false;
    std::uint32_t bridgeFrames=512;
};
struct PlaybackPlanUpdate {
    struct Voice {
        PlaybackEvent on{};
        std::uint64_t end=0;
        std::size_t onIndex=SIZE_MAX,offIndex=SIZE_MAX;
        std::array<std::vector<PlaybackEvent>,3> values; // Pitch, pressure, brightness.
        double valueAt(unsigned lane,std::uint64_t frame,double fallback) const noexcept;
        NotePlaybackHistory historyAt(std::uint64_t frame,double rate) const noexcept;
    };
    struct Delta {std::uint64_t id;Voice before,after;};
    struct Interval {std::uint64_t start,end,maxEnd;std::size_t delta;};
    RenderPlan plan;
    std::uint64_t safeUntil=UINT64_MAX;
    bool loopBoundary=false;
    std::uint32_t sourceWarmFrames=0;
    std::shared_ptr<const PlaybackBindings> bindings;
    std::vector<Delta> deltas; // Sorted by stable runtime ID; compiled off the audio thread.
    std::vector<Interval> intervals; // Balanced implicit tree, sorted by start.
    struct Source {
        std::size_t channel;Channel descriptor;std::unique_ptr<IInstrument> instrument;IInstrument *previous=nullptr;bool previousFailed=false;
        std::shared_ptr<PreparedPluginSource> native;
        std::vector<int> routes; // New resolved routes; becomes old routes during audio adoption.
        std::unique_ptr<std::array<LatencyDelay,32>> delays=std::make_unique<std::array<LatencyDelay,32>>();
        Source(std::size_t c,Channel d,std::unique_ptr<IInstrument> i,std::shared_ptr<PreparedPluginSource> n={}):channel(c),descriptor(std::move(d)),instrument(std::move(i)),native(std::move(n)){}
        Source(Source &&)=default;
        Source &operator=(Source &&)=delete;
        ~Source(){if(native && instrument)native->detach(instrument.get());}
    };
    struct PreviousEvent {PlaybackEvent event;std::size_t index;};
    std::vector<PreviousEvent> previousSourceEvents;
    std::vector<Source> sources; // Worker prepares; GUI reclaims after the audio transition.
    std::uint32_t sourceMask=0;
    bool sourcesAdopted=false;
};
enum class PlaybackQueueResult {Queued,Busy,Unsafe,Stale};
RenderPlan compilePlayback(const Document &,double sampleRate,const PlaybackCancellation & = {});
bool compatiblePlaybackDocuments(const Document &,const Document &);
bool compatiblePlaybackUpdate(const Document &,const Document &,bool native=false); // Also permits prepared zero-latency builtins.
std::unique_ptr<PlaybackPlanUpdate> compilePlaybackChange(const Document &,const Document &,const PlaybackCompileContext &,bool loopBoundary=false,const PlaybackCancellation & = {});
class AudioEngine {
    std::vector<std::unique_ptr<IInstrument>> instruments_;
    std::vector<Channel> preparedChannels_;
    auto audioSources() noexcept {return std::span(audioInstruments_.data(),instruments_.size());}
    std::array<std::vector<int>,32> audioRoutes_;
    std::array<IInstrument *,32> audioInstruments_{}; // Audio owner; GUI never mutates these while processing.
    std::filesystem::path sourceRoot_,sourceOverride_;
    bool offline_=false;
    std::string overrideKind_,overrideAsset_;
    std::uint32_t sourceLatencyBudget_=0;
    std::filesystem::path sourceWorkerExecutable_;
    std::uint32_t sourceBridgeFrames_=512;
    std::array<std::vector<std::unique_ptr<IInstrument>>, 33> effects_;
    std::vector<std::vector<PluginSlot>> preparedEffects_;
    RenderPlan plan_;
    std::unique_ptr<std::atomic<bool>[]> pluginAutomationReads_;
    std::array<std::atomic<bool>,32> nativeTouchReads_{};
    std::array<std::array<std::atomic<bool>,8>,33> effectTouchReads_{};
    std::array<std::array<std::uint32_t,8>,33> effectInputLatency_{};
    std::array<std::array<std::atomic<bool>,9>,33> eqAutomationReads_{};
    std::array<std::uint32_t,33> eqInputLatency_{};
    using PlanUpdate=PlaybackPlanUpdate;
    std::shared_ptr<const PlaybackBindings> playbackBindings_;
    std::atomic<std::uint64_t> playbackGeneration_{0};
    std::atomic<PlanUpdate *> pendingPlan_{nullptr}, retiredPlan_{nullptr};
    std::atomic<bool> automationError_{false};
    std::atomic<bool> planRejected_{false}, planUpdateBusy_{false};
    void clearPlanUpdates() noexcept; // Audio device must be stopped.
    void reclaimPlaybackUpdate(PlanUpdate *) noexcept; // GUI owner; adopted source ownership handoff.
    PlanUpdate *sourceTransition_=nullptr; // Audio owner until all old-source rendering completes.
    unsigned sourceFadeCursor_=0;
    std::uint64_t sourceOldEvent_=0;
    bool sourceHadAudio_=false;
    std::atomic<bool> sourceProcessingError_{false},previousSourceError_{false};
    std::atomic<std::uint32_t> sourceTransitionMask_{0};
    struct RetiredSourceState {Channel before,after;std::string state,error;};
    std::vector<RetiredSourceState> retiredSourceStates_;
    bool retirementStateLost_=false;
    std::uint64_t sourceWaitFrames_=0,renderedFrames_=0;
    bool collectPlaybackDeltas(const PlanUpdate &,std::size_t &) noexcept;
    NoteReadiness sourcesReady(PlanUpdate &) noexcept;
    void installSources(PlanUpdate &) noexcept;
    void finishSourceTransition() noexcept;
    void dispatchPreviousSource(const PlaybackEvent &);
    struct LivePreview {std::uint64_t id=0,first=0;double hz=440,velocity=.8,pressure=-1,brightness=-1;std::size_t channel=0;std::uint64_t pitchFrame=0;double frequencySeconds=0;
        NotePlaybackHistory historyAt(std::uint64_t at,double rate) const noexcept {return {double(at-first)/rate,frequencySeconds+hz*double(at-pitchFrame)/rate};}
    };
    std::unique_ptr<std::array<LivePreview,256>> livePreview_=std::make_unique<std::array<LivePreview,256>>();
    std::unique_ptr<std::array<std::size_t,8192>> liveEditScratch_=std::make_unique<std::array<std::size_t,8192>>();
    bool reconcilePlayback(const PlanUpdate &) noexcept;
    void dispatchPlaybackEvent(const PlaybackEvent &);

    std::array<std::array<LatencyDelay,32>,32> sourceDelays_;
    std::array<LatencyDelay, 33> busDelays_,limiterDelays_;
    LatencyDelay inputDelay_;
    std::atomic<bool> monitorEnabled_{false},inputOnly_{false};
    std::atomic<int> monitorRoute_{0};
    std::atomic<float> monitorGain_{.25118864f};
    const float *callbackInput_=nullptr;
    unsigned callbackInputChannels_=0;
    std::uint32_t callbackInputCursor_=0;
    bool countInRender_=false,postroll_=false; // Audio-owner state; display remains at the cut.
    std::uint32_t masterLimiterLatency_=0;
    std::atomic<std::uint64_t> builtinTailFrames_{144000};
    std::uint32_t latency_ = 0, automationLatency_ = 0;
    struct AtomicStrip {
        std::atomic<float> gain{1}, pan{0};
        std::atomic<bool> muted{false}, solo{false};
        std::atomic<int> route{0};
    };
    std::array<AtomicStrip, 32> channelMix_;
    std::array<AtomicStrip, 33> busMix_;
    std::array<std::atomic<float>, 33> busPeaks_{};
    std::atomic<float> masterGain_{.7f};
    std::size_t busCount_ = 0;
    double sampleRate_ = 48000;
    std::array<BusEffects, 33> busEffects_;
    struct PreviewEvent {
        std::uint64_t id = 0;
        double hz = 440, velocity = .8;
        std::size_t channel = 0;
        bool on = false;
        unsigned expression = 0; // 0 note, 1 pressure, 2 brightness, 3 pitch.
    };
    std::array<PreviewEvent, 256> previewQueue_{};
    std::atomic<unsigned> previewWrite_{0}, previewRead_{0};
    std::atomic<bool> previewPanic_{false}, auditionOnly_{false};
    void drainPreview() noexcept;

    std::size_t event_ = 0;
    std::size_t prefetchEvent_=0;
    bool streamingSources_=false;
    std::string processingErrorReason_;
    void prefetchSources();
    std::uint64_t position_ = 0, endFrame_ = 0,loopOffset_=0;
    std::atomic<std::uint64_t> capturePosition_{0};
    std::atomic<bool> midiLoopRecording_{false};
    std::atomic<std::uint64_t> displayedPosition_{0};
    std::atomic<float> peak_{0};
    std::atomic<bool> loop_{false}, finished_{false};
    void renderSegment(float *, int);
    void processAt(float *,std::uint32_t,std::uint64_t) noexcept;
    MidiRecordingClock midiClock_;
    // Fixed history allocated once before processing; do not inflate stack-resident engines.
    std::unique_ptr<MidiRecordingClock> captureClock_=std::make_unique<MidiRecordingClock>();
    ClickTrack clickTrack_;
    CountIn countIn_;
    std::atomic<bool> metronome_{false};
    std::atomic<std::uint64_t> countInRemaining_{0};

  public:
    std::uint64_t midiEventFirstTimestamp(bool unfolded=false) const noexcept {return (unfolded?*captureClock_:midiClock_).firstTimestamp();}
    std::int64_t midiEventFrameAt(std::uint64_t ns,bool unfolded=false) const noexcept {return (unfolded?*captureClock_:midiClock_).frameAt(ns);}
    std::uint32_t latencyFrames() const {
        return latency_;
    }
    ~AudioEngine();
    void setMetronome(bool enabled) {metronome_.store(enabled,std::memory_order_relaxed);}
    void beginCountIn(int bars,int numerator,int denominator); // Device stopped.
    std::uint64_t countInRemaining() const {return countInRemaining_.load(std::memory_order_relaxed);}
    bool queuePlaybackUpdate(const Document &before, const Document &after,bool loopBoundary=false);
    PlaybackCompileContext playbackCompileContext() const {PlaybackCompileContext result{sampleRate_,playbackGeneration_.load(std::memory_order_relaxed),playbackBindings_,sourceRoot_,sourceOverride_,offline_,position(),overrideKind_,overrideAsset_,sourceLatencyBudget_,sourceWorkerExecutable_};result.bridgeFrames=sourceBridgeFrames_;return result;} // GUI owner.
    PlaybackQueueResult queueCompiledPlayback(std::unique_ptr<PlaybackPlanUpdate> &,std::uint64_t generation); // GUI owner; never compiles.
    bool hasUnappliedPlaybackUpdate(bool sourcesOnly=false) const noexcept {const auto *p=pendingPlan_.load(std::memory_order_acquire);return p && (!sourcesOnly || p->sourceMask!=0);}
    bool playbackUpdatePending() const noexcept {return planUpdateBusy_.load(std::memory_order_acquire);}
    std::uint64_t playbackGeneration() const noexcept {return playbackGeneration_.load(std::memory_order_relaxed);}
    void setMidiLoopRecording(bool enabled) noexcept {midiLoopRecording_.store(enabled,std::memory_order_relaxed);}
    std::uint64_t capturePosition() const noexcept {return capturePosition_.load(std::memory_order_relaxed);}
    bool takePlanRejection() {
        return planRejected_.exchange(false);
    }
    void prepare(const Document &, const std::filesystem::path &asset, double sampleRate, bool offline = false, const std::filesystem::path &workerExecutable = {},std::uint32_t bridgeFrames=512);
    void process(float *, std::uint32_t frames) noexcept;
    // Single audio owner. Input remains valid only for this call; dry capture is upstream.
    void processInputAt(const float *input,unsigned channels,float *output,std::uint32_t frames,std::uint64_t clockNs) noexcept;
    void setInputMonitor(bool enabled,int route,double gainDb) noexcept;
    void setInputOnly(bool enabled) noexcept {inputOnly_.store(enabled,std::memory_order_relaxed);}
    void beginPostroll() noexcept; // Audio owner: release held notes, suppress future events, retain DSP/PDC.
    void stopProcessing(); // Audio thread, no concurrent process.
    void setLoop(bool x) {
        loop_.store(x, std::memory_order_relaxed);
    }
    std::uint64_t position() const {
        return displayedPosition_.load(std::memory_order_relaxed);
    }
    bool finished() const {
        return finished_.load(std::memory_order_relaxed);
    }
    float peak() const {
        return peak_.load(std::memory_order_relaxed);
    }
    void reset();
    void releasePrepared(); // Owner thread, audio device stopped; retain document state externally.
    void seek(std::uint64_t frame); // Device must be stopped.
    void updateMix(const Document &);
    void captureStates(Document &);
    void captureUnchangedStates(Document &,const Document &baseline);
    void preserveRetiredSourceStates(History &,Document &,std::string &error);
    bool takePreviousSourceError(){return previousSourceError_.exchange(false);}
    bool sourceMatches(std::size_t,const Channel &) const; // Stopped; preserve explicit state edits.
    // Main thread; prepare/rebuild requires the device to be stopped.
    bool setNativeTouchReadGuard(std::size_t channel, bool enabled);
    bool setEffectNativeTouchReadGuard(std::size_t bus,std::size_t slot,bool enabled);
    bool setEqAutomationRead(EqAutomationTarget target,bool enabled) noexcept;
    bool setEqLiveParameter(EqAutomationTarget target,double value) noexcept;
    std::uint32_t eqInputLatencyFrames(std::size_t bus) const {return bus<busCount_?eqInputLatency_[bus]:0;}
    std::uint32_t effectInputLatencyFrames(std::size_t bus,std::size_t slot) const {return bus<busCount_ && slot<8?effectInputLatency_[bus][slot]:0;}
    bool setEffectParameterAutomationRead(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool enabled);
    bool setParameterAutomationRead(std::size_t channel, std::uint32_t parameter, bool enabled);
    void mainThreadTick();
    bool takePluginStateDirty();
    bool takePluginRestartRequest();
    bool takePluginProcessingError();
    const std::string &processingErrorReason() const {return processingErrorReason_;}
    IInstrument *instrument(std::size_t i) {
        return i < instruments_.size() ? instruments_[i].get() : nullptr;
    }
    IInstrument *effect(std::size_t bus, std::size_t slot) {
        return bus < effects_.size() && slot < effects_[bus].size() ? effects_[bus][slot].get()
                                                                    : nullptr;
    }
    bool previewNote(std::uint64_t id, std::size_t channel, double hz, double velocity,
                     bool on) noexcept;
    bool previewPitch(std::uint64_t id,std::size_t channel,double hz) noexcept;
    bool previewExpression(std::uint64_t id,std::size_t channel,double value,bool brightness) noexcept;
    void setAuditionOnly(bool value) {
        auditionOnly_.store(value, std::memory_order_relaxed);
    }

    float limiterReduction(std::size_t i) const {return i<busEffects_.size()?busEffects_[i].limiterReduction():0;}
    float gainReduction(std::size_t i) const {
        return i < busEffects_.size() ? busEffects_[i].reduction() : 0;
    }
    float busPeak(std::size_t i) const {
        return i < busPeaks_.size() ? busPeaks_[i].load(std::memory_order_relaxed) : 0;
    }
};
// Returns true only when automatic detection reached its 120-second safety cap.
bool exportWav(const Document &, const std::filesystem::path &sf2,
               const std::filesystem::path &output, double sampleRate = 48000,
               const std::atomic<bool> *cancel = nullptr, double tailSeconds = 3,
               WavEncoding encoding = WavEncoding::Float32, bool automaticTail = false, double silenceThresholdDb = -100,
               double silenceWindowSeconds = .5, MainThreadTasks *mainThreadTasks = nullptr, const std::filesystem::path &workerExecutable = {});
} // namespace cw
