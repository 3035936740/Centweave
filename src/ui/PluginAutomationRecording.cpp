// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include "core/PluginFormat.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <iomanip>
namespace cw {
static std::uint64_t pluginEditNow() noexcept {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void AppShell::closeEffectFeedbackWindow() noexcept {
    if(pluginTakeBus_<effectFeedbackCutoff_.size() && pluginTakeSlot_<effectFeedbackCutoff_[pluginTakeBus_].size())
        effectFeedbackCutoff_[pluginTakeBus_][pluginTakeSlot_]=pluginEditNow();
}
bool AppShell::forwardPluginInputParameter(std::size_t channel,std::uint32_t id,double value,std::uint64_t timestampNs){
    // UI producer only. The device callback remains the private session's sole processing owner.
    AudioEngine *target=&engine_;auto inputChannel=channel;
    if(midiAudioEngine_ && channel<document_.channels.size() && midiAudioTrack_==document_.channels[channel].id){target=midiAudioEngine_;inputChannel=midiAudioChannel_;}
    else if(channel<document_.channels.size() && !playing_ && (!enginePreviewing_ || paused_) && auditioning_ && auditionChannel_==document_.channels[channel].id){target=&auditionEngine_;inputChannel=auditionChannelIndex_;}
    const auto epoch=target->pluginInputParameterEpoch(inputChannel);
    if(epoch && (channel>=document_.channels.size() || !target->pluginInputSourceMatches(inputChannel,document_.channels[channel])))return false;
    if(epoch && !target->previewPluginInputParameter(inputChannel,id,value,epoch,timestampNs))return false;
    const bool timeline=playing_ && channel<document_.channels.size() && engine_.pluginInputSourceMatches(channel,document_.channels[channel]);
    const bool hold=pluginTake_ && !pluginTake_->failed() && eqTakeBus_==SIZE_MAX && pluginTakeBus_==SIZE_MAX && pluginTakeChannel_==channel && !pluginTake_->readsParameter(id);
    if(timeline && !engine_.previewTimelineParameter(channel,id,value,hold,timestampNs))return false;
    if(epoch)return true;
    // An inactive track can still be edited through its floating native editor.
    // Preserve that edit after its previously observed controls, so switching
    // back cannot overwrite it with an older cached input receiver.
    if(midiInputHistoryEnabled_ && channel<document_.channels.size()){
        const auto &source=document_.channels[channel];
        try{if(auto cached=midiInputHistory_.get(source,base_,midiControlInput_.generation())){
            auto merged=mergePluginInputDeviceHistory(*cached,midiControlInput_.generation(),pluginInputDeviceHistory(midiControlInput_,midiInputOwner(source.id)));
            bool supported=false;for(const auto &control:merged.controls)if(const auto *p=std::get_if<PluginPresetParameter>(&control);p && p->id==id)supported=true;
            if(auto *original=engine_.instrument(channel);original && engine_.pluginInputSourceMatches(channel,source) && original->supportsParameterAutomation(id))supported=true;
            if(!supported || !PluginPresetParameter{id,value}.valid() || merged.controls.size()+merged.rejectedDeviceControls.size()>=PluginInputContinuation::capacity)
                throw std::runtime_error("Cached plugin input history cleared after an unsupported or excessive edit");
            if(merged.inputOrders.empty())merged.inputOrders.resize(merged.controls.size(),0);
            merged.controls.emplace_back(PluginPresetParameter{id,value});merged.inputOrders.push_back(0);
            const auto stored=midiInputHistory_.put(source,base_,std::move(merged));
            if(!stored.stored)throw std::runtime_error("Cannot retain plugin input history for this source");
            if(stored.evicted)midiError_="Plugin input cache limit reached; older track histories were discarded";
        }}catch(const std::exception &e){midiInputHistory_.eraseTrack(source.id);midiError_=e.what();}
    }
    return true; // The ordinary editor already accepted it; cache failure is not an audio queue failure.
}
double AppShell::pluginTakeBeatAt(std::uint64_t frame) const {
    return pluginTake_->beatAtFrame(frame>pluginTakeLatency_?frame-pluginTakeLatency_:0);
}
std::int64_t AppShell::pluginTakeEventFrame(const PluginEditEvent &event,bool editorClock) const {
    // CLAP audio feedback carries the owner's exact unfolded frame. VST GUI
    // callbacks still require the retained host timestamp history; never fold
    // an SDK frame or substitute the current cursor for an expired event.
    if(pluginTake_ && pluginTake_->looping()){
        if(!editorClock && event.projectFrame>=0)return event.projectFrame;
        if(editorClock && event.group){
            // Grouped SDK edits share one timestamp. A later callback can
            // refine jitter interpolation; resolve once for the whole group.
            if(event.kind==PluginEditKind::GroupBegin){
                pluginTakeClockGroup_=event.group;pluginTakeClockStamp_=event.timestampNs;
                pluginTakeClockFrame_=event.timestampNs?engine_.midiEventFrameAt(event.timestampNs,true,editorClock):-1;
            }
            if(pluginTakeClockGroup_!=event.group || pluginTakeClockStamp_!=event.timestampNs)return -1;
            const auto frame=pluginTakeClockFrame_;
            if(event.kind==PluginEditKind::GroupEnd){pluginTakeClockGroup_=pluginTakeClockStamp_=0;pluginTakeClockFrame_=-1;}
            return frame;
        }
        return event.timestampNs?engine_.midiEventFrameAt(event.timestampNs,true,editorClock):-1;
    }
    if(event.projectFrame<0 && editorClock && event.timestampNs)return engine_.midiEventFrameAt(event.timestampNs);
    return event.projectFrame;
}
double AppShell::pluginAutomationBeat() const {return pluginTakeBeatAt(pluginTake_->looping()?engine_.capturePosition():engine_.position());}
void AppShell::startPluginAutomationTake(std::size_t effectBus,std::size_t effectSlot){
    if(pluginTake_ || pluginLoopPreview_)return;
    if(!pollPanelCommits())throw std::runtime_error("Plugin control queue full or parameter unavailable");
    if(!playing_ || recorder_ || midiTake_ || exportFuture_.valid() || recordingOpen_ || dragging_ || automationDragging_ || clipDragging_ || mixBefore_)
        throw std::runtime_error("Parameter recording requires linear playback without another recording or edit");
    const bool effect=effectBus!=SIZE_MAX;
    if(loop_ && (!preparedDocument_ || *preparedDocument_!=document_ || playbackCompileTicket_ || playbackReady_ || timedPlayback_ || engine_.playbackUpdatePending()))
        throw std::runtime_error("Wait for playback updates before recording");
    std::optional<std::pair<Beat,Beat>> window;
    const auto rate=device_?device_->sampleRate():48000;
    if(loop_){
        const auto clock=engine_.playbackCursorSnapshot();
        if(!clock || !clock->accepting || !clock->loop || clock->loopEnd<=clock->loopStart)throw std::runtime_error("Wait for an audio callback before recording plugin events");
        const TempoMap tempo(document_);window=std::pair{Beat::fromDouble(tempo.beatAt(double(clock->loopStart)/rate)),Beat::fromDouble(tempo.beatAt(double(clock->loopEnd)/rate))};
    }
    if(effect && (effectBus>=document_.mixer.size() || effectSlot>=document_.mixer[effectBus].effects.size()))throw std::runtime_error("Effect unavailable");
    auto *plugin=effect?engine_.effect(effectBus,effectSlot):engine_.instrument(channelIndex_);
    if(!plugin)throw std::runtime_error("Plugin unavailable");
    std::vector<std::pair<std::uint32_t,double>> parameters;
    for(const auto &parameter:plugin->parameterSnapshot())
        if(!parameter.hidden && !parameter.readOnly && !parameter.programSelector && plugin->supportsParameterAutomation(parameter.id))
            parameters.emplace_back(parameter.id,parameter.value);
    pendingPluginEdit_.reset();
    pluginTakeClockGroup_=pluginTakeClockStamp_=0;pluginTakeClockFrame_=-1;
    pluginTakeOutput_=pluginRecordOutput_;
    pluginTakeStartFrame_=loop_?engine_.capturePosition():engine_.position();
    const auto kind=effect?pluginFileKind(pathFromUtf8(document_.mixer[effectBus].effects[effectSlot].asset)):
                           std::string_view(document_.channels[channelIndex_].kind);
    pluginTakeEditorClock_=kind=="vst3" || kind=="vst2";
    if(pluginTakeOutput_ && pluginTakeEditorClock_ && !loop_){
        const auto stamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        const auto frame=plugin->uiEventFrameAt(stamp);
        if(frame<0)throw std::runtime_error("Wait for an audio callback before recording plugin events");
        pluginTakeStartFrame_=std::uint64_t(frame);
    }
    pluginTakeLatency_=effect?engine_.effectInputLatencyFrames(effectBus,effectSlot):0;
    const auto compensated=pluginTakeStartFrame_-std::min<std::uint64_t>(pluginTakeStartFrame_,pluginTakeLatency_);
    const auto origin=loop_?0:TempoMap(document_).beatAt(double(compensated)/rate);
    const auto mode=static_cast<AutomationWriteMode>(pluginWriteMode_);
    auto take=std::make_unique<PluginAutomationTake>(document_,effect?document_.mixer[effectBus].effects[effectSlot].id:document_.channels[channelIndex_].id,
        mode,origin,parameters,rate,std::nullopt,window,loop_?std::optional<std::uint64_t>(compensated):std::nullopt);
    std::unique_ptr<LoopPlaybackPreview> preview;
    if(loop_)preview=std::make_unique<LoopPlaybackPreview>(engine_,preparedDocument_,LoopPlaybackPreview::Kind::Automation);
    PluginEditEvent stale;while(plugin->popPluginEdit(stale)){}plugin->takePluginEditOverflow();
    eqTakeBus_=SIZE_MAX;pluginTakeChannel_=channelIndex_;pluginTakeBus_=effectBus;pluginTakeSlot_=effectSlot;pluginTakeParameters_.clear();
    for(const auto &[id,value]:parameters)pluginTakeParameters_.push_back(id);
    // All control-side allocations precede publication of the initial Write values.
    if(!effect && mode==AutomationWriteMode::Write && !engine_.previewTimelineParameters(channelIndex_,parameters))throw std::runtime_error("Cannot queue initial Write parameters; wait for playback or stop and reprepare");
    pluginTakeTimelineCleared_=false;
    if(preview){cancelPlaybackCompilation();engine_.setMidiLoopRecording(true);pluginLoopBaseline_=preparedDocument_;pluginLoopPreviewEnd_.reset();pluginLoopFinalizing_=false;pluginLoopPreview_=std::move(preview);}

    for(const auto &[id,value]:parameters)setTakeParameterRead(id,take->readsParameter(id));
    const bool guardNativeEdits=pluginTakeOutput_ && mode!=AutomationWriteMode::Write;
    if(effect)engine_.setEffectNativeTouchReadGuard(effectBus,effectSlot,guardNativeEdits,mode==AutomationWriteMode::Latch);
    else engine_.setNativeTouchReadGuard(channelIndex_,guardNativeEdits,mode==AutomationWriteMode::Latch);
    pluginTake_=std::move(take);status_=pluginTakeOutput_?"Recording plugin edit events":"Recording host parameter controls";
}
void AppShell::capturePluginAutomation(std::size_t channel,PluginEditKind kind,std::uint32_t id,double value){
    if(!pluginTake_ || eqTakeBus_!=SIZE_MAX || pluginTakeBus_!=SIZE_MAX || pluginTakeOutput_ || channel!=pluginTakeChannel_)return;
    PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->captureControl(event,pluginAutomationBeat())){
        for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);
        releaseTakeTimelineRead();
        status_="Automation take invalid; discard or stop recording";
        return;
    }
    setTakeParameterRead(id,pluginTake_->readsParameter(id));
    if(pluginWriteMode_==0 && (kind==PluginEditKind::Begin || kind==PluginEditKind::End) && !engine_.previewTimelineRead(channel,id,pluginTake_->readsParameter(id))){
        pluginTake_->invalidate();for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);
        releaseTakeTimelineRead();status_="Plugin control queue full; automation take rejected";
    }
}
void AppShell::startEqAutomationTake(std::size_t bus){
    if(pluginTake_ || pluginLoopPreview_)return;
    if(takeRestorePending())throw std::runtime_error("Plugin control queue full or parameter unavailable");
    if(!playing_ || recorder_ || midiTake_ || exportFuture_.valid() || recordingOpen_ || dragging_ || automationDragging_ || clipDragging_ || mixBefore_)throw std::runtime_error("Parameter recording requires linear playback without another recording or edit");
    if(bus>=document_.mixer.size() || !document_.mixer[bus].eqEnabled)throw std::runtime_error("Enable EQ before recording");
    const auto rate=device_?device_->sampleRate():48000;
    const TempoMap tempo(document_);
    std::optional<std::pair<Beat,Beat>> window;
    std::unique_ptr<LoopPlaybackPreview> preview;
    if(loop_){
        if(!preparedDocument_ || *preparedDocument_!=document_ || playbackCompileTicket_ || playbackReady_ || timedPlayback_ || engine_.playbackUpdatePending())
            throw std::runtime_error("Wait for playback updates before recording");
        const auto clock=engine_.playbackCursorSnapshot();
        if(!clock || !clock->accepting || !clock->loop || clock->loopEnd<=clock->loopStart)
            throw std::runtime_error("Wait for an audio callback before recording plugin events");
        window=std::pair{Beat::fromDouble(tempo.beatAt(double(clock->loopStart)/rate)),Beat::fromDouble(tempo.beatAt(double(clock->loopEnd)/rate))};
        preview=std::make_unique<LoopPlaybackPreview>(engine_,preparedDocument_,LoopPlaybackPreview::Kind::Automation);
    }

    std::vector<std::pair<std::uint32_t,double>> parameters;
    for(std::uint32_t band=0;band<document_.mixer[bus].eqBandCount;++band){const auto &b=document_.mixer[bus].eq[band];eqTakeValues_[band*3]=b.hz;eqTakeValues_[band*3+1]=b.gainDb;eqTakeValues_[band*3+2]=b.q;}
    for(std::uint32_t id=0;id<document_.mixer[bus].eqBandCount * 3;++id)parameters.emplace_back(id,eqTakeValues_[id]);
    pluginTakeStartFrame_=loop_?engine_.capturePosition():engine_.position();
    pluginTakeLatency_=engine_.eqInputLatencyFrames(bus);
    const auto compensated=pluginTakeStartFrame_-std::min<std::uint64_t>(pluginTakeStartFrame_,pluginTakeLatency_);
    auto take=std::make_unique<PluginAutomationTake>(document_,"",static_cast<AutomationWriteMode>(pluginWriteMode_),
        window?0:tempo.beatAt(double(compensated)/rate),parameters,rate,bus,window,window?std::optional<std::uint64_t>(compensated):std::nullopt);
    if(preview){
        cancelPlaybackCompilation();engine_.setMidiLoopRecording(true);pluginLoopBaseline_=preparedDocument_;
        pluginLoopPreviewEnd_.reset();pluginLoopFinalizing_=false;pluginLoopPreview_=std::move(preview);
    }
    eqTakeBus_=bus;pluginTakeOutput_=false;pluginTakeBus_=pluginTakeSlot_=SIZE_MAX;pluginTakeParameters_.clear();
    for(const auto &[id,value]:parameters){pluginTakeParameters_.push_back(id);setTakeParameterRead(id,take->readsParameter(id));}
    pluginTake_=std::move(take);status_="Recording EQ controls";
}
void AppShell::captureEqAutomation(EqAutomationTarget target,PluginEditKind kind,double value){
    if(!pluginTake_ || target.bus!=eqTakeBus_ || target.band>=document_.mixer[target.bus].eqBandCount || std::size_t(target.parameter)>2)return;
    const auto id=std::uint32_t(target.band*3+std::size_t(target.parameter));PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->captureControl(event,pluginAutomationBeat())){for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);engine_.updateMix(document_);status_="Automation take invalid; discard or stop recording";return;}
    // Let the current pass play until the first Touch movement.
    const bool touch=pluginWriteMode_==int(AutomationWriteMode::Touch);
    if(touch && kind==PluginEditKind::Begin)return;
    const bool read=pluginTake_->readsParameter(id);
    if(kind==PluginEditKind::Value)eqTakeValues_[id]=value;
    if(touch && read){
        // Touch End (also implicit for wheel edits) releases the temporary
        // manual value. Read alone cannot restore a missing or detached lane.
        const auto &band=document_.mixer[target.bus].eq[target.band];
        const double manual=target.parameter==EqParameter::Frequency?band.hz:
                            target.parameter==EqParameter::GainDb?band.gainDb:band.q;
        engine_.setEqLiveParameter(target,manual);
    }else if(kind==PluginEditKind::Value)engine_.setEqLiveParameter(target,value);
    setTakeParameterRead(id,read);
}
void AppShell::releaseTakeTimelineRead(){
    if(eqTakeBus_==SIZE_MAX && pluginTakeBus_==SIZE_MAX && !pluginTakeTimelineCleared_)
        pluginTakeTimelineCleared_=engine_.previewTimelineRead(pluginTakeChannel_,UINT32_MAX,true);
}
static bool effectHasCurve(const Document &document,std::size_t bus,std::size_t slot,std::uint32_t id){
    const auto &effect=document.mixer.at(bus).effects.at(slot);
    const auto key="plugin:"+std::to_string(id);
    return std::any_of(document.automation.begin(),document.automation.end(),[&](const auto &lane){
        return lane.channelId==effect.id && lane.parameter==key && lane.enabled && !lane.outsideArrangement && !lane.points.empty();
    });
}
bool AppShell::releaseTakeEffect(std::uint32_t id){
    const auto &plan=preparedDocument_?*preparedDocument_:document_;
    const auto automated=effectHasCurve(plan,pluginTakeBus_,pluginTakeSlot_,id);
    const auto bus=pluginTakeBus_,slot=pluginTakeSlot_;
    const auto release=[&]{return engine_.releaseEffectTakeParameter(bus,slot,id,automated);};
    bool accepted=false;
#ifdef _WIN64
    auto *source=engine_.effect(bus,slot);
    if(auto *owner=source && !automated?directPluginOwner(*source):nullptr){
        DirectEditorFrame frame;
        bool ready=false;
        frame.poll([&]{ready=owner->pollEditor([&]{accepted=release();});});
        if(!ready){
            engine_.cancelEffectTakeEdits(bus,slot,id);
            return false;
        }
    }else
#endif
    accepted=release();
    if(accepted)pluginTake_->setEffectEditPending(id,false);
    else {pluginTake_->invalidate();status_="Cannot restore the manual effect parameter";}
    return true;
}
void AppShell::setTakeParameterRead(std::uint32_t id,bool enabled){
    if(eqTakeBus_!=SIZE_MAX)engine_.setEqAutomationRead({eqTakeBus_,id/3,static_cast<EqParameter>(id%3)},enabled);
    else if(pluginTakeBus_==SIZE_MAX){
        // Prepared sources use ordered audio-owned manual overrides. Keep the
        // historical read template intact for independent loop reconstruction.
        if(!pluginLoopPreview_ && !engine_.hasPreparedProgramSource(pluginTakeChannel_))engine_.setParameterAutomationRead(pluginTakeChannel_,id,enabled);
    }
    else {
        if(enabled && pluginTake_ && pluginTake_->effectEditPending(id)){
            // An adopted loop pass may have added a curve since Record. Let
            // that curve reclaim the receiver without injecting a manual value.
            try{
                if(!releaseTakeEffect(id)){
#ifdef _WIN64
                    auto *owner=dynamic_cast<DirectPluginOwner *>(engine_.effect(pluginTakeBus_,pluginTakeSlot_));
                    if(!owner)throw std::runtime_error("Effect unavailable");
                    std::erase_if(panelCommits_,[&](const auto &c){
                        return c.track==pluginTakeBus_ && c.slot==pluginTakeSlot_ && c.parameter==id;
                    });
                    panelCommits_.push_back({owner->lifetime(),pluginTakeBus_,pluginTakeSlot_,id,0.,PanelCommit::Restore});
#endif
                }
            }catch(const std::exception &e){pluginTake_->invalidate();status_=e.what();}
        }
        engine_.setEffectParameterAutomationRead(pluginTakeBus_,pluginTakeSlot_,id,enabled);
    }
}
bool AppShell::captureEffectAutomation(std::size_t bus,std::size_t slot,PluginEditKind kind,std::uint32_t id,double value){
    if(!pluginTake_ || eqTakeBus_!=SIZE_MAX || bus!=pluginTakeBus_ || slot!=pluginTakeSlot_)return kind==PluginEditKind::Value;
    if(pluginTakeOutput_ || pluginTake_->failed() || !pluginTake_->armedParameter(id))return false;
    PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->captureControl(event,pluginAutomationBeat())){
        for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);
        status_="Automation take invalid; discard or stop recording";return false;
    }
    if(kind==PluginEditKind::Begin && pluginWriteMode_==int(AutomationWriteMode::Touch))return false;
    const bool read=pluginTake_->readsParameter(id);
    setTakeParameterRead(id,read);
    // A wheel tick includes its own Touch End. Sending a live value after
    // that release would leave an unautomated insert stuck at the punch.
    if(kind!=PluginEditKind::Value || read)return false;
    pluginTake_->setEffectEditPending(id,true);
    return true;
}
IInstrument *AppShell::matchingEffectPlugin(std::size_t bus,std::size_t slot) {
    if(!preparedDocument_ || bus>=preparedDocument_->mixer.size() || bus>=document_.mixer.size())return nullptr;
    const auto &old=preparedDocument_->mixer[bus].effects;
    const auto &current=document_.mixer[bus].effects;
    if(slot>=old.size() || slot>=current.size())return nullptr;
    const auto &expected=current[slot];
    if(!expected.enabled || old[slot].id!=expected.id || old[slot].asset!=expected.asset ||
       old[slot].index!=expected.index)return nullptr;
    return engine_.effect(bus,slot);
}
void AppShell::rememberEffectTweak(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,
                                   std::uint64_t timestamp) {
    if(!(value>=0. && value<=1.))return;
    if(!timestamp)timestamp=pluginEditNow();
    if(lastEffectTweak_ && timestamp<lastEffectTweak_->timestamp)return;
    const auto *plugin=matchingEffectPlugin(bus,slot);
    if(!plugin || !plugin->supportsParameterAutomation(parameter))return;
    const auto &id=document_.mixer[bus].effects[slot].id;
    if(lastEffectTweak_ && lastEffectTweak_->id==id && lastEffectTweak_->parameter==parameter) {
        lastEffectTweak_->value=value;
        lastEffectTweak_->timestamp=timestamp;
        return;
    }
    lastEffectTweak_=EffectTweak{id,parameter,value,timestamp};
}
bool AppShell::deferPluginEdit(const PluginEditEvent &event,bool canWait){
    if(canWait && event.projectFrame==MidiRecordingClock::awaitingCallback){
        // As in the MIDI recorder, keep just the queue head on the GUI thread.
        // Retry the original timestamp without extending the deadline on each poll.
        const auto now=std::chrono::steady_clock::now();
        if(!pendingPluginEdit_)pendingPluginEdit_=PendingPluginEdit{event,now+std::chrono::milliseconds(100)};
        if(now<pendingPluginEdit_->deadline)return true;
    }
    pendingPluginEdit_.reset();
    return false;
}
void AppShell::pluginAutomationTick(bool finalizing,IInstrument *interrupted,std::optional<PluginEditEvent> firstEdit){
    auto drain=[&](IInstrument *plugin,bool recording,std::size_t channel=SIZE_MAX,std::size_t bus=SIZE_MAX,std::size_t slot=SIZE_MAX){
        if(!plugin || (interrupted && plugin!=interrupted))return;
        const bool overflow=plugin->takePluginEditOverflow();
        if(plugin->takeStateDirty() || overflow){
            if(channel!=SIZE_MAX)pluginPitchEdited(channel);
            pendingPatternSync_.insert(plugin);
            pluginStateUnsaved_=true;
        }
        if(overflow){
            if(channel<document_.channels.size()){
                const auto &source=document_.channels[channel];midiInputHistory_.eraseTrack(source.id);
                const char *reason="Plugin edit history overflow. Reprepare MIDI input; existing recording is retained.";
                auto invalidate=[&](AudioEngine &target,std::size_t index){if(target.pluginInputSourceMatches(index,source))target.invalidatePluginInputHistory(index,reason);};
                invalidate(engine_,channel);
                if(auditionChannel_==source.id)invalidate(auditionEngine_,auditionChannelIndex_);
                if(midiAudioEngine_ && midiAudioTrack_==source.id)invalidate(*midiAudioEngine_,midiAudioChannel_);
                midiError_=reason;status_=reason;
            }else status_="Plugin edit event queue overflow";
            if(recording){pluginTake_->invalidate();status_="Plugin event queue overflow; automation take rejected";}
        }
        PluginEditEvent event;
        for(;;){
            if(recording && pendingPluginEdit_){
                event=pendingPluginEdit_->event;
                if(pluginTake_->failed())pendingPluginEdit_.reset();
            }else if(firstEdit){
                event=*firstEdit;
                firstEdit.reset();
            }else if(!plugin->popPluginEdit(event))break;
            const bool effect=bus<effectFeedbackCutoff_.size() && slot<effectFeedbackCutoff_[bus].size();
            const bool deferred=event.kind==PluginEditKind::DeferredValue;
            // An isolated editor can deliver the previous take after its plan
            // has retired. Reject it before it can stage another DSP change.
            if(effect && ((pluginLoopFinalizing_ && bus==pluginTakeBus_ && slot==pluginTakeSlot_) ||
               (effectFeedbackCutoff_[bus][slot] && event.timestampNs<=effectFeedbackCutoff_[bus][slot])))continue;
            if(event.kind==PluginEditKind::Value || deferred){
                if(!recording && !panelCommits_.empty()){
                    std::erase_if(panelCommits_,[&](const PanelCommit &c){
                        return c.kind==PanelCommit::FinalRestore && c.parameter==event.parameter &&
                               c.track==(effect?bus:channel) && c.slot==slot;
                    });
                }
                pendingPatternSync_.insert(plugin);
                if(channel!=SIZE_MAX)pluginPitchEdited(channel);
                // Regular native edits have already reached the receiver,
                // even if the timestamp or the rest of this take is invalid.
                if(recording && effect && !deferred)pluginTake_->setEffectEditPending(event.parameter,true);
            }
            // Capture before forwarding. The timeline's hold flag must already
            // reflect a Latch value, even when it arrived without a Begin.
            if(recording && !pluginTake_->failed()){
                // A VST editor can have no worker-side audio clock. Use only
                // the retained host callback history, never the time of draining.
                event.projectFrame=pluginTakeEventFrame(event,pluginTakeEditorClock_);
                if(deferPluginEdit(event,pluginTakeEditorClock_ && pluginTake_->looping() && !finalizing))break;
                const bool traceTake=std::getenv("CENTWEAVE_TRACE_PLUGIN_TAKE")!=nullptr;
                if(event.projectFrame<0){
                    if(traceTake)std::cerr<<"PLUGIN_TAKE_CLOCK_REJECT kind="<<int(event.kind)
                        <<" parameter="<<event.parameter<<" ns="<<event.timestampNs
                        <<" group="<<event.group<<" frame="<<event.projectFrame
                        <<" finalizing="<<finalizing<<'\n';
                    pluginTake_->invalidate();status_="Plugin event has no project clock";
                }
                else if(std::uint64_t(event.projectFrame)>=pluginTakeStartFrame_){
                    const auto beat=pluginTakeBeatAt(std::uint64_t(event.projectFrame));
                    if(traceTake)std::cerr<<"PLUGIN_TAKE kind="<<int(event.kind)<<" parameter="<<event.parameter<<" ns="<<event.timestampNs<<" eventFrame="<<event.projectFrame<<" beat="<<std::setprecision(15)<<beat<<" capture="<<engine_.capturePosition()<<" start="<<pluginTakeStartFrame_<<" value="<<event.value<<'\n';
                    if(deferred)event.kind=PluginEditKind::Value;
                    const bool wasTouching=pluginTake_->touchingParameter(event.parameter);
                    if(!pluginTake_->capture(event,beat)){
                        if(event.kind==PluginEditKind::Begin && wasTouching)status_="Duplicate plugin gesture begin; automation take rejected";
                        else if(event.kind==PluginEditKind::End && !wasTouching)status_="Unmatched plugin gesture end; automation take rejected";
                        else status_="Invalid plugin automation clock or value; automation take rejected";
                    }
                    else if(pluginLoopPreviewEnd_ && beat<*pluginLoopPreviewEnd_)pluginLoopPreviewEnd_.reset(); // Late native event revises the same completed pass.
                    setTakeParameterRead(event.parameter,pluginTake_->readsParameter(event.parameter));
                    if(channel!=SIZE_MAX && pluginWriteMode_==0 && (event.kind==PluginEditKind::Begin || event.kind==PluginEditKind::End) &&
                       !engine_.previewTimelineRead(channel,event.parameter,pluginTake_->readsParameter(event.parameter),event.timestampNs)){
                        pluginTake_->invalidate();status_="Plugin control queue full; automation take rejected";
                    }
                }
            }
            if(deferred){
                // Stage once, only after a deferred clock has resolved and the
                // recording transaction has accepted this value.
                if(recording && (pluginTake_->failed() || event.kind!=PluginEditKind::Value ||
                   !pluginTake_->armedParameter(event.parameter) || pluginTake_->readsParameter(event.parameter)))continue;
                const bool stopped=!playing_ && !enginePreviewing_ && !inputRunning_;
                if(!effect || !engine_.queueEffectEditorParameter(bus,slot,event.parameter,event.value,stopped,recording)){
                    status_="Pending effect editor parameter was rejected.";
                    if(recording)pluginTake_->invalidate();
                    continue;
                }
                if(recording)pluginTake_->setEffectEditPending(event.parameter,true);
            }
            if(!overflow && !recording && effect && event.timestampNs && (event.kind==PluginEditKind::Value || deferred)){
                // Deferred values only become manual once the plugin accepts them.
                if(!deferred)engine_.rememberEffectManualParameter(bus,slot,event.parameter,event.value);
                rememberEffectTweak(bus,slot,event.parameter,event.value,event.timestampNs);
            }
            if(!overflow && channel!=SIZE_MAX && event.kind==PluginEditKind::Value && !forwardPluginInputParameter(channel,event.parameter,event.value,event.timestampNs)){
                status_="Plugin control queue full or parameter unavailable";
                if(recording)pluginTake_->invalidate();
            }
        }
        if(recording && pluginTake_->failed()){
            if(channel!=SIZE_MAX)releaseTakeTimelineRead();
            if(pluginTakeBus_==SIZE_MAX)engine_.setNativeTouchReadGuard(pluginTakeChannel_,false);
            else engine_.setEffectNativeTouchReadGuard(pluginTakeBus_,pluginTakeSlot_,false);
            for(auto id:pluginTakeParameters_)setTakeParameterRead(id,true);
        }
    };
    for(std::size_t channel=0;channel<document_.channels.size();++channel){
        const bool sameSource=engine_.pluginInputSourceMatches(channel,document_.channels[channel]);
        auto *plugin=usingProjectSource(channel)?auditionEngine_.instrument(channel):engine_.instrument(channel);
        drain(plugin,sameSource && pluginTake_ && pluginTakeOutput_ && pluginTakeBus_==SIZE_MAX && channel==pluginTakeChannel_,sameSource?channel:SIZE_MAX);
    }
    for(std::size_t bus=0;bus<document_.mixer.size();++bus)
        for(std::size_t slot=0;slot<document_.mixer[bus].effects.size();++slot)
            drain(engine_.effect(bus,slot),pluginTake_ && pluginTakeOutput_ && pluginTakeBus_==bus && pluginTakeSlot_==slot,SIZE_MAX,bus,slot);
}
bool AppShell::applyTakeRestore(IInstrument &source,const PanelCommit &c,bool stopped){
    if(c.slot==SIZE_MAX)return source.setLiveParameter(c.parameter,c.value);
    if(c.loopEffect)return engine_.restoreEffectManualLive(c.track,c.slot,c.parameter,stopped);
    return engine_.releaseEffectTakeParameter(c.track,c.slot,c.parameter,c.automated,stopped);
}
void AppShell::restoreTakeParameter(std::size_t track,std::size_t slot,std::uint32_t id,double initial,
                                    bool automated,bool stopped,bool loopEffect){
    const bool instrument=slot==SIZE_MAX;
    auto *source=instrument?engine_.instrument(track):engine_.effect(track,slot);
    PanelCommit restore{{},track,slot,id,initial,PanelCommit::FinalRestore,0,automated,loopEffect};
#ifdef _WIN64
    if(auto *owner=dynamic_cast<DirectPluginOwner *>(source)){
        restore.lifetime=owner->lifetime();
        panelCommits_.push_back(restore);
    }else
#endif
    if(!source || !applyTakeRestore(*source,restore,stopped)){
        status_=instrument?"Plugin control queue full or parameter unavailable":"Cannot restore the manual effect parameter";
        return;
    }
    // The input and timeline queues belong to this GUI frame. By the time
    // a busy editor accepts its own copy, Stop may have reset both epochs.
    if(instrument && !automated && !forwardPluginInputParameter(track,id,initial))
        status_="Plugin control queue full or parameter unavailable";
}
AppShell::TakeResult AppShell::finishPluginAutomationTake(bool keep,bool continuePlayback){
    if(!pluginTake_)return TakeResult::None;
    // A bridge can still own the final fraction of a block. Only drain
    // the recorded receiver here, after the device has handed the graph
    // back. In particular never wait on a running loop or on discard.
    if(keep && pluginTakeOutput_ && !continuePlayback && (!device_ || !device_->running()) && !pluginTake_->failed()){
        auto *target=pluginTakeBus_==SIZE_MAX?engine_.instrument(pluginTakeChannel_):engine_.effect(pluginTakeBus_,pluginTakeSlot_);
        try{
            if(!target || !target->finishPluginEditCapture())pluginTake_->invalidate();
        }catch(const std::exception &){pluginTake_->invalidate();}
    }
    pluginAutomationTick(true);
    // A removed or replaced source cannot drain the retained event.
    if(pendingPluginEdit_){pendingPluginEdit_.reset();pluginTake_->invalidate();}
    const auto end=pluginAutomationBeat();
    if(eqTakeBus_==SIZE_MAX){if(pluginTakeBus_==SIZE_MAX)engine_.setNativeTouchReadGuard(pluginTakeChannel_,false);
        else engine_.setEffectNativeTouchReadGuard(pluginTakeBus_,pluginTakeSlot_,false);}
    releaseTakeTimelineRead();
    if(eqTakeBus_==SIZE_MAX && pluginTakeBus_==SIZE_MAX && !pluginTakeTimelineCleared_)pluginTake_->invalidate();
    auto take=std::move(pluginTake_);
    // The final restore below owns every edited parameter, including any
    // last live monitor request that never reached a busy controller.
    std::erase_if(panelCommits_,[](const PanelCommit &c){return c.kind==PanelCommit::Monitor || c.kind==PanelCommit::Restore;});
    if(pluginTakeBus_!=SIZE_MAX)engine_.cancelEffectTakeEdits(pluginTakeBus_,pluginTakeSlot_);
    for(auto id:pluginTakeParameters_)setTakeParameterRead(id,true);
    if(!pluginLoopPreview_)closeEffectFeedbackWindow();
    pluginTakeParameters_.clear();
    if(pluginLoopPreview_ && pluginTakeBus_!=SIZE_MAX){
        // Releasing an untouched latency control would needlessly fade out
        // the entire insert. Only keep the controls the take actually moved.
        take->visitEditedParameters([&](std::uint32_t id,double,bool,bool){pluginTakeParameters_.push_back(id);});
    }
    const bool eq=eqTakeBus_!=SIZE_MAX;
    if(eq){engine_.updateMix(document_);eqTakeBus_=SIZE_MAX;}
    auto restoreLive=[&](bool detachedOnly){
        // Loop effects are restored after the old playback plan retires in
        // pollPluginLoopPreview. Linear playback has no such transition.
        const bool effect=pluginTakeBus_!=SIZE_MAX;
        if(eq || (effect && pluginLoopPreview_))return;
        const auto channel=pluginTakeChannel_;
        if(effect){
            if(pluginTakeBus_>=document_.mixer.size() || pluginTakeSlot_>=document_.mixer[pluginTakeBus_].effects.size() ||
               !engine_.effectMatches(pluginTakeBus_,pluginTakeSlot_,document_.mixer[pluginTakeBus_].effects[pluginTakeSlot_]))return;
        }else if(channel>=document_.channels.size() || !engine_.pluginInputSourceMatches(channel,document_.channels[channel]))return;
        const bool stopped=keep && !continuePlayback && (!device_ || !device_->running());
        take->visitEditedParameters([&](std::uint32_t id,double initial,bool automated,bool detached){
            if(detachedOnly && !detached)return;
            try{
                // A prepared timeline has an independent editor. Restore that
                // copy too, without overwriting an active playback curve.
                if(!effect && automated && !engine_.hasPreparedProgramSource(channel))return;
                restoreTakeParameter(effect?pluginTakeBus_:channel,effect?pluginTakeSlot_:SIZE_MAX,id,initial,automated,stopped);
            }catch(const std::exception &e){status_=e.what();}
        });
        if(takeRestorePending())pollPanelCommits(stopped);
    };
    auto discard=[&]{
        if(pluginLoopPreview_){pluginLoopFinalizing_=true;pluginLoopPreview_->restore(pluginLoopBaseline_);}
        restoreLive(false);
    };
    if(!keep){status_="Automation take discarded";discard();return TakeResult::Finished;}
    bool committed=false;
    try{
        auto next=take->finish(document_,end);
        const bool skipped=take->skippedDetachedParameters();
        if(skipped && nextRecordingLoopRange_)nextRecordingLoopRange_->preserveTakeStatus=true;
        if(next==document_){
            status_=skipped?"No automation recorded. Place the detached clips in the arrangement first.":
                            "Automation take empty; project unchanged";
            discard();return skipped?TakeResult::Detached:TakeResult::Finished;
        }
        const auto before=document_;
        document_=std::move(next);committed=true;history_.commit(before,document_);editCommitted_=true;
        historyFollowLatest_=true;
        refreshSaveState();
        status_=skipped?"Automation recorded. Detached clips were skipped. Place them in the arrangement to record them.":
                        "Automation take recorded; Undo removes the take";
        if(pluginLoopPreview_){
            pluginLoopFinalizing_=true;
            pluginLoopPreview_->request(std::make_shared<const Document>(document_));
            if(skipped)restoreLive(true);
        }else{
            // The old plan may have no curve to reclaim an edited control.
            // Restore its manual value while the mixer publishes the new plan.
            restoreLive(false);
            if(continuePlayback && playing_ && preparedDocument_)updatePlaybackAfterEdit(before);
            // A stopped take still owns the old graph, including manual values
            // that have never been saved. Rebind its lanes on the next Play.
            else if(continuePlayback)preparedDocument_.reset();
        }
        recoveryWriter_.submit(document_,storageDirectory(StorageLocation::Recovery) / "recovery.cwv");
        return skipped?TakeResult::Detached:TakeResult::Finished;
    }catch(const std::exception &e){
        if(!committed)discard();
        status_=e.what();
        if(nextRecordingLoopRange_)nextRecordingLoopRange_->preserveTakeStatus=true;
        return TakeResult::Failed;
    }
}
void AppShell::pollPluginLoopPreview(){
    if(!pluginLoopPreview_)return;
    auto recover=[this](std::string error){
        if(nextRecordingLoopRange_)nextRecordingLoopRange_->preserveTakeStatus=true;
        if(pluginTake_ && !pluginLoopFinalizing_){
            // A rejected preview has never changed the project. Use the
            // normal discard transaction to release the take and restore audio.
            pluginTake_->invalidate();
            finishPluginAutomationTake(false);
            status_=std::move(error);
        }else{
            // A failed final publication cannot be retried every GUI tick.
            // Keep any committed edit and force the next Play to rebuild it.
            stop();
            status_=std::move(error)+" Playback stopped. Play to prepare the project again.";
        }
    };
    try{
        if(pluginTake_ && !pluginTake_->failed() && !pluginLoopFinalizing_){
            const auto frame=engine_.capturePosition();
            const auto end=pluginTake_->completedEndAtFrame(frame-std::min<std::uint64_t>(frame,pluginTakeLatency_));
            if(end && (!pluginLoopPreviewEnd_ || *end>*pluginLoopPreviewEnd_)){
                auto next=std::make_shared<const Document>(pluginTake_->snapshot(document_,*end));
                pluginLoopPreview_->request(std::move(next));pluginLoopPreviewEnd_=end;
            }
        }
        pluginLoopPreview_->pump();preparedDocument_=pluginLoopPreview_->actual();
        if(!pluginLoopPreview_->error().empty()){
            recover(pluginLoopPreview_->error());
            return;
        }
        if(pluginLoopFinalizing_ && pluginLoopPreview_->settled() && !engine_.playbackUpdatePending()){
            if(pluginTakeBus_!=SIZE_MAX){
                for(auto id:pluginTakeParameters_){
                    const bool automated=effectHasCurve(*preparedDocument_,pluginTakeBus_,pluginTakeSlot_,id);
                    // An early discard can settle without ever publishing a
                    // curve, so no engine plan transition would restore it.
                    restoreTakeParameter(pluginTakeBus_,pluginTakeSlot_,id,0.,automated,false);
                }
                closeEffectFeedbackWindow();
                pluginTakeParameters_.clear();
            }
            pluginLoopPreview_.reset();pluginLoopBaseline_.reset();pluginLoopPreviewEnd_.reset();pluginLoopFinalizing_=false;engine_.setMidiLoopRecording(false);
            if(takeRestorePending())pollPanelCommits(false);
        }
    }catch(const std::exception &e){recover(e.what());}
}
void AppShell::clearPluginLoopPreviewStopped(){
    if(!pluginLoopPreview_)return;
    closeEffectFeedbackWindow();
    // Stop can precede adoption of the final loop plan. The normal control
    // tick will no longer receive a dry acknowledgement from the device.
    if(pluginTakeBus_!=SIZE_MAX && pluginLoopBaseline_ && pluginTakeBus_<pluginLoopBaseline_->mixer.size() &&
       pluginTakeSlot_<pluginLoopBaseline_->mixer[pluginTakeBus_].effects.size()){
        const auto &effect=pluginLoopBaseline_->mixer[pluginTakeBus_].effects[pluginTakeSlot_];
        if(engine_.effectMatches(pluginTakeBus_,pluginTakeSlot_,effect))for(auto id:pluginTakeParameters_){
            try{
                restoreTakeParameter(pluginTakeBus_,pluginTakeSlot_,id,0.,false,true,true);
            }catch(const std::exception &e){status_=e.what();}
        }
    }
    pluginLoopPreview_->resetStopped();pluginLoopPreview_.reset();pluginLoopBaseline_.reset();pluginLoopPreviewEnd_.reset();pluginLoopFinalizing_=false;
    pluginTakeParameters_.clear();engine_.setMidiLoopRecording(false);preparedDocument_.reset();
    if(takeRestorePending())pollPanelCommits(true);
}
}
