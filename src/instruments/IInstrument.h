// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEditEvents.h"
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>
#include <optional>
namespace cw {
struct PluginOutputBus {std::uint32_t id=0;std::string name;std::uint32_t channels=0;bool main=false;bool stableId=false;};
using PluginInputBus = PluginOutputBus;
struct PluginParameter { std::uint32_t id=0; std::string name; double value=0; };
enum class NoteReadiness {Ready,Pending,Failed};
// Age and integral of scheduled target Hz over time since the original note.
// Integral is independent of current Hz; sampler adapters apply root/fine tuning.
struct NotePlaybackHistory {double seconds=0,frequencySeconds=0;};
class IInstrument {
  public:
    virtual ~IInstrument() = default;
    // Non-processing thread. Missing means unknown; UINT32_MAX means infinite.
    virtual std::optional<std::uint32_t> tailFrames() const {return std::nullopt;}
    virtual bool takeTailChange() {return false;} // Non-processing consumer.
    virtual std::uint32_t latencyFrames() const {return 0;}
    virtual std::vector<PluginParameter> parameters() {return {};}
    virtual void setParameter(std::uint32_t,double) {}
    // GUI owner: snapshots and queued edits may be used while processing continues.
    virtual std::vector<PluginParameter> parameterSnapshot() {return parameters();}
    virtual bool supportsLiveParameter(std::uint32_t) const {return true;}
    virtual bool setLiveParameter(std::uint32_t id,double value) {setParameter(id,value);return true;}
    virtual void setParameterTouchGuard(bool) {} // Audio thread; guard queued remote automation at execution.
    virtual bool parameterGestureActive(std::uint32_t) const {return false;} // Audio thread only.
    virtual bool supportsParameterAutomation(std::uint32_t) const {return false;}
    // Audio-thread only; normalized value, applied before the next render block.
    virtual bool setAutomationParameter(std::uint32_t,double) {return false;}
    virtual std::vector<std::uint8_t> saveState() {return {};}
    virtual void loadState(const std::vector<std::uint8_t> &) {}
    virtual bool showEditor() {return false;}
    virtual void hideEditor() {}
    virtual void mainThreadTick() {}
    virtual bool popPluginEdit(PluginEditEvent &) {return false;}
    virtual bool takePluginEditOverflow() {return false;}
    virtual void stopProcessing() {} // Processing thread, after the last render, before deactivation.
    virtual void setOfflineRender(bool) {} // Non-processing thread, before rendering.
    virtual bool takeProcessingError() {return false;}
    // Single notification consumer: GUI normally, audio reply owner in isolated host.
    // Plugin adapters implement these exchanges without allocating or waiting.
    virtual bool takeStateDirty() {return false;}
    virtual bool takeRestartRequest() {return false;}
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
    // Audio thread: copy one bus from the last successful render, without advancing the plugin.
    virtual bool copyOutputBus(std::size_t,float *,int) const {return false;}
    virtual void publishUiEventClock(std::int64_t,std::uint32_t,double,std::uint64_t) {}
    virtual std::int64_t uiEventFrameAt(std::uint64_t) const {return -1;}
    virtual void setEventProjectFrame(std::int64_t) {} // Audio thread, before render.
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

    virtual bool noteOn(std::uint64_t id, double hz, double velocity) = 0;
    virtual void setPitch(std::uint64_t, double) {}
    virtual bool supportsLivePitch() const {return false;}
    virtual bool isNoteHeld(std::uint64_t) const {return false;} // Audio owner; excludes release tails.
    virtual bool supportsPressure() const {return false;}
    virtual bool supportsBrightness() const {return false;}
    virtual bool setPressure(std::uint64_t,double) {return false;} // Audio thread, normalized 0..1.
    virtual bool setBrightness(std::uint64_t,double) {return false;} // Audio thread, normalized 0..1.
    virtual void noteOff(std::uint64_t id) = 0;
    virtual void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) = 0; // Audio owner: Note Off only; preserve release, plugin state and delay buffers.
    virtual void silence() = 0;
    // Writes, rather than adds, interleaved stereo to the supplied buffer.
    virtual void render(float *output, int frames) = 0;
    virtual std::size_t logicalVoices() const = 0;
};
} // namespace cw
