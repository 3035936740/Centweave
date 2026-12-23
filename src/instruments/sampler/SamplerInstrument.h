// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sampler/SamplerMidiState.h"
#include "instruments/sampler/SamplerTempo.h"
#include <array>
#include <memory>
#include <atomic>
namespace cw {
class SincVoice;
class TempoStretchVoice;
class TempoOnsetPool;
class TempoColdStartWorkers;
struct TempoOnsetPoolStats;
class SamplerInstrument final : public IInstrument {
    enum class Stage { Attack, Decay, Sustain, Release };
    struct EnvelopeShape {
        double attackFrames=0,decayFrames=0,sustain=1,releaseFrames=0;
    };
    struct Voice {
        EnvelopeShape shape;
        std::uint64_t id = 0, age = 0;
        PlaybackVoiceIdentity playback;MidiControlAddress midi{};
        double position = 0, step = 1, velocity = 1, noteVolume = 1, envelope = 0, releaseStart = 0;
        std::uint64_t envelopeFrame = 0;
        std::size_t tempoEnd=0;
        TempoOnsetPool *auditionPool=nullptr; // Owned by the current or a retained waveform.
        Stage stage = Stage::Attack;
        int streamHint=-1;
        unsigned coldStartGroup=0;
        std::size_t controller=SIZE_MAX;
        std::uint64_t controllerGeneration=0;
        bool keyReleased=false,sostenuto=false;
        bool editTail=false;double editGainFrom=0,lastGain=0;unsigned editGainRemaining=0;
        double editTailGain=0;unsigned editTailRemaining=0;
        double ccLeft=1,ccRight=1;
        double notePan=0.;
        int memberPressure=0,memberBrightness=64;
        double tone=0,lowLeft=0,lowRight=0;
    };
    using ControlState=SamplerMidiState;
    struct Controller {MidiControlAddress address{};ControlState values{};std::uint64_t generation=0;bool active=false;};
    std::array<Controller,128> controllers_{};
    std::uint64_t controllerGeneration_=0;
    std::atomic<bool> controllerError_{false};
    std::size_t controller(MidiControlAddress,bool);
    bool controlledBy(const Voice &,std::size_t) const;
    void applyControls(Voice &,const ControlState &);
    bool setMemberExpression(std::uint64_t,double,bool brightness);
    void mixVoice(Voice &,float *,double left,double right,double gain) const noexcept;
    double toneCoefficient_=0;
    void startRelease(Voice &);
    void releaseIfUnheld(Voice &);
    struct SampleStorage {
        std::shared_ptr<const SampleAsset> asset;
        std::filesystem::path path;
        std::uintmax_t bytes=0;
        std::filesystem::file_time_type modified{};
        SampleStorage(const std::filesystem::path &,double,const SamplerSettings &,bool,SampleLoadMode);
        bool current() const;
    };
    SamplerInstrument(SampleStorage,double,const SamplerSettings &,bool,const Document *);
    SampleStorage sampleStorage_;
    const SampleAsset &sample_;
    std::uint64_t tempoPcmSignature_=0;
    SamplerSettings settings_;
    double sampleRate_;
    const double fineTuneFactor_;
    const EnvelopeShape newVoiceEnvelope_;
    std::size_t first_ = 0, end_ = 0;
    std::array<Voice, 128> voices_{};
    std::array<std::unique_ptr<SincVoice>,128> sinc_{};
    std::array<std::unique_ptr<TempoStretchVoice>,128> warped_{};
    // Keep the destination's default processor while a carried voice uses
    // the previous waveform. Audio only exchanges ownership of these slots.
    std::array<std::unique_ptr<TempoStretchVoice>,128> tempoHome_{};
    std::array<bool,128> foreignTempo_{};
    std::shared_ptr<const TempoStretchVoice> tempoNativeStart_;
    // The audio owner retains recent synchronous starts independently of
    // the active voices. Allocate their workspaces before publishing playback.
    std::array<std::unique_ptr<TempoStretchVoice>,2> recentTempoStarts_;
    std::size_t nextTempoStart_=0;
    struct ColdTempoStart {
        TempoOnset key;
        double factor=1;
        unsigned worker=0;
    };
    std::unique_ptr<TempoColdStartWorkers> tempoColdWorkers_;
    std::array<ColdTempoStart,3> tempoColdStarts_{};
    unsigned tempoColdStartCount_=0;
    unsigned tempoColdRequestsThisRender_=0;
    bool boundedTempoPcm_=true;
    std::atomic<std::uint64_t> tempoColdWorkerRequests_{0},tempoColdWorkerFullTakes_{0},tempoColdWorkerPartialTakes_{0};
    // Both sides of a swap retain ownership until reclaimed off audio.
    TempoOnsetBatch tempoPrepared_;
    TempoOnsetBatch nextLoopPreparation_;
    bool nextLoopPreparationReady_=false;
    // Read-only copies for the explicit loop entrance; cycle-independent
    // sample state stays available when a late toggle gives refill no lead.
    static constexpr unsigned maxTempoLoopEntranceStarts_=8;
    static constexpr unsigned maxTempoLoopEntranceBends_=4;
    TempoOnsetBatch tempoLoopEntrance_;
    // Keep one transferable processor per entrance alongside the immutable
    // seed. After the transfer, further entrances can still copy the seed.
    std::array<TempoOnsetBatch::Entry,maxTempoLoopEntranceStarts_+maxTempoLoopEntranceBends_> tempoLoopReady_{};
    void prepareTempoLoopCopies(std::span<const TempoOnsetBatch::Entry>,const std::function<void()> &,
                               std::span<TempoOnsetBatch::Entry *const> reused={});
    void prepareTempoBatch(TempoOnsetBatch &,std::span<const TempoOnset>,
                           const std::function<void()> &,unsigned extraStarts);
    bool takeTempoLoopEntrance(const TempoOnset &,std::unique_ptr<TempoStretchVoice> &,double pitchFactor) noexcept;
    std::unique_ptr<TempoOnsetPool> tempoRefill_,tempoAuditionRefill_;
    struct PendingAudition {
        std::uint64_t id=0,scope=0;
        TempoOnsetPool *pool=nullptr;
        EnvelopeShape shape;
        std::size_t end=0;
    };
    static constexpr std::size_t maxAuditionSlots=32;
    std::array<PendingAudition,maxAuditionSlots> pendingAudition_{};
    const PendingAudition *pendingTempoAudition(std::uint64_t id,std::uint64_t scope) const noexcept;
    // Each retained pool backs an adopted voice or an unstarted claim.
    std::array<std::unique_ptr<TempoOnsetPool>,2*maxAuditionSlots> retainedAuditionPools_{};
    std::size_t retainedAuditionPoolCount_=0;
    TempoOnsetPool *tempoPool(const TempoOnset &) const noexcept;
    bool sameTempoWorkspace(const SamplerInstrument &) const noexcept;
    bool sameTempoAuditionWorkspace(const SamplerInstrument &) const noexcept;
    TempoMap tempoTimeline_;
    bool tempoIdentityMapping_=false;
    std::atomic<std::uint64_t> tempoPreparedStarts_{0},tempoPreparationMisses_{0},tempoReusedOnsets_{0};
    bool tempoContextAudition_=false;
    std::uint64_t tempoContextScope_=0;
    std::atomic<std::uint64_t> tempoPreparedPitchStarts_{0};
    std::uint64_t tempoContextCycle_=0;
    std::uint64_t tempoContextId_=0;std::int64_t tempoContextOrigin_=0,tempoContextFrame_=0;double tempoContextOffset_=0;
    std::atomic<bool> resamplingError_{false};
    std::uint64_t clock_ = 0, stolen_ = 0;
    double envelope(Voice &);
    double voiceGain(Voice &);
    void restoreEnvelope(Voice &,double) noexcept;
    Voice *editVoice(std::uint64_t) noexcept;
    const Voice *editVoice(std::uint64_t) const noexcept;
    void renderSinc(Voice &,SincVoice &,float *,int);
    bool startTempoVoice(Voice &,double);
    bool stageColdTempoStart(Voice &,const TempoOnset &) noexcept;
    bool primeColdTempoStart(Voice &,const TempoOnset &) noexcept;
    void rememberColdTempoStart(Voice &,const TempoOnset &) noexcept;
    std::uint32_t finishColdTempoGroup(unsigned index) noexcept;
    void finishColdTempoStarts() noexcept;
    void cancelColdTempoWorkers() noexcept;
    bool takeTempoProcessor(const TempoOnset &,std::unique_ptr<TempoStretchVoice> &) noexcept;
    using TempoRenderBlock = std::array<float, 512>;
    struct RenderedTempoOnset {
        std::unique_ptr<TempoStretchVoice> after;
        TempoRenderBlock samples;
    };
    std::unique_ptr<RenderedTempoOnset> nativeTempoBlock_;
    std::atomic<std::uint64_t> nativeTempoBlockHits_{0};
    std::unique_ptr<TempoRenderBlock[]> tempoSharedBlocks_;
    // Equal spectral voices mix their own envelopes from one processor. A
    // follower keeps its original cursor until a pitch, slot or timeline edit.
    struct TempoFollower { unsigned source=0, frames=0; bool needsFullCopy=false; };
    std::array<TempoFollower,32> tempoFollowers_{};
    std::uint32_t tempoFollowerMask_=0;
    bool sharePreparedTempo(unsigned slot,unsigned owner,const TempoOnset &,double factor) noexcept;
    void detachTempoDependants(unsigned owner) noexcept;
    void detachTempoFollower(unsigned slot) noexcept;
    void detachTempoFollowers() noexcept;
    std::uint32_t retainedTempoLeaders(unsigned nextFrames) noexcept;
    std::unique_ptr<TempoRenderBlock[]> interleavedTempoBlocks_;
    void renderTempo(Voice &,TempoStretchVoice &,float *,int);
    void renderInterleavedTempo(float *,int);
    void mixTempoBlock(Voice &,TempoStretchVoice &,float *,std::span<const float>);
    void prefetchPosition(double position,double step,bool wait) const;
    NoteReadiness positionReadiness(double,double) const noexcept;
    double historyPosition(const NotePlaybackHistory &) const noexcept;
    std::optional<double> pitchStep(double) const noexcept;

  public:
    SamplerInstrument(const std::filesystem::path &, double outputRate, const SamplerSettings &,bool offline=false,SampleLoadMode=SampleLoadMode::Automatic,const Document *musicalTimeline=nullptr);
    // Stopped owner only. Discard one receiver before rendering the other.
    // A null result means the source needs normal preparation.
    std::unique_ptr<SamplerInstrument> withStoppedSettings(const SamplerSettings &) const;
    void prepareTempoContext(std::uint64_t,const PlaybackVoiceIdentity &,std::int64_t,const NotePlaybackHistory &) noexcept;
    ~SamplerInstrument() override;
    // Exclusive preparation owner only, before handing this instrument to audio.
    static constexpr unsigned maxExtraOpeningTempoStarts = 8;
    void prepareTempoOnsets(std::span<const TempoOnset>,const std::function<void()> &cancelCheck={},unsigned extraStarts=0);
    unsigned tempoLoopEntranceCapacity() const noexcept {
        return settings_.tempoSync?std::min(settings_.tempoVoices,maxTempoLoopEntranceStarts_):0;
    }
    unsigned tempoLoopEntranceBendCapacity() const noexcept {
        return settings_.tempoSync?std::min(settings_.tempoVoices,maxTempoLoopEntranceBends_):0;
    }
    void prepareTempoLoopEntrance(std::span<const TempoOnset>,const std::function<void()> &cancelCheck={});
    void swapTempoOnsets(TempoOnsetBatch &,std::optional<std::uint64_t> cycle={}) noexcept;
    void swapLoopRangePreparation(SamplerInstrument &prepared) noexcept;
    bool canAdoptTempoTimeline(const SamplerInstrument &prepared) const noexcept;
    void adoptTempoTimeline(SamplerInstrument &prepared) noexcept;
    void beginPreparedRangeLoop(std::uint64_t cycle) noexcept;
    unsigned tempoPreparationCapacity() const noexcept {return settings_.tempoSync?settings_.tempoVoices:0;}
    std::uint64_t preparedTempoStarts() const noexcept {return tempoPreparedStarts_.load(std::memory_order_relaxed);}
    std::uint64_t tempoPreparationMisses() const noexcept {return tempoPreparationMisses_.load(std::memory_order_relaxed);}
    TempoOnsetRequest tryRequestTempoOnset(const TempoOnset &,bool batchScoreFrame=false) noexcept;
    void flushScoreTempoOnsets() noexcept;
    bool requestTempoOnset(const TempoOnset &key) noexcept {return tryRequestTempoOnset(key)==TempoOnsetRequest::Accepted;}
    bool registerTempoAuditionStart(const TempoOnset &) noexcept;
    void forgetTempoAuditionStart(const TempoOnset &) noexcept;
    bool cancelTempoOnset(const TempoOnset &) noexcept;
    bool noteOnPreparedTempo(const TempoOnset &,double,MidiControlAddress) noexcept;
    bool canPrepareTempoPitch(double hz) const noexcept;
    bool canPrepareTempoAuditionPitch(TempoOnset start,double targetHz) const noexcept;
    unsigned tempoAuditionPitchCapacity() const noexcept;
    bool adoptPreparedTempoPitch(const TempoOnset &) noexcept;
    std::uint64_t preparedTempoPitchStarts() const noexcept{return tempoPreparedPitchStarts_.load(std::memory_order_relaxed);}
    bool readyTempoOnset(const TempoOnset &) const noexcept;
    void advanceTempoOnsets(std::uint64_t cycle,std::int64_t frame,std::uint64_t generation=0,std::optional<std::uint64_t> auditionGeneration={},bool allowFutureCycles=true, std::uint64_t loopEnd=UINT64_MAX) noexcept;
    TempoOnsetPoolStats tempoOnsetPoolStats() const noexcept;
    TempoOnsetPoolStats tempoAuditionOnsetPoolStats() const noexcept;
    std::uint64_t reusedNativeTempoBlocks() const noexcept {return nativeTempoBlockHits_.load(std::memory_order_relaxed);}
    std::uint64_t reusedTempoOnsets() const noexcept {return tempoReusedOnsets_.load(std::memory_order_relaxed);}
    std::uint64_t tempoColdWorkerRequests() const noexcept {return tempoColdWorkerRequests_.load(std::memory_order_relaxed);}
    std::uint64_t tempoColdWorkerTakes() const noexcept {return tempoColdWorkerFullTakes()+tempoColdWorkerPartialTakes();}
    std::uint64_t tempoColdWorkerFullTakes() const noexcept {return tempoColdWorkerFullTakes_.load(std::memory_order_relaxed);}
    std::uint64_t tempoColdWorkerPartialTakes() const noexcept {return tempoColdWorkerPartialTakes_.load(std::memory_order_relaxed);}
    void stopProcessing() override {cancelColdTempoWorkers();}
    bool takeProcessingError() override {const bool sample=resamplingError_.exchange(false),control=controllerError_.exchange(false);return sample || control;}
    bool usesStreaming() const override {return bool(sample_.stream) || bool(tempoRefill_);}
    void warmReplayVoices();
    void startRealtimeStreaming();
    bool realtimeStreamingReady() const noexcept;
    NoteReadiness replayVoiceReadiness() const noexcept;
    const char *processingErrorReason() const override {return "Sampler controller, sample cache or resampling failed. Playback stopped; check controller mapping and source file.";}
    void prefetchNote(double hz,double seconds,bool wait=false) override;
    NoteReadiness noteReadiness(double hz,double seconds) noexcept override;
    void prefetchNoteWithHistory(double,const NotePlaybackHistory &,bool=false) override;
    NoteReadiness noteReadinessWithHistory(double,const NotePlaybackHistory &) noexcept override;
    const char *pitchSupport() const override {return settings_.tempoSync?"Tempo-synced spectral playback; source/pitch factor 0.25 to 4":settings_.resamplingQuality?"Band-limited sinc; source step 1/256 to 256":"Native continuous pitch (linear)";}
    bool noteOn(std::uint64_t, double, double) override;
    bool noteOnWithMidi(std::uint64_t,double,double,MidiControlAddress) override;
    bool seekNoteWithMidi(std::uint64_t,double,double,const NotePlaybackHistory &,MidiControlAddress) override;
    bool supportsMidiController(unsigned) const override;
    bool supportsPressure() const override {return true;}
    bool supportsBrightness() const override {return true;}
    void setNoteVolume(std::uint64_t id,double value) override;
    void setNotePan(std::uint64_t id,double value) override;
    bool setPressure(std::uint64_t id,double value) override {return setMemberExpression(id,value,false);}
    bool setBrightness(std::uint64_t id,double value) override {return setMemberExpression(id,value,true);}
    bool supportsPlaybackMasterExpression(MidiControlAddress address,bool) const override {return address.channel<16;}
    bool setPlaybackMasterExpression(MidiControlAddress,double,bool) override;
    bool beginMidiControls(MidiControlAddress) override;
    bool controlChange(MidiControlAddress,unsigned,unsigned) override;
    void endMidiControls(MidiControlAddress) override;
    void clearMidiControls(bool=false) override;
    std::vector<std::uint8_t> midiControlState(MidiControlAddress) const override;
    bool restoreMidiControlState(MidiControlAddress,std::span<const std::uint8_t>) override;
    bool restoreMidiNoteState(std::uint64_t,bool,bool) override;
    bool inheritAuditionControls(const SamplerInstrument &,std::uint64_t scope=0) noexcept;
    bool hasVoiceInScope(std::uint64_t) const noexcept;
    bool canCarryTempoAudition(const SamplerInstrument &,std::uint64_t scope,
                               const SamplerInstrument *outgoingWorkspaces=nullptr) const noexcept;
    // Audio owner, after full playback adoption and a successful capacity check.
    void carryTempoAudition(SamplerInstrument &previous,std::uint64_t scope,
                           SamplerInstrument *outgoingWorkspaces) noexcept;
    void renderTempoBuses(float *score,float *audition,int frames,std::uint64_t scope);
    bool canStageAuditionNotes(std::size_t count) const noexcept;
    bool seekNote(std::uint64_t,double,double,double) override;
    bool seekNoteWithHistory(std::uint64_t,double,double,const NotePlaybackHistory &) override;
    void setPitch(std::uint64_t id, double hz) override;
    bool supportsMidiPitchRetarget() const override {return !settings_.tempoSync;}
    void bindPlaybackVoice(std::uint64_t,const PlaybackVoiceIdentity &) override;
    std::size_t playbackVoices(std::span<PlaybackVoiceRef>) const noexcept override;
    bool preparePlaybackTailEdits(std::span<const PlaybackTailEdit>) const noexcept override;
    void applyPlaybackTailEdits(std::span<const PlaybackTailEdit>) noexcept override;
    bool supportsMidiControlRetarget() const override {return !settings_.tempoSync;}
    bool prepareMidiControlEdits(std::span<const MidiControlEdit>) const override;
    void applyMidiControlEdits(std::span<const MidiControlEdit>) override;
    unsigned midiVoiceEditCapabilities() const override {return settings_.tempoSync?0:7;}
    NoteReadiness prepareMidiVoiceEdits(std::span<const MidiVoiceEdit>) const override;
    void applyMidiVoiceEdits(std::span<const MidiVoiceEdit>) override;
    PitchRetargetReadiness midiPitchRetargetReadiness(std::uint64_t,double) const override;
    bool supportsLivePitch() const override {return true;}
    bool isNoteHeld(std::uint64_t) const override;
    bool hasPedalHeldVoice(std::uint64_t context) const noexcept;
    void noteOff(std::uint64_t) override;
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override;
    void silence() override;
    void rewindTempoScore(std::uint64_t auditionScope,bool recording) noexcept;
    void render(float *, int) override;
    std::size_t logicalVoices() const override;
    std::uint64_t stolen() const {
        return stolen_;
    }
};
} // namespace cw
