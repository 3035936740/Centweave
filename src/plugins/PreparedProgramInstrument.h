// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramVoices.h"
namespace cw {
// Single forward pass over preloaded epochs. Transport seeks, CC chase, loop
// refill and source-editor ownership must be supplied before general hosting.
class PreparedProgramInstrument final:public IInstrument {
public:
    struct Receiver {
        std::uint64_t key;MidiControlAddress address;std::optional<unsigned> program;
        std::uint64_t retireAt;std::unique_ptr<IInstrument> instrument;std::uint64_t audibleAt=0;bool opaqueSysEx=false,sharedControls=false,globalNotes=false;std::uint16_t modeChannels=0;
        bool discardPreparationAudio=false;
        unsigned requestedHostPedals=0;
    };
private:
    struct Slot {
        std::uint64_t key;MidiControlAddress address;std::optional<unsigned> program;std::uint64_t retireAt;IInstrument *source;
        MidiCCCapabilities cc;bool retired=false,active=false,current=false,closed=false;
        std::array<std::uint8_t,32> inputOrder{};
        std::array<unsigned char,128> pedalAliases{};
        unsigned hostPedals=0;
        static unsigned pedalBit(unsigned cc) noexcept {
            return cc==64?1u:cc==66?2u:0u;
        }
        bool handlesUnmappedPedal(MidiControlAddress requested,unsigned controller) const noexcept {
            return requested==address && (hostPedals&pedalBit(controller));
        }
        bool damperKnown=false,sostenutoKnown=false,damper=false,sostenuto=false;
        bool rawMidiControllers=true,stopTransportOnRetirement=false;
        bool sysEx=false,followTailChanges=false;
        bool opaqueHistory=false,sharedControls=false,globalNotes=false;MidiProgramCapabilities programs;
        std::uint16_t modeChannels=0;
        bool handlesModeAddress(MidiControlAddress other) const noexcept {
            return address.context==other.context && other.channel<16 && (modeChannels&(1u<<other.channel));
        }
        bool orderedNoteQueued=false,orderedSysExQueued=false,playedNote=false;
        std::uint64_t restartDependencies=0; // Audio owner. Nonzero for a deferred program epoch.
        std::uint32_t releaseFrames=0;
        std::int64_t lastReleaseFrame=-1;
        std::optional<double> mpeMasterPitch,inputMasterPitch;
        std::optional<double> mpeMasterPressure,mpeMasterBrightness;
        bool scheduledExpressions=false,ownsExpressionPedals=false;
        std::array<std::uint32_t,2> pedalParameters{UINT32_MAX,UINT32_MAX};
    };
    std::vector<Slot> slots_;
    struct ExpressionVoice {std::uint64_t id=0,receiver=0;double pressure=0,brightness=64./127,memberHz=0;bool released=false,sostenuto=false;};
    std::array<ExpressionVoice,PluginProgramVoices::maxVoices> expressions_{};
    struct AutomationValue {std::uint32_t id;double value=0;bool present=false;};
    std::vector<AutomationValue> automation_;
    std::unique_ptr<PluginProgramVoices> voices_;
    std::vector<std::array<float,512>> outputs_;
    std::vector<PluginInputBus> inputs_;
    std::array<const float *,32> inputSources_{};
    std::array<float,512> scratch_{};
    std::optional<std::uint32_t> tail_=0,releaseTail_=0;
    unsigned restartRenderPrefix_=0;
    std::int64_t frame_=-1,end_=-1;int rendered_=0;
    bool pitch_=true,pressure_=true,brightness_=true,notePan_=false,exhausted_=false;
    struct Transport {double bpm=120,beat=0,loopStart=0,loopEnd=0,increment=0;int numerator=4,denominator=4;bool playing=false,loop=false,valid=false;} transport_;
    std::optional<std::int64_t> transportSamplePosition_;
    double rate_;
    std::atomic<bool> invalid_{false},error_{false};
    // Prepared slots remain in their initial order for the lifetime of this bank.
    std::atomic<std::uint64_t> completedReceivers_{0};
    // A deferred epoch still needs its replacement after the triggering tail ends.
    std::atomic<std::uint64_t> deferredRestartSources_{0};
    std::atomic<bool> tailUnknown_{false},tailChanged_{false};
    std::atomic<std::uint64_t> pendingUnknownTails_{0};
    std::atomic<bool> orderUnsupported_{false};
    Slot *slot(std::uint64_t)noexcept;
    bool activate(Slot &);
    bool setMasterExpression(MidiControlAddress,double,bool brightness,bool scheduled,bool healthyOnly=false);
    bool setExpression(std::uint64_t,double,bool brightness,bool healthyOnly=false);
    bool flushPedalVoices(Slot &);
    bool normalizeNativePedals(Slot &,bool force=false);
    void releaseReceiverNotes(std::uint64_t);
    bool retainPedals(Slot &);
    bool automate(Slot &,std::uint32_t,double);
    bool applyAutomationParameter(std::uint32_t,double,bool healthyOnly);
    bool applyControlChange(MidiControlAddress,unsigned,unsigned,bool healthyOnly);
    bool applyContextMpeMasterPitch(MidiControlAddress,double,bool healthyOnly);
    bool applyPlaybackMasterPitch(MidiControlAddress,double,bool healthyOnly);
    bool applyContextSysEx(std::uint64_t,std::span<const MidiSysExView>,bool healthyOnly);
    bool endProgramScope(MidiControlAddress,bool healthyOnly);
    bool selectProgram(MidiControlAddress,std::uint64_t,unsigned,bool healthyOnly);
    bool openProgramScope(MidiControlAddress,std::span<const std::uint8_t>,std::uint64_t,bool healthyOnly);
    bool canSelectProgramDuringRestart(MidiControlAddress,std::uint64_t) const noexcept;
    std::uint64_t restartProgramDependencies(MidiControlAddress,std::uint64_t,unsigned) const noexcept;
    bool deferProgramForRestart(MidiControlAddress,std::uint64_t,unsigned) noexcept;
    bool hasRunningNote(std::uint64_t);
    bool startProgramNote(std::uint64_t key,std::uint64_t id,double hz,double velocity,
                          const NotePlaybackHistory &,MidiControlAddress,bool mpeMember,bool healthyOnly);
    void fail()noexcept{invalid_.store(true);error_.store(true);rendered_=0;}
    void renderBlock(float *,int,bool keepOtherReceivers=false,bool continueHealthyDuringRestart=false,
                     const PreparedProgramInstrument *recoverFrom=nullptr);
    friend class PreparedProgramPosition;
    friend class PluginProgramPositionJob;
    // History replay owns the DSP, including bridge and compensation queues.
    // Samples generated in this mode are not exposed as a rendered block.
    void replayBlock(int frames){renderBlock(nullptr,frames);}
    unsigned drainReplayRestartAudio(int,std::uint64_t) noexcept;
public:
    explicit PreparedProgramInstrument(std::vector<Receiver>,double rate=48000,bool followTailChanges=false,
        std::optional<std::uint32_t> fixedLatency={});
    bool usesPreparedProgramReceivers()const override{return true;}
    bool supportsParameterAutomation(std::uint32_t)const override;
    std::vector<std::uint32_t> automationParameterIds()const; // Control owner, immutable metadata.
    bool lastAutomationValue(std::uint32_t,double &)const noexcept; // Audio owner; last host-applied value, not an SDK query.
    bool setAutomationParameter(std::uint32_t,double)override;
    bool supportsMidiController(unsigned)const override;
    // Immutable receiver capabilities, usable by the control owner while audio
    // runs. Out-of-scope receivers do not participate in a context command.
    bool supportsPlannedController(std::uint64_t,MidiControlAddress,unsigned,unsigned) const noexcept;
    bool controlChange(MidiControlAddress,unsigned,unsigned)override;
    // Processing owner, at a scheduled sample boundary. Applies to this logical
    // source's active/retired tails; future prepared receivers inherit the value.
    // This is additive to per-note Hz, not a replacement for input decomposition.
    bool supportsContextMpeMasterExpression(MidiControlAddress,bool brightness)const noexcept;
    bool setContextMpeMasterExpression(MidiControlAddress,double,bool brightness);
    bool supportsContextMpeMasterPitch(MidiControlAddress)const noexcept;
    bool setContextMpeMasterPitch(MidiControlAddress,double);
    // Scheduled full-Hz input. MPE receivers get manager cents separately;
    // native note-expression receivers keep full Hz without decomposition.
    bool setPlaybackMasterPitch(MidiControlAddress,double)override;
    bool supportsPlaybackMasterExpression(MidiControlAddress,bool brightness)const override;
    bool setPlaybackMasterExpression(MidiControlAddress address,double value,bool brightness)override{return setMasterExpression(address,value,brightness,true);}
    bool sendContextSysExBatch(std::uint64_t,std::span<const MidiSysExView>)override;
    const char *processingErrorReason()const override{
        if(orderUnsupported_.load())return mappedMidiControlOrderError;
        if(const auto *reason=voices_->receiverFailureReason();reason && *reason)return reason;
        return "Prepared plugin processing failed. Playback stopped.";
    }
    void endMidiControls(MidiControlAddress)override;
    bool selectMidiProgramReceiver(MidiControlAddress,std::uint64_t,unsigned)override;
    bool restoreMidiProgramReceiverState(MidiControlAddress,std::span<const std::uint8_t>,std::uint64_t)override;
    bool startMidiNoteInProgramReceiver(std::uint64_t,std::uint64_t,double,double,const NotePlaybackHistory &,MidiControlAddress,bool mpeMember=false)override;
    bool noteOn(std::uint64_t,double,double)override{return false;}
    void noteOff(std::uint64_t id)override;
    void releaseAllNotes(std::uint64_t id=UINT64_MAX)override;
    bool isNoteHeld(std::uint64_t id)const override{return voices_->isNoteHeld(id);}
    std::size_t logicalVoices()const override{return voices_->heldVoices();}
    bool supportsLivePitch()const override{return pitch_;}
    void setPitch(std::uint64_t id,double hz)override;
    bool supportsPressure()const override{return pressure_;}
    bool supportsBrightness()const override{return brightness_;}
    bool supportsNotePan() const override {return notePan_;}
    void setNotePan(std::uint64_t,double) override;
    bool setPressure(std::uint64_t id,double value)override{return setExpression(id,value,false);}
    bool setBrightness(std::uint64_t id,double value)override{return setExpression(id,value,true);}
    std::uint32_t latencyFrames()const override{return voices_->latencyFrames();}
    std::optional<std::uint32_t> tailFrames()const override{return tailUnknown_.load()?std::nullopt:tail_;}
    // The plugin's finite release is usable after explicit pedal and note release.
    std::optional<std::uint32_t> releaseTailFrames(std::uint64_t boundary)const noexcept;
    std::optional<std::uint64_t> remainingReleaseFrames()const noexcept{return voices_->remainingReleaseFrames();}
    // Replay owner only. A note-free active receiver can still run its DSP.
    std::uint64_t skipIdleReplayBlocks(std::uint64_t frame,std::uint64_t limit) noexcept;
    std::size_t outputBusCount()const override{return outputs_.size();}
    std::size_t inputBusCount()const override{return inputs_.size();}
    std::vector<PluginInputBus> inputBusInfo()const override{return inputs_;}
    void setAudioInput(const float *input)override{if(!inputs_.empty())inputSources_[0]=input;}
    bool setAudioInputBus(std::size_t bus,const float *input)override{if(bus>=inputs_.size())return false;inputSources_[bus]=input;return true;}
    std::vector<PluginOutputBus> outputBusInfo()const override{return voices_->outputBusInfo();}
    bool copyOutputBus(std::size_t,float *,int)const override;
    unsigned drainRestartAudio(float *,int,std::uint64_t,bool keepOtherReceivers=false,
                               std::optional<std::uint64_t> suspendedReceiver={}) noexcept;
    void setEventProjectFrame(std::int64_t)override;
    void setTransportSamplePosition(std::optional<std::int64_t> frame)override{transportSamplePosition_=frame;}
    void setTransport(double,double,int,int,bool,bool,double,double)override;
    void setTempoIncrement(double)override;
    void setOfflineRender(bool)override;
    void setPlaybackPreparation(bool,std::stop_token = {},bool replayAhead=false)override;
    void mainThreadTick()override;
    bool takeRestartRequest()override;
    void allowDeferredClapRestarts();
    bool canRenderDeferredClapRestart()const noexcept;
    bool confirmReplayControls();
    bool processingSuspendedForRestart() const noexcept override;
    unsigned restartRenderPrefix() const noexcept override{return restartRenderPrefix_;}
    bool takeTailChange()override;
    bool takeProcessingError()override{const bool own=error_.exchange(false),source=voices_->takeProcessingError();return own || source;}
    void render(float *,int)override;
    void render(float *,int,bool keepOtherReceivers);
    void silence()override;
    void stopProcessing()override{voices_->stopProcessing();}
};
}
