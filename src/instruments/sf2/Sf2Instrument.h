// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "core/Sf2ToneSettings.h"
#include "instruments/sf2/Sf2AssetIdentity.h"
#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <atomic>
#include <fluidsynth.h>
namespace cw {
struct Sf2NoteRecipe {
    std::uint64_t id=0,instance=0;
    int key=0,velocity=0,bank=0,preset=0;
    double hz=440;
    bool releasing=false,noteOffSent=false,sostenuto=false;
    PlaybackVoiceIdentity playback;MidiControlAddress midi{};
};
class Sf2Instrument final : public IInstrument {
    friend struct Sf2ExpressionTestAccess;
    friend class Sf2VoiceHandoff;
    friend class Sf2PreparedRestore;
    friend class Sf2PreparedChord;
    struct Slot {
        std::uint64_t id = 0, age = 0;
        int key = 0;
        bool releasing = false;
        std::size_t state=0;
        std::uint64_t generation=0;
        double hz=440;
        bool sostenuto=false,noteOffSent=false;
        PlaybackVoiceIdentity playback;MidiControlAddress midi{};
        int pressure=-1,brightness=-1;
        int authoredPressure=-1,authoredBrightness=-1;
        std::int64_t pressureFrame=INT64_MIN,brightnessFrame=INT64_MIN;
        int onsetVelocity=0,onsetBank=0,onsetPreset=0;
        float onsetCoarse=0,onsetFine=0;
        int onsetVoiceCount=0;
        double noteVolume=1.;
        double notePan=0.;
    };
    struct Controller {MidiControlAddress address{};std::uint64_t generation=0;bool active=false;int bank=0,program=0;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;int masterPressure=-1,masterBrightness=-1;};
    struct PendingRestore {Slot restored;const Slot *from=nullptr;Sf2Instrument *source=nullptr;std::size_t sourceChannel=0,channel=0,replacedChannel=SIZE_MAX;bool fadeRequested=false,historicalTail=false;};
    fluid_settings_t *settings_ = nullptr;
    fluid_synth_t *synth_ = nullptr;
    Sf2AssetIdentity assetIdentity_;
    std::array<Slot, 128> slots_{};
    std::array<Controller,128> controllers_{}; // Fluid channels 128..255, never allocated synthesis voices.
    std::uint64_t controllerGeneration_=0;
    std::atomic<bool> controllerError_{false};
    double sampleRate_;
    Sf2ToneSettings tone_;
    std::array<std::atomic<double>,sf2ToneControls.size()> requestedTone_{};
    std::atomic<std::uint64_t> toneRevision_{0};
    std::uint64_t appliedToneRevision_=0;
    void consumeTone() noexcept;
    void applyTone(int channel, int baseline = -1) noexcept;
    int soundFontId_=0,defaultBank_=0,defaultProgram_=0;
    std::vector<std::pair<int,int>> presets_;
    std::vector<std::uint8_t> defaultMidiState_;
    std::vector<std::uint8_t> retargetScratch_;
    std::vector<std::uint8_t> restoreRollbackScratch_; // Allocated on load, never resized by the audio owner.
    std::vector<PendingRestore> restorePending_; // 128 entries allocated on load.
    std::size_t restoreCount_=0,restoreTouched_=0;
    bool restoreStaged_=false,restoreSnapshot_=false;
    std::array<float,128> restoreFadePending_{},restoreFade_{};
    unsigned restoreFadeOffset_=64;
    std::array<bool,128> restoreExhaustedStops_{};
    struct BoundaryMix {
        MidiControlAddress address;
        std::vector<std::uint16_t> controllers; // Controller in the high byte, value in the low byte.
    };
    static bool supportsBoundaryModulator(unsigned) noexcept;
    bool prepareRestoreFade(std::span<const MidiVoiceEdit>,std::span<const BoundaryMix>,
                            std::span<const BoundaryMix>) noexcept;
    static std::pair<float,float> pitchGenerators(fluid_synth_t *,const Slot &,double hz) noexcept;
    std::optional<std::size_t> restoreTarget(std::uint64_t,const PlaybackVoiceIdentity &) const noexcept;
    std::array<Controller,128> restoreControllers_{};
    std::array<bool,128> restoreControlsChanged_{};
    std::uint64_t restoreControllerGeneration_=0;
    std::vector<std::uint8_t> restoreControlBytes_,restoreShadowScratch_;
    std::size_t restoreShadowStride_=0;
    std::vector<MidiVoiceEdit> restoreGateEdits_;
    std::vector<PlaybackTailEdit> restoreTailEdits_;
    std::vector<std::uint8_t> restoreTailBytes_;
    std::size_t restoreGateCount_=0,restoreTailCount_=0;
    bool prepareRestoreControls(std::span<const MidiControlEdit>) noexcept;
    void commitRestoreControls() noexcept;
    bool prepareRestoreGates(std::span<const MidiVoiceEdit>,std::span<const PlaybackTailEdit>,std::size_t,std::span<const std::uint64_t> exhausted={}) noexcept;
    static int combineExpression(int member,int master,bool brightness) noexcept {
        if(master<0)return member;
        return brightness?std::clamp((member<0?64:member)+master-64,0,127):std::max(member<0?0:member,master);
    }
    bool validControlState(std::span<const std::uint8_t>) const noexcept;
    void retargetSlot(std::size_t,std::span<const std::uint8_t>,std::int64_t pressureReset=INT64_MIN,std::int64_t brightnessReset=INT64_MIN) noexcept;
    void retargetSlotFromController(std::size_t) noexcept;
    bool hasPreset(int bank,int program) const;
    std::uint64_t clock_ = 0, stolen_ = 0, rejected_ = 0;
    void refreshSlots();
    std::size_t controller(MidiControlAddress,bool create);
    void applyPitch(std::size_t);
    void releaseIfUnheld(std::size_t);
    bool startNote(std::uint64_t,double,double,MidiControlAddress,std::optional<MidiProgramSelection>,
        std::optional<int> onsetKey={});
    bool controlChangeImpl(MidiControlAddress,unsigned,unsigned,bool);

  public:
    Sf2Instrument(const std::filesystem::path &, double sampleRate, int bank = 0, int preset = 0, const Sf2ToneSettings &tone = {});
    ~Sf2Instrument() override;
    Sf2Instrument(const Sf2Instrument &) = delete;
    Sf2Instrument &operator=(const Sf2Instrument &) = delete;
    double sampleRate() const noexcept {return sampleRate_;}
    std::optional<unsigned> cachedNativeFrames() const noexcept;
    bool synchronizeNativeBoundary() noexcept;
    unsigned nativeVoices() const noexcept;
    std::optional<unsigned> physicalNoteLayers(std::uint64_t id,std::uint64_t instance=0) const noexcept;
    bool silentReleasedNoteState(std::uint64_t id) const noexcept; // Bounded physical check; history proof belongs to the replay owner.
    // Constant-time check; all full-content comparisons happened during load.
    Sf2AssetIdentity soundFontIdentity() const noexcept {return assetIdentity_;}
    bool sameSoundFontContent(const Sf2Instrument &other) const noexcept {
        return assetIdentity_ && assetIdentity_==other.assetIdentity_;
    }
    // Worker or audio owner only. instance=0 requires a unique runtime ID;
    // otherwise selects the exact registry instance, including release tails.
    bool captureNoteRecipe(std::uint64_t id,std::uint64_t instance,Sf2NoteRecipe &) const noexcept;
    // Exclusive owners, exhausted native caches and drained event queues.
    // Receiver context must already match the prepared source's shadow state.
    // Imports a missing note only; never replaces an existing loop/release ID.
    // Does not publish asynchronous reconstruction capability to AudioEngine.
    bool restoreNoteAtBoundary(Sf2Instrument &source,std::uint64_t id,
        std::uint64_t instance,std::int64_t sourceFrameBias=0) noexcept;
    struct RestoreRequest {
        Sf2Instrument *source=nullptr;
        std::uint64_t id=0,instance=0;
        std::int64_t sourceFrameBias=0;
        bool replaceExisting=false; // Explicit opt-in; use a spare channel and a 64-sample stem crossfade.
        std::uint64_t targetTailInstance=0; // Exact released receiver instance from the historical pass.
    };
  private:
    // Only the owning replay packet can supply naturally exhausted-note proof.
    // Public native import APIs require missing IDs unless a request explicitly
    // opts into a unique active-ID replacement with a spare native channel.
    bool stageRestoreWithExhausted(std::span<const RestoreRequest>,std::span<const MidiControlEdit>,
        std::span<const MidiVoiceEdit>,std::span<const PlaybackTailEdit>,std::span<const std::uint64_t>,
        Sf2Instrument *idleHistory=nullptr,std::span<const BoundaryMix> oldMix={},
        std::span<const BoundaryMix> newMix={}) noexcept;
  public:
    // Exclusive owners at exhausted/drained native boundaries. Creates all
    // provisional layers in empty private channels before publishing any
    // logical slot. Failure removes all provisional layers; existing voices
    // and their controller contexts remain unchanged. No allocation/deletion.
    // Optional controls prepare new/updated/retired contexts in the same
    // transaction. Blobs are copied during staging; gate/tail edits are separate.
    bool restoreNotesAtBoundary(std::span<const RestoreRequest>,std::span<const MidiControlEdit> controls={},
        std::span<const MidiVoiceEdit> gates={},std::span<const PlaybackTailEdit> tails={}) noexcept;
    // Two-phase receiver for a cross-instrument transaction. The same exclusive
    // owner must stage every receiver, then commit every receiver or roll back
    // all staged receivers, without rendering or other mutations in between.
    // Donors may be destroyed once staging succeeds. Commit cannot fail under
    // this contract; no logical slots are published during staging.
    bool stageRestoreNotesAtBoundary(std::span<const RestoreRequest>,std::span<const MidiControlEdit> controls={},
        std::span<const MidiVoiceEdit> gates={},std::span<const PlaybackTailEdit> tails={}) noexcept;
    void commitRestoreNotesAtBoundary() noexcept;
    void rollbackRestoreNotesAtBoundary() noexcept;
    bool restoreNotesStaged() const noexcept {return restoreStaged_;}
    // Exclusive worker owner only, at an exhausted native 64-frame boundary.
    // Dispatches queued controls without advancing time, then previews just
    // this note's next dry stereo quantum. Ambiguous/reused IDs are rejected.
    // Does not enable realtime reconstruction or alter edit capabilities.
    bool previewNoteQuantum(std::uint64_t id,std::span<float,128> output,std::uint64_t instance=0) noexcept;
    void requestTone(const Sf2ToneSettings &) noexcept;
    bool noteOn(std::uint64_t id, double hz, double velocity) override;
    bool noteOnWithMidi(std::uint64_t,double,double,MidiControlAddress) override;
    bool startMidiNoteWithProgram(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &,MidiControlAddress address,MidiProgramSelection selected) override {return startNote(id,hz,velocity,address,selected);}
    bool restoreMidiNoteState(std::uint64_t,bool,bool) override;
    bool seekNoteWithMidi(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &,MidiControlAddress address) override {return noteOnWithMidi(id,hz,velocity,address);}
    bool supportsMidiController(unsigned cc) const override {return cc<124 && cc!=122;}
    bool beginMidiControls(MidiControlAddress) override;
    bool controlChange(MidiControlAddress,unsigned,unsigned) override;
    bool controlChangeAt(MidiControlAddress,unsigned,unsigned,std::int64_t) override;
    void setMidiExpressionResets(MidiControlAddress,std::int64_t,std::int64_t) override;
    void setPlaybackExpression(std::uint64_t,unsigned,double,std::int64_t) override;
    bool supportsMidiProgramChange() const override {return true;}
    bool programChange(MidiControlAddress,unsigned) override;
    // Device must be stopped: non-mutating lookup of the pending bank.
    bool hasMidiProgram(MidiControlAddress,unsigned) const;
    // Audio owner: carry live context 0 across an ordinary SoundFont swap.
    bool inheritAuditionPrograms(const Sf2Instrument &previous) noexcept;
    bool inheritAuditionControls(const Sf2Instrument &previous) noexcept;
    bool canStageAuditionNotes(std::size_t count) noexcept;
    bool restoreAuditionNote(const Sf2Instrument &previous,std::uint64_t id,double hz,double velocity,
        MidiControlAddress address);
    void endMidiControls(MidiControlAddress) override;
    void clearMidiControls(bool playbackOnly=false) override;
    const auto &defaultMidiState() const noexcept {return defaultMidiState_;}
    std::vector<std::uint8_t> midiControlState(MidiControlAddress) const override;
    bool restoreMidiControlState(MidiControlAddress,std::span<const std::uint8_t>) override;
    bool supportsMidiControlRetarget() const override {return true;}
    bool prepareMidiControlEdits(std::span<const MidiControlEdit>) const override;
    void applyMidiControlEdits(std::span<const MidiControlEdit>) override;
    void bindPlaybackVoice(std::uint64_t,const PlaybackVoiceIdentity &) override;
    std::size_t playbackVoices(std::span<PlaybackVoiceRef>) const noexcept override;
    bool preparePlaybackTailEdits(std::span<const PlaybackTailEdit>) const noexcept override;
    void applyPlaybackTailEdits(std::span<const PlaybackTailEdit>) noexcept override;
    bool takeProcessingError() override {return controllerError_.exchange(false);}
    const char *processingErrorReason() const override {return "SF2 MIDI controller/program failed: unavailable bank/preset, invalid snapshot, capacity or unsupported controller";}
    void setPitch(std::uint64_t id, double hz) override;
    bool supportsMidiPitchRetarget() const override {return true;}
    unsigned midiVoiceEditCapabilities() const override {return 1;}
    NoteReadiness prepareMidiVoiceEdits(std::span<const MidiVoiceEdit>) const override;
    void applyMidiVoiceEdits(std::span<const MidiVoiceEdit>) override;
    PitchRetargetReadiness midiPitchRetargetReadiness(std::uint64_t,double) const override;
    bool supportsLivePitch() const override {return true;}
    bool supportsPlaybackMasterExpression(MidiControlAddress address,bool)const override{return address.channel<16;}
    bool setPlaybackMasterExpression(MidiControlAddress,double,bool)override;
    bool supportsPressure() const override {return true;}
    bool supportsBrightness() const override {return true;}
    bool setPressure(std::uint64_t,double) override;
    bool setBrightness(std::uint64_t,double) override;
    void setNoteVolume(std::uint64_t,double) override;
    void applyNoteVolume(std::size_t) noexcept;
    void setNotePan(std::uint64_t,double) override;
    void applyNotePan(std::size_t) noexcept;
    bool isNoteHeld(std::uint64_t) const override;
    void noteOff(std::uint64_t id) override;
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override;
    void beginRecordingLoopIteration() noexcept;
    void silence() override;
    void render(float *interleaved, int frames) override;
    std::size_t logicalVoices() const override;
    std::uint64_t stolen() const {
        return stolen_;
    }
    std::uint64_t rejected() const {
        return rejected_;
    }
};
} // namespace cw
