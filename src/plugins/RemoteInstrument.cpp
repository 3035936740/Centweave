// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/RemoteInstrument.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/HostPitchDsp.h"
#include "plugins/ClapMidiPitch.h"
#include "plugins/Vst2Mpe.h"
#include "plugins/Vst3PianoWheels.h"
#include "plugins/PluginEventClock.h"
#include "plugins/MidiParameterState.h"
#include "plugins/OutputRouting.h"
#include "engine/AudioEngine.h"
#include "core/MidiTuning.h"
#include "core/Paths.h"
#include "core/PluginAutomationTake.h"
#include "mixer/LatencyDelay.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include <sndfile.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <iostream>
#include <fstream>
#include <unordered_map>
namespace cw {
namespace {
class RemoteInstrument final:public IInstrument, public PluginPitchReceiver {
    PluginWorkerAudioClient client_;
    PluginRenderPipeline pipeline_;
    std::unique_ptr<worker::Wire> request_=std::make_unique<worker::Wire>();
    std::array<std::uint64_t,512> notes_{};
    struct PitchTracking {
        std::uint64_t serial=0,acknowledged=0;
        unsigned previousCount=0;
        std::array<std::uint64_t,512> tokens{};
        std::array<double,512> base{};
        std::array<unsigned,16> holds{};
    };
    std::unique_ptr<PitchTracking> pitchTracking_;
    std::array<MidiControlAddress,512> noteOwners_{};
    std::array<unsigned,512> mpeMembers_{};
    std::array<int,512> standardMidiKeys_{};
    ClapMidiPitch midiPitch_;
    MpeDamperMembers mpeDamper_;
    Vst2MpeMembers vst2Members_;
    MpeDeferredPedals deferredPedals_;
    MpeMidiSelector mpeSelector_;
    std::size_t pendingMpeEvents_=0;
    double deferredPedalMasterCents_=0;
    std::optional<unsigned> projectMidiSource_;
    bool privateAllDialects_=false;
    MidiParameterState midiControls_;bool mappedMidi_=false;
    bool midiControlOrderRejected_=false;
    unsigned pendingNoteChannels_=0;
    std::vector<PluginParameter> projectEdits_;
    void rememberProjectEdit(std::uint32_t id,double value){auto it=std::find_if(projectEdits_.begin(),projectEdits_.end(),[&](const auto &p){return p.id==id;});if(it!=projectEdits_.end())it->value=value;else if(projectEdits_.size()<pluginParameterCapacity)projectEdits_.push_back({id,{},value});else feedbackLost_=true;}
    void adoptMidiMap(){const auto map=client_.midiParameterMap();mappedMidi_=bool(map);if(map)midiControls_.configure(*map);projectEdits_.clear();}
    bool obsoleteMappedParameter(std::uint32_t id) const {
        if(mappedMidi_ && !client_.midiMetadataValid())for(const auto &channel:midiControls_.mapping())for(const auto &entry:channel)if(entry.id!=UINT32_MAX && entry.id==id)return true;
        return false;
    }
    bool rejectMappedMidi(){
        // Restart can invalidate the worker mapping between the caller's
        // suspension check and a controller operation. Only buffered audio
        // can still come from this receiver; score events are chased on its replacement.
        if(!processingSuspendedForRestart())error_.store(true,std::memory_order_release);
        return false;
    }
    bool midiAddressAvailable(MidiControlAddress address) const {
        if(!mappedMidi_ || !client_.midiMetadataValid() || !midiControls_.available(address))return false;
        for(std::size_t i=0;i<notes_.size();++i)if(notes_[i] && noteOwners_[i]!=address && (noteOwners_[i].channel==address.channel || midiControls_.aliases(noteOwners_[i].channel,address.channel)))return false;
        return true;
    }
    bool enqueueMapped(std::span<const MidiParameterValue> values){
        if(failed_ || values.size()>maxMidiCCBatch || values.size()>request_->events.size()-request_->eventCount)return false;
        for(const auto &value:values)if(!std::isfinite(value.value) || value.value<0 || value.value>1 || !supportsMidiParameter(value.id))return false;
        for(const auto &value:values)request_->events[request_->eventCount++]={value.id,11,0,value.value,0};return true;
    }
    const double rate_;
    const std::thread::id owner_=std::this_thread::get_id();
    std::array<const float *,16> inputSources_{};
    std::uint64_t transportLoopOffset_=0;
    std::atomic<bool> error_{false},feedbackLost_{false};
    bool failed_=false,offline_=false,processedAudio_=false;
    bool legacyVst2_=false;
    bool clap_=false;
    bool bridgedVst2_=false;
    bool legacySerumEditor_=false;
    // A 32-bit VST2 always goes through the playback bridge. Some receivers
    // smooth per process call. Preserve the same packet boundaries on bounce,
    // even when MIDI for an unrelated track divides a render block.
    bool immediateOffline() const noexcept {return offline_ && !bridgedVst2_;}
    bool preparing_=false,replayAhead_=false;std::stop_token preparationCancel_;
    enum class Failure {None,Processing,Events,Exit,Timeout,Transport,Plugin,Deadline,Block,Drain};
    std::atomic<Failure> failure_{Failure::None};
    std::atomic<bool> liveFailed_{false},guiDirty_{false};
    std::array<worker::NoteEvent,256> controls_{};
    std::atomic<unsigned> controlWrite_{0},controlRead_{0};std::uint64_t controlSerial_=0;
    PluginEventClock eventClock_;
    void drainControls(){
        auto read=controlRead_.load(std::memory_order_relaxed);const auto write=controlWrite_.load(std::memory_order_acquire);
        while(read!=write && request_->eventCount<request_->events.size()){
            if(!append(controls_[read]))break;
            read=(read+1)%controls_.size();
        }
        controlRead_.store(read,std::memory_order_release);
    }
    std::array<LatencyDelay,worker::maxOutputBuses+1> offlineDelays_;
    std::array<std::array<float,512>,worker::maxOutputBuses> offlineBuses_{};
    unsigned offlineFrames_=0,offlineRestartPrefix_=0;
    std::optional<unsigned> offlineRestartRemaining_;
    bool budgetsRawMpe() const {return supportsMpeMasterPitch() && !defersMpeNoteOffForPedals();}
    bool budgetsClapMidiEvents() const {return budgetsRawMpe() || usesSharedMidiPitchBend();}
    bool hasRawMpeRoom(std::size_t count) const {return !budgetsClapMidiEvents() || count<=mpeOrdinaryEventCapacity-pendingMpeEvents_;}
    void addRawMpeEvents(std::size_t count) {if(budgetsClapMidiEvents())pendingMpeEvents_+=count;}
    unsigned pitchChannel(unsigned channel) const {return projectMidiSource_ && privateAllDialects_ ? 0 : channel;}
    unsigned activeMpeMembers() const {
        unsigned active=0;
        for(std::size_t i=0;i<notes_.size();++i)if(notes_[i])active|=1u<<mpeMembers_[i];
        return active;
    }
    bool append(worker::NoteEvent event){
        if(failed_)return false;
        const auto cost=usesSharedMidiPitchBend() ?
            (event.type==1 || event.type==10 ? 2u : event.type==4 ? 16u : 1u) :
            (event.type==1?mpeNoteOnEventCount(false):event.type==4?0u:1u);
        if(!hasRawMpeRoom(cost))return false;
        if(request_->eventCount==request_->events.size()){fail(Failure::Events);return false;}
        request_->events[request_->eventCount++]=event;
        addRawMpeEvents(cost);
        return true;
    }
    void acknowledgePitchVoices(){
        auto &t=*pitchTracking_;
        const auto &ack=client_.pitchVoices();
        if(t.acknowledged==ack.through && t.previousCount==ack.count)return;
        t.acknowledged=ack.through;
        t.previousCount=ack.count;
        const auto end=ack.held.begin()+ack.count;
        for(std::size_t i=0;i<notes_.size();++i){
            // The pipeline can be several blocks behind the sending thread.
            if(notes_[i] && t.tokens[i]<=ack.through &&
               std::find(ack.held.begin(),end,t.tokens[i])==end)notes_[i]=0;
        }
    }
    bool appendNoteEvent(worker::NoteEvent event,unsigned channel,std::size_t slot){
        if(pitchTracking_){
            auto &t=*pitchTracking_;
            if(event.type==1 || event.type==10){
                if(!++t.serial)++t.serial;
                t.tokens[slot]=t.serial;
            }
            event.id=t.tokens[slot];
        }
        if(!append(event))return false;
        pendingNoteChannels_|=1u<<channel;
        return true;
    }
    void clearPendingEvents(){
        request_->eventCount=0;
        pendingMpeEvents_=0;
        request_->sysex.clear();
        pendingNoteChannels_=0;
    }
    void fail(Failure reason=Failure::Processing){
        if(reason==Failure::Processing){
            const auto pipeline=pipeline_.failureReason();const auto client=client_.failureReason();
            if(pipeline==PluginRenderPipeline::Failure::DeadlineMiss)reason=Failure::Deadline;
            else if(pipeline==PluginRenderPipeline::Failure::DrainTimeout)reason=Failure::Drain;
            else if(pipeline==PluginRenderPipeline::Failure::PreparationTimeout)reason=Failure::Timeout;
            else if(pipeline==PluginRenderPipeline::Failure::InvalidBlock)reason=Failure::Block;
            else if(pipeline==PluginRenderPipeline::Failure::QueueOverflow)reason=Failure::Events;
            else if(client==PluginWorkerAudioClient::Failure::ProcessExit)reason=Failure::Exit;
            else if(client==PluginWorkerAudioClient::Failure::Timeout)reason=Failure::Timeout;
            else if(client==PluginWorkerAudioClient::Failure::TransportError)reason=Failure::Transport;
            else if(client==PluginWorkerAudioClient::Failure::PluginError)reason=Failure::Plugin;
        }
        auto expected=Failure::None;failure_.compare_exchange_strong(expected,reason,std::memory_order_release);
        failed_=true;liveFailed_.store(true,std::memory_order_release);error_.store(true);feedbackLost_.store(true);notes_.fill(0);clearPendingEvents();}
    void resetStoppedPipeline(){
        inputSources_.fill(nullptr);
        offlineFrames_=offlineRestartPrefix_=0;
        try{if(!pipeline_.drainAndReset()){fail();throw std::runtime_error("Remote plugin pipeline failed");}}
        catch(...){if(pipeline_.failureReason()!=PluginRenderPipeline::Failure::None)fail();throw;}
    }
    void control(bool replacePending=false){
        if(std::this_thread::get_id()!=owner_)throw std::runtime_error("Remote control requires owner thread");
        if(failed_)throw std::runtime_error("Remote plugin pipeline failed");
        if(replacePending){
            // Loading replaces the pending performance. Queries/saves still
            // drain it, but must not start old notes just before a restore.
            const bool initialPanic=!processedAudio_ && std::any_of(request_->events.begin(),request_->events.begin()+request_->eventCount,
                [](const auto &event){return event.type==4;});
            clearPendingEvents();
            if(initialPanic)append({0,4,0,0,0});
        }
        resetStoppedPipeline();
        drainControls();if(failed_)throw std::runtime_error("Remote control queue could not be applied");
        // Queries/saves retain unrendered events; an explicit replacement cancels them above.
        // Initial reset is delivered with the first audio block. State queries
        // must not advance DSP just to deliver this panic, but keep it queued
        // so even a plugin restoring active voices is silenced before note-on.
        const bool initialPanic=!processedAudio_ && request_->eventCount==1 && request_->events[0].type==4;
        if(request_->eventCount && !initialPanic){
            auto &wire=*request_;wire.frames=1;wire.input.fill(0);for(auto &input:wire.auxiliaryInputs)input.fill(0);
            processedAudio_=true;
            if(!client_.submit(wire))throw std::runtime_error("Remote pending events submission failed");
            std::array<float,512> discard{};std::uint32_t voices=0;
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            // This is the stopped control owner. Wait on the response
            // event so a short request is not delayed by a scheduler tick.
            for(;;){
                const auto result=client_.wait(discard.data(),voices,5);
                if(result==PluginWorkerAudioClient::Result::Ready)break;
                if(result==PluginWorkerAudioClient::Result::Failed || std::chrono::steady_clock::now()>=deadline){
                    fail();
                    throw std::runtime_error("Remote pending events failed");
                }
            }
            clearPendingEvents();client_.stopRemoteProcessing();
        }
    }
public:
    RemoteInstrument(const std::filesystem::path &exe,const std::filesystem::path &plugin,double rate,int index,
                     std::uint32_t bridgeFrames,const std::string &state,PluginWorkerAudioClient::Standby *standby,
                     PluginRenderStandby *renderStandby)
        :client_(exe,plugin,rate,index,5000,state,standby),pipeline_(client_,bridgeFrames,renderStandby),rate_(rate),
         legacyVst2_(pluginFileKind(plugin)=="vst2"),clap_(pluginFileKind(plugin)=="clap"),
         bridgedVst2_(pluginWorkerExecutableFor(exe,plugin).filename()=="CentweaveVST2-x86.exe"),
         legacySerumEditor_(bridgedVst2_ && plugin.stem()=="Serum"){
        // Keep the setting in host snapshots. Only the worker translates events.
        pitchAdjustment_=pluginPitchAdjustment(state);
        hostPitch_=pluginHostPitch(state);
        if(hostPitch_)pitchTracking_=std::make_unique<PitchTracking>();
        adoptMidiMap();
        for(std::size_t bus=0;bus<=client_.outputBusInfo().size();++bus)
            offlineDelays_[bus].prepare(pipeline_.latencyFrames());
        if(client_.latencyFrames()>UINT32_MAX-pipeline_.latencyFrames())throw std::runtime_error("Remote latency overflow");
        auto &w=*request_;w.rate=rate;w.clockRate=rate;w.bpm=120;w.beat=0;w.projectFrame=0;w.numerator=4;w.denominator=4;w.playing=0;w.looping=0;w.tempoIncrement=0;
    }
    void setOfflineRender(bool offline) override{control();client_.setOfflineRender(offline);if(client_.latencyFrames()>UINT32_MAX-pipeline_.latencyFrames()){fail();throw std::runtime_error("Remote mode latency overflow");}offline_=offline;offlineFrames_=offlineRestartPrefix_=0;offlineRestartRemaining_.reset();for(auto &delay:offlineDelays_)delay.reset();}
    void setPlaybackPreparation(bool enabled,std::stop_token cancel={},bool replayAhead=false)override{
        const auto finishingReplay=preparing_ && replayAhead_ && !offline_ && !enabled;
        const auto replayCancel=preparationCancel_;
        preparing_=enabled;
        replayAhead_=enabled && replayAhead;
        preparationCancel_=enabled?cancel:std::stop_token{};
        if(finishingReplay && !replayCancel.stop_requested() && !pipeline_.finishPreparingReplay(replayCancel)){
            const auto reason=pipeline_.failureReason();
            if(reason==PluginRenderPipeline::Failure::PreparationCancelled)return;
            fail();
            const auto diagnostic=pipeline_.diagnostics();
            const char *detail="The worker could not finish a queued render request.";
            switch(reason){
                case PluginRenderPipeline::Failure::PreparationSuspended:detail="The plugin suspended audio processing during replay.";break;
                case PluginRenderPipeline::Failure::PreparationTimeout:detail="Waiting for the queued render requests timed out.";break;
                case PluginRenderPipeline::Failure::DeadlineMiss:detail="A queued audio block missed its deadline.";break;
                default:break;
            }
            throw std::runtime_error(std::string("Isolated plugin replay could not complete before handoff. ")+detail+
                " Bridge requests completed: "+std::to_string(diagnostic.completed)+"/"+std::to_string(diagnostic.submitted)+".");
        }
    }
    bool supportsPedalPitchReserve() const override {
        return !failed_ && client_.supportsPedalPitchReserve();
    }
    void preparePedalPitchReserve() override {
        control();
        client_.preparePedalPitchReserve();
    }
    bool configureProjectMidiSource(unsigned channel,bool allDialects=false) override{
        if(channel>15 || logicalVoices() || request_->eventCount)return false;
        control();
        if(!client_.configureProjectMidiSource(channel,allDialects))return false;
        projectMidiSource_=channel;
        // CLAP exposes output-zone configuration even when using native notes.
        // VST3 accepts the base source hint without remapping its channels.
        // A legacy receiver offering an optional channel split still uses
        // its original MIDI channel until that split is enabled.
        privateAllDialects_=allDialects && mpeOutputConfiguration().has_value() &&
                            (!legacyVst2_ || supportsMpeMasterPitch());
        return true;
    }
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const override{return client_.mpeOutputConfiguration();}
    std::span<const PluginAudioConfiguration> audioConfigurations() const override{return client_.audioConfigurations();}
    std::optional<std::uint32_t> audioConfiguration() const override{return client_.audioConfiguration();}
    bool configureMpeOutput(MpeOutputConfig config) override {
        if(!config.valid() || logicalVoices() || request_->eventCount)return false;
        const bool changed=client_.mpeOutputConfiguration()!=config;
        control();if(!client_.configureMpeOutput(config))return false;
        if(changed){midiPitch_.reset();mpeDamper_={};vst2Members_={};deferredPedals_={};mpeSelector_={};deferredPedalMasterCents_=0;for(auto &delay:offlineDelays_)delay.reset();offlineBuses_={};offlineFrames_=0;}
        return true;
    }
    std::atomic<bool> editorEventProcessing_{false};
    bool editorVisible() const noexcept override{return requiresIdleEventProcessing() && client_.editorVisible();}
    bool requiresIdleEventProcessing() const noexcept override{return editorEventProcessing_.load(std::memory_order_acquire);}
    // Owner only. An opened floating window may have no host HWND and
    // a completed asynchronous open may still be waiting for its UI poll.
    bool editorMayBeOpen_=false;
    PluginEditorOpenResult requestEditorOpen() noexcept override{
        const auto result=client_.requestEditorOpen();
        if(result!=PluginEditorOpenResult::Failed)editorMayBeOpen_=true;
        return result;
    }
    PluginEditorOpenResult pollEditorOpen() noexcept override{
        const auto result=client_.pollEditorOpen();
        if(result==PluginEditorOpenResult::Opened)editorEventProcessing_.store(true,std::memory_order_release);
        return result;
    }
    void cancelEditorOpen() noexcept override{client_.cancelEditorOpen();}
    std::string_view editorOpenError() const noexcept override{return client_.editorOpenError();}
    bool showEditor() override{control();const bool opened=client_.showEditor();if(opened){editorMayBeOpen_=true;editorEventProcessing_.store(true,std::memory_order_release);}return opened;}
    void setEditorAppearance(const PluginEditorAppearance &appearance) noexcept override {client_.setEditorAppearance(appearance);}
    PluginPresetAction takePresetMenuRequest() noexcept override{return client_.takePresetMenuRequest();}
    void hideEditor() override{control();client_.hideEditor();editorMayBeOpen_=false;}
    void hideForSnapshot(){
        if(!editorMayBeOpen_)return;
        if(!snapshotOwner())throw std::runtime_error("Remote control requires owner thread");
        cancelEditorOpen();
        if(failed_)throw std::runtime_error("Remote plugin pipeline failed");
        // Drain submitted audio only. The pending parameter overlay is
        // part of the snapshot and the next real block still owns its events.
        beginSuspendedState({},true);
        client_.hideEditor();
        editorMayBeOpen_=false;
    }
    void closeLegacyEditorBeforeStopping(){
        if(!legacySerumEditor_ || !editorEventProcessing_.load(std::memory_order_acquire))return;
        if(!client_.closeEditorWhileRendering())
            throw std::runtime_error("Serum editor could not close before stopping audio.");
        // This build queues its control changes behind the editor close.
        // Give the still-running DSP time to finish them before quiescing it.
        const auto last=pipeline_.completedJobs();
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
        while(pipeline_.completedJobs()-last<48 && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        editorEventProcessing_.store(false,std::memory_order_release);
        editorMayBeOpen_=false;
    }
    void deferEditorParameter(std::uint32_t id) override{control();client_.deferEditorParameter(id);}
    bool finishPluginEditCapture() override {
        // The device is stopped. Complete only the captured audio and retain
        // the bridge delay for Resume. A VST editor can still have delivered
        // an SDK callback after the last complete packet left the worker.
        if(failed_ || std::this_thread::get_id()!=owner_)return false;
        try{
            if(!pipeline_.drainForSnapshot()){fail();return false;}
            if(client_.restartPending())return false;
            return clap_ || client_.confirmReplayControls(5000);
        }catch(...){fail();return false;}
    }
    bool popPluginEdit(PluginEditEvent &event) override{if(!client_.popPluginEdit(event))return false;if(event.kind==PluginEditKind::Value)rememberProjectEdit(event.parameter,event.value);return true;}
    bool takePluginEditOverflow() override{const bool lost=feedbackLost_.exchange(false);return client_.takePluginEditOverflow() || lost;}
    bool takeStateDirty() override{const bool gui=guiDirty_.exchange(false);return client_.takeStateDirty() || gui;}
    bool confirmReplayControls(std::chrono::steady_clock::time_point deadline){
        if(std::this_thread::get_id()!=owner_ || failed_)return false;
        const auto remaining=[&]{return std::chrono::duration_cast<std::chrono::milliseconds>(deadline-
            std::chrono::steady_clock::now()).count();};
        const auto drainMs=remaining();
        // Submit the last partial packet without resetting the output ring.
        if(drainMs<10 || !pipeline_.drainForSnapshot(std::uint32_t(drainMs)) || client_.restartPending())return false;
        const auto controlMs=remaining();
        return controlMs>0 && client_.confirmReplayControls(std::uint32_t(controlMs));
    }
    void allowDeferredClapRestart(){
        // The prepared owner has joined replay. Preserve its partial packet
        // and delay ring while waiting for the last published worker reply.
        if(!pipeline_.waitForRestartSnapshot())
            throw std::runtime_error("Isolated CLAP restart policy could not settle the worker");
        client_.allowDeferredClapRestart();
    }
    bool canRenderDeferredClapRestart() const noexcept {
        return client_.deferredRestartPending() && !pipeline_.processingSuspendedForRestart();
    }
    bool takeRestartRequest() override{return client_.takeRestartRequest();}
    bool processingSuspendedForRestart() const noexcept override {
        return pipeline_.processingSuspendedForRestart();
    }
    bool takeTailChange() override{return client_.takeTailChange();}
    bool takeAudioTailChange(std::optional<std::uint32_t> &frames) noexcept override {
        if(!client_.takeTailChange())return false;
        frames=client_.tailFrames();
        return true;
    }
    std::optional<std::uint32_t> announcedRestartLatency() const override {
        const auto reported=client_.announcedRestartLatency();
        if(!client_.restartPending() || !reported || *reported>UINT32_MAX-pipeline_.latencyFrames())
            return {};
        return *reported+pipeline_.latencyFrames();
    }
    bool refreshStoppedMetadata(bool keepPorts) override{
        if(std::this_thread::get_id()!=owner_ || logicalVoices() || request_->eventCount)return false;
        const bool latencyOnly=announcedRestartLatency().has_value();
        std::vector<MidiParameterValue> pending;
        if(latencyOnly){
            if(failed_)return false;
            // Let the bridge finish acknowledgements without submitting new
            // changes to the suspended worker. Refresh resets its edit cache.
            resetStoppedPipeline();
            pending=client_.pendingParameterValues();
            if(pending.size()>=controls_.size() || pending.size()>UINT64_MAX-controlSerial_)return false;
        }else control();
        const auto previousLatency=client_.latencyFrames();
        const bool restarting=client_.restartPending();
        if(!client_.refreshStoppedMetadata(keepPorts))return false;
        offlineRestartRemaining_.reset();
        const auto latency=client_.latencyFrames();
        if(latency>UINT32_MAX-pipeline_.latencyFrames()){fail();throw std::runtime_error("Remote refreshed latency overflow");}
        if(restarting || latency!=previousLatency){
            // The caller can drain completed PCM before accepting a restart.
            // Once accepted, no samples from before the restart belong to
            // the refreshed timeline, even if the reported latency is unchanged.
            for(auto &delay:offlineDelays_)delay.reset();
            offlineBuses_={};
            offlineFrames_=0;
        }
        adoptMidiMap();
        if(latencyOnly){
            controlRead_.store(controlWrite_.load(std::memory_order_acquire),std::memory_order_release);
            for(const auto &edit:pending)if(!setLiveParameter(edit.id,edit.value))return false;
        }
        return true;
    }
    std::vector<PluginParameter> parameterSnapshot() override{return client_.parameterSnapshot();}
    std::vector<PlaybackParameterValue> playbackParameterValues() override{return client_.playbackParameterValues();}
    std::vector<PluginParameter> displayParameters(bool processing,const KeepHiddenPluginParameter &keepHidden) override{
        return client_.displayParameters(processing,keepHidden);
    }
    bool supportsLiveParameter(std::uint32_t id) const override{return client_.supportsParameterAutomation(id);}
    bool setLiveParameter(std::uint32_t id,double value) override{
        if(std::this_thread::get_id()!=owner_ || liveFailed_.load(std::memory_order_acquire) || obsoleteMappedParameter(id) || !client_.supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1 || controlSerial_==UINT64_MAX)return false;
        const unsigned write=controlWrite_.load(std::memory_order_relaxed),next=unsigned((write+1)%controls_.size());
        if(next==controlRead_.load(std::memory_order_acquire)){feedbackLost_.store(true);return false;}
        const auto serial=++controlSerial_;if(!client_.requestParameter(id,value,serial))return false;
        controls_[write]={id,8,0,value,0,serial};controlWrite_.store(unsigned(next),std::memory_order_release);guiDirty_.store(true);rememberProjectEdit(id,value);return true;
    }
    void publishUiEventClock(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t stamp) override{
        eventClock_.publish(frame,frames,rate,stamp);request_->clockFrame=frame;request_->clockFrames=frames;request_->clockRate=rate;request_->clockStamp=stamp;
    }
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override{return eventClock_.frameAt(stamp);}
    void setParameterTouchGuard(std::uint32_t guard) override{request_->touchGuard=guard;}
    void setEditorReadGuard(std::uint32_t guard) noexcept override{client_.setEditorReadGuard(guard);}
    bool parameterGestureActive(std::uint32_t id) const override{return client_.parameterGestureActive(id);}
    bool supportsParameterAutomation(std::uint32_t id) const override{return client_.supportsParameterAutomation(id);}
    bool setAutomationParameter(std::uint32_t id,double value) override{if(!client_.midiMetadataValid() || !supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1)return false;return append({id,5,0,value,0});}
    std::uint32_t schedulingFlags() const{return client_.audioSchedulingFlags();}
    IsolatedDiagnostics diagnostics() const{return pipeline_.diagnostics();}
    std::optional<std::uint64_t> restartTransportCut() const noexcept {return pipeline_.restartTransportCut();}
    IsolatedStartupTiming startupTiming() const noexcept {
        auto timing=client_.startupTiming();
        timing.bridgeSetupMs=pipeline_.setupMs();
        timing.bridgePreallocated=pipeline_.usedStandby();
        return timing;
    }
    std::uint32_t bridgeLatency() const noexcept{return pipeline_.latencyFrames();}
    std::uint32_t latencyFrames() const override{return client_.latencyFrames()+bridgeLatency();}
    std::optional<std::uint32_t> tailFrames() const override{return client_.tailFrames();}
    std::size_t outputBusCount() const override{return client_.outputBusInfo().size();}
    std::vector<PluginOutputBus> outputBusInfo() const override{return client_.portInfoWithNames(false);}
    bool copyOutputBus(std::size_t bus,float *out,int frames) const override{
        if(!immediateOffline())return !failed_ && pipeline_.copyOutputBus(bus,out,frames);
        if(failed_ || !out || bus>=outputBusCount() || frames<1 || unsigned(frames)>offlineFrames_)return false;std::copy_n(offlineBuses_[bus].begin(),frames*2,out);return true;
    }
    bool usesGlobalPitchBendOnly() const override{return !failed_ && client_.usesGlobalPitchBendOnly();}
    bool usesSharedMidiPitchBend() const override{return !failed_ && client_.usesSharedMidiPitchBend();}
    bool usesMidi2NotePitch() const override{return !failed_ && client_.usesMidi2NotePitch();}
    HostPitchStats pitchStats() const noexcept override {return client_.pitchStats();}
    void preparePitchOffline(unsigned count) override {
        if(hostPitch_){control();client_.preparePitchOffline(count);}
    }
    const char *pitchSupport() const override{
        if(hostPitch_)return hostPitch_->description();
        if(pitchAdjustment_.mts)return "MIDI Tuning Standard (single-note tuning)";
        if(legacyVst2_)return supportsMpeMasterPitch()?
            "VST2 per-channel pitch bend":
            "VST2 shared pitch bend (±2 semitones). Simultaneous notes share a bend.";
        if(pitchAdjustment_.pitch79)return "CLAP MIDI 2.0 Pitch 7.9";
        if(pitchAdjustment_.clapMidi2)return "CLAP MIDI 2.0 per-note pitch (plugin response requires verification)";
        if(pitchAdjustment_.mappedVst3)return "VST3 pitch bend per MIDI channel";
        if(supportsMpeMasterPitch())return "CLAP MPE: configured zone and bend range (plugin response requires verification)";
        if(client_.rasterToneNeedsPitchUpgrade())return rasterToneLegacyPitchStatus;
        return usesGlobalPitchBendOnly()?globalPitchBendOnlyStatus:usesSharedMidiPitchBend()?sharedMidiPitchStatus:
            "Remote plugin pitch events; actual capability depends on plugin";
    }
    std::optional<int> availableStandardMidiKey(double hz,double velocity,unsigned channel) const noexcept {
        if(velocity<=0)return std::nullopt;
        const auto key=standardMidiKeyForPitch(69+12*std::log2(hz/440));
        if(!key)return std::nullopt;
        for(std::size_t i=0;i<notes_.size();++i)
            if(notes_[i] && noteOwners_[i].channel==channel && standardMidiKeys_[i]==*key)return std::nullopt;
        return key;
    }
    // Reject an unaddressable key before reserving a voice or posting a
    // Note On. A worker rejection would stop the entire audio graph. MPE,
    // shared wheels and host pitch have their own wider admission rules.
    bool prepareAttack(std::size_t slot,unsigned channel,double hz,double velocity) {
        if(!std::isfinite(hz) || hz<=0 || hz>=rate_/2 || !std::isfinite(velocity) || velocity<0 || velocity>1)return false;
        if(hostPitch_){
            // Match HostPitchInstrument::start even when the nearest source
            // key is clamped or falls on the other side of Nyquist.
            const auto [raw,base]=HostPitchKey(hz,*hostPitch_);
            const double ratio=hz/base;
            if(velocity<=0 || raw>=rate_/2 || ratio<HostPitchDsp::minRatio || ratio>HostPitchDsp::maxRatio)return false;
            pitchTracking_->base[slot]=base;
            return true;
        }
        const bool vst3=!legacyVst2_ && !clap_;
        if(pitchAdjustment_.mts || (clap_ && usesMidi2NotePitch())){
            const auto pitch=69+12*std::log2(hz/440);
            // MTS uses one table across channels, MIDI 2.0 rotates keys
            // per channel. An overlap can select a different key trim.
            if(!vst3 && (velocity<=0 || pitch<0 || pitch>=128))return false;
            const int preferred=vst3?Vst3PianoWheels::noteKey(pitch).value_or(-1):
                std::min(127,int(std::round(pitch)));
            if(preferred<0)return false;
            std::array<bool,128> used{};
            unsigned count=0;
            for(std::size_t i=0;i<notes_.size();++i)if(notes_[i]){
                if(++count>=128)return false;
                if(pitchAdjustment_.mts || noteOwners_[i].channel==channel)used[standardMidiKeys_[i]]=true;
            }
            int key=preferred;
            if(pitchAdjustment_.mts)key=mts::availableKey(preferred,used);
            else while(used[key])key=(key+1)%128; // Fewer than 128 voices are held.
            if(key<0)return false;
            const auto corrected=pitch+pitchAdjustment_.keyOffset(key);
            if(!(corrected>=0 && corrected<128))return false;
            standardMidiKeys_[slot]=key;
            return true;
        }
        if(vst3)return Vst3PianoWheels::noteKey(69+12*std::log2(hz/440)).has_value();
        if(legacyVst2_ || supportsMpeMasterPitch() || usesSharedMidiPitchBend() || usesGlobalPitchBendOnly())return true;
        const auto key=std::round(69+12*std::log2(hz/440));
        return key>=0 && key<=127;
    }
    bool noteOn(std::uint64_t id,double hz,double velocity) override{
        // A CLAP effect with no supported note port can still process audio.
        // Reject locally as ClapHost does. A rejected event sent to the
        // worker would fail the entire block, including its audio input.
        if(clap_ && !midiNoteChannelMask() && !supportsMpeMasterPitch())return false;
        if(failed_ || request_->eventCount==request_->events.size() || !id)return false;
        if(std::find(notes_.begin(),notes_.end(),id)!=notes_.end())return false;
        const auto free=std::find(notes_.begin(),notes_.end(),0);if(free==notes_.end())return false;
        const auto channel=privateAllDialects_?projectMidiSource_.value_or(0):0;
        if(!prepareAttack(free-notes_.begin(),channel,hz,velocity))return false;
        if(supportsMpeMasterPitch()){
            const auto zone=mpeOutputConfiguration();
            if(!zone || velocity<=0 || !hasRawMpeRoom(mpeNoteOnAdmission))return false;
            const auto key=zone->keyForPitch(69+12*std::log2(hz/440)+deferredPedalMasterCents_/100);
            if(!key)return false;
            const auto occupied=mpeDamper_.reserved|activeMpeMembers();
            const auto member=legacyVst2_?vst2Members_.acquire(*zone,occupied):zone->freeMember(occupied);
            if(!member)return false;
            mpeMembers_[free-notes_.begin()]=*member;
            standardMidiKeys_[free-notes_.begin()]=*key;
        }
        const bool sharedPitch=usesSharedMidiPitchBend();
        const auto sharedNote=sharedPitch?midiPitch_.note(pitchChannel(channel),69+12*std::log2(hz/440),velocity):std::nullopt;
        if(sharedPitch && !sharedNote)return false;
        if(usesGlobalPitchBendOnly()){
            const auto key=availableStandardMidiKey(hz,velocity,channel);
            if(!key)return false;
            standardMidiKeys_[free-notes_.begin()]=*key;
        }
        if(!appendNoteEvent({id,1,0,hz,velocity},0,free-notes_.begin()))return false;
        if(sharedNote){
            standardMidiKeys_[free-notes_.begin()]=sharedNote->key;
            midiPitch_.noteOn(pitchChannel(channel),*sharedNote);
        }
        noteOwners_[free-notes_.begin()]={UINT64_MAX,channel};
        *free=id;
        return true;
    }
    bool noteOnMidiChannel(std::uint64_t id,double hz,double velocity,unsigned channel) override {
        return startChannelNote(id,hz,velocity,channel,false);
    }
    bool startChannelNote(std::uint64_t id,double hz,double velocity,unsigned channel,bool fixedPitch) {
        if(channel>15 || failed_ || request_->eventCount==request_->events.size() ||
           supportsMpeMasterPitch() || !(midiNoteChannelMask()&(1u<<channel)) ||
           (privateAllDialects_ && projectMidiSource_!=channel) || !id)return false;
        if(std::find(notes_.begin(),notes_.end(),id)!=notes_.end())return false;
        const auto free=std::find(notes_.begin(),notes_.end(),0);if(free==notes_.end())return false;
        if(!prepareAttack(free-notes_.begin(),channel,hz,velocity))return false;
        const bool sharedPitch=usesSharedMidiPitchBend();
        const auto sharedNote=sharedPitch?midiPitch_.note(pitchChannel(channel),69+12*std::log2(hz/440),velocity):std::nullopt;
        if(sharedPitch && !sharedNote)return false;
        if(usesGlobalPitchBendOnly()){
            const auto key=availableStandardMidiKey(hz,velocity,channel);
            if(!key)return false;
            standardMidiKeys_[free-notes_.begin()]=*key;
        }
        if(!appendNoteEvent({id,10,0,hz,velocity,fixedPitch?worker::fixedPitchSource:channel},channel,free-notes_.begin()))return false;
        if(sharedNote){
            standardMidiKeys_[free-notes_.begin()]=sharedNote->key;
            midiPitch_.noteOn(pitchChannel(channel),*sharedNote);
        }
        noteOwners_[free-notes_.begin()]={UINT64_MAX,channel};*free=id;return true;
    }
    void noteOff(std::uint64_t id) override{
        if(!id)return;
        const auto found=std::find(notes_.begin(),notes_.end(),id);
        if(found==notes_.end())return;
        releaseNote(std::size_t(found-notes_.begin()));
    }
    void releaseNote(std::size_t index){
        auto &id=notes_[index];
        if(!hasRawMpeRoom(1)){fail(Failure::Events);return;}
        if(!appendNoteEvent({id,2,0,0,0},noteOwners_[index].channel,index))return;
        if(pitchTracking_ && pitchTracking_->holds[noteOwners_[index].channel])return;
        if(usesSharedMidiPitchBend())midiPitch_.noteOff(pitchChannel(noteOwners_[index].channel),standardMidiKeys_[index]);
        if(defersMpeNoteOffForPedals() && !deferredPedals_.release(1u<<mpeMembers_[index]))return;
        mpeDamper_.release(mpeMembers_[index]);
        id=0;
    }
    void setPitch(std::uint64_t id,double hz) override {
        // A receiver without note tuning ignores pitch updates in-process.
        // Skip the matching worker event so it cannot block a later mode CC.
        if(!id || !supportsLivePitch())return;
        const auto found=std::find(notes_.begin(),notes_.end(),id);
        if(found==notes_.end())return;
        // The worker accepts only frequencies below Nyquist. An MPE bend
        // beyond that limit leaves the held note at its last playable pitch.
        if(std::isfinite(hz) && hz>=rate_/2 && (supportsMpeMasterPitch() || usesSharedMidiPitchBend()))return;
        if(!std::isfinite(hz) || hz<=0 || hz>=rate_/2){fail();return;}
        const auto index=std::size_t(found-notes_.begin());
        if(usesSharedMidiPitchBend()){
            const auto channel=pitchChannel(noteOwners_[index].channel);
            const auto bend=midiPitch_.retune(channel,standardMidiKeys_[index],69+12*std::log2(hz/440));
            if(bend && midiPitch_.needsBend(channel,*bend) && appendNoteEvent({id,3,0,hz,0},noteOwners_[index].channel,index))
                midiPitch_.setBend(channel,*bend);
            return;
        }
        if(budgetsRawMpe()){
            const auto zone=mpeOutputConfiguration();
            if(!zone || std::abs(69+12*std::log2(hz/440)-standardMidiKeys_[index])>zone->bendSemitones ||
               request_->eventCount==request_->events.size())return;
        }
        appendNoteEvent({id,3,0,hz,0},noteOwners_[index].channel,index);
    }
    // Success acknowledges bounded enqueue; unsupported SDK expressions surface as processing errors.
    bool supportsMidiPitchRetarget() const override {return bool(pitchTracking_);}
    PitchRetargetReadiness midiPitchRetargetReadiness(std::uint64_t id,double hz) const override {
        if(!pitchTracking_)return PitchRetargetReadiness::Unsupported;
        const auto slot=std::find(notes_.begin(),notes_.end(),id);
        if(!id || slot==notes_.end() || failed_)return PitchRetargetReadiness::Inactive;
        const auto ratio=hz/pitchTracking_->base[slot-notes_.begin()];
        return hz<rate_*.5 && ratio>=HostPitchDsp::minRatio && ratio<=HostPitchDsp::maxRatio ?
            PitchRetargetReadiness::Ready : PitchRetargetReadiness::Unsupported;
    }
    bool isNoteHeld(std::uint64_t id) const override{return id && !failed_ && std::find(notes_.begin(),notes_.end(),id)!=notes_.end();}
    bool supportsLivePitch() const override{return !failed_ && client_.supportsLivePitch();}
    bool supportsMpeMasterPitch() const override{return !failed_ && client_.supportsMpeMasterPitch();}
    bool reservesMpeDamperMembers() const override{return !failed_ && client_.reservesMpeDamperMembers();}
    bool reservesMpeSostenutoMembers() const override{return !failed_ && client_.reservesMpeSostenutoMembers();}
    bool defersMpeNoteOffForPedals() const override{return !failed_ && client_.defersMpeNoteOffForPedals();}
    bool isMpeNoteOffDeferred(std::uint64_t id) const override {
        if(!id || failed_ || !deferredPedals_.pending)return false;
        const auto found=std::find(notes_.begin(),notes_.end(),id);
        return found!=notes_.end() && (deferredPedals_.pending&(1u<<mpeMembers_[found-notes_.begin()]));
    }
    bool setMpeMasterPitch(double cents) override {
        const bool hostEmulated=defersMpeNoteOffForPedals();
        if(!supportsMpeMasterPitch() || !validMpeMasterPitch(cents,hostEmulated) ||
           request_->eventCount>=request_->events.size())return false;
        if(!append({0,14,0,cents,0}))return false;
        if(hostEmulated)deferredPedalMasterCents_=cents;
        return true;
    }
    bool supportsMpeMasterExpression(bool brightness) const override{return !failed_ && client_.supportsMpeMasterExpression(brightness);}
    bool setMpeMasterExpression(double value,bool brightness) override {
        if(!supportsMpeMasterExpression(brightness) || !std::isfinite(value) || value<0 || value>1 || request_->eventCount>=request_->events.size())return false;
        return append({0,brightness?16u:15u,0,value,0});
    }
    bool supportsPressure() const override{return !failed_ && client_.supportsPressure();}
    bool supportsBrightness() const override{return !failed_ && client_.supportsBrightness();}
    bool supportsNotePan() const override {return !failed_ && client_.supportsNotePan();}
    void setNotePan(std::uint64_t id, double pan) override {
        if (supportsNotePan()) expression(id, (pan + 1.) * .5, worker::notePanEvent);
    }
    bool setPressure(std::uint64_t id,double value) override{return supportsPressure() && expression(id,value,6);}
    bool setBrightness(std::uint64_t id,double value) override{return supportsBrightness() && expression(id,value,7);}
    std::uint32_t midiNoteChannelMask() const override{return client_.midiNoteChannelMask();}
    MidiCCCapabilities midiCCCapabilities() const override{return failed_?MidiCCCapabilities{}:client_.midiCCCapabilities();}
    bool midiSysExTransportSupported() const override{return !failed_ && client_.midiSysExTransportSupported();}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> batch) override {
        if(batch.empty())return true;
        if(!midiSysExTransportSupported() || batch.size()>request_->events.size()-request_->eventCount ||
           !hasRawMpeRoom(batch.size()) || !request_->sysex.canAppend(batch))return false;
        for(const auto &message:batch)worker::appendSysEx(*request_,message);
        addRawMpeEvents(batch.size());
        return true;
    }
    std::optional<MidiParameterMap> midiParameterMap() const override{return mappedMidi_ && client_.midiMetadataValid()?std::optional<MidiParameterMap>(midiControls_.mapping()):std::nullopt;}
    bool supportsMidiParameter(std::uint32_t id) const override{if(!mappedMidi_ || !client_.midiMetadataValid() || id==UINT32_MAX)return false;for(const auto &channel:midiControls_.mapping())for(const auto &entry:channel)if(entry.id==id)return true;return false;}
    bool sendMidiParameterBatch(std::span<const MidiParameterValue> values) override{return enqueueMapped(values);}
    void setMidiControlPreparation(bool enabled) override{if(enabled){control();client_.refreshMidiParameterMap();adoptMidiMap();}midiControls_.preparation(enabled);}
    bool supportsMidiController(unsigned cc) const override{
        return (hostPitch_ && hostPitchGate(cc)) || (mappedMidi_ && client_.midiMetadataValid() && midiControls_.supports(cc));
    }
    bool beginMidiControls(MidiControlAddress address) override{
        if(midiAddressAvailable(address) && midiControls_.begin(address))return true;
        return rejectMappedMidi();
    }
    bool canAcceptMidiContext(MidiControlAddress address) const override {return !mappedMidi_ || midiAddressAvailable(address);}
    bool controlChange(MidiControlAddress address,unsigned cc,unsigned value) override{
        if(!MidiCCMessage{address.channel,cc,value}.validForPlayback()){error_=true;return false;}
        if(hostPitch_ && (hostPitchGate(cc) || !mappedMidi_ || !midiControls_.supports(cc)))
            return sendMidiCC({address.channel,cc,value});
        if(midiAddressAvailable(address)){
            if(cc==123){
                if(midiControls_.change(address,cc,value,[&](auto){return sendMidiCC({address.channel,cc,value});}))return true;
                return rejectMappedMidi();
            }
            if(cc==120 || (cc>=124 && cc<=127)){if(value<=127 && midiCCCapabilities().supports(address.channel,cc) &&
                (midiControls_.preparing() || sendMidiCC({address.channel,cc,value})) && midiControls_.begin(address))return true;}
            else if(midiControls_.change(address,cc,value,[&](auto values){return enqueueMapped(values);}))return true;
        }
        return rejectMappedMidi();
    }
    void endMidiControls(MidiControlAddress address) override{
        if(processingSuspendedForRestart() || !midiControls_.active(address))return;
        if(!midiControls_.end(address,[&](auto values){return enqueueMapped(values);})){
            rejectMappedMidi();
            return;
        }
        for(std::size_t i=0;i<notes_.size();++i)if(notes_[i] && noteOwners_[i]==address)noteOff(notes_[i]);
    }
    void clearMidiControls(bool playbackOnly=false) override{for(unsigned c=0;c<16;++c)if(auto lease=midiControls_.lease(c);lease && (!playbackOnly || lease->context))endMidiControls(*lease);}
    std::vector<std::uint8_t> midiControlState(MidiControlAddress address) const override{
        if(!client_.midiMetadataValid())throw std::runtime_error("Remote MIDI mapping invalidated before context capture");
        return mappedMidi_?midiControls_.capture(address):std::vector<std::uint8_t>{};
    }
    bool restoreMidiControlState(MidiControlAddress address,std::span<const std::uint8_t> bytes) override{
        if(midiAddressAvailable(address) && midiControls_.restore(address,bytes,[&](auto values){return enqueueMapped(values);}))return true;
        return rejectMappedMidi();
    }
    bool noteOnWithMidi(std::uint64_t id,double hz,double velocity,MidiControlAddress address) override{
        return startProjectNote(id,hz,velocity,address,false);
    }
    bool noteOnFixedPitch(std::uint64_t id,double hz,double velocity,MidiControlAddress address) override {
        return startProjectNote(id,hz,velocity,address,!address.channel);
    }
    bool startProjectNote(std::uint64_t id,double hz,double velocity,MidiControlAddress address,bool fixedPitch){
        if(!mappedMidi_)return IInstrument::noteOnWithMidi(id,hz,velocity,address);
        // Note-only clip scopes may coexist until a mapped CC leases the channel.
        // Match the in-process VST3 path: controller changes still check voices.
        if(!client_.midiMetadataValid() || !midiControls_.available(address))return false;
        if(!startChannelNote(id,hz,velocity,address.channel,fixedPitch))return false;
        noteOwners_[std::find(notes_.begin(),notes_.end(),id)-notes_.begin()]=address;return true;
    }
    bool restoreMidiNoteState(std::uint64_t id,bool released,bool sostenuto) override {
        if(pitchTracking_ && isNoteHeld(id)){
            const auto i=std::find(notes_.begin(),notes_.end(),id)-notes_.begin();
            return appendNoteEvent({id,worker::restoreHostGateEvent,0,double(released),double(sostenuto)},
                                   noteOwners_[i].channel,i);
        }
        if(!mappedMidi_ || sostenuto || !isNoteHeld(id))return false;
        if(!released)return true;
        const auto found=std::find(notes_.begin(),notes_.end(),id);
        const auto channel=noteOwners_[found-notes_.begin()].channel;
        if(request_->eventCount==request_->events.size() || !appendNoteEvent({id,2,0,0,0},channel,found-notes_.begin()))return false;
        *found=0;
        return true;
    }
    MidiProgramCapabilities midiProgramCapabilities() const override{return failed_?MidiProgramCapabilities{}:client_.midiProgramCapabilities();}
    bool sendMidiProgramBatch(std::span<const MidiProgramMessage> messages) override {
        if(failed_ || messages.size()>maxMidiCCBatch)return false;
        const auto caps=midiProgramCapabilities();
        const bool scoped=projectMidiSource_ && (privateAllDialects_ || supportsMpeMasterPitch());
        const auto addressed=[&](const MidiProgramMessage &message){return !scoped || message.channel==*projectMidiSource_;};
        std::size_t count=0;
        for(const auto &message:messages){
            if(!message.valid() || !caps.supports(message.channel,message.program))return false;
            count+=addressed(message);
        }
        if(count>request_->events.size()-request_->eventCount || !hasRawMpeRoom(count))return false;
        for(const auto &message:messages)if(addressed(message))
            request_->events[request_->eventCount++]={message.packed(),12,0,0,0};
        addRawMpeEvents(count);
        return true;
    }
    bool sendMidiCC(MidiCCMessage message) override {return sendMidiCCBatch({&message,1});}
    bool takeMidiControlOrderRejection() noexcept override {
        const bool rejected=midiControlOrderRejected_;
        midiControlOrderRejected_=false;
        return rejected;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) override {
        midiControlOrderRejected_=false;
        if(failed_ || messages.size()>maxMidiCCBatch)return false;
        const auto zone=supportsMpeMasterPitch()?mpeOutputConfiguration():std::nullopt;
        const bool scoped=projectMidiSource_ && (zone || privateAllDialects_);
        const auto addressed=[&](const MidiCCMessage &message){return !scoped || message.channel==*projectMidiSource_;};
        const auto capabilities=midiCCCapabilities();
        std::size_t remaining=0;
        for(const auto &message:messages){
            if(!message.validForPlayback() || !capabilities.supports(message.channel,message.controller))return false;
            remaining+=addressed(message);
        }
        // A private CLAP receiver discards foreign controls. Keep the same
        // capacity available for its notes and expressions across the bridge.
        if(remaining>request_->events.size()-request_->eventCount)return false;
        if(!remaining)return true;
        if(mappedMidi_ && pendingNoteChannels_){
            auto pending=pendingNoteChannels_;
            for(const auto &message:messages){
                if(!addressed(message))continue;
                if(message.controller==120)pending&=~(1u<<message.channel);
                else if(message.controller>=123 && pending && !(pitchTracking_ && message.controller==123)){
                    midiControlOrderRejected_=true;
                    return false;
                }
            }
        }
        const bool trackDamper=zone && reservesMpeDamperMembers();
        const bool trackSostenuto=trackDamper && reservesMpeSostenutoMembers();
        const bool budget=budgetsRawMpe();
        const auto ccPlan=budget?std::optional(planMpeMidiCc(messages,*zone,projectMidiSource_,mpeSelector_,mpeDamper_,
                                                             trackDamper,trackSostenuto,activeMpeMembers())):std::nullopt;
        if(ccPlan && !hasRawMpeRoom(ccPlan->eventCount))return false;
        std::size_t sharedCost=0;
        if(usesSharedMidiPitchBend()){
            sharedCost=remaining;
            unsigned ended=0;
            for(const auto &message:messages){
                if(!addressed(message))continue;
                if(message.controller==121)++sharedCost;
                if(message.controller!=120 && message.controller<123)continue;
                const auto channel=pitchChannel(message.channel);
                if(message.controller>=124 && !(ended&(1u<<channel)))
                    for(std::size_t i=0;i<notes_.size();++i)
                        sharedCost+=notes_[i] && pitchChannel(noteOwners_[i].channel)==channel;
                ended|=1u<<channel;
            }
            if(!hasRawMpeRoom(sharedCost))return false;
        }
        std::array<unsigned,maxMidiCCBatch> pedalResets{};
        if(trackDamper){
            auto damper=mpeDamper_;
            for(std::size_t i=0;i<messages.size();++i){
                const auto &message=messages[i];
                if(!addressed(message))continue;
                const auto channel=scoped?zone->manager():message.channel;
                pedalResets[i]=damper.resetPedals(channel,zone->manager(),message.controller,trackSostenuto);
                remaining+=std::popcount(pedalResets[i]);
                damper.control(channel,zone->manager(),message.controller,message.value,trackSostenuto);
            }
            // Explicit pedal releases also keep the worker from expanding CC121 again.
            if(remaining>maxMidiCCBatch || remaining>request_->events.size()-request_->eventCount)return false;
        }
        for(std::size_t i=0;i<messages.size();++i){
            const auto &message=messages[i];
            if(!addressed(message))continue;
            if(pedalResets[i]&MpeDamperMembers::damperUp){
                const MidiCCMessage release{message.channel,64,0};
                request_->events[request_->eventCount++]={release.packed(),9,0,0,0,remaining--};
            }
            if(pedalResets[i]&MpeDamperMembers::sostenutoUp){
                const MidiCCMessage release{message.channel,66,0};
                request_->events[request_->eventCount++]={release.packed(),9,0,0,0,remaining--};
            }
            request_->events[request_->eventCount++]={message.packed(),9,0,0,0,remaining--};
            if(pitchTracking_){
                auto &holds=pitchTracking_->holds[message.channel];
                if(message.controller==121)holds=0;
                if(message.controller==64 || message.controller==66){
                    const unsigned bit=message.controller==64?1:2;
                    holds=message.value>=64 ? (holds|bit) : (holds&~bit);
                }
            }
            // VST3 All Sound Off removes queued note events for this channel.
            // Keep the host's preflight in sync for the next submitted batch.
            if(message.controller==120)pendingNoteChannels_&=~(1u<<message.channel);
        }
        if(ccPlan){
            mpeSelector_=ccPlan->selector;
            addRawMpeEvents(ccPlan->eventCount);
        }else if(mpeOutputConfiguration()){
            const auto manager=zone?zone->manager():0;
            for(const auto &message:messages)
                if(addressed(message) && (scoped || message.channel==manager))mpeSelector_.observe(message.controller,message.value);
        }
        addRawMpeEvents(sharedCost);
        if(zone && defersMpeNoteOffForPedals()){
            unsigned active=0;
            for(std::size_t i=0;i<notes_.size();++i)if(notes_[i])active|=1u<<mpeMembers_[i];
            for(const auto &message:messages){
                if(!addressed(message))continue;
                const auto changed=deferredPedals_.control(scoped?zone->manager():message.channel,
                    zone->manager(),message.controller,message.value,active);
                active&=~(changed.release|changed.choke);
            }
            for(std::size_t i=0;i<notes_.size();++i)
                if(notes_[i] && !(active&(1u<<mpeMembers_[i])))notes_[i]=0;
            return true;
        }
        for(const auto &message:messages){
            if(!addressed(message))continue;
            if(usesSharedMidiPitchBend()){
                const auto channel=pitchChannel(message.channel);
                midiPitch_.control(channel,message.controller,message.value);
                if(message.controller==121)
                    if(const auto bend=midiPitch_.bendAfterControllerReset())midiPitch_.setBend(channel,*bend);
            }
            if(trackDamper){
                unsigned active=0;
                if(trackSostenuto && message.controller==66 && message.value>=64)
                    for(std::size_t i=0;i<notes_.size();++i)if(notes_[i])active|=1u<<mpeMembers_[i];
                mpeDamper_.control(scoped?zone->manager():message.channel,zone->manager(),
                                  message.controller,message.value,trackSostenuto,active);
            }
            if(message.controller!=120 && message.controller<123)continue;
            if(pitchTracking_ && message.controller==123 && pitchTracking_->holds[message.channel])continue;
            const bool wholeZone=zone && (scoped || message.channel==zone->manager());
            for(std::size_t i=0;i<notes_.size();++i){
                const auto channel=zone?mpeMembers_[i]:noteOwners_[i].channel;
                if(notes_[i] && (wholeZone || channel==message.channel)){
                    if(message.controller>=123)mpeDamper_.release(channel);
                    notes_[i]=0;
                }
            }
        }
        return true;
    }
    bool expression(std::uint64_t id,double value,std::uint32_t type){
        if(!id || !std::isfinite(value) || value<0 || value>1)return false;
        if(budgetsRawMpe() && request_->eventCount==request_->events.size())return false;
        const auto found=std::find(notes_.begin(),notes_.end(),id);
        return found!=notes_.end() && appendNoteEvent({id,type,0,value,0},noteOwners_[found-notes_.begin()].channel,found-notes_.begin());
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override{
        for(std::size_t i=0;i<notes_.size();++i)if(notes_[i] && notes_[i]<=throughId)releaseNote(i);
    }
    void silence() override{
        if(pitchTracking_)pitchTracking_->holds={};
        notes_.fill(0);midiPitch_.reset();mpeDamper_={};vst2Members_={};deferredPedals_={};deferredPedalMasterCents_=0;clearPendingEvents();
        append({0,4,0,0,0});
    }
    std::size_t logicalVoices() const override{return std::count_if(notes_.begin(),notes_.end(),[](auto id){return id!=0;});}
    void setAudioInput(const float *input) override{setAudioInputBus(0,input);}
    std::size_t inputBusCount() const override{return client_.inputBusInfo().size();}
    std::vector<PluginInputBus> inputBusInfo() const override{return client_.portInfoWithNames(true);}
    bool setAudioInputBus(std::size_t bus,const float *input) override{
        if(bus>=inputBusCount())return false;inputSources_[bus]=input;return true;
    }
    void setTransport(double bpm,double beat,int numerator,int denominator,bool playing,bool looping,double begin,double end) override{
        auto &w=*request_;w.bpm=bpm;w.beat=beat;w.numerator=static_cast<std::uint32_t>(numerator);w.denominator=static_cast<std::uint32_t>(denominator);w.playing=playing;w.looping=looping;w.loopBegin=begin;w.loopEnd=end;
    }
    void setTempoIncrement(double increment) override{request_->tempoIncrement=increment;}
    void setEventProjectFrame(std::int64_t frame) override{request_->projectFrame=std::max(std::int64_t(0),frame);}
    void setTransportSamplePosition(std::optional<std::int64_t> frame) override{request_->transportSample=frame.value_or(worker::unsetTransportSample);}
    void setTransportLoopOffset(std::uint64_t offset) override{transportLoopOffset_=offset;}
    void render(float *out,int frames) override{
        const auto loopOffset=std::exchange(transportLoopOffset_,0);
        if(!out || frames<=0)return;
        std::fill_n(out,std::size_t(frames)*2,0.f);
        if(failed_)return;if(frames>256){fail(Failure::Block);return;}
        if(immediateOffline() && client_.restartPending()){
            // The old worker cannot process another request. Advance only the
            // host delay lines containing the last successful reply.
            offlineRestartPrefix_=takeRestartAudio(out,unsigned(frames));
            offlineFrames_=unsigned(frames);
            for(std::size_t bus=0;bus<outputBusCount();++bus)
                std::fill(offlineBuses_[bus].begin()+2*offlineRestartPrefix_,
                          offlineBuses_[bus].begin()+2*frames,0.f);
            inputSources_.fill(nullptr);
            clearPendingEvents();
            return;
        }
        processedAudio_=true;
        drainControls();if(failed_)return;
        auto &w=*request_;w.frames=static_cast<std::uint32_t>(frames);
        struct ClearTransportSample {std::int64_t &value;~ClearTransportSample(){value=worker::unsetTransportSample;}} clear{w.transportSample};
        if(inputSources_[0])std::copy_n(inputSources_[0],frames*2,w.input.begin());else std::fill_n(w.input.begin(),frames*2,0.f);
        for(std::size_t bus=1;bus<inputBusCount();++bus){auto &target=w.auxiliaryInputs[bus-1];if(inputSources_[bus])std::copy_n(inputSources_[bus],frames*2,target.begin());else std::fill_n(target.begin(),frames*2,0.f);}
        inputSources_.fill(nullptr);
        if(immediateOffline()){
            offlineFrames_=0;if(!client_.submit(w)){fail();return;}
            std::uint32_t voices=0;
            // Offline rendering owns the client and may wait. Reuse the bounded
            // response event instead of a fixed sleep after every small block.
            for(;;){const auto result=client_.wait(out,voices,5);if(result==PluginWorkerAudioClient::Result::Ready)break;if(result==PluginWorkerAudioClient::Result::Failed){fail();return;}}
            for(std::size_t bus=0;bus<outputBusCount();++bus){if(!client_.copyOutputBus(bus,offlineBuses_[bus].data(),frames)){std::fill_n(out,frames*2,0.f);fail();return;}offlineDelays_[bus+1].process(offlineBuses_[bus].data(),frames);}
            offlineDelays_[0].process(out,frames);offlineFrames_=frames;
            if(client_.restartPending() && !offlineRestartRemaining_)
                offlineRestartRemaining_=pipeline_.latencyFrames()+client_.renderedFrames();
            offlineRestartPrefix_=offlineRestartRemaining_?std::min(unsigned(frames),*offlineRestartRemaining_):unsigned(frames);
            if(offlineRestartRemaining_)*offlineRestartRemaining_-=offlineRestartPrefix_;
        }else if(offline_ || preparing_){
            if(!pipeline_.processPreparing(w,out,preparationCancel_,5000, !offline_ && replayAhead_,loopOffset))fail();
        }else if(!pipeline_.process(w,out,loopOffset))fail();
        if(pitchTracking_ && !failed_)acknowledgePitchVoices();
        clearPendingEvents();
    }
    // Audio-thread lifecycle hook is intentionally nonblocking; owner-thread controls drain later.
    void stopProcessing() override{}
    void settleStoppedAudio() {control();}
    void discardStoppedAudio() noexcept {
        pipeline_.discardStoppedOutput();
        // CLAP inserts can hold modulated delay or feedback beyond their
        // declared latency. Deliver reset on the worker's audio thread, just
        // like an instrument panic, without displacing queued parameter edits.
        if(clap_ && !offline_ && processedAudio_ && inputBusCount()){
            auto &first=request_->events.front();
            if(!request_->eventCount)append({0,4,0,0,0});
            else if(first.type==5 || first.type==8)first.velocity=worker::resetBeforeParameter;
        }
        if(request_->eventCount && request_->events[0].type==4)
            request_->events[0].serial=worker::stoppedTransportPanic;
        if(offline_)for(auto &delay:offlineDelays_)delay.reset();
    }
    unsigned restartRenderPrefix() const noexcept override {
        return failed_?0:immediateOffline()?offlineRestartPrefix_:pipeline_.lastRenderPrefix();
    }
    unsigned takeRestartAudio(float *output,unsigned frames) noexcept override {
        if(failed_ || frames>256)return 0;
        if(!immediateOffline())return pipeline_.takeRestartAudio(output,frames);
        // A GUI control can request a restart between render replies. In
        // that case the bridge contains only previously completed PCM.
        if(!offlineRestartRemaining_ && processedAudio_ && client_.restartPending())
            offlineRestartRemaining_=pipeline_.latencyFrames();
        const auto valid=std::min(frames,offlineRestartRemaining_.value_or(0));
        offlineFrames_=valid;
        if(!valid)return 0;
        *offlineRestartRemaining_-=valid;
        std::fill_n(output,2*valid,0.f);
        offlineDelays_[0].process(output,int(valid));
        for(std::size_t bus=0;bus<outputBusCount();++bus){
            auto &samples=offlineBuses_[bus];
            std::fill_n(samples.data(),2*valid,0.f);
            offlineDelays_[bus+1].process(samples.data(),int(valid));
        }
        return valid;
    }
    bool takeProcessingError() override{return error_.exchange(false);}
    const char *processingErrorReason() const override {
        switch(failure_.load(std::memory_order_acquire)){
            case Failure::Exit:return "Isolated plugin process exited. Playback stopped.";
            case Failure::Deadline:return "Isolated plugin missed its audio deadline. Playback stopped.";
            case Failure::Timeout:return "Isolated plugin timed out. Playback stopped.";
            case Failure::Transport:return "Isolated plugin transport failed. Playback stopped.";
            case Failure::Plugin:return "Isolated plugin reported a processing error. Playback stopped.";
            case Failure::Events:return "Isolated plugin event queue overflowed. Playback stopped.";
            case Failure::Block:return "Isolated plugin block exceeds supported limits. Playback stopped.";
            case Failure::Drain:return "Isolated plugin control drain timed out. Playback stopped.";
            default:return "Isolated plugin processing failed. Playback stopped.";
        }
    }
    std::vector<PluginParameter> parameters() override{control();return client_.parameters();}
    std::vector<PluginParameter> projectParameters() override{
        auto list=parameters();auto replace=[&](std::uint32_t id,double value){auto it=std::find_if(list.begin(),list.end(),[&](const auto &p){return p.id==id;});if(it==list.end())list.push_back({id,{},value});else it->value=value;};
        if(mappedMidi_)midiControls_.projectBaseline([&](const auto &entry){
            const auto edit=std::ranges::find(projectEdits_,entry.id,&PluginParameter::id);
            replace(entry.id,edit==projectEdits_.end()?entry.value:edit->value);
        });
        for(const auto &entry:client_.pendingParameterValues())replace(entry.id,entry.value);
        return list;
    }
    void setParameter(std::uint32_t id,double value) override {
        if(applyProjectParameter(id,value))guiDirty_.store(true);
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double value) override{
        if(obsoleteMappedParameter(id))throw std::runtime_error("Remote MIDI parameter mapping requires stopped refresh");
        control();
        const auto accepted=client_.setParameter(id,value);
        rememberProjectEdit(id,accepted);
        return accepted;
    }
    std::vector<std::uint8_t> saveState() override{
        control();const auto snapshot=client_.saveProjectState();constexpr std::string_view prefix="cwv-plugin-state:";
        if(!snapshot.starts_with(prefix))throw std::runtime_error("Remote snapshot format invalid");
        const auto json=nlohmann::json::parse(snapshot.substr(prefix.size()));return decodePluginState(json.at("native").get<std::string>());
    }
    void loadState(const std::vector<std::uint8_t> &state) override{control(true);notes_.fill(0);midiPitch_.reset();mpeDamper_={};vst2Members_={};deferredPedals_={};mpeSelector_={};deferredPedalMasterCents_=0;for(auto &delay:offlineDelays_)delay.reset();offlineBuses_={};offlineFrames_=offlineRestartPrefix_=0;offlineRestartRemaining_.reset();
        const auto native=encodePluginState(state);
        auto snapshot=pitchAdjustment_==PluginPitchAdjustment{}?native:pluginStateWithPitchAdjustment(native,pitchAdjustment_);
        client_.loadProjectState(pluginStateWithHostPitch(snapshot,hostPitch_));
        adoptMidiMap();
    }
    bool snapshotOwner() const noexcept {return std::this_thread::get_id()==owner_;}
    bool beginSuspendedState(std::optional<std::chrono::steady_clock::time_point> deadline={},bool discard=false){
        if(!snapshotOwner())throw std::runtime_error("Remote control requires owner thread");
        // Keep unsent events for the first resumed audio block. A dummy
        // render here would advance the plugin delay without the bridge.
        // Explicit UI edits are already stored in the project parameter
        // overlay and reapplied when the snapshot is restored.
        using Status=PluginRenderPipeline::DrainStatus;
        const auto result=deadline?pipeline_.pollSnapshotDrain(*deadline):
            (pipeline_.drainForSnapshot()?Status::Ready:Status::Failed);
        if(result==Status::Pending)return false;
        if(result==Status::Failed){fail();throw std::runtime_error("Remote plugin snapshot drain failed");}
        if(!discard)client_.beginProjectStateCapture(false);
        return true;
    }
    std::string captureSuspendedProjectState(){
        beginSuspendedState();
        return projectSnapshot(client_.finishProjectStateCapture());
    }
    std::optional<std::string> pollSuspendedState(bool discard,bool wait=false){
        auto state=client_.pollProjectStateCapture(wait);
        if(discard || !state)return state;
        return projectSnapshot(std::move(*state));
    }
    std::string captureRestartState(bool preserveBridge,bool activateLatency){
        // The worker snapshot pairs native state with the plugin's own project
        // parameters. Pending GUI mirrors can predate a plugin's restart edits.
        if(preserveBridge)waitForRestartState();
        else control();
        return projectSnapshot(client_.saveProjectState(true,activateLatency));
    }
    void beginRestartStateCapture(){
        waitForRestartState();
        client_.beginProjectStateCapture(true);
    }
    std::string finishStateCapture(){
        return projectSnapshot(client_.finishProjectStateCapture());
    }
private:
    void waitForRestartState(){
        // Offline processing has no outstanding RPC after its render call.
        // Its delay lines still belong to the render owner.
        if(!offline_ && !pipeline_.waitForRestartSnapshot())
            throw std::runtime_error("Remote restart snapshot drain failed");
    }
    std::string projectSnapshot(std::string snapshot){
        const auto pending=client_.pendingParameterValues();
        if(!mappedMidi_ && pending.empty())return snapshot;

        // Mapped playback CC is translated by this host before sending it to
        // the worker. Only those performed IDs need the host project baseline.
        std::unordered_map<std::uint32_t,double> baseline;
        midiControls_.projectBaseline([&](const auto &entry){baseline.insert_or_assign(entry.id,entry.value);});
        // After acknowledgment, the worker knows the actual value (including
        // stepped controls and delayed VST2 writes). Only performed MIDI needs
        // an authoring override. The unacknowledged queue is handled below.
        for(const auto &entry:projectEdits_){
            if(auto found=baseline.find(entry.id);found!=baseline.end())found->second=entry.value;
        }

        if(baseline.empty() && pending.empty())return snapshot;
        constexpr std::string_view prefix="cwv-plugin-state:";
        if(!snapshot.starts_with(prefix))throw std::runtime_error("Remote snapshot format invalid");
        auto saved=nlohmann::json::parse(std::string_view(snapshot).substr(prefix.size()));
        for(auto &parameter:saved.at("parameters")){
            const auto id=parameter.at("id").get<std::uint32_t>();
            if(const auto found=baseline.find(id);found!=baseline.end())parameter["value"]=found->second;
            if(const auto edit=std::find_if(pending.begin(),pending.end(),[id](const auto &entry){return entry.id==id;});
               edit!=pending.end()){
                parameter["value"]=edit->value;
                parameter["pending"]=true;
            }
        }
        return std::string(prefix)+saved.dump();
    }
};
}
std::string captureRestartingPluginState(IInstrument &source,bool preserveBridge,bool activateLatency){
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source))return remote->captureRestartState(preserveBridge,activateLatency);
    return capturePluginRestartState(source,activateLatency);
}
std::uint32_t remoteBridgeLatency(const IInstrument &source) noexcept{
    const auto *remote=dynamic_cast<const RemoteInstrument *>(&source);
    return remote?remote->bridgeLatency():0u;
}
bool remoteEditorVisible(const IInstrument &source) noexcept{
    const auto *remote=dynamic_cast<const RemoteInstrument *>(&source);
    return remote && remote->editorVisible();
}
void closeLegacyEditorBeforeAudioStops(IInstrument &source){
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source))remote->closeLegacyEditorBeforeStopping();
}
bool hideStoppedRemoteEditor(IInstrument &source){
    auto *remote=dynamic_cast<RemoteInstrument *>(&source);
    if(!remote)return false;
    remote->hideForSnapshot();
    return true;
}
void discardStoppedRemoteAudio(IInstrument &source) noexcept {
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source))remote->discardStoppedAudio();
}
void settleStoppedRemoteAudio(IInstrument &source) {
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source))remote->settleStoppedAudio();
}
void captureRestartingPluginStates(std::span<RestartStateCapture> captures){
    std::vector<RemoteInstrument *> pending(captures.size());
    for(std::size_t i=0;i<captures.size();++i){
        auto &capture=captures[i];
        capture.state.reset();
        try{
            if(auto *remote=dynamic_cast<RemoteInstrument *>(capture.source)){
                remote->beginRestartStateCapture();
                pending[i]=remote;
            }else if(capture.source)capture.state=capturePluginRestartState(*capture.source,false);
        }catch(const std::exception &){ /* This source can recover separately. */ }
    }
    for(std::size_t i=0;i<captures.size();++i)if(auto *remote=pending[i]){
        try{captures[i].state=remote->finishStateCapture();}
        catch(const std::exception &){ /* Take the remaining replies even if one failed. */ }
    }
}
std::string captureSuspendedProjectPluginState(IInstrument &source,bool *capturedDirty){
    // Native bytes, parameter values and acknowledgment belong to one SDK
    // turn. A later edit can arrive while the next receiver is still saving.
    bool dirty=false;
    auto state=invokePluginControl(source,[&]{
        auto *remote=dynamic_cast<RemoteInstrument *>(&source);
        auto snapshot=remote?remote->captureSuspendedProjectState():capturePluginState(source);
        if(capturedDirty)dirty=source.takeStateDirty();
        return snapshot;
    });
    if(capturedDirty && dirty)*capturedDirty=true;
    return state;
}
StoppedGraphCapture::~StoppedGraphCapture(){
    // An aborted transaction must not leave outstanding commands on a receiver
    // which will be restored to the audio thread.
    for(auto &entry:entries_){
#ifdef _WIN64
        if(entry.native.valid())DirectPluginThread::waitForSnapshot(entry.native);
#endif
        // A draining bridge still owns its ordinary render queue. Only a
        // submitted control request must be collected before releasing it.
        if(entry.remote!=RemoteStage::Saving)continue;
        try{static_cast<RemoteInstrument *>(entry.source)->pollSuspendedState(true,true);}
        catch(...){}
    }
}
void StoppedGraphCapture::add(IInstrument &source){
    if(std::ranges::find(entries_,&source,&Entry::source)!=entries_.end())return;
    auto &entry=entries_.emplace_back();
    entry.source=&source;
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source)){
        entry.remote=RemoteStage::Finished;
        entry.deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        entry.remote=remote->beginSuspendedState(entry.deadline)?RemoteStage::Saving:RemoteStage::Draining;
    }
}
bool StoppedGraphCapture::pollRemote(Entry &entry,bool discard){
    auto *remote=static_cast<RemoteInstrument *>(entry.source);
    if(!remote->snapshotOwner())throw std::runtime_error("Remote control requires owner thread");
    if(entry.remote==RemoteStage::Finished)throw std::logic_error("Remote snapshot already abandoned");
    try{
        if(entry.remote==RemoteStage::Draining){
            if(!remote->beginSuspendedState(entry.deadline,discard))return false;
            if(discard){entry.remote=RemoteStage::Finished;return true;}
            entry.remote=RemoteStage::Saving;
        }
        auto state=remote->pollSuspendedState(discard);
        if(!state)return false;
        entry.remote=RemoteStage::Finished;
        if(!discard)entry.state=std::move(state);
        return true;
    }catch(...){
        entry.remote=RemoteStage::Finished;
        throw;
    }
}
bool StoppedGraphCapture::poll(){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
    for(auto &entry:entries_){
        if(entry.state)continue;
        if(entry.remote!=RemoteStage::Local){
            if(!pollRemote(entry,false)){
                if(std::chrono::steady_clock::now()>=deadline)break;
                continue;
            }
        }
#ifdef _WIN64
        else if(auto *thread=directPluginOwner(*entry.source)){
            if(!entry.native.valid())
                entry.native=thread->submit([source=entry.source]{return capturePluginState(*source);});
            if(entry.native.wait_for(std::chrono::seconds(0))!=std::future_status::ready)continue;
            entry.state=entry.native.get();
        }
#endif
        else{
            // Direct plugins can require the host main thread. Yield between
            // expensive calls instead of accumulating their costs in one frame.
            entry.state=capturePluginState(*entry.source);
        }
        ++completed_;
        if(std::chrono::steady_clock::now()>=deadline)break;
    }
    return completed_==entries_.size();
}
bool StoppedGraphCapture::drain() noexcept {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
    bool idle=true;
    for(auto &entry:entries_){
#ifdef _WIN64
        if(entry.native.valid() && entry.native.wait_for(std::chrono::seconds(0))!=std::future_status::ready)
            idle=false;
#endif
        if(entry.remote==RemoteStage::Local || entry.remote==RemoteStage::Finished)continue;
        // Retire queued renders without starting getState. If it was already
        // submitted, consume its reply before permitting another control call.
        try{if(!pollRemote(entry,true))idle=false;}
        catch(...){if(entry.remote!=RemoteStage::Finished)idle=false;}
        if(std::chrono::steady_clock::now()>=deadline)return false;
    }
    return idle;
}
std::string StoppedGraphCapture::take(IInstrument &source){
    auto entry=std::ranges::find(entries_,&source,&Entry::source);
    if(entry==entries_.end() || !entry->state)throw std::logic_error("Plugin snapshot not ready");
    return std::move(*entry->state);
}
std::optional<std::uint32_t> isolatedSchedulingFlags(const IInstrument &source){if(const auto *remote=dynamic_cast<const RemoteInstrument *>(&source))return remote->schedulingFlags();return {};}
std::optional<IsolatedDiagnostics> isolatedDiagnostics(const IInstrument &source){if(const auto *remote=dynamic_cast<const RemoteInstrument *>(&source))return remote->diagnostics();return {};}
std::optional<std::uint64_t> isolatedRestartTransportCut(const IInstrument &source) noexcept {
    if(const auto *remote=dynamic_cast<const RemoteInstrument *>(&source))return remote->restartTransportCut();
    return {};
}
IsolatedStartupTiming isolatedStartupTiming(const IInstrument &source) noexcept {
    const auto *remote=dynamic_cast<const RemoteInstrument *>(&source);
    return remote?remote->startupTiming():IsolatedStartupTiming{};
}
bool confirmRemoteReplayControls(IInstrument &source,std::chrono::steady_clock::time_point deadline){
    auto *remote=dynamic_cast<RemoteInstrument *>(&source);
    return !remote || remote->confirmReplayControls(deadline);
}
void allowDeferredIsolatedClapRestart(IInstrument &source){
    if(auto *remote=dynamic_cast<RemoteInstrument *>(&source))remote->allowDeferredClapRestart();
}
bool canRenderDeferredIsolatedClapRestart(const IInstrument &source) noexcept{
    const auto *remote=dynamic_cast<const RemoteInstrument *>(&source);
    return remote && remote->canRenderDeferredClapRestart();
}
std::unique_ptr<IInstrument> makeRemotePlugin(const std::filesystem::path &exe,const std::filesystem::path &plugin,double rate,int index,
                                              const std::string &state,std::uint32_t bridgeFrames,
                                              PluginWorkerAudioClient::Standby *standby,PluginRenderStandby *renderStandby){
    return std::make_unique<RemoteInstrument>(exe,plugin,rate,index,bridgeFrames,state,standby,renderStandby);
}
void probePluginSidechain(const std::filesystem::path &exe,const std::filesystem::path &plugin,const std::filesystem::path &output){
    auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
    std::filesystem::create_directories(output);nlohmann::json report={{"rate",48000},{"frames",8192},{"cases",nlohmann::json::array()}};
    auto document=demoDocument();document.patterns[0].notes.clear();
    auto metadata=makePlugin(plugin,48000,0,{});const auto inputs=metadata->inputBusInfo();
    check(inputs.size()==2,"Sidechain calibration requires two inputs");
    const PluginInputRoute auxiliary{inputs[1].stableId?inputs[1].id:1u,2,inputs[1].stableId};metadata.reset();
    auto &first=document.channels[0];first.kind=plugin.extension()==".clap"?"clap":"vst3";first.asset=pathToUtf8(plugin);first.mixer=1;
    auto second=first;second.id="sidechain-source";second.mixer=2;document.channels.push_back(second);document.mixer[2].gain=0;
    for(const auto &channel:document.channels){Note note;note.id=newId();note.channelId=channel.id;note.start=Beat(0);note.duration=Beat(4);note.pitch={PitchBinding::AbsoluteHz,440,{}};note.velocity=.8;document.patterns[0].notes.push_back(note);}
    for(unsigned profile=0;profile<3;++profile)for(unsigned graph=0;graph<4;++graph){
        if(profile==2 && graph!=1)continue;const bool isolated=profile!=0,offline=profile!=2;
        const unsigned targetBus=graph<2?1:0,slot=graph==1 || graph==3?1:0;
        const unsigned stages=graph==0?1:2;const unsigned expected=(stages+1)*(isolated?576u:64u);const double ratio=graph==0?3:5;
        auto render=[&](bool routed){
            auto take=document;
            if(graph==0 || graph==1)for(unsigned i=0;i<=slot;++i)take.mixer[1].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});
            else{if(graph==2)take.mixer[1].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});for(unsigned i=0;i<=slot;++i)take.mixer[0].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});}
            if(routed)take.mixer[targetBus].effects[slot].inputRoutes={auxiliary};
            auto engine=std::make_unique<AudioEngine>();engine->prepare(take,exe.parent_path(),48000,offline,isolated?exe:std::filesystem::path{});
            check(engine->latencyFrames()==expected,"Sidechain changed graph compensation budget");
            std::vector<float> audio(8192*2);
            for(unsigned block=0;block<32;++block){
                if(block==16){take.mixer[2].muted=true;engine->updateMix(take);}
                if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                engine->process(audio.data()+block*512,256);
                check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest(),"Sidechain graph processing failed");
            }
            engine->stopProcessing();return audio;
        };
        const auto baseline=render(false),routed=render(true);unsigned onset=8192;double error=0,mutedError=0,peak=0;
        for(unsigned i=0;i<routed.size();++i){check(std::isfinite(routed[i]) && std::isfinite(baseline[i]),"Sidechain nonfinite audio");if(i<8192)error=std::max(error,std::abs(double(routed[i])-ratio*baseline[i]));if(i/2>4096+expected+256)mutedError=std::max(mutedError,std::abs(double(routed[i])-baseline[i]));if(std::abs(routed[i])>1e-7)onset=std::min(onset,i/2);peak=std::max(peak,std::abs(double(routed[i])));}
        nlohmann::json row={{"isolated",isolated},{"offline",offline},{"graph",graph},{"latencyFrames",expected},{"firstAudible",onset},{"ratioBeforeSourceMute",ratio},{"alignmentError",error},{"sourceMuteError",mutedError},{"peak",peak}};report["cases"].push_back(row);std::ofstream(output/"sidechain.json")<<report.dump(2);std::cout<<row.dump()<<std::endl;
        check(onset==expected+1 && peak>1e-5 && error<=1e-6 && mutedError<=1e-6,"Auxiliary source, compensation, pre-fader or mute behavior incorrect");
    }

    // Exercise the real plan queue with held voices, rather than calling a
    // private route setter. Compare every sample against an independent static
    // graph and the fixture's documented linear input response.
    for(bool isolated:{false,true})for(bool sidechain:{false,true}){
        auto take=document;
        std::vector<PluginOutputBus> outputPorts;
        if(sidechain){
            take.mixer[1].effects={{newId(),pathToUtf8(plugin),{},0,true},{newId(),pathToUtf8(plugin),{},0,true}};
            take.mixer[1].effects[1].inputRoutes={auxiliary};
        }else{
            auto metadata=makePlugin(plugin,48000,0,{});
            take.channels[0].pluginOutputRoutes.assign(metadata->outputBusCount(),1);
            if(plugin.extension()==".clap"){
                outputPorts=metadata->outputBusInfo();
                auto &channel=take.channels[0];
                check(!outputPorts.empty() && outputPorts.size()<32,"Missing CLAP stable output fixture");
                auto missing=UINT32_MAX-1;
                for(const auto &port:outputPorts){
                    check(port.stableId,"CLAP fixture output has no stable ID");
                    channel.pluginOutputIds.push_back(port.id);
                }
                while(std::find(channel.pluginOutputIds.begin(),channel.pluginOutputIds.end(),missing)!=channel.pluginOutputIds.end())--missing;
                channel.pluginOutputIds.push_back(missing);
                channel.pluginOutputRoutes.push_back(-1);
            }
        }
        auto changed=take;
        if(sidechain)changed.mixer[1].effects[1].inputRoutes[0].source=3;
        else{
            changed.mixer[3].gain=0;take.mixer[3].gain=0;
            if(!outputPorts.empty())changed.channels[0]=reconcileOutputPorts(take.channels[0],outputPorts,true);
            std::fill(changed.channels[0].pluginOutputRoutes.begin(),changed.channels[0].pluginOutputRoutes.end(),3);
        }
        auto removed=take;
        if(sidechain)removed.mixer[1].effects[1].inputRoutes.clear();else std::fill(removed.channels[0].pluginOutputRoutes.begin(),removed.channels[0].pluginOutputRoutes.end(),-1);
        auto remapped=removed;
        if(!outputPorts.empty()){
            // Leave all destinations unchanged, but make the saved IDs absent
            // so the same transition must silence every connected output.
            remapped=take;
            auto unused=remapped.channels[0].pluginOutputIds.back()-1;
            for(std::size_t i=0;i<outputPorts.size();++i){
                while(std::any_of(outputPorts.begin(),outputPorts.end(),[&](const auto &port){return port.id==unused;}))--unused;
                remapped.channels[0].pluginOutputIds[i]=unused--;
            }
        }
        auto referenceDocument=sidechain?changed:take;
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        const auto worker=isolated?exe:std::filesystem::path{};
        engine->prepare(take,exe.parent_path(),48000,true,worker);reference->prepare(referenceDocument,exe.parent_path(),48000,true,worker);
        auto *source=engine->instrument(0);auto *effect=sidechain?engine->effect(1,1):nullptr;
        const auto generation=engine->playbackGeneration(),latency=std::uint64_t(engine->latencyFrames());
        check(compatiblePlaybackDocuments(take,changed),"Existing route destination edit rejected as graph replacement");
        auto topology=changed;
        if(sidechain)topology.mixer[1].effects[1].enabled=false;
        else{topology.channels[0].pluginOutputRoutes.clear();topology.channels[0].pluginOutputIds.clear();}
        check(compatiblePlaybackDocuments(take,topology)!=sidechain,"Unexpected compatibility for route mode or effect removal");
        constexpr unsigned blocks[]={1,17,64,7,256};
        std::array<float,512> actual{},expected{};unsigned frame=0,block=0;double error=0;
        const unsigned downstream=sidechain?2u*(isolated?576u:64u):0;
        while(frame<24576){
            if(frame==4096)check(engine->queuePlaybackUpdate(take,changed),"Live route edit could not be queued");
            if(frame==8192)check(engine->queuePlaybackUpdate(changed,take),"Live route undo could not be queued");
            if(frame==12288)check(engine->queuePlaybackUpdate(take,removed),"Live send removal could not be queued");
            if(frame==16384)check(engine->queuePlaybackUpdate(removed,sidechain?take:topology),"Live route restoration could not be queued");
            if(frame==20480)check(engine->queuePlaybackUpdate(sidechain?take:topology,remapped),"Live send removal or ID-only edit could not be queued");
            unsigned count=std::min(blocks[block++%5],24576-frame);
            for(unsigned boundary:{4096u,8192u,12288u,16384u,20480u})if(frame<boundary)count=std::min(count,boundary-frame);
            engine->process(actual.data(),count);reference->process(expected.data(),count);
            engine->mainThreadTick();reference->mainThreadTick();
            check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest(),"Live route update failed DSP or requested restart");
            check(engine->instrument(0)==source && (!sidechain || engine->effect(1,1)==effect) && engine->playbackGeneration()==generation && engine->latencyFrames()==latency,"Live routing replaced DSP or changed its clock/PDC");
            for(unsigned i=0;i<count;++i){
                const auto at=frame+i;
                double changedWeight=0;
                if(at>=4096+downstream)changedWeight=std::min(1.,double(at-(4096+downstream)+1)/64);
                if(at>=8192+downstream)changedWeight=1-std::min(1.,double(at-(8192+downstream)+1)/64);
                if(at>=12288+downstream)changedWeight=std::min(1.,double(at-(12288+downstream)+1)/64);
                if(at>=16384+downstream)changedWeight=1-std::min(1.,double(at-(16384+downstream)+1)/64);
                if(at>=20480+downstream)changedWeight=std::min(1.,double(at-(20480+downstream)+1)/64);
                const double factor=sidechain?5-4*changedWeight:1-changedWeight;
                for(unsigned side=0;side<2;++side){const auto n=2*i+side;check(std::isfinite(actual[n]),"Nonfinite live routing output");error=std::max(error,std::abs(double(actual[n])-factor*expected[n]));}
            }
            frame+=count;
        }
        engine->stopProcessing();reference->stopProcessing();
        check(!engine->playbackUpdatePending(),"Live routing transition or retirement remained stuck");
        nlohmann::json row={{"liveRoute",sidechain?"auxiliary-source":"output-destination"},{"stableOutputMap",!outputPorts.empty()},
            {"isolated",isolated},{"samples",49152},{"maxError",error},{"latencyFrames",latency}};
        report["cases"].push_back(row);std::ofstream(output/"sidechain.json")<<report.dump(2);std::cout<<row.dump()<<std::endl;
        check(error<=3e-6,"Live route fade, held-state continuity or delay alignment differs from independent PCM expectation");
    }

    std::cout<<"PASS plugin sidechain: pre-FX/pre-fader sends, source mute, insert/master upstream compensation\n";
}
void probeRemoteInputs(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool stateChange){
    auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
    if(stateChange){
        auto original=makePlugin(plugin,48000,0,{});check(original->inputBusCount()==2,"Input state fixture missing initial ports");
        const auto before=original->saveState();const bool vst3=plugin.extension()==".vst3";
        if(vst3){
            // This calibration module exposes its alternate setup only through
            // native state, independent of the host parameter machinery.
            auto alternate=before;check(alternate.size()==12 && alternate[0]==8 && alternate[8]==0,"Unexpected VST3 calibration state");
            alternate[8]=1;original->loadState(alternate);
            check(original->inputBusCount()==0 && original->outputBusCount()==2 && original->latencyFrames()==128,"Native VST3 state layout not rescanned");
        }else original->setParameter(0,.25);
        const auto state=capturePluginState(*original);
        auto restored=makeRemotePlugin(exe,plugin,48000,0,state);
        check(restored->inputBusCount()==0 && restored->inputBusInfo().empty() && !restored->setAudioInputBus(0,nullptr),"Initial state retained removed inputs");
        if(vst3)check(restored->outputBusCount()==2 && restored->latencyFrames()==640 && !restored->outputBusInfo()[1].stableId,"VST3 restored output/latency preparation lost");
        restored->setOfflineRender(true);check(restored->noteOn(1,440,.8),"Zero-input note rejected");std::array<float,512> audio{};double peak=0;
        std::array<float,512> main{},aux{};double outputError=0;
        for(unsigned block=0;block<12;++block){restored->render(audio.data(),256);check(!restored->takeProcessingError(),"Zero-input restored instrument failed");for(auto value:audio){check(std::isfinite(value),"Zero-input nonfinite audio");peak=std::max(peak,std::abs(double(value)));}
            if(vst3){
                check(restored->copyOutputBus(0,main.data(),256) && restored->copyOutputBus(1,aux.data(),256),"Restored VST3 output copy failed");
                for(unsigned i=0;i<audio.size();++i){check(std::isfinite(main[i]) && std::isfinite(aux[i]),"Restored VST3 output nonfinite");outputError=std::max({outputError,std::abs(double(aux[i])+.25*main[i]),std::abs(double(audio[i])-main[i]-aux[i])});}
            }
        }
        check(peak>1e-5,"Zero-input restored instrument silent");
        if(vst3)check(outputError<=1e-6,"Restored VST3 auxiliary output mixed or aliased");
        bool rejected=false;try{restored->loadState(before);}catch(const std::exception &error){
            // The worker checks outputs before inputs. This VST3 state changes
            // both, whereas the CLAP input fixture only changes its inputs.
            rejected=std::string(error.what()).find(vst3?"restored output layout changed":"restored input layout changed")!=std::string::npos;
        }
        check(rejected && !restored->copyOutputBus(0,audio.data(),256),"Published input layout changed or stale output remained");
        if(vst3){
            auto document=demoDocument();document.patterns[0].notes.clear();auto &channel=document.channels[0];
            channel.kind="vst3";channel.asset=pathToUtf8(plugin);channel.pluginState=state;channel.pluginOutputRoutes={1,2};channel.pluginOutputIds.clear();
            Note note;note.id=newId();note.channelId=channel.id;note.start=Beat(0);note.duration=Beat(4);note.pitch={PitchBinding::AbsoluteHz,440,{}};note.velocity=.8;document.patterns[0].notes.push_back(note);
            for(bool isolated:{false,true}){
                const unsigned latency=isolated?640:128;
                auto render=[&](int selected){
                    auto take=document;if(selected==0)take.channels[0].pluginOutputRoutes={1,-1};else if(selected==1)take.channels[0].pluginOutputRoutes={-1,2};
                    auto engine=std::make_unique<AudioEngine>();engine->prepare(take,exe.parent_path(),48000,true,isolated?exe:std::filesystem::path{});
                    check(engine->latencyFrames()==latency,"Restored VST3 source budget used pre-state latency");std::vector<float> result(4096*2);
                    for(unsigned block=0;block<16;++block){engine->process(result.data()+block*512,256);check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest(),"Restored VST3 routed engine failed");}
                    engine->stopProcessing();return result;
                };
                const auto mainOnly=render(0),auxOnly=render(1),both=render(2);double error=0,routedPeak=0;unsigned onset=4096;
                for(unsigned i=0;i<both.size();++i){check(std::isfinite(both[i]) && std::isfinite(mainOnly[i]) && std::isfinite(auxOnly[i]),"Restored VST3 route nonfinite");error=std::max({error,std::abs(double(auxOnly[i])+.25*mainOnly[i]),std::abs(double(both[i])-mainOnly[i]-auxOnly[i])});routedPeak=std::max(routedPeak,std::abs(double(both[i])));if(std::abs(both[i])>1e-7)onset=std::min(onset,i/2);}
                check(error<=1e-6 && routedPeak>1e-5 && onset==latency+1,"Restored VST3 independent routes or audio compensation incorrect");
                std::cout<<"VST3 restored graph isolated="<<isolated<<" inputs=0 outputs=2 latency="<<latency<<" firstAudible="<<onset<<" routingError="<<error<<std::endl;
            }
            const auto output=std::filesystem::temp_directory_path()/pathFromUtf8("centweave-vst3-state-"+newId()+".cwv");
            struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{output};
            saveProject(document,output);check(loadProject(output)==document,"VST3 restored routes/state project roundtrip failed");
            std::cout<<"PASS VST3 initial state: inputs 2-to-0, outputs 1-to-2, latency 64-to-128, indexed routes and project roundtrip\n";return;
        }
        for(bool isolated:{false,true}){
            auto document=demoDocument();
            auto &effect=document.mixer[1].effects.emplace_back(PluginSlot{newId(),pathToUtf8(plugin),{},0,true,{{1,1,false}}});
            auto engine=std::make_unique<AudioEngine>();
            const auto worker=isolated?exe:std::filesystem::path{};
            engine->prepare(document,exe.parent_path(),48000,true,worker);
            const auto oldPorts=engine->effect(1,0)->inputBusInfo();
            check(oldPorts.size()==2 && oldPorts[1].stableId,"Sidechain restart fixture lost the original input identity");
            effect.inputRoutes={{1,2,false}};
            engine->effect(1,0)->setParameter(0,.25);
            engine->captureStates(document,true);
            const std::vector<PluginInputRoute> expected{{oldPorts[1].id,2,true}};
            check(document.mixer[1].effects[0].inputRoutes==expected,"Staged legacy send was not pinned to the removed input");
            engine->prepare(document,exe.parent_path(),48000,true,worker);
            check(engine->effect(1,0)->inputBusInfo().empty(),"Restored effect retained removed sidechain inputs");
            engine->process(audio.data(),256);
            check(!engine->takePluginProcessingError(),"Removed sidechain caused a processing error");
            engine->stopProcessing();
            engine->captureStates(document);
            check(document.mixer[1].effects[0].inputRoutes==expected,"Missing sidechain configuration was discarded after rebuild");
            std::cout<<"CLAP sidechain rebuild isolated="<<isolated<<" removedInputs=2 preservedPort="<<oldPorts[1].id<<std::endl;
        }
        std::cout<<"PASS isolated input state: two-to-zero preparation, instrument audio, post-publication guard\n";return;
    }
    for(bool offline:{true,false}){
        auto local=makePlugin(plugin,48000,0,{}),remote=makeRemotePlugin(exe,plugin,48000,0);
        local->setOfflineRender(offline);remote->setOfflineRender(offline);
        const auto ports=remote->inputBusInfo();
        const auto nativePorts=local->inputBusInfo();
        check(ports.size()==2 && remote->inputBusCount()==2 && nativePorts.size()==ports.size(),"Remote auxiliary input count lost");
        for(std::size_t i=0;i<ports.size();++i)check(ports[i].id==nativePorts[i].id && ports[i].stableId==nativePorts[i].stableId && ports[i].name==nativePorts[i].name && ports[i].main==nativePorts[i].main && ports[i].channels==2 && ports[i].channels==nativePorts[i].channels,"Remote auxiliary input metadata lost");
        check(!remote->setAudioInputBus(2,nullptr) && !remote->setAudioInputBus(16,nullptr),"Out-of-range input accepted");
        constexpr unsigned total=8192;const unsigned sizes[]{32,64,96,128,256};
        std::vector<float> reference(total*2),actual(total*2),mixed(total*2);std::array<float,512> main{},auxiliary{},bus{};
        unsigned cursor=0,block=0,omittedAuxiliary=0;
        while(cursor<total){
            const unsigned frames=std::min(sizes[block%5],total-cursor);
            for(unsigned frame=0;frame<frames;++frame){const auto at=cursor+frame;main[frame*2]=float(.1*std::sin(at*.03));main[frame*2+1]=float(-.07*std::cos(at*.021));auxiliary[frame*2]=float(.005*(at%73));auxiliary[frame*2+1]=float(-.003*(at%41));}
            for(unsigned i=0;i<frames*2;++i)mixed[cursor*2+i]=(block%7!=3?main[i]*.5f:0.f)+(block%5!=2?auxiliary[i]:0.f);
            if(block%7!=3){local->setAudioInput(main.data());remote->setAudioInput(main.data());}
            if(block%5!=2){check(local->setAudioInputBus(1,auxiliary.data()) && remote->setAudioInputBus(1,auxiliary.data()),"Auxiliary input refused");}else ++omittedAuxiliary;
            for(auto *source:{local.get(),remote.get()}){source->setEventProjectFrame(cursor);source->setTransport(120,cursor/24000.,4,4,true,false,0,4);}
            local->render(reference.data()+cursor*2,int(frames));
            if(!offline)std::this_thread::sleep_for(std::chrono::milliseconds((frames*1000+47999)/48000+1));
            remote->render(actual.data()+cursor*2,int(frames));
            check(!local->takeProcessingError() && !remote->takeProcessingError() && !remote->takeRestartRequest(),"Multi-input processing failed");
            check(remote->copyOutputBus(0,bus.data(),int(frames)),"Multi-input output bus unavailable");
            for(unsigned i=0;i<frames*2;++i)check(bus[i]==actual[cursor*2+i],"Multi-input copied output differs");
            cursor+=frames;++block;
        }
        double maximumError=0,oracleError=0,peak=0;
        for(unsigned i=0;i<actual.size();++i){check(std::isfinite(actual[i]) && std::isfinite(reference[i]),"Multi-input nonfinite audio");const double expected=i<1024?0:reference[i-1024];maximumError=std::max(maximumError,std::abs(double(actual[i])-expected));oracleError=std::max(oracleError,std::abs(double(reference[i])-(i<128?0:mixed[i-128])));peak=std::max(peak,std::abs(double(actual[i])));}
        std::cout<<"Multi-input "<<(offline?"offline":"realtime")<<" frames="<<total<<" omittedAuxBlocks="<<omittedAuxiliary<<" nativeOracleError="<<oracleError<<" maxError="<<maximumError<<" peak="<<peak<<std::endl;
        check(omittedAuxiliary && peak>1e-5 && maximumError<=1e-6 && oracleError<=1e-6,"Auxiliary input lost, stale or misaligned across packets");
    }
}
void probeRemoteLatencyAudio(const std::filesystem::path &exe,const std::filesystem::path &plugin,const std::filesystem::path &output){
    auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
    std::filesystem::create_directories(output);
    auto source=makePlugin(plugin,48000,0,{});const auto high=capturePluginState(*source);
    source->setParameter(0,.25);const auto low=capturePluginState(*source);
    auto document=demoDocument();document.patterns[0].notes.clear();
    auto &first=document.channels[0];first.kind="clap";first.asset=pathToUtf8(plugin);first.pluginState=high;first.mixer=1;
    auto second=first;second.id="latency-second";second.mixer=2;document.channels.push_back(second);
    for(const auto &channel:document.channels){Note note;note.id=newId();note.channelId=channel.id;note.start=Beat(0);note.duration=Beat(4);note.pitch={PitchBinding::AbsoluteHz,440,{}};note.velocity=.8;document.patterns[0].notes.push_back(note);}
    nlohmann::json report={{"rate",48000},{"frames",8192},{"cases",nlohmann::json::array()}};
    for(unsigned profile=0;profile<3;++profile)for(bool effect:{false,true}){
        const bool isolated=profile!=0,offline=profile!=2;
        auto graph=document;
        if(effect)graph.mixer[2].effects.push_back({newId(),pathToUtf8(plugin),low,0,true});
        else graph.channels[1].pluginState=low;
        const unsigned expected=effect?(isolated?1216u:192u):(isolated?640u:128u);
        auto render=[&](unsigned muted){
            auto take=graph;take.channels[muted].muted=true;
            auto engine=std::make_unique<AudioEngine>();engine->prepare(take,exe.parent_path(),48000,offline,isolated?exe:std::filesystem::path{});
            check(engine->latencyFrames()==expected,"Restored graph compensation metadata incorrect");
            std::vector<float> samples(8192*2);
            for(unsigned block=0;block<32;++block){
                if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                engine->process(samples.data()+block*512,256);
                check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest(),"Restored latency graph processing failed");
            }
            engine->stopProcessing();for(auto value:samples)check(std::isfinite(value),"Latency graph nonfinite audio");return samples;
        };
        const auto a=render(1),b=render(0);const double normalization=effect?4:2;
        unsigned onsetA=8192,onsetB=8192;double maximumError=0,peak=0;
        for(unsigned i=0;i<a.size();++i){
            maximumError=std::max(maximumError,std::abs(double(a[i])-normalization*b[i]));peak=std::max(peak,std::abs(double(a[i])));
            if(std::abs(a[i])>1e-7)onsetA=std::min(onsetA,i/2);
            if(std::abs(b[i])>1e-7)onsetB=std::min(onsetB,i/2);
        }
        const nlohmann::json row={{"hosting",isolated?"isolated":"native"},{"offline",offline},{"graph",effect?"source and restored insert effect":"two restored sources"},{"latencyFrames",expected},{"firstAudibleA",onsetA},{"firstAudibleB",onsetB},{"normalization",normalization},{"maximumError",maximumError},{"peak",peak}};
        report["cases"].push_back(row);std::ofstream(output/"alignment.json")<<report.dump(2);std::cout<<row.dump()<<std::endl;
        check(peak>1e-5 && onsetA==expected+1 && onsetB==expected+1,"Restored actual audio latency does not match compensation");
        check(maximumError<=1e-6,"Restored source/effect signals are not sample aligned");
    }
    std::cout<<"PASS actual restored latency: native/isolated offline and isolated realtime source/effect sample alignment\n";
}
void probeRemoteInitialLayout(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
    auto original=makePlugin(plugin,48000,0,{});
    check(original->outputBusCount()==2,"Initial layout fixture not stereo pair of buses");
    const auto oldState=original->saveState();
    original->setParameter(0,.25);const auto state=capturePluginState(*original);
    const auto native=encodePluginState(original->saveState());
    std::array<float,512> audio{},aux{};
    for(const auto &saved:{state,native}){
        auto restored=makeRemotePlugin(exe,plugin,48000,0,saved);
        const auto ports=restored->outputBusInfo();
        check(ports.size()==3 && ports[0].id==100 && ports[1].id==102 && ports[2].id==101 && ports[2].channels==2,"Restored layout was not published before returning source");
        check(!restored->takeRestartRequest(),"Inactive state rescan caused a stale rebuild request");
        restored->setOfflineRender(true);
        for(unsigned block=0;block<8;++block){restored->render(audio.data(),256);check(!restored->takeProcessingError() && !restored->takeRestartRequest(),"Restored multi-output audio failed or requested stale restart");}
        check(restored->copyOutputBus(1,aux.data(),256) && std::abs(aux[0]-.3f)<1e-6 && std::abs(aux[1]-.4f)<1e-6,"New output audio identity lost");
        check(restored->copyOutputBus(2,aux.data(),256) && std::abs(aux[0]-.125f)<1e-6 && std::abs(aux[1]+.25f)<1e-6,"Reordered auxiliary audio identity lost");
        bool rejected=false;try{restored->loadState(oldState);}catch(const std::exception &error){rejected=std::string(error.what()).find("restored output layout changed")!=std::string::npos;}
        check(rejected && !restored->copyOutputBus(0,aux.data(),256),"Published source accepted unsafe layout replacement or stale audio");
    }
    for(const bool isolated:{false,true}){
        auto source=isolated?makeRemotePlugin(exe,plugin,48000,0,state):makePlugin(plugin,48000,0,state);
        source->setOfflineRender(true);
        const auto latency=source->latencyFrames();
        check(source->noteOn(1,440,.8),"Port title fixture note rejected");
        for(unsigned block=0;block<4;++block)source->render(audio.data(),256);
        for(const bool renamed:{true,false}){
            source->setParameter(0,renamed?.625:.375);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            bool updated=false;
            while(!updated && std::chrono::steady_clock::now()<deadline){
                source->render(audio.data(),256);
                source->mainThreadTick();
                check(!source->takeProcessingError() && !source->takeRestartRequest() && source->latencyFrames()==latency,
                      "Port title change interrupted the source");
                const auto in=source->inputBusInfo(),out=source->outputBusInfo();
                check(in.size()==1 && out.size()==3 && out[0].id==100 && out[1].id==102 && out[2].id==101,
                      "Port title change altered routing identities");
                updated=in[0].name==(renamed?"Renamed input":"Main") &&
                    out[0].name==(renamed?"Renamed output":"Main") && out[1].name==(renamed?"Renamed output":"Additional");
                if(!updated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
            check(updated,"Port title update did not reach the host");
            check(source->logicalVoices()>0,"Port title update dropped held voices");
            check(source->copyOutputBus(1,aux.data(),256) && std::abs(aux[0]-.3f)<1e-6,
                  "Port title update lost auxiliary audio");
        }
        for(const double gain:{.6875,.8125,.9375}){
            auto changed=isolated?makeRemotePlugin(exe,plugin,48000,0,state):makePlugin(plugin,48000,0,state);
            changed->setOfflineRender(true);
            const auto oldInputs=changed->inputBusInfo(),oldOutputs=changed->outputBusInfo();
            changed->setParameter(0,gain);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            bool requested=false;
            do {
                changed->render(audio.data(),256);
                changed->mainThreadTick();
                requested=changed->takeRestartRequest();
                if(!requested)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }while(!requested && std::chrono::steady_clock::now()<deadline);
            const auto samePorts=[](const auto &before,const auto &after){
                return std::equal(before.begin(),before.end(),after.begin(),after.end(),[](const auto &a,const auto &b){
                    return a.id==b.id && a.name==b.name && a.channels==b.channels &&
                           a.main==b.main && a.stableId==b.stableId;
                });
            };
            check(requested && samePorts(oldInputs,changed->inputBusInfo()) && samePorts(oldOutputs,changed->outputBusInfo()),
                  "Misreported CLAP port configuration change did not request restart or published unsafe titles");
        }
    }
    auto document=demoDocument();auto &channel=document.channels[0];channel.kind="clap";channel.asset=pathToUtf8(plugin);channel.pluginState=state;
    channel.pluginOutputIds={101};channel.pluginOutputRoutes={2};
    const auto unchanged=document;
    AudioEngine engine;engine.prepare(document,exe.parent_path(),48000,true,exe);
    double peak=0;for(unsigned block=0;block<8;++block){engine.process(audio.data(),256);check(!engine.takePluginProcessingError(),"Restored routed engine failed");for(auto value:audio)peak=std::max(peak,std::abs(double(value)));}
    check(peak>1e-5,"Stable-ID route did not survive restored port growth/reorder");
    document.mixer[2].muted=true;engine.updateMix(document);
    for(unsigned block=0;block<8;++block){engine.process(audio.data(),256);check(!engine.takePluginProcessingError(),"Muted restored route processing failed");}
    for(auto value:audio)check(value==0,"Unassigned new output leaked past muted routed insert");
    engine.stopProcessing();document.mixer[2].muted=false;check(document==unchanged,"Preparation changed saved routing or notes");
    auto separated=document;
    separated.mixer[2].muted=true;
    auto combined=separated;
    combined.channels[0].pluginOutputIds.clear();combined.channels[0].pluginOutputRoutes.clear();
    for(const bool isolated:{false,true}){
        auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        const auto worker=isolated?exe:std::filesystem::path{};
        actual->prepare(combined,exe.parent_path(),48000,true,worker);
        reference->prepare(combined,exe.parent_path(),48000,true,worker);
        const auto *source=actual->instrument(0);
        const auto generation=actual->playbackGeneration(),latency=std::uint64_t(actual->latencyFrames());
        double error=0,peak=0;
        for(unsigned at=0;at<12288;at+=256){
            if(at==4096)check(actual->queuePlaybackUpdate(combined,separated),"Could not enable separate output routes during playback");
            if(at==8192)check(actual->queuePlaybackUpdate(separated,combined),"Could not restore combined output during playback");
            actual->process(audio.data(),256);reference->process(aux.data(),256);
            actual->mainThreadTick();
            check(!actual->takePluginProcessingError() && !actual->takePluginRestartRequest() &&
                actual->instrument(0)==source && actual->playbackGeneration()==generation &&
                actual->latencyFrames()==latency && actual->position()==at+256,"Live output mode replaced the source or changed its transport");
            for(unsigned frame=0;frame<256;++frame){
                const auto sample=at+frame;
                const double blend=sample<4096?1.:sample<8192?1.-std::min(1.,double(sample-4096+1)/64):
                    std::min(1.,double(sample-8192+1)/64);
                for(unsigned i=2*frame;i<2*frame+2;++i){
                    peak=std::max(peak,std::abs(double(aux[i])));
                    error=std::max(error,std::abs(double(audio[i])-blend*aux[i]));
                }
            }
        }
        check(peak>1e-5 && error<=3e-6 && !actual->playbackUpdatePending(),"Live multi-output transition differed from its PCM reference");
        std::cout<<"PASS three-output mode switch "<<(isolated?"isolated":"native")<<", 24576 PCM values, max error "<<error<<"\n";
    }
    const auto output=std::filesystem::temp_directory_path()/pathFromUtf8("centweave-layout-"+newId()+".cwv");
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{output};
    saveProject(document,output);check(loadProject(output)==document,"Restored layout project roundtrip failed");
    std::cout<<"PASS isolated initial layout: native/project state, 2-to-3 outputs, stable-ID reorder/routing, new output disabled, post-publication guard and project roundtrip\n";
}
void probeRemoteRestart(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool okay,const char *message){if(!okay)throw std::runtime_error(message);};
    {
        auto initial=makePlugin(plugin,48000,0,{});
        initial->setParameter(0,.25);
        const auto state=capturePluginState(*initial);
        PluginWorkerAudioClient client(exe,plugin,48000,0,5000,state);
        auto packet=std::make_unique<worker::RenderRequest>();
        packet->frames=256;
        packet->eventCount=4;
        // Process the first segment with the restored receiver. The gain edit
        // requests a restart on the next process call, at the note-off edge.
        packet->events[0]={1,1,0,440,.8};
        packet->events[1]={0,5,0,.5,0};
        packet->events[2]={1,2,128,0,0};
        packet->events[3]={0,5,192,.5,0};
        check(client.submit(*packet),"Split restart fixture packet rejected");
        std::array<float,512> audio{};
        std::uint32_t voices=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){
            const auto result=client.wait(audio.data(),voices,5);
            if(result==PluginWorkerAudioClient::Result::Ready)break;
            check(result==PluginWorkerAudioClient::Result::Pending && std::chrono::steady_clock::now()<deadline,
                  "Split restart fixture did not return audio");
        }
        check(client.takeRestartRequest() && !voices && client.renderedFrames()==192,
              "Split restart lost the triggering segment or did not retire the receiver");
        const auto checkSegment=[&](const auto &samples){
            return std::any_of(samples.begin(),samples.begin()+256,[](float value){return std::abs(value)>1e-5f;}) &&
                std::all_of(samples.begin()+384,samples.end(),[](float value){return value==0;});
        };
        check(checkSegment(audio),"Restart discarded completed audio or emitted an unsafe suffix");
        for(std::size_t bus=0;bus<client.outputBusInfo().size();++bus)
            check(client.copyOutputBus(bus,audio.data(),256) && checkSegment(audio),
                  "Restart discarded completed bus audio or emitted an unsafe bus suffix");
    }
    for(bool offline:{false,true}){
        auto source=makeRemotePlugin(exe,plugin,48000,0);source->setOfflineRender(offline);
        check(source->noteOn(1,440,.8),"Restart fixture note rejected");
        std::array<float,512> audio{};bool notified=false;
        for(unsigned block=0;block<60 && !notified;++block){
            source->render(audio.data(),256);
            check(!source->takeProcessingError(),"Restart notification became processing failure");
            notified=source->takeRestartRequest();
            if(!offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        check(notified && !source->takeRestartRequest(),"Restart notification missing or not consumed");
        // The triggering block can still be in flight at notification time.
        // After its bridge window, the suspended instance must be silent.
        const auto drainBlocks=(source->latencyFrames()+255)/256;
        for(unsigned block=0;block<12;++block){
            source->render(audio.data(),256);
            check(!source->takeProcessingError(),"Pending reconfiguration resumed the old instance");
            if(block>=drainBlocks)
                for(auto value:audio)check(value==0,"Pending reconfiguration emitted audio after the bridge drained");
            if(!offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        const auto saved=capturePluginState(*source);
        check(!source->takeRestartRequest(),"Control calls repeated the same restart request");
        auto restored=makeRemotePlugin(exe,plugin,48000,0,saved);restored->setOfflineRender(offline);
        const auto parameters=restored->parameters();
        check(!parameters.empty() && parameters[0].id==0 && std::abs(parameters[0].value-.25)<1e-9,"Restart lost changed state");
        check(restored->noteOn(2,440,.8),"Rebuilt plugin note rejected");double peak=0;
        for(unsigned block=0;block<24;++block){
            restored->render(audio.data(),256);
            check(!restored->takeProcessingError() && !restored->takeRestartRequest(),"Rebuilt state failed or requested restart again");
            for(auto value:audio){check(std::isfinite(value),"Rebuilt plugin nonfinite output");peak=std::max(peak,std::abs(double(value)));}
            if(!offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        check(peak>1e-5,"Rebuilt plugin remained silent");
        std::cout<<"PASS isolated restart "<<(offline?"offline":"realtime")<<": notification, gating, changed state and rebuilt audio\n";
    }
    auto document=demoDocument();document.channels[0].kind="clap";document.channels[0].asset=pathToUtf8(plugin);
    const auto output=std::filesystem::temp_directory_path()/pathFromUtf8("centweave-restart-"+newId()+".wav");
    auto temporary=output;temporary+=".tmp";
    struct Cleanup {std::filesystem::path output,temporary;~Cleanup(){std::error_code error;std::filesystem::remove(output,error);std::filesystem::remove(temporary,error);}} cleanup{output,temporary};
    ExportOptions options;options.workerExecutable=exe;options.tailSeconds=0;
    bool rejected=false;try{exportProject(document,exe.parent_path(),output,nullptr,options);}
    catch(const std::exception &error){rejected=std::string(error.what()).find("restart during offline export")!=std::string::npos;}
    check(rejected && !std::filesystem::exists(output) && !std::filesystem::exists(temporary),"Isolated export restart published incomplete audio");
    std::cout<<"PASS isolated export restart: aborted without final or partial WAV\n";
}
void probeRemoteInstrument(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool expectCrash){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);check(remote->latencyFrames()==576,"Remote bridge latency missing");
    check(remote->noteOn(7,440,.8) && remote->noteOn(8,442,.8),"Remote note allocation failed");check(remote->logicalVoices()==2,"Remote logical voice count wrong");
    const auto fixtureName=pathToUtf8(plugin.filename());
    if(fixtureName.find("-port")!=std::string::npos){
        const bool mpe=fixtureName.find("-mpe-port")!=std::string::npos;
        for(bool brightness:{false,true}){
            check(remote->supportsMpeMasterExpression(brightness)==mpe,"Remote manager expression confused native notes with MIDI-MPE");
            check(remote->setMpeMasterExpression(brightness?64./127:0,brightness)==mpe,"Remote manager expression capability not enforced");
        }
        check(remote->supportsMpeMasterPitch()==mpe,"Remote MPE master capability confused native expression with MIDI-MPE");
        check(mpe?remote->setMpeMasterPitch(0):!remote->setMpeMasterPitch(0),"Remote MPE master capability not enforced");
        check(remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness(),"Remote expression capability missing");
        check(remote->setPressure(7,.25) && remote->setPressure(8,.75) && remote->setBrightness(7,.2) && remote->setBrightness(8,.8),"Remote expression enqueue failed");
        check(!remote->setPressure(99,.5) && !remote->setBrightness(7,2) && !remote->setPressure(0,.5),"Remote invalid expression accepted");
    }
    std::array<float,512> audio{},bus{};double peak=0;bool fault=false;
    for(unsigned block=0;block<20;++block){
        remote->setEventProjectFrame(block*128);remote->setTransport(123,block*128*123./(60*48000),7,8,true,false,4,12);
        if(block==4 && fixtureName.find("-port")!=std::string::npos)check(remote->setPressure(7,.4) && remote->setBrightness(7,.4),"Remote expression update failed");
        if(block==8){remote->setPitch(7,450);remote->noteOff(8);check(remote->logicalVoices()==1,"Remote independent note off failed");}
        std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);fault=remote->takeProcessingError();
        if(fault){check(expectCrash,"Remote processing failed");for(unsigned i=0;i<256;++i)check(audio[i]==0,"Remote crash not silent");break;}
        std::array<float,512> sum{};
        for(std::size_t output=0;output<remote->outputBusCount();++output){check(remote->copyOutputBus(output,bus.data(),128),"Remote output bus missing");for(unsigned i=0;i<256;++i)sum[i]+=bus[i];}
        for(unsigned i=0;i<256;++i){check(std::abs(sum[i]-audio[i])<1e-6,"Remote bus timeline mismatch");peak=std::max(peak,std::abs(double(audio[i])));}
    }
    if(expectCrash){check(fault && remote->takePluginEditOverflow() && remote->logicalVoices()==0 && !remote->noteOn(9,440,.8),"Remote failed instrument accepted notes");std::cout<<"Remote IInstrument crash PASS: parent survived, silent failure\n";return;}
    check(peak>1e-5,"Remote IInstrument silent");remote->silence();remote->stopProcessing();
    remote->setParameter(0,.25);const auto state=capturePluginState(*remote);check(remote->logicalVoices()==0,"Remote panic lost");
    // State produced remotely must also restore through the ordinary in-process host.
    auto local=makePlugin(plugin,48000,0,state);auto restored=makeRemotePlugin(exe,plugin,48000,0,state);
    check(restored->latencyFrames()==local->latencyFrames()+PluginRenderPipeline::bridgeLatencyFrames,"Restored worker retained initial latency metadata");
    const auto originalParameters=remote->parameters();check(originalParameters.size()==1 && std::abs(originalParameters[0].value-.25)<1e-5,"Remote parameter edit lost");
    for(auto *instrument:{local.get(),restored.get()}){const auto values=instrument->parameters();check(values.size()==originalParameters.size(),"Remote snapshot parameter count differs");for(std::size_t i=0;i<values.size();++i)check(values[i].id==originalParameters[i].id && std::abs(values[i].value-originalParameters[i].value)<1e-5,"Remote snapshot parameter value differs");}
    if(local->outputBusCount()==worker::maxOutputBuses){
        const auto nativePorts=local->outputBusInfo(),restoredPorts=restored->outputBusInfo();
        check(std::equal(nativePorts.begin(),nativePorts.end(),restoredPorts.begin(),restoredPorts.end(),samePluginPortAtIndex),
              "Restored worker lost high output IDs");
        restored->setOfflineRender(true);
        for(unsigned block=0;block<4;++block)restored->render(audio.data(),256);
        const auto last=worker::maxOutputBuses-1;
        check(!restored->takeProcessingError() && restored->copyOutputBus(last,bus.data(),256),
              "Restored offline worker could not copy its last output");
        for(unsigned frame=0;frame<256;++frame)
            check(std::abs(bus[2*frame]-float(last)/100)<1e-7 &&
                  std::abs(bus[2*frame+1]+float(last)/50)<1e-7,"Offline worker changed the last output's PCM");
    }
    std::cout<<"Remote IInstrument PASS: notes/pitch/off/panic, bridge latency, buses, portable state\n";
}
}

namespace cw {
void probeRemoteEngine(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool expectCrash){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    AudioEngine engine;engine.prepare(document,plugin,48000,false,exe);check(engine.latencyFrames()==576,"Remote engine PDC latency wrong");
    std::array<float,256> audio{};double peak=0;bool failed=false;
    for(unsigned block=0;block<24;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));engine.process(audio.data(),128);failed=engine.takePluginProcessingError();if(failed)break;for(float sample:audio)peak=std::max(peak,std::abs(double(sample)));}
    engine.stopProcessing();
    if(expectCrash){check(failed,"Remote engine crash not surfaced");engine.process(audio.data(),128);for(float sample:audio)check(sample==0,"Remote engine crash audio not muted");std::cout<<"Remote AudioEngine crash PASS: parent survived, engine surfaced error\n";return;}
    check(!failed && peak>1e-5,"Remote engine silent or failed");engine.captureStates(document);check(!document.channels[0].pluginState.empty(),"Remote engine state not captured");
    std::cout<<"Remote AudioEngine PASS: scheduled notes, mixer, 576-frame PDC, portable state\n";
}
}

namespace cw {
void probeRemoteAutomation(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    document.automation={{newId(),document.channels[0].id,"plugin:0",true,true,{{newId(),Beat{},0},{newId(),Beat(1,16),1}}}};
    AudioEngine engine;engine.prepare(document,plugin,48000,false,exe);std::array<float,256> audio{};double laterPeak=0;std::uint64_t firstAudible=UINT64_MAX;
    for(unsigned block=0;block<48;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));engine.process(audio.data(),128);check(!engine.takePluginProcessingError(),"Remote engine automation processing failed");
        for(unsigned i=0;i<audio.size();++i){const auto frame=block*128+i/2;const auto sample=audio[i];if(frame<2076)check(sample==0,"Remote curve changed before its scheduled frame");if(std::abs(sample)>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(frame));if(block>24)laterPeak=std::max(laterPeak,std::abs(double(sample)));}}
    check(laterPeak>1e-5 && firstAudible==2076,"Remote curve offset/latency differs");engine.stopProcessing();engine.captureStates(document);
    auto restored=makeRemotePlugin(exe,plugin,48000,0,document.channels[0].pluginState);check(std::abs(restored->parameters()[0].value-1)<1e-5,"Remote automated state lost");
    check(!restored->setAutomationParameter(999,0) && !restored->setAutomationParameter(0,2),"Remote invalid automation accepted");
    document.automation[0].step=false;document.channels[0].pluginState.clear();AudioEngine ramp;ramp.prepare(document,plugin,48000,false,exe);firstAudible=UINT64_MAX;
    for(unsigned block=0;block<24;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));ramp.process(audio.data(),128);check(!ramp.takePluginProcessingError(),"Remote ramp automation failed");for(unsigned i=0;i<audio.size();++i)if(std::abs(audio[i])>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(block*128+i/2));}
    check(firstAudible==608,"Remote ramp first 32-frame update misplaced");ramp.stopProcessing();
    std::cout<<"Remote automation PASS: step frame 2076, ramp frame 608, state, invalid events\n";
}
}

namespace cw {
void probeRemoteEdits(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    if(plugin.extension()==L".vst3"){
        auto source=makeRemotePlugin(exe,plugin,48000,0);
        constexpr auto guard=latchGuardBit|1u;
        source->setEditorReadGuard(guard);
        // The fixture's inert controls issue real SDK callbacks before the
        // first guarded packet has reached the worker.
        source->setParameter(2007,0);
        source->setParameter(2008,.375);
        source->setParameter(2009,0);
        source->setParameterTouchGuard(guard);
        source->setPlaybackPreparation(true);
        std::array<float,512> audio{},main{};
        const auto attack=source->latencyFrames();
        for(unsigned frame=0;frame<=attack;frame+=256){
            source->setEventProjectFrame(frame);
            source->setTransport(120,frame/24000.,4,4,true,false,0,8);
            check(source->setAutomationParameter(1002,.75),"Remote VST3 curve rejected");
            source->render(audio.data(),256);
            check(!source->takeProcessingError() && source->copyOutputBus(0,main.data(),256),
                  "Remote VST3 Latch render failed");
        }
        check(std::abs(main[2*(attack%256)]-.0375)<1e-7,
              "Remote VST3 curve replaced the edit made before the first Latch packet");
        source->setPlaybackPreparation(false);
        std::cout<<"Remote VST3 Latch PASS: editor gesture before the first guarded packet\n";
        return;
    }
    {
        auto source=makeRemotePlugin(exe,plugin,48000,0);
        source->setEditorReadGuard(latchGuardBit);
        source->setParameterTouchGuard(latchGuardBit);
        source->setEventProjectFrame(512);
        source->setTransport(120,512./24000,4,4,true,false,0,8);
        std::array<float,256> audio{};
        source->render(audio.data(),128); // Only half a bridge packet before Pause.
        source->stopProcessing();
        check(!source->takeProcessingError() && source->finishPluginEditCapture(),"Remote Latch finalization failed");
        PluginEditEvent event;
        check(source->popPluginEdit(event) && event.kind==PluginEditKind::Begin && event.projectFrame==520 &&
              source->popPluginEdit(event) && event.kind==PluginEditKind::Value && event.projectFrame==528 && event.value==.8 &&
              source->popPluginEdit(event) && event.kind==PluginEditKind::End && event.projectFrame==536 &&
              !source->popPluginEdit(event),"Remote Latch lost the final partial packet on Pause");
        check(source->finishPluginEditCapture() && !source->popPluginEdit(event) && !source->takePluginEditOverflow(),
              "A second stopped drain repeated the final CLAP gesture");
    }
    if(plugin.extension()==L".clap"){
        auto source=makeRemotePlugin(exe,plugin,48000,0,pluginStateWithHostPitch("",HostPitchConfig{}));
        check(source->noteOn(7,440,.8) && source->noteOn(8,442,.8),"Remote Host Pitch notes rejected");
        std::array<float,512> audio{};
        // Pool warm-up also emits .8. Require a fresh edit in each packet,
        // including the one that processes the first edit on the copies.
        for(int frame:{1024,1280}){
            source->setEventProjectFrame(frame);
            source->setTransport(120,frame/24000.,4,4,true,false,0,8);
            source->render(audio.data(),256);
            check(source->finishPluginEditCapture() && !source->takeProcessingError(),
                  "Remote Host Pitch edit processing failed");
            const auto stats=hostPitchStats(*source);
            check(stats.starts==2 && !stats.faults,"Remote Host Pitch voices failed during edit feedback");
            PluginEditEvent event;
            bool received=false;
            while(source->popPluginEdit(event))
                if(event.kind==PluginEditKind::Value && event.parameter==0 && event.projectFrame==frame+16 &&
                   event.value==.8)received=true;
            check(received && !source->takePluginEditOverflow(),"Remote Host Pitch lost the current CLAP edit");
        }
    }
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->noteOn(7,440,.8);std::array<float,512> audio{};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    PluginAutomationTake touch(document,document.channels[0].id,AutomationWriteMode::Touch,0,{{0,.5}}),write(document,document.channels[0].id,AutomationWriteMode::Write,0,{{0,.5}});
    unsigned received=0;std::int64_t previous=-1;
    for(unsigned block=0;block<12;++block){remote->setEventProjectFrame(block*128);remote->setTransport(120,block*128./24000,4,4,true,false,0,8);std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);check(!remote->takeProcessingError(),"Remote edit processing failed");
        PluginEditEvent event;while(remote->popPluginEdit(event)){
            check(event.parameter==0 && event.projectFrame>=previous,"Remote edit identity/order lost");previous=event.projectFrame;
            const auto packet=(received/3)*256;const auto offset=received%3==0?8:received%3==1?16:24;
            check(event.projectFrame==packet+offset && event.sampleOffset==offset,"Remote edit exact frame lost");
            check(event.kind==(received%3==0?PluginEditKind::Begin:received%3==1?PluginEditKind::Value:PluginEditKind::End),"Remote edit kind lost");
            if(event.kind==PluginEditKind::Value)check(std::abs(event.value-.8)<1e-12,"Remote edit value lost");
            const auto beat=event.projectFrame/24000.;check(touch.capture(event,beat) && write.capture(event,beat),"Remote edit take rejected");++received;
        }
        check(!remote->takePluginEditOverflow(),"Remote edit queue overflowed");
    }
    check(received>=9,"Remote edits missing");check(remote->takeStateDirty(),"Remote output edit dirty notification lost");
    const auto touched=touch.finish(document,.1),written=write.finish(document,.1);check(!touched.automation.empty() && !written.automation.empty(),"Remote edits did not commit curves");
    for(const auto *saved:{&touched,&written})check(std::any_of(saved->automation[0].points.begin(),saved->automation[0].points.end(),[](const auto &p){return std::abs(p.value-.8)<1e-12;}),"Remote take value not recorded");
    // Stop consuming on purpose: the bounded parent queue must report lost feedback.
    for(unsigned block=12;block<220;++block){remote->setEventProjectFrame(block*128);remote->setTransport(120,block*128./24000,4,4,true,false,0,8);std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);check(!remote->takeProcessingError(),"Remote overflow audio failed");}
    check(remote->takePluginEditOverflow(),"Remote feedback loss was silent");
    PluginAutomationTake lost(document,document.channels[0].id,AutomationWriteMode::Touch,0,{{0,.5}});lost.invalidate();bool rejected=false;try{lost.finish(document,2);}catch(const std::exception &){rejected=true;}check(rejected,"Lost remote gesture take committed");
    // This fixture closes its gesture in every block. Queue automation
    // ahead of it, with no UI consumer to change the read policy. The
    // worker must hold the recorded value across packets and restore
    // the curve when the take ends.
    remote=makeRemotePlugin(exe,plugin,48000,0);
    check(remote->noteOn(8,440,.8),"Remote latch note rejected");
    for(unsigned block=0;block<72;++block){
        const bool latch=block<36;
        if(block%36==0)remote->setEditorReadGuard(latch?latchGuardBit:0u);
        remote->setParameterTouchGuard(latch?latchGuardBit:0u);
        remote->setEventProjectFrame(block*128);
        remote->setTransport(120,block*128./24000,4,4,true,false,0,8);
        check(remote->setAutomationParameter(0,0),"Remote latch automation rejected");
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        remote->render(audio.data(),128);
        check(!remote->takeProcessingError(),"Remote latch worker failed");
        if(block%36>=24){
            const bool signal=std::any_of(audio.begin(),audio.begin()+256,[](float v){return std::abs(v)>1e-5f;});
            check(signal==latch,"Remote Latch failed to hold a short edit or return to the curve");
        }
    }
    check(!remote->parameterGestureActive(0) && !remote->takePluginEditOverflow(),"Latch leaked into the gesture snapshot");
    std::cout<<"Remote edits PASS: begin/value/end, exact project frames, dirty, Touch/Write take, Latch across packets, explicit overflow\n";
}
}

namespace cw {
void probeRemoteTouch(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->setParameterTouchGuard(true);check(remote->noteOn(7,440,.8),"Remote touch note rejected");std::array<float,64> audio{};std::uint64_t firstAudible=UINT64_MAX;unsigned begins=0,values=0;
    for(unsigned block=0;block<64;++block){
        remote->setEventProjectFrame(block*32);remote->setTransport(120,block*32./24000,4,4,true,false,0,8);
        check(remote->setAutomationParameter(0,0),"Remote touch automation rejected");std::this_thread::sleep_for(std::chrono::milliseconds(2));remote->render(audio.data(),32);check(!remote->takeProcessingError(),"Remote touch processing failed");
        for(unsigned i=0;i<audio.size();++i)if(std::abs(audio[i])>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(block*32+i/2));
        PluginEditEvent event;while(remote->popPluginEdit(event)){if(event.kind==PluginEditKind::Begin)++begins;if(event.kind==PluginEditKind::Value)++values;}
    }
    check(begins==1 && values>4 && remote->parameterGestureActive(0),"Remote held gesture feedback lost");check(firstAudible==608,"Remote execution guard did not protect touched parameter");
    remote->setParameterTouchGuard(false);
    for(unsigned block=64;block<112;++block){remote->setEventProjectFrame(block*32);remote->setTransport(120,block*32./24000,4,4,true,false,0,8);check(remote->setAutomationParameter(0,0),"Remote touch guard disable failed");std::this_thread::sleep_for(std::chrono::milliseconds(2));remote->render(audio.data(),32);check(!remote->takeProcessingError(),"Remote disabled guard failed");if(block>96)for(float value:audio)check(value==0,"Remote disabled guard still suppresses curve");PluginEditEvent event;while(remote->popPluginEdit(event)){} }
    check(!remote->takePluginEditOverflow(),"Remote touch feedback overflow");
    std::cout<<"Remote Touch guard PASS: held gesture, worker-side curve suppression, guard disable\n";
}
}

namespace cw {
void probeRemoteEditor(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);
    check(remote->showEditor(),"Remote editor did not open");
    // No audio requests: WM_TIMER and on_main_thread must still run in the worker.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!remote->takeStateDirty()){
        check(std::chrono::steady_clock::now()<deadline,"Idle editor edit required an audio or parameter request");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    auto values=remote->parameters();
    check(values.size()==1 && std::abs(values[0].value-.83)<1e-12,"Remote idle GUI timer/resize/callback did not run");
    remote->hideEditor();check(remote->showEditor(),"Remote editor did not reopen");std::this_thread::sleep_for(std::chrono::milliseconds(200));values=remote->parameters();check(std::abs(values[0].value-.83)<1e-12,"Remote reopened editor failed");
    remote->hideEditor();const auto state=capturePluginState(*remote);auto restored=makeRemotePlugin(exe,plugin,48000,0,state);check(std::abs(restored->parameters()[0].value-.83)<1e-12,"Remote GUI parameter not persisted");
    std::cout<<"Remote editor PASS: open/hide/reopen, idle messages, resize validation, main callback, state\n";
}
}

namespace cw {
void probeRemoteOffline(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool automation){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);document.patterns[0].notes.resize(1);document.patterns[0].notes[0].duration=Beat(1,4);document.clips[0].length=Beat(1,4);
    if(automation){
        auto candidate=makeRemotePlugin(exe,plugin,48000,0);
        const auto parameters=candidate->parameters();
        const auto found=std::find_if(parameters.begin(),parameters.end(),[&](const auto &parameter){return candidate->supportsParameterAutomation(parameter.id);});
        check(found!=parameters.end(),"Offline automation probe: plugin declares no automatable parameter");
        document.automation={{newId(),document.channels[0].id,"plugin:"+std::to_string(found->id),true,false,{{newId(),Beat{},0},{newId(),Beat(1,16),1}}}};
        std::cout<<"Offline automation parameter: "<<found->id<<" "<<found->name<<"\n";
    }
    auto read=[](const std::filesystem::path &path){SF_INFO info{};
#ifdef _WIN32
        auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);
#else
        auto *file=sf_open(path.c_str(),SFM_READ,&info);
#endif
        if(!file)throw std::runtime_error("Offline test WAV read failed");struct Close{SNDFILE *file;~Close(){sf_close(file);}}close{file};if(info.channels!=2 || info.samplerate!=48000 || info.frames!=6000)throw std::runtime_error("Offline WAV content length differs");std::vector<float> samples(std::size_t(info.frames)*2);if(sf_readf_float(file,samples.data(),info.frames)!=info.frames)throw std::runtime_error("Offline WAV short read");return samples;};
    const auto directory=std::filesystem::current_path()/"test-output"/("remote-offline-"+newId());std::filesystem::create_directories(directory);
    ExportOptions options;options.tailSeconds=0;exportProject(document,plugin,directory/"local.wav",nullptr,options);options.workerExecutable=exe;exportProject(document,plugin,directory/"remote.wav",nullptr,options);
    const auto local=read(directory/"local.wav"),remote=read(directory/"remote.wav");double peak=0;
    for(std::size_t i=0;i<local.size();++i){check(std::isfinite(remote[i]) && std::abs(local[i]-remote[i])<=1e-6,"Remote offline WAV differs from local host");peak=std::max(peak,std::abs(double(remote[i])));}check(peak>1e-5,"Remote offline WAV silent");
    // Owner constructs and configures; a separate export thread performs all processing.
    auto instrument=makeRemotePlugin(exe,plugin,48000,0);instrument->setOfflineRender(true);check(!instrument->showEditor(),"Offline remote editor opened");
    bool okay=false;std::thread render([&]{try{std::array<float,512> audio{},bus{};check(instrument->noteOn(9,440,.8),"Offline threaded note rejected");for(unsigned block=0;block<8;++block){instrument->setEventProjectFrame(block*256);instrument->render(audio.data(),256);check(!instrument->takeProcessingError() && instrument->copyOutputBus(0,bus.data(),256),"Offline threaded rendering failed");for(unsigned i=0;i<audio.size();++i)check(std::abs(bus[i]-audio[i])<1e-7,"Offline bus delay differs");}instrument->silence();instrument->stopProcessing();okay=true;}catch(...){}});render.join();check(okay,"Remote export thread ownership failed");
    const auto state=capturePluginState(*instrument);check(!state.empty(),"Offline final state capture failed");instrument->setOfflineRender(false);
    std::cout<<"Remote offline PASS: 6000-frame WAV matches local, automation="<<automation<<", bus delay, export thread, mode switch\n";
}
}

namespace cw {
void probeRemoteExpressionState(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *message){if(!value)throw std::runtime_error(message);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->setOfflineRender(true);
    auto silent=[&]{std::array<float,512> audio{};for(int i=0;i<4;++i){remote->render(audio.data(),256);check(!remote->takeProcessingError(),"Restored silence processing failed");for(float x:audio)check(x==0,"State restore retained old SDK voices or bridge audio");}};
    auto audible=[&]{std::array<float,512> audio{};double peak=0;
        for(int i=0;i<12;++i){remote->render(audio.data(),256);check(!remote->takeProcessingError(),"Restored expression processing failed");for(float x:audio)peak=std::max(peak,std::abs(double(x)));}
        check(peak>1e-5,"Restored expression instrument silent");};
    check(remote->supportsLivePitch() && remote->usesSharedMidiPitchBend() && !remote->supportsPressure() && !remote->supportsBrightness(),"Plain MIDI advertised per-note expression");
    check(remote->midiNoteChannelMask()==0xffffu,"Plain MIDI receiver lost explicit source channels");
    const auto plain=remote->saveState();
    check(remote->noteOn(1,440,.8) && !remote->setPressure(1,.5) && !remote->setBrightness(1,.5),"Plain MIDI expression not rejected locally");audible();
    remote->setParameter(0,.25);const auto mpe=remote->saveState();remote->loadState(mpe);silent();
    check(remote->logicalVoices()==0 && remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness(),"Restored MPE metadata or voices stale");
    check(!remote->setPressure(1,.5),"State restore retained old note ID");
    check(remote->midiNoteChannelMask()==0,"MPE receiver exposed direct-channel routing instead of member allocation");
    check(remote->noteOnWithMidi(2,440,.8,{0,2}) && remote->noteOnWithMidi(3,441,.8,{0,11}),"MPE same-key performance notes rejected");
    check(remote->setPressure(2,.25) && remote->setPressure(3,.75) && remote->setBrightness(2,.2) && remote->setBrightness(3,.8),"Restored MPE expressions rejected");audible();
    remote->loadState(plain);silent();check(remote->logicalVoices()==0 && remote->supportsLivePitch() && remote->usesSharedMidiPitchBend() && !remote->supportsPressure() && !remote->supportsBrightness(),"Restored plain MIDI metadata or voices stale");
    check(remote->midiNoteChannelMask()==0xffffu,"Restored plain MIDI source channels stale");
    check(remote->noteOn(4,440,.8) && !remote->setPressure(4,.5) && !remote->setBrightness(4,.5),"Restored plain MIDI expression accepted");audible();
    remote->loadState(mpe);check(remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness() && remote->logicalVoices()==0,"Repeated MPE restore failed");
    std::cout<<"Remote expression state PASS: plain MIDI/MPE/plain MIDI, child values, stale IDs, audible rejected-expression recovery\n";
}
}
