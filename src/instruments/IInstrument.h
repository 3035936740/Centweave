// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/MidiSysExTransport.h"
#include "instruments/MidiCC.h"
#include "instruments/MpeOutput.h"
#include "instruments/PluginEditorChrome.h"
#include "plugins/PluginEditEvents.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>
#include <string>
#include <string_view>
#include <stdexcept>
#include <optional>
#include <span>
#include <stop_token>
namespace cw {
struct Vst3OutputIdentity;
// Context separates overlapping Clip occurrences; channel is the original MIDI channel.
struct MidiControlAddress {std::uint64_t context=0;unsigned channel=0;bool operator==(const MidiControlAddress &) const=default;};
struct MidiProgramSelection {unsigned bank=0,program=0;bool operator==(const MidiProgramSelection &) const=default;};
struct PluginOutputBus {std::uint32_t id=0;std::string name;std::uint32_t channels=0;bool main=false;bool stableId=false;};
using PluginInputBus = PluginOutputBus;
inline constexpr std::size_t pluginAudioConfigurationCapacity=64;
struct PluginAudioConfiguration {
    std::uint32_t id=0;
    std::string name;
    std::uint32_t inputs=0,outputs=0;
};
struct PluginParameter { std::uint32_t id=0; std::string name; double value=0; bool programSelector=false,hidden=false,readOnly=false; std::optional<double> defaultValue{}; };
struct PlaybackParameterValue { std::uint32_t id; double value; bool programSelector; };
using KeepHiddenPluginParameter = std::function<bool(std::uint32_t)>;
enum class NoteReadiness {Ready,Pending,Failed};
enum class PluginEditorOpenResult {Unsupported,Pending,Opened,Failed};
// Audio-owned per-note validation; Inactive never starts/revives a voice.
enum class PitchRetargetReadiness {Inactive,Ready,Pending,Unsupported};
// Age and integral of scheduled target Hz over time since the original note.
// Integral is independent of current Hz; sampler adapters apply root/fine tuning.
struct NotePlaybackHistory {double seconds=0,frequencySeconds=0,sampleOffsetSeconds=0;};
struct PlaybackVoiceIdentity {
    std::uint64_t scope=0,iteration=0;std::int64_t originFrame=0;double sourceBeat=0;bool valid=false;
    bool operator==(const PlaybackVoiceIdentity &) const=default;
};
struct PlaybackVoiceRef {std::uint64_t id=0,instance=0;PlaybackVoiceIdentity playback;MidiControlAddress address{};bool releasing=false;};
struct PlaybackTailEdit {std::uint64_t id=0,instance=0;MidiControlAddress address{};std::span<const std::uint8_t> state;bool bind=false,killed=false;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;bool fadeOut=false;};
struct MidiGateState {bool active=false,released=false,sostenuto=false,killed=false;bool operator==(const MidiGateState &) const=default;};
struct MidiControlEdit {MidiControlAddress address{};std::span<const std::uint8_t> state;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;};
struct MidiVoiceEdit {
    std::uint64_t id=0;MidiGateState before,after;MidiControlAddress address{};
    double hz=440,velocity=1;NotePlaybackHistory history{};
    bool preserve=false,pitch=false,velocityChanged=false;PlaybackVoiceIdentity playback;
    struct Boundary {
        double hz=0;
        std::array<int,2> expression{-1,-1}; // Pressure and brightness events still to be dispatched.
        std::array<std::int64_t,2> stamp{};
    };
    Boundary oldBoundary,newBoundary;
    std::optional<double> pan;
    double volume=1.;
};
class IInstrument {
  public:
    virtual ~IInstrument() = default;
    // Non-processing thread. Missing means unknown; UINT32_MAX means infinite.
    virtual std::optional<std::uint32_t> tailFrames() const {return std::nullopt;}
    virtual bool setPlaybackMasterPitch(MidiControlAddress,double) {return false;}
    virtual bool supportsPlaybackMasterExpression(MidiControlAddress,bool) const {return false;}
    virtual bool setPlaybackMasterExpression(MidiControlAddress,double,bool) {return false;}
    virtual bool takeTailChange() {return false;} // Non-processing consumer.
    // For audio owners which opt into dynamic tails after preparation.
    virtual bool takeAudioTailChange(std::optional<std::uint32_t> &) noexcept {return false;}
    virtual std::uint32_t latencyFrames() const {return 0;}
    virtual std::vector<PluginParameter> parameters() {return {};}
    // Non-processing owner: project defaults can differ from temporary playback
    // controller values. Native saveState/parameters still expose actual state.
    virtual std::vector<PluginParameter> projectParameters() {return parameters();}
    virtual void setParameter(std::uint32_t,double) {}
    // Control owner: apply an edit and return the normalized value confirmed by the controller.
    virtual std::optional<double> applyProjectParameter(std::uint32_t id,double value) {
        setParameter(id,value);
        return value;
    }
    // GUI owner: snapshots and queued edits may be used while processing continues.
    virtual std::vector<PluginParameter> parameterSnapshot() {return parameters();}
    // Stopped control owner. Input admission needs the same IDs as playback
    // (including hidden controls) without a per-parameter value round trip.
    virtual std::vector<std::uint32_t> playbackParameterIds() {
        const auto values=playbackParameterValues();
        std::vector<std::uint32_t> ids;
        ids.reserve(values.size());
        for(const auto &p:values)ids.push_back(p.id);
        return ids;
    }
    // Stopped control owner. Seek needs current values, not display strings.
    // This is deliberately separate from the editor and saved-state snapshots.
    virtual std::vector<PlaybackParameterValue> playbackParameterValues() {
        const auto snapshot=parameterSnapshot();
        std::vector<PlaybackParameterValue> values;
        values.reserve(snapshot.size());
        for(const auto &p:snapshot)values.push_back({p.id,p.value,p.programSelector});
        return values;
    }
    virtual std::vector<PluginParameter> displayParameters(bool processing,const KeepHiddenPluginParameter &keepHidden) {
        auto values=processing?parameterSnapshot():parameters();
        std::erase_if(values,[&](const auto &parameter){
            return parameter.hidden && (!keepHidden || !keepHidden(parameter.id));
        });
        return values;
    }
    // GUI owner: names/visibility/text changed, without DSP or automation changes.
    virtual bool takeParameterPresentationChange() {return false;}
    virtual bool takeAudioPortNameChange() {return false;}
    virtual bool supportsLiveParameter(std::uint32_t) const {return true;}
    virtual bool setLiveParameter(std::uint32_t id,double value) {return applyProjectParameter(id,value).has_value();}
    virtual void setParameterTouchGuard(std::uint32_t) {} // Audio owner, including queued remote packets.
    // Update the native editor immediately, even between two callbacks.
    virtual void setEditorReadGuard(std::uint32_t) noexcept {}
    // The worker binds a shared, atomically accessed editor token for the
    // lifetime of this instance. Queued audio blocks carry separate tokens.
    virtual void bindEditorReadGuard(std::uint32_t *) noexcept {}
    // Exclusive control owner after stopping audio. Deliver any remaining
    // native edits from submitted blocks before the take is finalized.
    virtual bool finishPluginEditCapture() {return true;}
    virtual bool parameterLatched(std::uint32_t,std::uint32_t) const {return false;}
    bool automationReadHeld(std::uint32_t id,std::uint32_t guard) const {
        return guard && (isLatchGuard(guard)?parameterLatched(id,guard):parameterGestureActive(id));
    }
    virtual bool parameterGestureActive(std::uint32_t) const {return false;} // Audio thread only.
    // Stopped control owner. Resolve metadata needed by an existing lane
    // even when a native-only preset has never opened a parameter panel.
    virtual void prepareAutomationParameter(std::uint32_t) {}
    // Read-only feedback once exposed as a writable parameter. Keep old
    // lanes loadable, but never forward their values to the processor.
    virtual bool isAutomationMirror(std::uint32_t) const noexcept {return false;}
    virtual bool supportsParameterAutomation(std::uint32_t) const {return false;}
    // Audio-thread only; normalized value, applied before the next render block.
    virtual bool setAutomationParameter(std::uint32_t,double) {return false;}
    // An explicit user edit is not a read from the recorded curve.
    virtual bool setManualAutomationParameter(std::uint32_t id,double value) {return setAutomationParameter(id,value);}
    virtual std::vector<std::uint8_t> saveState() {return {};}
    // Exclusive non-audio owner during snapshot restore. Legacy adapters may
    // use state capture to flush queued edits.
    virtual void flushRestoredParameterEdits() {(void)saveState();}
    virtual void loadState(const std::vector<std::uint8_t> &) {}
    virtual void loadStateWithAudioConfiguration(const std::vector<std::uint8_t> &,std::uint32_t) {
        throw std::runtime_error("Plugin does not support saved audio layout");
    }
    // Some remote editors return SDK feedback through their audio replies.
    // Once requested, keep servicing them so a final hidden-window edit can drain.
    virtual bool requiresIdleEventProcessing() const noexcept {return false;}
    // Optional GUI-owner request independent of the render/control owner.
    virtual PluginEditorOpenResult requestEditorOpen() noexcept {return PluginEditorOpenResult::Unsupported;}
    virtual PluginEditorOpenResult pollEditorOpen() noexcept {return PluginEditorOpenResult::Unsupported;}
    virtual void cancelEditorOpen() noexcept {}
    virtual bool showEditor() {return false;}
    // Control owner only. Automatic maintenance must never dismiss an editor.
    virtual bool editorVisible() const noexcept {return false;}
    virtual void setEditorAppearance(const PluginEditorAppearance &) noexcept {}
    virtual PluginPresetAction takePresetMenuRequest() noexcept {return PluginPresetAction::None;}
    virtual std::string_view editorOpenError() const noexcept {return {};}
    virtual void hideEditor() {}
    virtual void mainThreadTick() {}
    virtual void deferEditorParameter(std::uint32_t) {}
    virtual bool popPluginEdit(PluginEditEvent &) {return false;}
    virtual bool takePluginEditOverflow() {return false;}
    virtual void stopProcessing() {} // Processing thread, after the last render, before deactivation.
    virtual void setOfflineRender(bool) {} // Non-processing thread, before rendering.
    // Exclusive non-realtime preparation owner only. Unlike offline mode, this
    // must preserve DSP, pending events and latency across the handoff to audio.
    virtual void setPlaybackPreparation(bool,std::stop_token = {},bool = false) {}
    virtual bool takeProcessingError() {return false;}
    // Single notification consumer: GUI normally, audio reply owner in isolated host.
    // Plugin adapters implement these exchanges without allocating or waiting.
    virtual bool takeStateDirty() {return false;}
    virtual bool takeRestartRequest() {return false;}
    virtual bool processingSuspendedForRestart() const noexcept {return false;}
    // On an event rejection only. A controller can invalidate its mappings
    // just before it publishes the one-shot restart notification.
    virtual bool restartInvalidatedEvents() const noexcept {return processingSuspendedForRestart();}
    virtual bool completedAudioBeforeRestart() const noexcept {return false;}
    virtual unsigned takeRestartAudio(float *,unsigned) noexcept {return 0;}
    // Valid prefix of the render call that just raised a restart.
    virtual unsigned restartRenderPrefix() const noexcept {return 0;}
    // Exclusive control owner, processing stopped, no held notes or pending
    // commands. Refresh supported metadata in the same SDK instance.
    // Callers retaining existing audio routing can require identical port
    // identities before and after any latency reactivation.
    virtual bool refreshStoppedMetadata(bool = false) {return false;}
    // Exclusive stopped control owner, after restart-state capture. A
    // latency-only notice may report a new value before reactivation.
    // Pure latency restart of a stopped instance. The hint may still be the
    // old latency. Use latencyFrames() after refreshStoppedMetadata().
    virtual std::optional<std::uint32_t> announcedRestartLatency() const {return {};}
    virtual void setAudioInput(const float *) {}
    virtual std::size_t inputBusCount() const {return 0;}
    virtual std::vector<PluginInputBus> inputBusInfo() const {return {};} // Non-audio thread.
    // Audio thread, interleaved stereo source valid until the next render.
    virtual bool setAudioInputBus(std::size_t bus,const float *input) {
        if(bus!=0)return false;
        setAudioInput(input);return true;
    }
    virtual std::size_t outputBusCount() const {return 1;}
    virtual std::vector<PluginOutputBus> outputBusInfo() const {return {};} // Non-audio thread.
    virtual std::span<const PluginAudioConfiguration> audioConfigurations() const {return {};} // Control owner.
    virtual std::optional<std::uint32_t> audioConfiguration() const {return {};}
    // Missing slots in the stable mixer layout of the currently active receiver.
    virtual std::uint32_t missingOutputBusMask() const noexcept {return 0;}
    virtual std::uint32_t unassignedOutputBusMask() const noexcept {return 0;}
    // Non-audio thread. Metadata for physical outputs outside the mixer graph.
    virtual std::vector<PluginOutputBus> unassignedOutputBusInfo() const {return {};}
    // Audio owner, after render(). An absent additional port produces silence.
    virtual void copyAdditionalVst3Output(const Vst3OutputIdentity &,float *out,int frames) const noexcept {
        std::fill_n(out,frames*2,0.f);
    }
    // Valid prefix of the additional outputs during a restart fade, if active.
    virtual std::optional<unsigned> additionalOutputRestartPrefix(int) const noexcept {return std::nullopt;}
    virtual bool hasMixedAdditionalRestartOutput() const noexcept {return false;}
    // Audio thread: copy one bus from the last successful render, without advancing the plugin.
    virtual bool copyOutputBus(std::size_t,float *,int) const {return false;}
    virtual void publishUiEventClock(std::int64_t,std::uint32_t,double,std::uint64_t) {}
    virtual std::int64_t uiEventFrameAt(std::uint64_t) const {return -1;}
    virtual void setEventProjectFrame(std::int64_t) {} // Audio thread, before render.
    virtual void setTransportSamplePosition(std::optional<std::int64_t>) {} // Folded song position, independent of capture time.
    virtual void setTransportLoopOffset(std::uint64_t) {} // Unfolded minus folded position for the current block.
    virtual void setTransport(double,double,int,int,bool,bool,double,double) {}
    virtual void setTempoIncrement(double) {} // BPM increment per sample for the current process block.
    virtual bool seekNote(std::uint64_t id,double hz,double velocity,double) {return noteOn(id,hz,velocity);}
    virtual bool seekNoteWithHistory(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history) {return seekNote(id,hz,velocity,history.seconds);}
    virtual bool usesStreaming() const {return false;}
    virtual NoteReadiness noteReadiness(double,double) noexcept {return NoteReadiness::Ready;}
    virtual void prefetchNote(double,double,bool=false) {} // wait=true only before publication or while the device is stopped.
    virtual void prefetchNoteWithHistory(double hz,const NotePlaybackHistory &history,bool wait=false) {prefetchNote(hz,history.seconds,wait);}
    virtual NoteReadiness noteReadinessWithHistory(double hz,const NotePlaybackHistory &history) noexcept {return noteReadiness(hz,history.seconds);}
    virtual const char *processingErrorReason() const {return "Plugin processing failed. Playback stopped.";}
    virtual const char *pitchSupport() const {return "Native continuous pitch";}
    virtual bool usesGlobalPitchBendOnly() const {return false;}

    virtual bool noteOn(std::uint64_t id, double hz, double velocity) = 0;
    // Cached receiver metadata. Zero retains native/automatic voice routing (e.g.
    // MPE member allocation); a nonzero mask routes source channels explicitly.
    virtual std::uint32_t midiNoteChannelMask() const {return 0;}
    // Explicit SDK channel, distinct from Clip-context routing. Never drop a channel.
    virtual bool noteOnMidiChannel(std::uint64_t id,double hz,double velocity,unsigned channel) {return channel==0 && noteOn(id,hz,velocity);}
      // Quiescent control owner only: bind a private project receiver's logical
      // origin. MPE-only adapters may then map that source to their zone master.
      // Unconfigured SDK instances retain physical MIDI transport semantics.
      // allDialects opts a private CLAP candidate into a stable physical origin
      // across note-dialect changes; ordinary native receivers keep their parts.
      virtual bool configureProjectMidiSource(unsigned channel,bool =false) {return channel<16;}
    // Query cached capability before scanning the score. Only prepare on the
    // stopped owner thread, when held keys need more than 16 independent bends.
    virtual bool supportsPedalPitchReserve() const {return false;}
    virtual void preparePedalPitchReserve() {}
    // Exclusive control owner, with no held/pending notes. Native CLAP notes
    // keep their dialect; this configures its MIDI-MPE fallback only.
    virtual std::optional<MpeOutputConfig> mpeOutputConfiguration() const {return {};}
    virtual bool configureMpeOutput(MpeOutputConfig) {return false;}
      virtual bool noteOnWithMidi(std::uint64_t id,double hz,double velocity,MidiControlAddress address) {
        if(address.channel>15)return false;
        const auto mask=midiNoteChannelMask();
        return mask?((mask&(1u<<address.channel)) && noteOnMidiChannel(id,hz,velocity,address.channel)):noteOn(id,hz,velocity);
    }
    // Only compiled onsets with no scheduled pitch changes may share a
    // matching wheel. Live input and seeks keep the ordinary expressive path.
    virtual bool noteOnFixedPitch(std::uint64_t id,double hz,double velocity,MidiControlAddress address) {
        return noteOnWithMidi(id,hz,velocity,address);
    }
    // SDK-level CC delivery. Routing/chase owns Clip contexts separately; this
    // interface neither invents a mapping nor silently translates unsupported CCs.
    virtual MidiCCCapabilities midiCCCapabilities() const {return {};}
    // SDK input transport only; this does not promise that a plugin implements
    // a particular manufacturer's command, or that project chase is supported.
    virtual bool midiSysExTransportSupported() const {return false;}
    virtual bool sendMidiSysExBatch(std::span<const MidiSysExView> batch) {return batch.empty();}
    // Private prepared playback only: opaque messages affect an entire Clip
    // context across MIDI channels, including its still-live old preset tails.
    // Ordinary instruments must not guess a context binding.
    virtual bool sendContextSysExBatch(std::uint64_t,std::span<const MidiSysExView> batch) {return batch.empty();}
    virtual MidiProgramCapabilities midiProgramCapabilities() const {return {};}
    virtual bool sendMidiProgramBatch(std::span<const MidiProgramMessage> messages) {return messages.empty();}

    // Non-audio preparation metadata; normalized mapped values avoid 7-bit loss
    // when restoring an arbitrary source preset through a process bridge.
    virtual std::optional<MidiParameterMap> midiParameterMap() const {return {};}
    virtual bool supportsMidiParameter(std::uint32_t) const {return false;}
    virtual bool sendMidiParameterBatch(std::span<const MidiParameterValue> values) {return values.empty();}
    virtual bool sendMidiCC(MidiCCMessage) {return false;}
    // One audio owner. Reject invalid/oversized batches without changing queues.
    // Used for ordered controller restore, not a sequence of fallible single sends.
    virtual bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) {return messages.empty() || (messages.size()==1 && sendMidiCC(messages.front()));}
    // Read on the dispatch owner immediately after a rejected CC batch.
    virtual bool takeMidiControlOrderRejection() noexcept {return false;}
    virtual bool seekNoteWithMidi(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history,MidiControlAddress address) {
        if(address.channel>15)return false;
        return midiNoteChannelMask()?noteOnWithMidi(id,hz,velocity,address):seekNoteWithHistory(id,hz,velocity,history);
    }
    virtual bool supportsMidiController(unsigned) const {return false;}
    virtual bool supportsMidiProgramChange() const {return false;}
    // Explicit compiled-receiver path. SDK event support alone never enables it.
    virtual bool usesPreparedProgramReceivers() const {return false;}
    virtual bool selectMidiProgramReceiver(MidiControlAddress,std::uint64_t,unsigned) {return false;}
    virtual bool restoreMidiProgramReceiverState(MidiControlAddress,std::span<const std::uint8_t>,std::uint64_t) {return false;}
    virtual bool startMidiNoteInProgramReceiver(std::uint64_t,std::uint64_t,double,double,const NotePlaybackHistory &,MidiControlAddress,bool=false) {return false;}
    virtual bool programChange(MidiControlAddress,unsigned) {return false;}
    virtual bool startMidiNoteWithProgram(std::uint64_t,double,double,const NotePlaybackHistory &,MidiControlAddress,MidiProgramSelection) {return false;}
    // Non-real-time validation owns the receiver; do not enqueue SDK events while
    // compiling potentially long CC histories. Ends before audio ownership begins.
    virtual void setMidiControlPreparation(bool) {}
    virtual bool beginMidiControls(MidiControlAddress) {return false;}
    virtual bool canAcceptMidiContext(MidiControlAddress) const {return true;}
    virtual bool controlChange(MidiControlAddress,unsigned,unsigned) {return false;}
    virtual bool controlChangeAt(MidiControlAddress a,unsigned cc,unsigned value,std::int64_t) {return controlChange(a,cc,value);}
    virtual void setMidiExpressionResets(MidiControlAddress,std::int64_t,std::int64_t) {}
    virtual void setPlaybackExpression(std::uint64_t id,unsigned type,double value,std::int64_t) {if(type==1)setPressure(id,value);else if(type==2)setBrightness(id,value);}
    virtual void endMidiControls(MidiControlAddress) {}
    virtual void clearMidiControls(bool=false) {}
    // Capture on a stopped/worker-owned instance. Restoration is bounded and allocation-free.
    virtual std::vector<std::uint8_t> midiControlState(MidiControlAddress) const {return {};}
    virtual bool restoreMidiControlState(MidiControlAddress,std::span<const std::uint8_t>) {return false;}
    // Restore a trimmed source note's key/pedal state after starting its voice.
    virtual bool restoreMidiNoteState(std::uint64_t,bool,bool) {return false;}
    virtual void setPitch(std::uint64_t, double) {}
    virtual bool supportsLivePitch() const {return false;}
    virtual bool usesSharedMidiPitchBend() const {return false;}
    virtual bool usesMidi2NotePitch() const {return false;}
    // Audio owner: additive MPE zone transpose, including released pedal tails.
    // Separate from per-note target Hz; fixed manager sensitivity is +/-200 cents.
    virtual bool supportsMpeMasterPitch() const {return false;}
    // Some raw MIDI receivers need member leases to survive key release.
    virtual bool reservesMpeDamperMembers() const {return false;}
    virtual bool reservesMpeSostenutoMembers() const {return false;}
    virtual bool defersMpeNoteOffForPedals() const {return false;}
    virtual bool isMpeNoteOffDeferred(std::uint64_t) const {return false;}
    virtual bool setMpeMasterPitch(double) {return false;}
    // Audio owner: raw-MPE manager pressure/CC74, normalized [0,1].
    // The receiver defines how manager and member expressions combine.
    virtual bool supportsMpeMasterExpression(bool /*brightness*/) const {return false;}
    virtual bool setMpeMasterExpression(double,bool /*brightness*/) {return false;}
    virtual bool supportsMidiPitchRetarget() const {return false;}
    // Non-audio capability metadata; preparation may only request streaming data.
    virtual void bindPlaybackVoice(std::uint64_t,const PlaybackVoiceIdentity &) {}
    virtual std::size_t playbackVoices(std::span<PlaybackVoiceRef>) const noexcept {return 0;}
    virtual bool preparePlaybackTailEdits(std::span<const PlaybackTailEdit> edits) const noexcept {return edits.empty();}
    virtual void applyPlaybackTailEdits(std::span<const PlaybackTailEdit>) noexcept {}
    virtual bool supportsMidiControlRetarget() const {return false;}
    virtual bool prepareMidiControlEdits(std::span<const MidiControlEdit>) const {return false;}
    virtual void applyMidiControlEdits(std::span<const MidiControlEdit>) {}
    virtual unsigned midiVoiceEditCapabilities() const {return 0;} // 1 gate, 2 velocity, 4 reconstruction.
    virtual NoteReadiness prepareMidiVoiceEdits(std::span<const MidiVoiceEdit>) const {return NoteReadiness::Failed;}
    virtual void applyMidiVoiceEdits(std::span<const MidiVoiceEdit>) {}

    virtual PitchRetargetReadiness midiPitchRetargetReadiness(std::uint64_t,double) const {return PitchRetargetReadiness::Unsupported;}
    virtual bool isNoteHeld(std::uint64_t) const {return false;} // Audio owner; excludes release tails.
    virtual bool supportsPressure() const {return false;}
    virtual bool supportsBrightness() const {return false;}
    virtual bool setPressure(std::uint64_t,double) {return false;} // Audio thread, normalized 0..1.
    virtual void setNoteVolume(std::uint64_t,double) {}
    virtual bool supportsNotePan() const {return false;}
    virtual void setNotePan(std::uint64_t,double) {}
    virtual bool setBrightness(std::uint64_t,double) {return false;} // Audio thread, normalized 0..1.
    virtual void noteOff(std::uint64_t id) = 0;
    virtual void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) = 0; // Audio owner: Note Off only; preserve release, plugin state and delay buffers.
    virtual void silence() = 0;
    // Writes, rather than adds, interleaved stereo to the supplied buffer.
    virtual void render(float *output, int frames) = 0;
    virtual std::size_t logicalVoices() const = 0;
};
} // namespace cw
