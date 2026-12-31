// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/MixerAudioTap.h"
#include "plugins/IsolatedDiagnostics.h"
#include "plugins/PluginHost.h"
#include "core/Model.h"
#include "core/MidiRecordingClock.h"
#include "core/MidiInput.h"
#include "core/WavEncoding.h"
#include "engine/ClickTrack.h"
#include "engine/DevicePreviewClock.h"
#include "engine/PlaybackCursor.h"
#include "engine/PlaybackEvents.h"
#include "engine/MidiControlTimeline.h"
#include "instruments/IInstrument.h"
#include "plugins/NativeSourceStaging.h"
#include "plugins/LivePluginProgramInput.h"
#include "instruments/sampler/TempoAuditionInput.h"
#include "plugins/PluginInputHistory.h"
#include "mixer/BusEffects.h"
#include "mixer/LatencyDelay.h"
#include "mixer/LatencyLayout.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <span>
namespace cw {
bool onlyMidiEventsAndPluginRoutesChanged(const Document &before,const Document &after);
struct LatencyLayout;
inline constexpr std::uint32_t directVst3PlaybackProtectionFrames=4096;
inline constexpr std::uint32_t directVst3PlaybackProtectionShortFrames=3072;
class MainThreadTasks;
class EngineProgramSources;
class DirectSourceRender;
class DirectPluginPool;
class Sf2PreparedChord;
class PreparedProgramPosition;
class MixerBusObserver {
public:
    virtual ~MixerBusObserver()=default;
    virtual void capture(std::uint64_t firstFrame,unsigned frames,
                         std::span<const std::array<float,512>> buses) noexcept=0;
    enum class SourceRestartStage { Adopted, OutgoingReleased };
    virtual void sourceRestart(std::size_t, SourceRestartStage, std::uint64_t) noexcept {}
    virtual bool deferPrimedSourceRestart(std::uint64_t, unsigned) noexcept { return false; }
    // Diagnostic hook on the control owner, before the final loop position starts.
    virtual bool deferLastLoopSourcePosition(std::uint32_t,unsigned,unsigned) noexcept { return false; }
    // Diagnostic hook on the control owner, after replay and before publishing.
    virtual void beforePrimedSourceRestartPublication(std::uint64_t) noexcept {}
};
class Sf2Instrument;
class StoppedGraphCapture;
using RetiringPlugins=std::vector<std::unique_ptr<IInstrument>>;
class EngineProgramSourcesUpdate;
class EngineProgramLoopUpdate;
struct CompiledPluginSysEx;
struct TempoOnsetBatch;
struct PluginInputDeviceControl;
struct MidiGatePoint {std::uint64_t frame=0;MidiGateState state{};};
struct CompiledAutomation {
    struct Point {
        double frame, value, beat=0;
        AutomationShape shape = AutomationShape::Inherit;
        std::uint32_t section=0; // One-based index. Ordinary points need no additional storage.
        bool operator==(const Point &) const = default;
    };
    bool step = false;
    double musicalSampleRate = 0, musicalFrameOffset = 0;
    // Immutable after playback compilation. A long curved tempo map can
    // have hundreds of thousands of segments. All lanes share its storage.
    std::shared_ptr<const TempoMap> musicalTempo;
    std::vector<Point> points;
    std::vector<AutomationSection> sections;
    double valueAt(double frame, double fallback) const noexcept;
    double controlFrameAt(std::uint64_t frame,std::uint32_t latency) const noexcept;
    bool operator==(const CompiledAutomation &other) const {
        return step==other.step && musicalSampleRate==other.musicalSampleRate &&
               musicalFrameOffset==other.musicalFrameOffset && points==other.points && sections==other.sections &&
               (musicalTempo==other.musicalTempo ||
                (musicalTempo && other.musicalTempo && *musicalTempo==*other.musicalTempo));
    }
};
struct PlaybackNoteSnapshot;
struct RenderPlan {
    struct MidiEvent {
        std::uint64_t frame=0;std::size_t channel=0;MidiControlAddress address{};
        unsigned kind=0,controller=0,value=0; // 0 channel message, 1 begin, 2 end, 3 independent master pitch, 4 manager pressure, 5 manager brightness.
        MidiControlKind messageKind=MidiControlKind::Controller;
        std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;
        std::uint64_t pluginProgramReceiver=0;
        std::uint64_t captureOrder=0;
        double sourceBeat=-1; // Original source position, for sub-sample mixed-event order.
        std::uint64_t sourceIndex=UINT64_MAX;
        double masterCents=0,masterValue=0;
        bool lazyControlScope=false;
        bool pedalAutomation=false;
        bool operator==(const MidiEvent &) const=default;
    };
    struct MidiInitial {std::size_t channel=0;std::vector<MidiControlCommand> prefix;std::vector<std::uint8_t> state;unsigned midiChannel=0;double prefixKillBeat=-1;bool lazyControlScope=false;bool operator==(const MidiInitial &)const=default;};
    struct MidiSnapshot {std::size_t channel=0;MidiControlAddress address{};unsigned sostenuto=0;std::vector<std::uint8_t> state;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;};
    PlaybackEvents events;
    std::shared_ptr<const PlaybackNoteSnapshot> noteSnapshot;
    std::vector<MidiEvent> midiEvents;
    std::vector<MidiInitial> midiInitial;
    std::vector<MidiSnapshot> loopMidi;
    struct PluginProgramInput {
        Pattern::PluginInputState state;
        std::vector<MidiControlEvent> events; // All source channels, in the same take.
        bool operator==(const PluginProgramInput &)const=default;
    };
    struct PluginProgramHistory {
        std::size_t channel=0;unsigned midiChannel=0;std::string patternId,captureId;std::vector<MidiControlEvent> events;
        std::shared_ptr<const PluginProgramInput> input; // Shared across source-channel receivers.
        bool operator==(const PluginProgramHistory &b)const{
            return channel==b.channel && midiChannel==b.midiChannel && patternId==b.patternId && captureId==b.captureId && events==b.events &&
                (input==b.input || (input && b.input && *input==*b.input));
        }
    };
    struct PluginProgramReceiver {
        std::uint64_t key=0;std::size_t channel=0;MidiControlAddress address{};std::size_t history=0,event=SIZE_MAX;
        std::uint64_t selectedAt=UINT64_MAX,retireAt=UINT64_MAX,lastNoteOn=0,notes=0,audibleAt=0;
        std::string clipId;unsigned cycle=0;bool globalNotes=false;std::uint16_t modeChannels=0;bool modePrograms=false;
        bool operator==(const PluginProgramReceiver &)const=default;
    };
    double sourceTransportBeatOffset=0; // Private replay origin; never serialized.
    std::int64_t sourceTransportFrameOffset=0;
    std::vector<PluginProgramHistory> pluginProgramHistories;
    std::vector<PluginProgramReceiver> pluginProgramReceivers;
    struct PluginDispatch {std::uint64_t frame=0;std::size_t index=0;bool midi=false,captureOrdered=false,sysEx=false;};
    std::vector<PluginDispatch> pluginDispatch;
    std::shared_ptr<const CompiledPluginSysEx> pluginSysEx;
    // Channel gain/pan, soft pedal and the plug-in output fallback for note volume/pan.
    std::array<std::array<CompiledAutomation, 5>, 32> automation;
    // First onset of each change of playlist row on a channel.
    using RowStart=std::pair<std::uint64_t,int>;
    std::array<std::vector<RowStart>,32> rowStarts;
    std::uint32_t sharedNotePanMask=0; // CLAP channels without simultaneous independent pans.
    CompiledAutomation masterAutomation;
    std::array<std::array<CompiledAutomation,2>,33> mixerAutomation;
    struct PluginCurve {
        std::size_t channel;
        std::uint32_t parameter;
        CompiledAutomation curve;
        std::size_t bus=SIZE_MAX,slot=SIZE_MAX;
        std::uint32_t latencyOffset=0;
        bool isEffect() const {return bus!=SIZE_MAX;}
        double controlValueAt(std::uint64_t frame,std::uint64_t quantumFloor=0) const noexcept {
            // Only a wrap can start a tick between this lane's own knots and regular ticks.
            return curve.valueAt(std::max(double(quantumFloor),curve.controlFrameAt(frame,latencyOffset)),0);
        }
        bool operator==(const PluginCurve &)const=default;
    };
    std::vector<PluginCurve> pluginAutomation;
    struct EqCurve {EqAutomationTarget target;CompiledAutomation curve;std::uint32_t latencyOffset=0;};
    std::vector<EqCurve> eqAutomation;
    struct BuiltinEffectCurve {BuiltinEffectTarget target;CompiledAutomation curve;std::uint32_t latencyOffset=0;};
    std::vector<BuiltinEffectCurve> builtinEffectAutomation;
    struct MixerLanes;
    std::shared_ptr<const MixerLanes> mixerLanes;
    std::vector<std::uint64_t> pluginAutomationFrames; // Sorted unique point boundaries.
    std::uint64_t length = 0;
    double gain = .7, bpm = 120;
    TempoMap tempo;
    std::vector<std::uint64_t> tempoFrames;
    std::vector<Marker> meters;
    std::uint64_t loopStart = 0, loopEnd = 0;
    bool explicitLoopRange = false;
    std::size_t loopEvent = 0;
    std::vector<PlaybackEvent> loopHeld;
    std::vector<std::pair<double, double>> channels;
};
struct PreparedMidiPlayback {
    std::uint32_t pitchRetargetMask=0;
    std::uint32_t gateEditMask=0,velocityEditMask=0,reconstructMask=0,controlRetargetMask=0;
    std::vector<RenderPlan::MidiEvent> events;
    std::vector<RenderPlan::MidiInitial> initial;
    std::vector<RenderPlan::MidiSnapshot> loop;
};
class PlaybackCompileStale final : public std::exception {
public: const char *what() const noexcept override {return "Playback controller snapshot changed; retry after publication";}
};
class PlaybackCompileCancelled final : public std::exception {
public: const char *what() const noexcept override {return "Playback compilation cancelled";}
};
struct PlaybackCancellation {
    const std::atomic<std::uint64_t> *revision=nullptr;
    std::uint64_t expected=0;
    const std::atomic<bool> *cancelled=nullptr;
    void check() const {
        if((cancelled && cancelled->load(std::memory_order_relaxed)) ||
           (revision && revision->load(std::memory_order_acquire)!=expected))
            throw PlaybackCompileCancelled{};
    }
};
struct PlaybackBindings {
    struct Plugin {std::size_t channel,bus,slot;std::uint32_t parameter,latency;};
    struct Eq {EqAutomationTarget target;std::uint32_t latency;};
    std::vector<Plugin> plugins;
    std::vector<Plugin> availableEffects;
    std::vector<Eq> eq;
    std::array<std::uint32_t,33> builtinEffectLatency{};
    std::array<std::uint8_t,33> coldEffects{}; // Slots with no receiver in this prepared graph.
};
struct Sf2LoopDirectEdits {
    static constexpr std::size_t capacity=128;
    struct Restore {std::uint64_t id=0;bool replaceExisting=false;};
    template<class Edit> struct Batch {
        struct Range {std::size_t first=0,count=0;};
        std::array<Edit,capacity> entries{};
        std::array<Range,32> ranges{};
        std::size_t count=0;
        bool fits(std::size_t size) const noexcept {return size<=entries.size()-count;}
        void append(std::size_t channel,std::span<const Edit> edits) noexcept {
            if(edits.empty())return;
            ranges[channel]={count,edits.size()};
            std::copy(edits.begin(),edits.end(),entries.begin()+count);
            count+=edits.size();
        }
        std::span<const Edit> at(std::size_t channel) const noexcept {
            const auto range=ranges[channel];
            return {entries.data()+range.first,range.count};
        }
    };
    Batch<MidiControlEdit> controls;
    Batch<MidiVoiceEdit> voices;
    Batch<PlaybackTailEdit> tails;
    Batch<Restore> restores;
    Batch<std::uint64_t> exhausted;
    std::uint32_t restoredMask=0,idleHistoryMask=0;
    bool empty() const noexcept {return !controls.count && !voices.count && !tails.count && !restoredMask;}
    void retainState(); // Control owner, before retiring the originating update.
private:
    std::vector<std::uint8_t> state_;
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
    std::shared_ptr<const PlaybackNoteSnapshot> noteSnapshot;
    // Private copies of immutable preset defaults, never live controller state.
    std::vector<std::vector<std::uint8_t>> sf2Defaults;
    std::array<std::shared_ptr<PreparedPluginSource>,32> nativeSources;
    bool allowNative=false;
    std::uint32_t bridgeFrames=512;
    std::shared_ptr<const PreparedMidiPlayback> midi;
    std::shared_ptr<const PlaybackCursorMailbox> renderCursor;
    std::array<std::array<std::vector<PluginInputBus>,8>,33> effectInputs;
    std::array<std::vector<PluginOutputBus>,32> sourceOutputs; // GUI-cached metadata, never SDK calls on the compiler.
    std::uint32_t programMask=0;
    std::uint32_t restartingSource=0;
    std::uint32_t sourcePreviewControlMask=0; // Private input state is outside the authored replay.
    std::uint32_t untrackedAuditionMask=0; // Input outside the supported audition handoff.
    PrimaryLatencyHistory primaryHistory;
    struct Sf2LoopPlan {
        std::uint64_t revision=0;
        std::shared_ptr<const RenderPlan> plan;
        std::shared_ptr<const std::vector<Channel>> sources;
        std::shared_ptr<const std::vector<Sf2LoopHistory::PitchRetarget>> pitchRetargets;
        std::shared_ptr<const Sf2LoopDirectEdits> directEdits;
    };
    std::array<Sf2LoopPlan,16> retiredSf2LoopPlans;
    bool prepareLoopActivation=false;
    bool liveArrangementMix=false;
    bool followPlayheadTempo=false; // Interactive transport only, never a recording clock.
    const Sf2LoopPlan *retiredSf2Plan(std::uint64_t revision) const noexcept;
    std::shared_ptr<const RenderPlan> retiredSf2LoopPlan(std::uint64_t iteration,
        std::shared_ptr<const std::vector<Channel>> *sources=nullptr) const noexcept;
    std::array<std::uint32_t,3> pedalPlaybackFallback{};
};
class Sf2PreparedRestore;
// Optional control/audio handshake for loop previews. Claim and cancel race
// through one CAS: a successful cancel cannot later become an adopted plan.
class LoopPlaybackPublication {
public:
    enum class Phase {Queued,Applying,Adopted,Rejected,Cancelled,Failed,ObsoleteHistory,CancelledKeepingOutgoing};
private:
    std::atomic<Phase> phase_{Phase::Queued};
public:
    Phase phase()const noexcept{
        const auto p=phase_.load(std::memory_order_acquire);
        return p==Phase::CancelledKeepingOutgoing?Phase::Cancelled:p;
    }
    bool keepsOutgoingPlayback()const noexcept{
        return phase_.load(std::memory_order_acquire)==Phase::CancelledKeepingOutgoing;
    }
    bool cancelKeepingOutgoingPlayback()noexcept{
        auto p=Phase::Queued;
        return phase_.compare_exchange_strong(p,Phase::CancelledKeepingOutgoing,std::memory_order_acq_rel);
    }
    bool cancel()noexcept{
        auto p=Phase::Queued;
        if(phase_.compare_exchange_strong(p,Phase::Cancelled,std::memory_order_acq_rel))return true;
        if(p==Phase::CancelledKeepingOutgoing)
            phase_.compare_exchange_strong(p,Phase::Cancelled,std::memory_order_acq_rel);
        return false;
    }
    bool claim()noexcept{auto p=Phase::Queued;return phase_.compare_exchange_strong(p,Phase::Applying,std::memory_order_acq_rel);}
    void obsoleteHistory()noexcept{auto p=Phase::Queued;phase_.compare_exchange_strong(p,Phase::ObsoleteHistory,std::memory_order_release);}
    void retry()noexcept{auto p=Phase::Applying;phase_.compare_exchange_strong(p,Phase::Queued,std::memory_order_release);}
    void finish(bool adopted,bool fatal=false)noexcept{auto p=Phase::Applying;phase_.compare_exchange_strong(p,fatal?Phase::Failed:adopted?Phase::Adopted:Phase::Rejected,std::memory_order_release);}
    void reject()noexcept{auto p=Phase::Queued;if(!phase_.compare_exchange_strong(p,Phase::Rejected,std::memory_order_acq_rel) && p==Phase::Applying)finish(false);}
};
struct PlaybackPlanUpdate {
    std::shared_ptr<LoopPlaybackPublication> loopPublication;
    std::optional<std::uint64_t> loopSourcePublicationIteration;
    ~PlaybackPlanUpdate();
    std::uint64_t requiredLimiterMask=0; // Prepared DSP must survive a live bypass toggle.
    std::uint64_t lookaheadChangeMask=0;std::array<double,33> requestedLookahead{};
    std::array<std::uint8_t,33> requiredEffects{};
    std::shared_ptr<Sf2PreparedRestore> sf2Restore;
    std::uint32_t requiredSf2RepeatRestore=0;
    std::shared_ptr<const RenderPlan> programReplay;
    std::uint64_t programReplayPrefix=0;
    std::shared_ptr<EngineProgramSourcesUpdate> programNotes;
    std::shared_ptr<EngineProgramLoopUpdate> programLoop;
    bool automationOnlyLoop=false;
    std::uint32_t rebuiltLoopProgramMask=0,createdLoopProgramMask=0;
    // Optional exact adoption time for worker-prepared state. The anchor is a
    // coherent audio-owner observation, not a reservation. Late/stale work is
    // retired without applying it; storage is reclaimed by the GUI owner.
    struct AdoptionTime {
        PlaybackCursorSnapshot anchor;
        std::uint64_t frame=0;
        // Exclusive onset coverage. Nonzero only for retargetable sampler batches.
        std::uint64_t preparedTempoOnsetsThrough=0;
        // Prepared plugin restart audio can cross ordinary loop wraps.
        std::uint64_t restartTransportFrame=0;
    };
    std::optional<AdoptionTime> adoptionTime;
    struct Voice {
        PlaybackEvent on{};
        std::uint64_t end=0;
        std::size_t onIndex=SIZE_MAX,offIndex=SIZE_MAX;
        std::vector<MidiGatePoint> gates;
        std::vector<PlaybackPitchPoint> pitches;
        std::array<std::vector<PlaybackEvent>,3> expressions; // 1 pressure, 2 brightness, 3 volume.
        const auto &expression(unsigned lane) const noexcept {return expressions[lane-1];}
        double valueAt(unsigned lane,std::uint64_t frame,double fallback) const noexcept;
        NotePlaybackHistory historyAt(std::uint64_t frame,double rate) const noexcept;
    };
    struct Delta {std::uint64_t id;Voice before,after;bool midiPitchOnly=false,midiGateEdit=false,retireSf2Voice=false;};
    struct Interval {std::uint64_t start,end,maxEnd;std::size_t delta;};
    RenderPlan plan;
    std::uint64_t retiredSf2LoopPlanRevision=0;
    std::array<Sf2LoopHistory::PitchRetarget,128> sf2LoopPitchRetargets{};
    std::size_t sf2LoopPitchCount=0;
    std::uint32_t sf2LoopPitchOverflow=0;
    std::unique_ptr<Sf2LoopDirectEdits> sf2LoopDirectEdits;
    std::uint64_t safeUntil=UINT64_MAX;
    bool sourceOnsetBoundary=false; // The audio owner may adopt at safeUntil before dispatch.
    std::uint64_t previousLinearEnd=UINT64_MAX;
    bool loopBoundary=false,requiresUnchangedPrefix=false,hasMidiPitchRetarget=false,hasMidiGateEdits=false;
    std::shared_ptr<const PreparedMidiPlayback> midi,replacementMidi;
    std::uint32_t midiControlMask=0,futureMidiMask=0,sf2CurrentIterationMask=0,sf2ControlHistoryMask=0;bool midiAdopted=false;
    std::uint32_t futureNativeControlMask=0;
    bool futureMidiPublication=false; // GUI retains the old plan until the audio receipt settles.
    struct TempoLoopOnsets {std::size_t channel;std::shared_ptr<TempoOnsetBatch> batch;};
    std::vector<TempoLoopOnsets> tempoLoopOnsets;
    bool loopRangeEdit=false,futureTempoEdit=false;
    bool retimeAtPlayhead=false; // Same gate and controller sequence in musical time.
    // Ordered old/new event indices for note on/off. The number of sampled
    // pitch and expression events between them can change with tempo.
    struct GateCursor {std::size_t before,after;};
    std::vector<GateCursor> retimedGates;
    std::optional<ClickTrack> retimedClick;
    std::optional<std::uint64_t> loopActivationToken;
    bool activatesPreparedLoop() const noexcept {return loopBoundary && loopRangeEdit && loopActivationToken.has_value();}
    struct LoopRangeTempo {std::size_t channel;std::unique_ptr<IInstrument> preparation;};
    std::vector<LoopRangeTempo> loopRangeTempo;
    unsigned tempoLoopOpeningFrames=0; // Zero for updates without a realtime onset window.
    bool hasTimedTempoOnsets() const noexcept {return !loopBoundary && !linearProgramReplacement && !tempoLoopOnsets.empty();}
    bool futureNativeVoiceEvents=false;
    bool hasGuardedNativeUpdate() const noexcept {
        return replaySourceMask || futureNativeControlMask || futureNativeVoiceEvents || hasTimedTempoOnsets() || loopRangeEdit || futureTempoEdit;
    }
    std::vector<MidiControlTimeline> controlTimelines;
    std::vector<std::uint64_t> removedControlScopes;
    std::vector<std::size_t> controlLookup;
    std::uint32_t sourceWarmFrames=0,automationTailFrames=0;
    std::shared_ptr<const PlaybackBindings> bindings,replacementBindings;
    std::shared_ptr<const PlaybackBindings> sourceGrowthBindings;
    std::uint32_t sourceLatencyGrowth=0;
    std::unique_ptr<std::atomic<bool>[]> replacementAutomationReads;
    struct EffectRestore {PlaybackBindings::Plugin binding;bool pending=true;};
    std::vector<EffectRestore> effectRestores;
    bool automationBindingsAdopted=false,changedEffectBindings=false;
    std::vector<Delta> deltas; // Sorted by stable runtime ID; compiled off the audio thread.
    std::vector<Interval> intervals; // Balanced implicit tree, sorted by start.
    struct Source {
        std::vector<Vst3OutputIdentity> previousAdditionalOutputs;
        std::size_t channel;Channel descriptor;std::unique_ptr<IInstrument> instrument;IInstrument *previous=nullptr;bool previousFailed=false,previousQuiesced=false;
        bool sf2AuditionControlsCarried=false;
        bool tempoAuditionPrepared=false; // Retains the input clock and staged controls across adoption.
        bool tempoAuditionCarry=false; // A single audition render feeds both sides of the crossfade.
        std::unique_ptr<IInstrument> outgoingTempoWorkspaces; // Privately prepared for a different waveform.
        struct ControllerCheckpoint {
            std::size_t consumed=0;
            MidiControlAddress address;
            std::vector<std::uint8_t> state;
        };
        std::array<std::vector<ControllerCheckpoint>,16> restartControllers;
        bool preparePresetControllers=false; // Ordinary live VST3 preset replacement.
        std::optional<std::uint64_t> replayFrame;
        std::shared_ptr<PreparedPluginSource> native;
        std::vector<PluginInputBus> restartInputs; // Bound input layout for a plugin restart.
        struct DirectShadowBinding {
            const IInstrument *retiring,*incoming;
            std::uint32_t retiringLatency,incomingLatency;
            std::uint64_t retiringEditRevision,incomingEditRevision;
        };
        std::optional<DirectShadowBinding> directShadowBinding;
        bool capturedRestartState=false; // Descriptor state was captured from the outgoing instance.
        std::shared_ptr<PreparedProgramPosition> manualMirror; // Old storage retires with this source update.
        std::vector<int> routes; // New resolved routes; becomes old routes during audio adoption.
        std::uint32_t delayFrames=0;
        unsigned previousRestartDrain=0,previousRestartPadding=0; // Audio owner, after source handoff.
        unsigned primedFadeFrames=0; // Valid compensated old PCM after the primed adoption point.
        std::uint64_t primedReadRevision=0;
        std::uint64_t delayHistoryBytes=0;
        std::unique_ptr<std::array<LatencyDelay,32>> delays=std::make_unique<std::array<LatencyDelay,32>>();
        Source(std::size_t c,Channel d,std::unique_ptr<IInstrument> i,std::shared_ptr<PreparedPluginSource> n={}):channel(c),descriptor(std::move(d)),instrument(std::move(i)),native(std::move(n)){}
        Source(Source &&)=default;
        Source &operator=(Source &&)=delete;
        ~Source(){if(native && instrument)native->detach(instrument.get());}
    };
    struct PreviousEvent {PlaybackEvent event;std::size_t index;};
    std::vector<PreviousEvent> previousSourceEvents;
    struct PreviousMidiEvent {RenderPlan::MidiEvent event;std::size_t index;};
    std::vector<PreviousMidiEvent> previousSourceMidi;
    std::vector<Source> sources; // Worker prepares; GUI reclaims after the audio transition.
    std::uint32_t sourceMask=0,replaySourceMask=0;
    std::uint32_t auditionReplayMask=0;
    bool conflictsWithLiveControls(std::uint32_t live,std::uint32_t untracked) const noexcept {
        const auto history=replaySourceMask|(linearProgramReplacement?(rebuiltLoopProgramMask|midiControlMask):0u);
        return (live&history&(~auditionReplayMask|untracked))!=0;
    }
    bool primedSourceRestart=false; // All sources were replayed up to adoptionTime.
    bool primedSourceReadChanged=false; // Audio invalidated the prepared automation history.
    unsigned primedSourceRestartRetries=0;
    bool preserveDirectShadows=false;
    std::uint32_t tempoPreparationChanges=UINT32_MAX; // Score tracks whose prepared onsets must be retired.
    std::uint32_t crossfadeSourceMask() const noexcept {return sourceMask&~programSourceReplacementMask;}
    std::uint32_t programSourceReplacementMask=0;
    bool linearProgramReplacement=false;
    std::uint32_t unchangedLoopProgramMask=0;
    bool sourcesAdopted=false;
    struct LiveProgramRouting {
        std::array<std::uint8_t,32> outputOrder{};
        std::array<int,32> auditionRoutes{};
        std::uint32_t auditionOnlyOutputs=0;
        std::uint64_t epoch=0;
    };
    std::optional<LiveProgramRouting> liveProgramRouting;
    struct OutputRoutes {
        std::size_t channel;
        std::vector<int> resolved,document;
        std::vector<std::uint32_t> documentIds;
        std::vector<Vst3OutputIdentity> documentVst3Identities;
        std::vector<Vst3OutputIdentity> additionalPorts,audioAdditionalPorts;
        std::vector<LatencyDelay> additionalDelays;
        std::uint64_t addedHistoryBytes=0;
    };
    std::vector<OutputRoutes> outputRoutes;
    bool routesAdopted=false;
    struct AuxiliarySources {struct Target{std::size_t input;int source;};std::size_t bus,slot;std::vector<Target> targets;std::vector<PluginInputRoute> document;};
    std::vector<AuxiliarySources> auxiliarySources;
    bool auxiliaryAdopted=false;
};
enum class PlaybackQueueResult {Queued,Busy,Unsafe,Stale};
struct PluginRestartRequests {
    std::uint32_t sources=0;
    std::uint32_t replaySources=0; // Private playback receivers, not editable plugin instances.
    std::array<std::uint32_t,33> effects{};
    bool intersects(const PluginRestartRequests &other) const noexcept {
        if ((sources|replaySources) & (other.sources|other.replaySources)) return true;
        for (std::size_t bus=0; bus<effects.size(); ++bus)
            if (effects[bus] & other.effects[bus]) return true;
        return false;
    }
    void merge(const PluginRestartRequests &other) noexcept {
        sources |= other.sources;
        replaySources |= other.replaySources;
        for (std::size_t bus=0; bus<effects.size(); ++bus)
            effects[bus] |= other.effects[bus];
    }
    explicit operator bool()const noexcept{
        return sources || replaySources || std::any_of(effects.begin(),effects.end(),[](auto slots){return slots!=0;});
    }
};
struct ProgramRestartEdit {
    std::uint32_t id;
    double value;
    bool read, flag;
};
struct ProgramRestartOverride {
    std::uint32_t id;
    double value;
    bool hasValue;
    std::uint64_t remainingFrames;
    bool verifiedNonLane=false;
};
struct ProgramRestartEdits {
    std::string channelId, asset;
    int pluginIndex;
    std::vector<ProgramRestartOverride> overrides;
    std::vector<ProgramRestartEdit> edits;
};
RenderPlan compilePlayback(const Document &,double sampleRate,const PlaybackCancellation & = {});
bool onlyTempoMapChanged(const Document &,const Document &);
bool compatiblePlaybackDocuments(const Document &,const Document &);
bool compatiblePlaybackUpdate(const Document &,const Document &,bool native=false); // Also permits prepared zero-latency builtins.
std::unique_ptr<PlaybackPlanUpdate> compilePlaybackChange(const Document &,const Document &,const PlaybackCompileContext &,bool loopBoundary=false,const PlaybackCancellation & = {});
// The first live score only depends on the immutable project and device
// rate. Compile it while the SDK owners are loading, before binding any
// receivers, automation parameters or latency offsets.
class InitialGraphScore {
    friend class AudioEngine;
    std::shared_ptr<const Document> project_;
    double rate_=0;
    std::future<RenderPlan> task_;
public:
    void start(std::shared_ptr<const Document>,double,const std::shared_ptr<std::atomic<bool>> &cancel);
    bool ready() const;
};
// A preloaded or retained instrument or effect entering the stopped graph.
struct InitialGraphPlugin {
    std::string id;
    std::unique_ptr<IInstrument> source;
    std::optional<std::string> inputOrigin;
    struct ControlSnapshot {
        const IInstrument *receiver=nullptr;
        std::uint64_t tail=0;
        std::vector<PluginParameter> parameters;
    };
    std::future<ControlSnapshot> controls;
    // A stopped pitch route may keep an unrelated automated receiver in its
    // original slot. Never reinterpret a moved insert as a pitch sibling.
    IInstrument *pitchSibling=nullptr;
    void stageControls(IInstrument *,bool effect);
    bool controlsReady() const;
};
class AudioEngine {
    enum class RetainMode { Fixed, AllowMove, PitchSibling };
    IInstrument *retainedSource(const Document &,const std::string &,const std::filesystem::path &,
                                const std::filesystem::path &,RetainMode) const;
    bool movableStoppedSource(std::size_t channel,bool sameSlot=false) const;
    std::vector<std::unique_ptr<IInstrument>> instruments_;
    std::unique_ptr<LivePluginProgramInput> livePrograms_;
    std::vector<LatencyDelay> liveProgramDelays_; // Audio-owned audition compensation after preparation.
    PlaybackPlanUpdate::LiveProgramRouting liveProgramRouting_;
    std::uint32_t liveProgramLatencyBudget(std::size_t channel,const IInstrument &seed)const;
    void prepareLiveProgramDelays(std::size_t channel,const LivePluginProgramInput &);
    std::array<std::unique_ptr<TempoAuditionInput>,32> tempoAudition_;
    std::array<std::optional<std::string>,32> liveProgramOrigins_;
    std::vector<std::uint8_t> liveHistoryAccepted_;
    bool liveProgramsPrimed_=false;
    std::size_t liveProgramsChannel_=SIZE_MAX;
    void adoptPluginInput(std::unique_ptr<LivePluginProgramInput>,std::size_t,std::uint32_t); // Control owner; ingress/audio detached.
    std::shared_ptr<EngineProgramSources> programSources_; // Stable during playback; channel views are published inside the root.
    std::uint32_t programSourceMask()const noexcept;
    std::vector<Channel> preparedChannels_;
    void captureStatesImpl(Document &, bool preserveRestartRoutes, const PluginRestartRequests *,
                           bool requireStableGraph, std::uint32_t *changedLayouts, bool updatePrepared,
                           StoppedGraphCapture *staged=nullptr,bool *capturedDirty=nullptr);
    auto audioSources() noexcept {return std::span(audioInstruments_.data(),instruments_.size());}
    std::array<std::vector<int>,32> audioRoutes_;
    std::array<std::vector<Vst3OutputIdentity>,32> additionalOutputPorts_,audioAdditionalOutputPorts_;
    struct OutputRouteFade {int previous=-1;unsigned remaining=0,waitRemaining=0;};
    std::array<std::array<OutputRouteFade,32>,32> outputRouteFades_{};
    std::atomic<std::uint32_t> outputRouteFadeMask_{0};
    std::array<IInstrument *,32> audioInstruments_{}; // Audio owner; GUI never mutates these while processing.
    std::filesystem::path sourceRoot_,sourceOverride_;
    bool offline_=false;
    bool liveArrangementMix_=false;
    std::array<std::atomic<std::uint64_t>,2> mutedRows_{};
    std::string overrideKind_,overrideAsset_;
    std::uint32_t sourceLatencyBudget_=0; // Control owner. The render owner uses automationLatency_.
    PrimaryLatencyHistory primaryHistory_; // Control owner, updated when a source transition is reclaimed.
    struct SourceHistoryGrowth;
    std::unique_ptr<SourceHistoryGrowth> sourceHistoryGrowth_;
    std::atomic<SourceHistoryGrowth *> pendingSourceHistoryGrowth_{nullptr};
    struct RestartStandby;
    std::unique_ptr<RestartStandby> restartStandby_,spareRestartStandby_; // Control owner.
    std::future<std::unique_ptr<RestartStandby>> restartStandbyBuild_;
    std::array<std::unique_ptr<RestartStandby>,2> surgeRestartStandbys_; // Loaded only when preparing a larger isolated graph.
    std::chrono::steady_clock::time_point restartStandbyDeadline_{};
    bool reserveSecondRestartWorker_=false;
    std::size_t restartStandbyPrimeTarget_=0; // One-time reserve refill after a preloaded insert.
    struct DirectVst3RestartReserve {
        std::filesystem::path path;
        int index=0;
        std::unique_ptr<IInstrument> instrument;
    };
    std::optional<DirectVst3RestartReserve> directVst3RestartReserve_; // Metadata owner only.
    bool directVst3RestartReserveEnabled_=false;
    struct DirectVst3Shadow;
    // Prepared stopped, then owned by the audio callback.
    std::array<std::unique_ptr<DirectVst3Shadow>,32> directVst3Shadows_;
    std::array<std::atomic<std::uint64_t>,32> directVst3ShadowFrames_{};
    bool directVst3ShadowEnabled_=false,directVst3ShadowExtended_=false;
    bool directVst3ShadowGraphEligible_=false;
    bool directVst3ShadowPristine_=false; // The native instances have not processed yet.
    void prepareDirectVst3RestartOpening(std::uint64_t startFrame);
    // A restart burst can replace every instrument while earlier workers are
    // still exiting. Keep one retirement slot per supported instrument track.
    std::array<std::future<void>,std::tuple_size_v<decltype(audioInstruments_)>> retiringRestartWorkers_;
    void retireRestartWorker(std::unique_ptr<IInstrument> &) noexcept;
    // Keep stopped native receivers on their GUI owner until idle service.
    static constexpr std::size_t maxSourceRestartCohort=4;
    std::array<std::unique_ptr<IInstrument>,std::tuple_size_v<decltype(audioInstruments_)>> deferredNativeRestartRetirements_;
    std::uint64_t nativeRestartRetirementsServiced_=0;
    std::size_t nativeRestartRetirementPeak_=0;
    std::size_t nativeRestartRetirementDepth() const noexcept;
    bool nativeRestartRetirementHasRoom() const noexcept;
    bool waitingForNativeRestartRetirement(std::size_t) const noexcept;
    bool livePluginRestartNeedsService() const noexcept;
    void collectRestartStandby();
    std::unique_ptr<RestartStandby> takeRestartStandby();
    void replenishRestartStandby(bool includeSpare=false);
    struct RestartSourceCandidate;
    struct RestartSourceSnapshot {
        std::string state;
        std::optional<std::uint64_t> projectEditWatermark;
    };
    static RestartSourceSnapshot captureSourceRestartSnapshot(IInstrument &,bool activateLatency=false);
    enum class RestartWorkerLoad { Synchronous, PreferAsync, AsyncOnly };
    std::array<std::unique_ptr<RestartSourceCandidate>,32> followingRestarts_; // Control owner.
    bool waitingForFollowingRestart(std::size_t);
    std::unique_ptr<RestartSourceCandidate> stageRestartSource(const Channel &,std::size_t,bool,bool,
                                                              bool latencyOnly=false,
                                                              std::optional<RestartSourceSnapshot> capturedState={},
                                                              std::optional<std::uint64_t> quietFrame={},
                                                              RestartWorkerLoad workerLoad=RestartWorkerLoad::Synchronous);
    std::filesystem::path sourceWorkerExecutable_;
    std::uint32_t sourceBridgeFrames_=512;
    std::array<std::vector<std::unique_ptr<IInstrument>>, 33> effects_;
    std::array<std::array<IInstrument *,8>,33> audioEffects_{};
    struct EffectReplacement;
    std::unique_ptr<EffectReplacement> effectReplacement_;
    std::atomic<EffectReplacement *> pendingEffectReplacement_{nullptr}, adoptedEffectReplacement_{nullptr};
    struct EffectControlEdit {
        std::size_t bus=0,slot=0;
        std::uint32_t parameter=0;
        double value=0;
        std::uint64_t token=0,settleFrame=0;
        bool pending=false,temporary=false;
        const IInstrument *projectEditOwner=nullptr;
        std::uint64_t projectEditSerial=0;
    } effectControlEdit_; // Control owner.
    // Only one insert at a time needs to fade to dry. Pending gestures stay
    // on the control thread and never allocate or acquire locks in render().
    std::vector<EffectControlEdit> queuedEffectEdits_;
    // Low nine bits address a mixer slot. The serial prevents an old audio
    // block from acknowledging a new edit of the same slot.
    static constexpr std::uint64_t effectControlSlotMask=511;
    std::uint64_t effectControlSerial_=0;
    std::atomic<std::uint64_t> effectControlToken_{0},effectControlDry_{0};
    void clearEffectControlEdit() noexcept;
    void advanceEffectControlEdit() noexcept;
    bool settleOneEffectControlEdit(bool deviceStopped);
    bool stageEffectControlEdit(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,bool temporary);
    std::atomic<int> requestedEffectQuiescence_{-1}, acknowledgedEffectQuiescence_{-1}, drainedEffectQuiescence_{-1};
    int audioQuiescedEffect_=-1;
    std::atomic<int> sourceRestartRequest_{-1},sourceRestartAck_{-1};
    std::uint64_t sourceRestartRequestedFrame_=0; // Control owner.
    std::atomic<std::uint64_t> sourceRestartQuiescedFrame_{0},sourceRestartAdoptedFrame_{0};
    int audioQuiescedSource_=-1; // The only source eligible for graph publication.
    std::atomic<std::uint32_t> restartPreflightMask_{0}; // Audio owner publishes suspended sources.
    std::atomic<std::uint32_t> restartNeedsNativeStopMask_{0}; // Audio released it; GUI still owes setProcessing(false).
    bool stopReleasedNativeRestartSource(std::size_t) noexcept; // Control owner.
    std::array<std::uint64_t,32> restartPreflightFrames_{};
    std::uint32_t suspendedOrdinarySources_=0,suspendedOriginSources_=0; // Observed by the current audio callback.
    struct ProgramOriginReplacement;
    std::unique_ptr<ProgramOriginReplacement> programOriginReplacement_;
    std::atomic<ProgramOriginReplacement *> pendingProgramOrigin_{nullptr}, completedProgramOrigin_{nullptr};
    ProgramOriginReplacement *drainingProgramOrigin_=nullptr; // Audio owner after adoption.
    void adoptProgramOriginReplacement()noexcept;
    void finishProgramOriginReplacement(bool stopped=false)noexcept;
    void reclaimProgramOriginReplacement(bool stopped=false);
    std::array<unsigned,32> sourceRestartDrainRemaining_{}; // Audio owner; bounded by each old source latency.
    bool audioSourceQuiesced(std::size_t channel) const noexcept {
        return channel<32 && (audioQuiescedSource_==int(channel) ||
            (restartPreflightMask_.load(std::memory_order_relaxed)&(std::uint32_t(1)<<channel)));
    }
    struct RestartPreviewControls {
        std::array<MidiCCMessage,256> values{};
        std::array<bool,16> damper{},sostenuto{};
        std::size_t count=0;
        bool overflow=false;
        void remember(MidiCCMessage) noexcept;
        void forget(unsigned midiChannel) noexcept;
        void clear() noexcept {count=0;overflow=false;damper.fill(false);sostenuto.fill(false);}
    };
    std::array<RestartPreviewControls,32> restartPreviewControls_{};
    void rememberRestartPreviewControl(std::size_t track,unsigned midiChannel,unsigned cc,unsigned value,bool program)noexcept;
    void setRestartPreviewSostenuto(std::size_t track,unsigned midiChannel,bool down)noexcept;
    bool effectQuiesced(std::size_t bus,std::size_t slot)const noexcept {
        return audioQuiescedEffect_==int(bus*8+slot);
    }
    void reclaimEffectReplacement(bool stopped=false);
    void adoptEffectReplacement() noexcept;
    static constexpr unsigned maxDirectWorkers=4;
    std::array<std::unique_ptr<DirectSourceRender>,maxDirectWorkers> directWorkers_;
    unsigned directWorkerCount_=0;
    // Set only on the playback render owner for one physical device block.
    const float *deviceBlockEnd_=nullptr;
    std::atomic<bool> *deviceMixReady_=nullptr;
    struct PreparedEffectBypasses;
    std::unique_ptr<PreparedEffectBypasses> effectBypasses_;
    std::array<std::array<std::atomic<bool>,8>,33> effectEnabled_{};
    std::vector<std::vector<PluginSlot>> preparedEffects_;
    RenderPlan plan_;
    std::unique_ptr<std::atomic<bool>[]> pluginAutomationReads_;
    std::atomic<bool> automationBindingTransition_{false};
    std::array<std::atomic<std::uint32_t>,32> nativeTouchReads_{};
    std::array<std::atomic<std::uint64_t>,32> sourceReadRevisions_{};
    std::array<std::array<std::atomic<std::uint32_t>,8>,33> effectTouchReads_{};
    std::array<std::array<std::uint32_t,8>,33> effectInputLatency_{};
    struct PreparedAuxInput {std::size_t input=0;int source=0,previousSource=0;LatencyHistoryTap delay;unsigned waitRemaining=0,fadeRemaining=0;std::array<float,512> audio{};};
    struct PreparedAuxiliaryInputs {
        std::array<std::array<float,512>,33> taps{};
        std::array<std::vector<float>,33> history;
        std::size_t historyFrames=256,writeFrame=0;
        LatencyHistoryWindow historyWindow; // Audio-owner; excludes full-block padding.
        std::array<std::array<std::vector<PreparedAuxInput>,8>,33> routes;
    };
    std::unique_ptr<PreparedAuxiliaryInputs> auxiliaryInputs_;
    std::atomic<bool> auxiliaryInputError_{false},auxiliaryRouteFading_{false};
    std::size_t auxiliaryRouteFadeCount_=0; // Audio owner; routes share source-aligned history.
    static std::unique_ptr<PreparedAuxiliaryInputs> prepareAuxiliaryInputs(
        const Document &,const LatencyLayout &,const decltype(effects_) &);
    static void initializeAuxiliaryHistory(PreparedAuxiliaryInputs &,std::uint32_t maxDelay,std::size_t buses);
    struct EffectAutomationParameter {
        std::atomic<bool> read{true};
        std::atomic<double> manual{0};
        bool latencyControl=false;
        bool temporaryLatencyApplied=false; // Control owner. A queued request alone needs no restore.
        // A take can change the receiver without changing the manual baseline.
        // Only publish accepted writes. Negative means no unconsumed write.
        std::atomic<double> appliedLive{-1};
        double automationValue=0; // Audio owner while playing.
    };
    struct EffectAutomationReads {
        std::vector<std::uint32_t> parameters;
        std::unique_ptr<EffectAutomationParameter[]> values;
    };
    std::array<std::array<EffectAutomationReads,8>,33> effectAutomationReads_;
    std::size_t effectAutomationParameterIndex(std::size_t bus,std::size_t slot,std::uint32_t parameter) const noexcept;
    EffectAutomationParameter *effectAutomationParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter) noexcept;
    bool hasMixerOrPluginAutomation() const noexcept;
    bool collectLocalMixerSlots(std::array<std::uint8_t,33> &slots,bool *sourceGrid=nullptr) const noexcept;
    void restoreEffectAutomationParameter(PlaybackPlanUpdate::EffectRestore &) noexcept;
    std::array<std::array<std::atomic<bool>,maxEqBands * 3>,33> eqAutomationReads_{};
    std::array<std::uint32_t,33> eqInputLatency_{};
    using PlanUpdate=PlaybackPlanUpdate;
    std::shared_ptr<const PlaybackBindings> playbackBindings_;
    std::shared_ptr<const PreparedMidiPlayback> playbackMidi_;
    // Low bits reject replay; high bits require a VST3 controller replay.
    std::atomic<std::uint64_t> restartMidiCompatibility_{UINT32_MAX};
    bool canQuiesceOrdinarySource(std::size_t channel) const noexcept;
    void setPlaybackMidi(std::shared_ptr<const PreparedMidiPlayback>) noexcept;
    std::atomic<std::uint64_t> playbackGeneration_{0};
    std::shared_ptr<PlaybackCursorMailbox> renderCursor_=std::make_shared<PlaybackCursorMailbox>();
    std::uint64_t renderEpoch_=0,playbackPlanRevision_=0;
    std::optional<Sf2LoopHistory> sf2RecordingLoopStart_;
    bool activePlanHasCompletedSf2Loop_=false; // Audio owner.
    std::array<PlaybackCompileContext::Sf2LoopPlan,16> retiredSf2LoopPlans_; // Control owner.
    std::size_t nextRetiredSf2LoopPlan_=0;
    friend struct PlaybackCursorEngineTestAccess;
    struct PlanCursors {std::size_t note,midi;};
    void adoptPlaybackPlan(PlanUpdate &,std::optional<PlanCursors> replayCursors={}) noexcept;
    void applyPlaybackRoutes(PlanUpdate &) noexcept;
    bool recordSf2LoopPlanChange(PlanUpdate &,std::optional<PlanCursors>) noexcept;
    void publishSf2TailSnapshot(std::size_t channel,Sf2Instrument &,std::uint64_t generation) noexcept;
    void recordSf2LoopOpening() noexcept;
    void recordSf2LoopCompletion() noexcept;
    std::uint64_t tempoAuditionRevision_=0; // Source/input lifetime, independent of note-plan edits.
    std::uint64_t tempoPreparationRevision_=0; // Audio-owned plan revision; loops keep it stable.
    std::array<std::uint64_t,32> tempoTrackRevisions_{};
    void invalidateTempoPreparation(std::uint32_t tracks=UINT32_MAX) noexcept {
        ++tempoPreparationRevision_;
        for(std::size_t ch=0;ch<tempoTrackRevisions_.size();++ch)
            if(tracks&(std::uint32_t(1)<<ch))tempoTrackRevisions_[ch]=tempoPreparationRevision_;
    }
    std::uint64_t sf2ReplayFrame_=0;
    std::uint32_t historyReplayMask_=0,sf2NoteReplayMask_=0;
    std::atomic<std::uint32_t> sourcePreviewControlMask_{0},untrackedAuditionMask_{0};
    Sf2ReplayOrigin sf2ReplayOrigin_=Sf2ReplayOrigin::Linear;
    bool cursorRunning_=false;
    PlaybackCursorMode lastCursorMode_=PlaybackCursorMode::Unprepared;
    void publishRenderCursor(std::uint32_t frames,bool running) noexcept;
    std::atomic<PlanUpdate *> pendingPlan_{nullptr}, retiredPlan_{nullptr};
    std::atomic<PlanUpdate *> missedPrimedSourceRestart_{nullptr};
    std::atomic<bool> automationError_{false};
    // A throwing receiver may have advanced only part of the graph.
    enum class RenderFailure : std::uint8_t { None, Pending, Reported };
    std::atomic<RenderFailure> renderFailure_{RenderFailure::None};
    PluginRestartRequests pendingPluginRestarts_; // Control owner, until handled or the graph is replaced.
    std::atomic<bool> planRejected_{false}, planUpdateBusy_{false};
    void clearPlanUpdates() noexcept; // Audio device must be stopped.
    void reclaimPlaybackUpdate(PlanUpdate *,bool duringPlayback=false) noexcept; // GUI owner.
    std::future<void> retiringPitchEvents_;
    void retirePitchEvents(RenderPlan &,std::vector<PlanUpdate::Delta> *changes=nullptr) noexcept;
    void installProgramSourceReplacement(PlanUpdate &) noexcept;
    PlanUpdate *automationTransition_=nullptr; // Audio owner until delayed input for the old curves drains.
    std::uint64_t automationTransitionStart_=0;
    PlanUpdate *sourceTransition_=nullptr; // Audio owner until all old-source rendering completes.
    unsigned sourceFadeCursor_=0;
    std::uint64_t sourceOldEvent_=0,sourceOldMidiEvent_=0;
    bool sourceHadAudio_=false;
    std::atomic<bool> sourceProcessingError_{false},previousSourceError_{false};
    std::atomic<std::uint32_t> sourceTransitionMask_{0};
    struct RetiredSourceState {Channel before,after;std::string state,error;};
    std::vector<RetiredSourceState> retiredSourceStates_;
    std::uint32_t replacedRestartOwners_=0; // Control owner, after successful source adoption.
    bool retirementStateLost_=false;
    std::uint64_t sourceWaitFrames_=0,renderedFrames_=0;
    bool collectPlaybackDeltas(const PlanUpdate &,std::size_t &) noexcept;
    NoteReadiness sourcesReady(PlanUpdate &) noexcept;
    bool stageSourceReplayAudition(PlanUpdate::Source &,std::uint64_t incomingLoopEnd) noexcept;
    void installSources(PlanUpdate &) noexcept;
    void finishSourceTransition(std::uint64_t frame) noexcept;
    void applyPreviousSourceAutomation(PlanUpdate::Source &,std::uint64_t frame,std::uint64_t quantumFloor);
    void dispatchPreviousSource(const PlaybackEvent &);
    struct LivePreview {std::uint64_t id=0,first=0;double hz=440,velocity=.8,pressure=-1,brightness=-1;std::size_t channel=0;std::uint64_t pitchFrame=0;double frequencySeconds=0;unsigned midiChannel=0;bool mpeMember=false,released=false,sostenutoCaptured=false;
        NotePlaybackHistory historyAt(std::uint64_t at,double rate) const noexcept {return {double(at-first)/rate,frequencySeconds+hz*double(at-pitchFrame)/rate};}
    };
    std::unique_ptr<std::array<LivePreview,256>> livePreview_=std::make_unique<std::array<LivePreview,256>>();
    std::unique_ptr<std::array<std::size_t,8192>> liveEditScratch_=std::make_unique<std::array<std::size_t,8192>>();
    bool reconcilePlayback(PlanUpdate &, std::uint32_t restartingSources, bool deferUnchangedBoundary) noexcept;
    bool primeSourceRestart(PlanUpdate &,const PlanUpdate::AdoptionTime *resume=nullptr);
    void retryPrimedSourceRestart();
    bool advancePrimedSourceRestart(PlanUpdate &,const PlanUpdate::AdoptionTime &);
    bool resetPrimedSourceRestart(PlanUpdate &);
    bool sourceRestartReadsUnchanged(const PlanUpdate &) const noexcept;
    bool canGrowSourceLatency(std::uint32_t) const noexcept;
    bool prepareSourceHistoryGrowth(std::uint32_t growth,std::size_t restartChannel=SIZE_MAX);
    void finishSourceHistoryGrowth() noexcept;
    void reclaimSourceHistoryGrowth(bool stopped=false) noexcept;
    void retargetSourceLatency(std::uint32_t growth,std::uint32_t replacedSources,std::uint32_t fade=64) noexcept;
    void commitSourceLatencyGrowth(std::uint32_t,std::shared_ptr<const PlaybackBindings>) noexcept;
    void adoptSourceLatencyGrowth(PlanUpdate &) noexcept;
    bool retargetMidiPlayback(PlanUpdate &) noexcept;
    NoteReadiness midiPitchReadiness(const PlanUpdate &) noexcept;
    std::unique_ptr<std::array<MidiVoiceEdit,4096>> midiVoiceEdits_=std::make_unique<std::array<MidiVoiceEdit,4096>>();
    std::array<std::size_t,33> midiVoiceEditOffsets_{};
    std::unique_ptr<std::array<MidiControlEdit,4096>> midiControlEdits_=std::make_unique<std::array<MidiControlEdit,4096>>();
    std::array<std::size_t,33> midiControlEditOffsets_{};
    std::unique_ptr<std::array<PlaybackVoiceRef,128>> playbackVoiceScratch_=std::make_unique<std::array<PlaybackVoiceRef,128>>();
    std::unique_ptr<std::array<std::size_t,8192>> controlIndexSet_=std::make_unique<std::array<std::size_t,8192>>();
    std::unique_ptr<std::array<PlaybackTailEdit,4096>> playbackTailEdits_=std::make_unique<std::array<PlaybackTailEdit,4096>>();
    std::array<std::size_t,33> playbackTailOffsets_{};
    void applyPlaybackTailBatch(std::uint32_t skipMask=0) noexcept;
    bool prepareMidiControlBatch(const PlanUpdate &) noexcept;
    void applyMidiControlBatch(std::uint32_t skipMask=0) noexcept;
    NoteReadiness prepareMidiVoiceBatch(const PlanUpdate &) noexcept;
    void applyMidiVoiceBatch(std::uint32_t skipMask=0) noexcept;
    bool stageSf2Restore(PlanUpdate &) noexcept;
    bool cursorConsumed() const noexcept;

    std::unique_ptr<Sf2PreparedChord> sf2Opening_;
    void prepareSf2Opening() noexcept;
    void dispatchPlaybackEvent(const PlaybackEvent &);
    void dispatchMidiEvent(const RenderPlan::MidiEvent &);
    void restoreMidiNotes(const std::vector<PlaybackEvent> &,const std::vector<RenderPlan::MidiSnapshot> &,std::uint64_t);

    std::array<std::array<LatencyDelay,32>,32> sourceDelays_;
    struct ProgramDelayChange {std::uint32_t remaining=0,target=0;};
    std::array<ProgramDelayChange,32> programDelayChanges_{};
    std::atomic<std::uint32_t> programDelayChangeMask_{0};
    void advanceProgramDelayChanges(std::uint32_t frames) noexcept;
    struct SourceRestartFade {
        std::array<std::array<float,2>,32> last{};
        unsigned remaining=0,additionalRemaining=0;
        unsigned incomingWarm=0,incomingFade=0; // Resume envelope once the outgoing source has retired.
        bool suspended=false,additionalGap=false;
    };
    std::array<SourceRestartFade,32> sourceRestartFades_{};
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
    std::atomic<std::uint32_t> latency_{0};
    // Audio owner. Every non-master strip reaches its EQ and fader after
    // the source budget and the longest parallel insert chain.
    std::uint32_t automationLatency_ = 0, parallelInsertLatency_ = 0;
    struct AtomicStrip {
        std::atomic<float> gain{1}, pan{0};
        std::atomic<bool> muted{false}, solo{false};
        std::atomic<int> route{0};
    };
    std::array<AtomicStrip, 32> channelMix_;
    std::array<AtomicStrip, 33> busMix_;
    std::array<std::atomic<float>, 33> busPeaks_{};
    std::atomic<float> masterGain_{.7f};
    std::atomic<bool> auditionOutputMuted_{false};
    std::atomic<std::uint64_t> auditionFadeEnd_{0}, auditionFadeIn_{0}, auditionFadeOut_{0}, auditionCut_{0};
    std::size_t busCount_ = 0;
    double sampleRate_ = 48000;
    MixerAudioTap mixerTap_;
    std::array<BusEffects, 33> busEffects_;
    struct PreviewEvent {
        std::uint64_t id = 0;
        double hz = 440, velocity = .8;
        std::size_t channel = 0;
        bool on = false;
        unsigned expression = 0; // 0 note, 1 pressure, 2 brightness, 3 pitch.
        unsigned midiChannel=0,controller=0;
        std::uint64_t timestampNs=0; // steady_clock; zero requests the next audio boundary.
        std::uint64_t parameterEpoch=0; // Input epoch for 7; playback generation for 14/15.
        double memberValue=-1; // Separate raw member expression for actual MPE receivers.
        std::uint64_t midiIngressSequence=0; // Audio-owned queue order, independent of driver time.
        std::uint64_t midiTargetNs=0; // Lead-adjusted driver time before MIDI ordering.
        bool mpeMember=false;
        enum class Slide : unsigned char { None, Key, BusyKey, PressureKey } slide=Slide::None;
    };
    std::unique_ptr<std::array<PreviewEvent,256>> previewQueue_=std::make_unique<std::array<PreviewEvent,256>>();
    std::atomic<unsigned> previewWrite_{0}, previewRead_{0};
    // Audio owner only. Only adjacent moves can hold back a new attack.
    struct SlideHistory {
        std::uint64_t sounding=0,pending=0;
        unsigned heldFrames=0,pressureFrames=0;
        // Recent pointer attacks, decayed on the audio clock even between moves.
        unsigned retriggerFrames=0;
    } slideHistory_;
    std::atomic<bool> previewPanic_{false}, auditionOnly_{false};
    std::atomic<bool> rollPreviewHeadroom_{false};
    // Audio-owned storage fits a full batch from both 256-slot ingress queues.
    using PendingPreviewStorage=std::array<PreviewEvent,512>;
    std::unique_ptr<PendingPreviewStorage> pendingPreview_=std::make_unique<PendingPreviewStorage>();
    // One bounded Write-arm transaction; queue owns access until execution or discard.
    struct TimelineParameterBatch {std::array<std::pair<std::uint32_t,double>,512> values{};std::size_t count=0;};
    std::unique_ptr<TimelineParameterBatch> timelineParameterBatch_=std::make_unique<TimelineParameterBatch>();
    std::atomic<bool> timelineParameterBatchBusy_{false};
    void releaseTimelineBatch(const PreviewEvent &e)noexcept {if(e.expression==16)timelineParameterBatchBusy_.store(false,std::memory_order_release);}
    unsigned pendingPreviewFirst_=0,pendingPreviewCount_=0;
    std::span<PreviewEvent> pendingPreviewEvents() noexcept {
        return std::span(*pendingPreview_).subspan(pendingPreviewFirst_,pendingPreviewCount_);
    }
    void clearPendingPreview() noexcept;
    std::uint64_t previewBlockNs_=0,previewBlockFrame_=0;
    double previewBlockRate_=48000,previewDeviceFrameNs_=0,previewDevicePhaseNs_=0;
    std::atomic<std::uint64_t> latePreviewEvents_{0},droppedPreviewEvents_{0};
    std::atomic<std::uint64_t> inputParameterEpoch_{1},staleInputParameters_{0};
    std::uint64_t inputParameterSinceNs_=0; // Control owner, set while callback is detached.
    std::uint32_t nextPreviewFrames(std::uint32_t limit) const noexcept;
    std::uint32_t framesUntilPreview(std::uint64_t timestampNs,std::uint32_t limit) const noexcept;
    struct RealtimeMidi {
        MidiMessageQueue queue;
        MidiPerformance performance;
        std::array<double,128> keyHz{};
        std::array<std::uint64_t,16*128> lastGateNs{}; // Audio owner, one entry per wire channel and key.
        std::array<std::uint64_t,16> lastChannelControlNs{}, lastChannelGateNs{};
        std::size_t channel=0;
        std::uint64_t leadNs=0,ingressSequence=0;
        std::atomic<bool> cancel{false},failed{false},blocked{false},receiveExpression{true};
        std::atomic<std::uint64_t> received{0},dispatched{0},late{0},maxLatenessNs{0},rejectedNotes{0};
        void clearTiming() noexcept {received=0;dispatched=0;late=0;maxLatenessNs=0;rejectedNotes=0;} // Producer detached, audio stopped.
    };
    std::unique_ptr<RealtimeMidi> realtimeMidi_=std::make_unique<RealtimeMidi>();
    void insertPreview(PreviewEvent) noexcept;
    void dispatchPreview(const PreviewEvent &) noexcept;
    void dispatchRealtimeMidi(std::uint32_t,std::uint64_t inputOrder) noexcept;
    void cancelRealtimeMidi(bool preservePrograms=false) noexcept;
    void drainPreview(bool collect=false,bool flushStopped=false,unsigned blockFrames=0) noexcept;
    std::size_t primePluginInputHistoryImpl(std::size_t,std::span<const PluginPresetControl>,bool,std::span<const std::uint64_t>,std::uint64_t,std::unique_ptr<IInstrument> prepared={},DirectPluginPool *pool=nullptr);

    std::size_t event_ = 0;
    std::size_t midiEvent_=0;
    std::size_t prefetchEvent_=0;
    std::uint64_t prefetchLoopEnd_=UINT64_MAX;
    std::array<std::optional<std::size_t>,32> pendingTempoPrefetch_{};
    void resetPrefetchCursor(std::size_t next) noexcept {
        prefetchEvent_=next;
        prefetchLoopEnd_=UINT64_MAX;
        pendingTempoPrefetch_.fill(std::nullopt);
    }
    struct LoopTempoPrefetch {
        std::optional<std::pair<std::uint64_t,std::uint64_t>> key; // Plan revision and unfolded cycle.
        std::array<std::size_t,32> offsets{}; // Offsets across loopHeld and this cycle's events.
    };
    std::array<LoopTempoPrefetch,8> loopTempoPrefetch_{};
    bool streamingSources_=false;
    std::string processingErrorReason_;
    void prefetchSources(unsigned callbackFrames);
    std::uint64_t position_ = 0, preparedTailFrames_ = 0,loopOffset_=0;
    PlaybackAutomationClock automationClock_;
    std::atomic<std::uint64_t> capturePosition_{0};
    std::atomic<bool> midiLoopRecording_{false};
    std::atomic<bool> midiLoopPublicationAllowed_{true};
    std::atomic<std::uint64_t> displayedPosition_{0};
    std::atomic<float> peak_{0};
    std::uint32_t renderingTracks_=0; // Audio owner, accumulated across callback segments.
    std::atomic<unsigned> processingTracks_{0};
    std::array<float,32> callbackChannelPeaks_{};
    std::array<std::atomic<float>,32> channelPeaks_{};
    // Bit 0 is the active mode. Explicit controls advance the other bits so
    // a prepared range can only arm playback if no newer control supersedes it.
    std::atomic<std::uint64_t> loopMode_{0};
    std::atomic<bool> finished_{false};
    MixerBusObserver *mixerBusObserver_=nullptr;
    void renderSegment(float *, int, std::uint32_t stagedAutomationSources=0);
    void claimObservedSourceQuiescence(std::uint32_t retiringRestartMask=0) noexcept;
    bool beginRequestedSourceQuiescence() noexcept;
    void allowRestartPreflight(bool nativeStopAvailable) noexcept;
    void publishChannelPeaks(std::uint32_t frames) noexcept;
    void processAt(float *,std::uint32_t,std::uint64_t,PreviewClockBlock={}) noexcept;
    void renderBlockAt(float *,std::uint32_t,std::uint64_t,PreviewClockBlock,bool deferTimedUpdate=false);
    MidiRecordingClock midiClock_;
    // Fixed history allocated once before processing; do not inflate stack-resident engines.
    std::unique_ptr<MidiRecordingClock> captureClock_=std::make_unique<MidiRecordingClock>();
    ClickTrack clickTrack_;
    CountIn countIn_;
    std::atomic<bool> metronome_{false};
    std::atomic<std::uint64_t> countInRemaining_{0};

  public:
    std::uint64_t midiEventFirstTimestamp(bool unfolded=false) const noexcept {return (unfolded?*captureClock_:midiClock_).firstTimestamp();}
    bool latestMidiCallback(PluginEventClock::Snapshot &result) const noexcept {
        return midiClock_.latestBlock(result);
    }
    std::int64_t midiEventFrameAt(std::uint64_t ns,bool unfolded=false,bool permitWait=false) const noexcept {
        return (unfolded?*captureClock_:midiClock_).frameAt(ns,permitWait);
    }
    std::uint32_t latencyFrames() const {
        return latency_.load(std::memory_order_acquire);
    }
    AudioEngine();
    ~AudioEngine();
    // Opt in on the SONG engine only, before preparing its first graph.
    void enableLiveArrangementMix() noexcept {liveArrangementMix_=true;}
    static bool canMixArrangementRows(const Document &);
    static std::optional<Document> liveArrangementScore(const Document &);
    void setMetronome(bool enabled) {metronome_.store(enabled,std::memory_order_relaxed);}
    void beginCountIn(int bars,int numerator,int denominator); // Device stopped.
    std::uint64_t countInRemaining() const {return countInRemaining_.load(std::memory_order_relaxed);}
    bool queuePlaybackUpdate(const Document &before, const Document &after,bool loopBoundary=false);
    PlaybackCompileContext playbackCompileContext() const; // GUI owner.
    std::optional<PlaybackCursorSnapshot> playbackCursorSnapshot() const noexcept {return renderCursor_->read();}
    PlaybackQueueResult queueCompiledPlayback(std::unique_ptr<PlaybackPlanUpdate> &,std::uint64_t generation); // GUI owner; never compiles.
    bool hasUnappliedPlaybackUpdate(bool sourcesOnly=false) const noexcept {const auto *p=pendingPlan_.load(std::memory_order_acquire);return p && (!sourcesOnly || p->sourceMask!=0);}
    bool playbackUpdatePending() const noexcept {return pendingSourceHistoryGrowth_.load(std::memory_order_acquire) || planUpdateBusy_.load(std::memory_order_acquire) || programDelayChangeMask_.load(std::memory_order_acquire)!=0 || outputRouteFadeMask_.load(std::memory_order_acquire)!=0 || auxiliaryRouteFading_.load(std::memory_order_acquire);}
    std::uint64_t playbackGeneration() const noexcept {return playbackGeneration_.load(std::memory_order_relaxed);}
    void setMidiLoopRecording(bool enabled) noexcept {
        midiLoopPublicationAllowed_.store(enabled,std::memory_order_release);
        midiLoopRecording_.store(enabled,std::memory_order_relaxed);
    }
    bool supportsPluginLoopPublication(std::size_t channel)const noexcept;
    void deferMidiLoopPublication() noexcept {midiLoopPublicationAllowed_.store(false,std::memory_order_release);}
    std::uint64_t capturePosition() const noexcept {return capturePosition_.load(std::memory_order_relaxed);}
    bool takePlanRejection() {
        return planRejected_.exchange(false);
    }
    void prepare(const Document &,const std::filesystem::path &asset,double sampleRate,bool offline=false,
                 const std::filesystem::path &workerExecutable={},std::uint32_t bridgeFrames=512,
                 bool protectDirectVst3Playback=false,
                 std::uint32_t directVst3ProtectionFrames=directVst3PlaybackProtectionFrames,
                 bool deferDirectVst3RestartOpening=false,
                 std::unique_ptr<IInstrument> preloadedSf2 = {}, InitialGraphPlugin initialPlugin = {},
                 std::span<InitialGraphPlugin> projectSources = {},RetiringPlugins *retiring=nullptr,
                 const std::atomic<bool> *offlineCancel=nullptr,InitialGraphScore *initialScore=nullptr);
    // Offline control owner only, after prepare() and before the first block.
    std::pair<std::uint64_t,std::uint64_t> exportFrameRange(double fromBeat,double toBeat) const;
    void prepareInputOrigins(); // Control owner, with the device stopped.
    // Asynchronously clone the stopped native origin for a pristine input.
    std::future<InitialGraphPlugin> stageDirectInputSeed(
        std::size_t channel,const std::shared_ptr<std::atomic<bool>> &cancel) const;
    void process(float *, std::uint32_t frames) noexcept;
    // Single audio owner. Input remains valid only for this call; dry capture is upstream.
    // A ready flag permits a PCM-only reader to copy the complete output.
    // The caller must still join before reusing the buffer or accessing DSP state.
    void processInputAt(const float *input,unsigned channels,float *output,std::uint32_t frames,
                        std::uint64_t clockNs,PreviewClockBlock previewClock={},
                        std::atomic<bool> *deviceMixReady=nullptr,bool shortPeriodSources=false) noexcept;
    void setInputMonitor(bool enabled,int route,double gainDb) noexcept;
    void setAuditionOutput(bool mute = false, double fadeEndSeconds = 0,
                           double fadeInSeconds = 0, double fadeOutSeconds = 0, double cutSeconds = 0) noexcept {
        auditionOutputMuted_.store(mute, std::memory_order_relaxed);
        auditionCut_.store(std::uint64_t(std::llround(cutSeconds * sampleRate_)),std::memory_order_relaxed);
        auditionFadeEnd_.store(std::uint64_t(fadeEndSeconds * sampleRate_), std::memory_order_relaxed);
        auditionFadeIn_.store(std::uint64_t(fadeInSeconds * sampleRate_), std::memory_order_relaxed);
        auditionFadeOut_.store(std::uint64_t(fadeOutSeconds * sampleRate_), std::memory_order_relaxed);
    }
    void beginPausedInputMonitoring(); // Control owner, with the device stopped.
    void resumePausedPlayback(unsigned openingFrames);
    void beginPostroll() noexcept; // Audio owner: release held notes, suppress future events, retain DSP/PDC.
    void stopProcessing(); // Audio thread, no concurrent process.
    // Attach or detach with the device stopped. Samples are valid only for capture().
    void attachMixerBusObserver(MixerBusObserver *observer) noexcept {mixerBusObserver_=observer;}
    void setLoop(bool x);
    std::uint64_t loopModeToken() const noexcept {return loopMode_.load(std::memory_order_relaxed);}
    bool loopEnabled(std::memory_order order=std::memory_order_relaxed) const noexcept {return (loopMode_.load(order)&1)!=0;}
    void cancelLoopActivation(std::uint64_t token) noexcept {
        loopMode_.compare_exchange_strong(token,token+2,std::memory_order_relaxed);
    }
    bool needsPlaybackPrefill() const noexcept; // Stopped device only.
    bool hasCompensatedDeviceWork() const noexcept; // Stopped device only.
    IInstrument *renderInstrument(std::size_t) const noexcept; // Playback metadata; instrument() remains the editable preset.
    std::uint64_t position() const {
        return displayedPosition_.load(std::memory_order_relaxed);
    }
    bool finished() const {
        return finished_.load(std::memory_order_relaxed);
    }
    unsigned processingTracks() const noexcept {return processingTracks_.load(std::memory_order_relaxed);}
    float channelPeak(std::size_t index) const noexcept {
        return index<channelPeaks_.size()?channelPeaks_[index].load(std::memory_order_relaxed):0.f;
    }
    float peak() const {
        return peak_.load(std::memory_order_relaxed);
    }
    // Like reset(), but retain an untouched MIDI receiver on the same stopped graph.
    void resetForMidiReplay(std::size_t channel,std::uint64_t deviceSession,const std::string *cachedOrigin);
    void reset();
    // Control owner, both devices stopped. The caller verifies which preset
    // is authoritative and returns borrowed sources before a graph rebuild.
    bool canExchangeStoppedSource(const AudioEngine &other, std::size_t channel) const;
    // A matching id without a new receiver in projectSources requests reuse
    // on the stopped control owner. prepare() rechecks before moving anything.
    IInstrument *retainedInsertSource(const Document &,const std::string &id,
        const std::filesystem::path &root,const std::filesystem::path &worker,bool allowMoved=false) const;
    IInstrument *retainedPitchSibling(const Document &d,const std::string &id,
        const std::filesystem::path &root,const std::filesystem::path &worker) const {
        return retainedSource(d,id,root,worker,RetainMode::PitchSibling);
    }
    // Only on a discarded PAT graph, immediately before prepare().
    bool reuseStoppedPatternEffect(const Document &before,std::size_t bus,std::size_t slot,const PluginSlot &next,
                                   const std::filesystem::path &root,const std::filesystem::path &worker);
    bool keepStoppedSourceForInsert(std::size_t channel, const Channel &, InitialGraphPlugin &,
                                    const std::filesystem::path &root, const std::filesystem::path &worker);
    void exchangeStoppedSources(AudioEngine &other, std::uint32_t mask) noexcept;
    static bool sameStoppedPlaybackGraph(const Document &,const Document &);
    // A linear take can enable dormant targets or add lanes to retained receivers.
    static bool canExtendStoppedAutomation(const Document &,const Document &);
    // Only for an idle transport. May rebind ordinary samplers and rebuild the score clock.
    static bool canRefreshStoppedPlayback(const Document &,const Document &);
    bool playbackTimingMatches(double rate,std::uint32_t bridgeFrames) const noexcept {
        return sampleRate_==rate && sourceBridgeFrames_==bridgeFrames;
    }
    bool needsStoppedPitchRebuild(const Document &before,const Document &after) const;
    // After reset, before seek. Only verified, unbound score snapshots may be reused.
    bool refreshStoppedPlayback(const Document &before,const Document &after,RenderPlan *staged=nullptr);
    bool updateSoundFontTone(std::size_t index,const Channel &before,const Channel &after);
    std::vector<ProgramRestartEdits> captureProgramRestartEdits() const; // Device stopped, before reset.
    void restoreProgramRestartEdits(std::span<const ProgramRestartEdits>); // Device stopped, after seek.
    void releasePrepared(RetiringPlugins *retiring=nullptr); // Owner thread, audio device stopped; retain document state externally.
    enum class SeekState { Reset, AlreadyReset };
    void seek(std::uint64_t frame,unsigned openingFrames=256,SeekState state=SeekState::Reset); // Device must be stopped.
    void updateMix(const Document &);
    void beginStoppedGraphCapture(const Document &,StoppedGraphCapture &);
    void captureStates(Document &,bool preserveRestartRoutes=false,const PluginRestartRequests *requests=nullptr,
                       bool requireStableGraph=false,std::uint32_t *changedLayouts=nullptr,StoppedGraphCapture *staged=nullptr,
                       bool *capturedDirty=nullptr);
    // Both devices stopped. An offline snapshot must not re-key the live receivers.
    void captureExportStates(Document &snapshot,StoppedGraphCapture *staged=nullptr);
    void captureUnchangedStates(Document &,const Document &baseline);
    bool queueEffectReplacement(std::size_t bus,std::size_t slot,PluginSlot &replacement,
                                PluginSlot *mirror=nullptr,bool requireConfigurationChange=false,
                                bool stateFromQuiescedEffect=false);
    bool canCarryLiveProgramInput(std::size_t channel) const noexcept;
    bool requestSourceQuiescence(std::size_t channel);
    bool sourceReadyForRestartCapture(std::size_t channel)const noexcept;
    bool waitingForSourceRestartStandby(std::size_t channel); // Control owner.
    void setDirectVst3RestartReserve(bool enabled) noexcept {directVst3RestartReserveEnabled_=enabled;} // Before prepare.
    void setDirectVst3ShadowCover(bool enabled,bool extend=false) noexcept {
        directVst3ShadowEnabled_=enabled;directVst3ShadowExtended_=enabled && extend;
    } // Stopped control owner, before prepare.
    std::uint64_t directVst3ShadowFrames() const noexcept;
    std::uint64_t directVst3ShadowFrames(std::size_t channel) const noexcept;
    struct SourceRestartTiming {
        double captureMs=0, instanceMs=0, prepareMs=0;
        IsolatedStartupTiming worker{};
        Vst3RestartPreparationTiming directVst3{};
        std::size_t channel=SIZE_MAX;
        std::uint64_t requestFrame=0, quiescedFrame=0, prepareStartFrame=0, publishFrame=0, queueFrame=0;
        std::optional<std::uint64_t> primedFrame;
        bool preparedDuringPreviousHandoff=false;
        bool preloadedWorker=false;
        bool preloadedDirectVst3=false;
        bool cachedDirectVst3Automation=false;
        double automationMetadataMs=0;
            bool initializedFromActivatedState=false;
    };
    bool prepareNativeRestartGroup(const Document &,std::size_t primary,std::uint32_t requested,bool measure);
    void preloadIsolatedRestartGroup(const Document &,std::size_t primary,std::uint32_t requested,bool measure);
    void stageFollowingSourceRestart(const Document &,std::uint32_t requested,bool measure,
                                     std::size_t justQueued=SIZE_MAX);
    // Only the control owner that tracks the installed document may request
    // reuse of its prepared score. Otherwise compile the supplied baseline.
    bool queueSourceRestart(const Document &before,Document &after,std::size_t channel,
                            SourceRestartTiming *timing=nullptr,bool requireConfigurationChange=false,
                            bool anotherPluginWaiting=false,bool latencyOnly=false,std::uint32_t followingSources=0,
                            std::uint32_t *publishedSources=nullptr,std::span<SourceRestartTiming> timings={},
                            bool usePreparedScore=false);
    bool sourceRestartHistoryPending(std::size_t channel) const noexcept;
    std::uint64_t sourceRestartAdoptedFrame() const noexcept {
        return sourceRestartAdoptedFrame_.load(std::memory_order_acquire);
    }
    bool requestEffectQuiescence(std::size_t bus,std::size_t slot);
    bool effectReadyForRestartCapture(std::size_t bus,std::size_t slot)const noexcept;
    bool effectRestartAudioDrained(std::size_t bus,std::size_t slot)const noexcept;
    bool effectReplacementPending()const noexcept{return bool(effectReplacement_);}
    bool programOriginRestartPending()const noexcept{return bool(programOriginReplacement_);}
    void preserveRetiredSourceStates(History &,Document &,std::string &error);
    bool takePreviousSourceError();
    bool sourceMatches(std::size_t,const Channel &) const; // Stopped; preserve explicit state edits.
    // Main thread; prepare/rebuild requires the device to be stopped.
    bool setNativeTouchReadGuard(std::size_t channel, bool enabled,bool latch=false);
    bool setEffectNativeTouchReadGuard(std::size_t bus,std::size_t slot,bool enabled,bool latch=false);
    bool setEqAutomationRead(EqAutomationTarget target,bool enabled) noexcept;
    bool setEqLiveParameter(EqAutomationTarget target,double value) noexcept;
    std::uint32_t eqInputLatencyFrames(std::size_t bus) const {return bus<busCount_?eqInputLatency_[bus]:0;}
    std::uint32_t effectInputLatencyFrames(std::size_t bus,std::size_t slot) const {return bus<busCount_ && slot<8?effectInputLatency_[bus][slot]:0;}
    bool setEffectParameterAutomationRead(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool enabled);
    bool editLiveEffectParameter(std::size_t bus,std::size_t slot,const PluginParameter &,double value,bool temporary=false);
    bool settleEffectControlEdit(bool deviceStopped=false);
    bool queueEffectEditorParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,bool deviceStopped,bool temporary=false);
    void cancelEffectTakeEdits(std::size_t bus,std::size_t slot,std::uint32_t parameter=UINT32_MAX) noexcept;
    bool releaseEffectTakeParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool automated,bool deviceStopped=false);
    bool effectControlEditPending() const noexcept {return effectControlEdit_.pending || !queuedEffectEdits_.empty();}
    void rememberEffectManualParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value) noexcept;
    bool restoreEffectManualLive(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool deviceStopped=false);
    bool setParameterAutomationRead(std::size_t channel, std::uint32_t parameter, bool enabled);
    void mainThreadTick();
    bool takePluginStateDirty();
    PluginRestartRequests observePluginRestartRequests(); // Collect without losing the notification for recovery.
    PluginRestartRequests takePluginRestartRequests();
    bool takePluginRestartRequest(){return bool(takePluginRestartRequests());}
    bool takePluginProcessingError();
    const std::string &processingErrorReason() const {return processingErrorReason_;}
    IInstrument *instrument(std::size_t i) {
        return i < instruments_.size() ? instruments_[i].get() : nullptr;
    }
    bool effectMatches(std::size_t bus,std::size_t slot,const PluginSlot &wanted,bool exact=false) const noexcept {
        if(bus>=preparedEffects_.size() || slot>=preparedEffects_[bus].size())return false;
        const auto &prepared=preparedEffects_[bus][slot];
        if(exact)return prepared==wanted;
        return prepared.id==wanted.id && prepared.asset==wanted.asset && prepared.index==wanted.index;
    }
    IInstrument *effect(std::size_t bus, std::size_t slot) {
        return bus < effects_.size() && slot < effects_[bus].size() ? effects_[bus][slot].get()
                                                                    : nullptr;
    }
    static constexpr std::uint64_t keyboardPreviewBit=std::uint64_t{1}<<63;
    bool previewNote(std::uint64_t id, std::size_t channel, double hz, double velocity,
                     bool on,unsigned midiChannel=0,std::uint64_t timestampNs=0,bool mpeMember=false) noexcept;
    // GUI producer. Publish both edges of one continuous pointer move together.
    bool previewKeyboardSlide(std::uint64_t previous,std::uint64_t id,std::size_t channel,double hz,
                              double velocity,double loadPercent) noexcept;
    bool previewControlChange(std::size_t channel,unsigned midiChannel,unsigned controller,unsigned value,std::uint64_t timestampNs=0,std::uint64_t inputOrder=0) noexcept;
    bool previewProgramChange(std::size_t channel,unsigned midiChannel,unsigned program,std::uint64_t timestampNs=0,std::uint64_t inputOrder=0) noexcept;
    // GUI producer. Capture the epoch before editing; zero means no attached input session.
    std::uint64_t pluginInputParameterEpoch(std::size_t channel)const noexcept;
    bool pluginInputSourceMatches(std::size_t channel,const Channel &source)const noexcept {
        return channel<preparedChannels_.size() && preparedChannels_[channel].id==source.id && preparedChannels_[channel].kind==source.kind && preparedChannels_[channel].asset==source.asset && preparedChannels_[channel].preset==source.preset;
    }
    bool supportsLiveParameterInput(std::size_t channel,std::uint32_t id)const noexcept;
    bool pluginRestartNeedsService()const noexcept; // Control owner.
    bool deferredNativeRestartRetirementPending() const noexcept; // Control owner.
    std::uint64_t nativeRestartRetirementsServiced() const noexcept {return nativeRestartRetirementsServiced_;}
    std::size_t nativeRestartRetirementPeak() const noexcept {return nativeRestartRetirementPeak_;}
    std::size_t nativeRestartRetirementCapacity() const noexcept {return deferredNativeRestartRetirements_.size();}
    std::uint32_t takeReplacedRestartOwners() noexcept; // Control owner.
    bool linearRestartNeedsService()const noexcept;
    bool linearPlaybackRestartPending()const noexcept;
    bool hasPreparedProgramSource(std::size_t channel)const noexcept;
    bool hasPreparedProgramSources() const noexcept {return programSourceMask()!=0;}
    bool previewTimelineParameter(std::size_t channel,std::uint32_t id,double value,bool hold,std::uint64_t timestampNs=0)noexcept;
    bool previewTimelineParameters(std::size_t channel,std::span<const std::pair<std::uint32_t,double>> values)noexcept;
    bool previewTimelineRead(std::size_t channel,std::uint32_t id,bool enabled,std::uint64_t timestampNs=0)noexcept;
    bool previewPluginInputParameter(std::size_t channel,std::uint32_t id,double value,std::uint64_t epoch,std::uint64_t timestampNs=0)noexcept;
    std::uint64_t staleInputParameters()const noexcept{return staleInputParameters_.load(std::memory_order_relaxed);}
    bool previewPitch(std::uint64_t id,std::size_t channel,double hz,std::uint64_t timestampNs=0) noexcept;
    bool previewMpeMasterExpression(std::size_t channel,unsigned source,double value,bool brightness)noexcept;
    bool previewMpeMasterPitch(std::size_t channel,unsigned source,double cents)noexcept;
    bool previewMidiPhysicalRelease(std::uint64_t id,std::size_t channel)noexcept;
    bool previewMidiPedal(std::size_t channel,unsigned source,unsigned cc,unsigned value)noexcept;
    bool previewExpression(std::uint64_t id,std::size_t channel,double value,bool brightness,std::uint64_t timestampNs=0,double memberValue=-1) noexcept;
    // Both audio callback and driver sink must be stopped/detached during configuration.
    void configureMidiInput(std::size_t,const std::array<double,128> &,const MidiPerformance &,unsigned leadFrames);
    std::size_t primePluginInputHistory(std::size_t,std::span<const PluginPresetControl>,bool preserveHistory=false); // Control owner, device stopped; returns skipped count.
    std::size_t primePluginInputDeviceHistory(std::size_t,std::span<const PluginInputDeviceControl>,std::uint64_t deviceSession,
                                              std::unique_ptr<IInstrument> prepared={},DirectPluginPool *pool=nullptr); // Pool outlives the device session.
    PluginInputContinuation capturePluginInputContinuation(std::size_t,bool flushQueued=false); // Control owner, ingress/audio detached; optionally settle accepted queued input without advancing transport.
    // Control owner, with the device stopped. Only a pristine, isolated origin
    // can supply a standby receiver, never a live controller history.
    std::optional<PluginProgramInputEpoch::Config> automaticInputConfig(std::size_t) const;
    bool startAutomaticPluginInput(std::size_t,std::uint64_t deviceSession,
                                   std::unique_ptr<PluginProgramInputEpoch::Preload>,bool captureEditor);
    void primePluginInputContinuation(std::size_t,const PluginInputContinuation &,DirectPluginPool *pool=nullptr); // Transactional candidate; explicitly chosen plugin track.
    bool pluginInputPrimed(std::size_t channel)const noexcept{return liveProgramsPrimed_ && liveProgramsChannel_==channel && livePrograms_ && livePrograms_->accepting();}
    std::span<const std::uint8_t> acceptedPluginInputHistory()const noexcept{return liveHistoryAccepted_;}
    bool enqueueMidiInput(const MidiStampedMessage &) noexcept; // Independent driver producer.
    void setMidiExpressionInput(bool receive) noexcept {
        realtimeMidi_->receiveExpression.store(receive,std::memory_order_relaxed);
    }
    bool invalidatePluginInputHistory(std::size_t channel,const char *reason); // Control owner; callback performs scoped cancellation.
    void cancelMidiInput() noexcept {realtimeMidi_->cancel.store(true,std::memory_order_release);}
    bool takeMidiInputFailure() noexcept {return realtimeMidi_->failed.exchange(false,std::memory_order_acq_rel);}
    bool supportsLiveProgramInput(std::size_t channel)const noexcept{return livePrograms_ && channel==liveProgramsChannel_ && livePrograms_->supportsPrograms();}
    bool supportsLiveControllerInput(std::size_t track,unsigned channel,unsigned cc)const noexcept{return livePrograms_ && track==liveProgramsChannel_ && livePrograms_->supportsController(channel,cc);}
    bool journalsLiveControllerInput(std::size_t track,unsigned channel,unsigned cc) const noexcept;
    std::optional<LivePluginProgramInput::Status> liveProgramInputStatus()const{return livePrograms_?std::optional(livePrograms_->status()):std::nullopt;}
    struct TempoAuditionStatus {std::uint64_t delayFrames;bool waiting,failed;double sampleRate;};
    std::optional<TempoAuditionStatus> tempoAuditionStatus(std::size_t channel)const noexcept {
        if(channel>=tempoAudition_.size() || !tempoAudition_[channel] || !tempoAudition_[channel]->enabled())return {};
        const auto &input=*tempoAudition_[channel];return TempoAuditionStatus{input.delayFrames(),input.waiting(),input.failed(),sampleRate_};
    }

    struct MidiInputTiming {std::uint64_t received,dispatched,late,maxLatenessNs,rejectedNotes;};
    // Independent diagnostic counters; a live snapshot is not an atomic transaction.
    MidiInputTiming midiInputTiming() const noexcept {
        const auto &m=*realtimeMidi_;
        return {m.received.load(std::memory_order_relaxed),m.dispatched.load(std::memory_order_relaxed),
                m.late.load(std::memory_order_relaxed),m.maxLatenessNs.load(std::memory_order_relaxed),m.rejectedNotes.load(std::memory_order_relaxed)};
    }
    std::uint64_t latePreviewEvents() const noexcept {return latePreviewEvents_.load(std::memory_order_relaxed);}
    std::uint64_t droppedPreviewEvents() const noexcept {return droppedPreviewEvents_.load(std::memory_order_relaxed);}
    void setAuditionOnly(bool value) {
        rollPreviewHeadroom_.store(false,std::memory_order_relaxed);
        auditionOnly_.store(value, std::memory_order_relaxed);
    }
    void setRollPreviewHeadroom(bool enabled) noexcept {
        rollPreviewHeadroom_.store(enabled,std::memory_order_relaxed);
    }

    void selectMixerTap(unsigned bus, MixerTapPoint point = MixerTapPoint::Eq) noexcept {mixerTap_.select(bus, point);}
    bool mixerTapSamples(MixerAudioTap::Stereo &out) const noexcept {return mixerTap_.read(out);}
    bool hasPreparedReverb(std::size_t i) const noexcept {return i<busCount_ && busEffects_[i].hasPreparedReverb();}
    bool hasPreparedLimiter(std::size_t i) const noexcept {return i<busCount_ && busEffects_[i].hasPreparedLimiter();}
    bool canUpdateLimiterLookahead(std::size_t bus,double ms) const noexcept {return bus<busCount_ && busEffects_[bus].canUpdateLimiterLookahead(ms);}
    double activeLimiterLookaheadMs(std::size_t bus)const noexcept {return bus<busCount_?busEffects_[bus].activeLimiterLookaheadMs():0;}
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
               double silenceWindowSeconds = .5, MainThreadTasks *mainThreadTasks = nullptr, const std::filesystem::path &workerExecutable = {},
               double fromBeat = 0, double toBeat = -1, unsigned outputChannels = 2,
               std::atomic<float> *progress = nullptr);
} // namespace cw
