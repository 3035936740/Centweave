// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include <chrono>
namespace cw {
double AppShell::pluginTakeBeatAt(std::uint64_t frame) const {
    return pluginTakeTempo_->beatAt(double(frame>pluginTakeLatency_?frame-pluginTakeLatency_:0)/(device_?device_->sampleRate():48000));
}
double AppShell::pluginAutomationBeat() const {return pluginTakeBeatAt(engine_.position());}
void AppShell::startPluginAutomationTake(std::size_t effectBus,std::size_t effectSlot){
    if(pluginTake_)return;
    if(!playing_ || loop_ || recorder_ || midiTake_ || exportFuture_.valid() || recordingOpen_ || dragging_ || automationDragging_ || clipDragging_ || mixBefore_)
        throw std::runtime_error("Parameter recording requires linear playback without another recording or edit");
    const bool effect=effectBus!=SIZE_MAX;
    if(effect && (effectBus>=document_.mixer.size() || effectSlot>=document_.mixer[effectBus].effects.size()))throw std::runtime_error("Effect unavailable");
    auto *plugin=effect?engine_.effect(effectBus,effectSlot):engine_.instrument(channelIndex_);
    if(!plugin)throw std::runtime_error("Plugin unavailable");
    std::vector<std::pair<std::uint32_t,double>> parameters;
    for(const auto &parameter:plugin->parameterSnapshot())if(plugin->supportsParameterAutomation(parameter.id))parameters.emplace_back(parameter.id,parameter.value);
    pluginTakeOutput_=pluginRecordOutput_;
    pluginTakeStartFrame_=engine_.position();
    const bool vst3=effect?pathFromUtf8(document_.mixer[effectBus].effects[effectSlot].asset).extension()==".vst3":document_.channels[channelIndex_].kind=="vst3";
    if(pluginTakeOutput_ && vst3){
        const auto stamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        const auto frame=plugin->uiEventFrameAt(stamp);
        if(frame<0)throw std::runtime_error("Wait for an audio callback before recording plugin events");
        pluginTakeStartFrame_=std::uint64_t(frame);
    }
    pluginTakeLatency_=effect?engine_.effectInputLatencyFrames(effectBus,effectSlot):0;
    const auto origin=TempoMap(document_).beatAt(double(pluginTakeStartFrame_>pluginTakeLatency_?pluginTakeStartFrame_-pluginTakeLatency_:0)/(device_?device_->sampleRate():48000));
    auto take=std::make_unique<PluginAutomationTake>(document_,effect?document_.mixer[effectBus].effects[effectSlot].id:document_.channels[channelIndex_].id,
        pluginWriteMode_==0?AutomationWriteMode::Touch:AutomationWriteMode::Write,origin,parameters,device_?device_->sampleRate():48000);
    PluginEditEvent stale;while(plugin->popPluginEdit(stale)){}plugin->takePluginEditOverflow();
    pluginTakeTempo_=std::make_unique<TempoMap>(document_);
    eqTakeBus_=SIZE_MAX;pluginTakeChannel_=channelIndex_;pluginTakeBus_=effectBus;pluginTakeSlot_=effectSlot;pluginTakeParameters_.clear();
    for(const auto &[id,value]:parameters){pluginTakeParameters_.push_back(id);setTakeParameterRead(id,take->readsParameter(id));}
    if(effect)engine_.setEffectNativeTouchReadGuard(effectBus,effectSlot,pluginTakeOutput_ && pluginWriteMode_==0);
    else engine_.setNativeTouchReadGuard(channelIndex_,pluginTakeOutput_ && pluginWriteMode_==0);
    pluginTake_=std::move(take);status_=pluginTakeOutput_?"Recording plugin edit events":"Recording host parameter controls";
}
void AppShell::capturePluginAutomation(std::size_t channel,PluginEditKind kind,std::uint32_t id,double value){
    if(!pluginTake_ || eqTakeBus_!=SIZE_MAX || pluginTakeBus_!=SIZE_MAX || pluginTakeOutput_ || channel!=pluginTakeChannel_)return;
    PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->capture(event,pluginAutomationBeat())){
        for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);
        status_="Automation take invalid; discard or stop recording";
        return;
    }
    engine_.setParameterAutomationRead(channel,id,pluginTake_->readsParameter(id));
}
void AppShell::startEqAutomationTake(std::size_t bus){
    if(pluginTake_)return;
    if(!playing_ || loop_ || recorder_ || midiTake_ || exportFuture_.valid() || recordingOpen_ || dragging_ || automationDragging_ || clipDragging_ || mixBefore_)throw std::runtime_error("Parameter recording requires linear playback without another recording or edit");
    if(bus>=document_.mixer.size() || !document_.mixer[bus].eqEnabled)throw std::runtime_error("Enable EQ before recording");
    std::vector<std::pair<std::uint32_t,double>> parameters;
    for(std::uint32_t band=0;band<3;++band){const auto &b=document_.mixer[bus].eq[band];eqTakeValues_[band*3]=b.hz;eqTakeValues_[band*3+1]=b.gainDb;eqTakeValues_[band*3+2]=b.q;}
    for(std::uint32_t id=0;id<9;++id)parameters.emplace_back(id,eqTakeValues_[id]);
    pluginTakeStartFrame_=engine_.position();pluginTakeLatency_=engine_.eqInputLatencyFrames(bus);
    auto tempo=std::make_unique<TempoMap>(document_);
    const auto origin=tempo->beatAt(double(pluginTakeStartFrame_>pluginTakeLatency_?pluginTakeStartFrame_-pluginTakeLatency_:0)/(device_?device_->sampleRate():48000));
    auto take=std::make_unique<PluginAutomationTake>(document_,"",pluginWriteMode_==0?AutomationWriteMode::Touch:AutomationWriteMode::Write,origin,parameters,device_?device_->sampleRate():48000,bus);
    eqTakeBus_=bus;pluginTakeOutput_=false;pluginTakeBus_=pluginTakeSlot_=SIZE_MAX;pluginTakeTempo_=std::move(tempo);pluginTakeParameters_.clear();
    for(const auto &[id,value]:parameters){pluginTakeParameters_.push_back(id);setTakeParameterRead(id,take->readsParameter(id));}
    pluginTake_=std::move(take);status_="Recording EQ controls";
}
void AppShell::captureEqAutomation(EqAutomationTarget target,PluginEditKind kind,double value){
    if(!pluginTake_ || target.bus!=eqTakeBus_ || target.band>=3 || std::size_t(target.parameter)>2)return;
    const auto id=std::uint32_t(target.band*3+std::size_t(target.parameter));PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->capture(event,pluginAutomationBeat())){for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);engine_.updateMix(document_);status_="Automation take invalid; discard or stop recording";return;}
    if(kind==PluginEditKind::Value){eqTakeValues_[id]=value;engine_.setEqLiveParameter(target,value);}
    setTakeParameterRead(id,pluginTake_->readsParameter(id));
}
void AppShell::setTakeParameterRead(std::uint32_t id,bool enabled){
    if(eqTakeBus_!=SIZE_MAX)engine_.setEqAutomationRead({eqTakeBus_,id/3,static_cast<EqParameter>(id%3)},enabled);
    else if(pluginTakeBus_==SIZE_MAX)engine_.setParameterAutomationRead(pluginTakeChannel_,id,enabled);
    else engine_.setEffectParameterAutomationRead(pluginTakeBus_,pluginTakeSlot_,id,enabled);
}
void AppShell::captureEffectAutomation(std::size_t bus,std::size_t slot,PluginEditKind kind,std::uint32_t id,double value){
    if(!pluginTake_ || eqTakeBus_!=SIZE_MAX || pluginTakeOutput_ || bus!=pluginTakeBus_ || slot!=pluginTakeSlot_)return;
    PluginEditEvent event;event.kind=kind;event.parameter=id;event.value=value;
    if(!pluginTake_->capture(event,pluginAutomationBeat())){
        for(auto parameter:pluginTakeParameters_)setTakeParameterRead(parameter,true);
        status_="Automation take invalid; discard or stop recording";return;
    }
    setTakeParameterRead(id,pluginTake_->readsParameter(id));
}
void AppShell::pluginAutomationTick(){
    auto drain=[&](IInstrument *plugin,bool recording){
        if(!plugin)return;
        if(plugin->takePluginEditOverflow() && recording){pluginTake_->invalidate();status_="Plugin event queue overflow; automation take rejected";}
        PluginEditEvent event;
        while(plugin->popPluginEdit(event)){
            if(!recording || pluginTake_->failed())continue;
            if(event.projectFrame<0){pluginTake_->invalidate();status_="Plugin event has no project clock";continue;}
            if(std::uint64_t(event.projectFrame)<pluginTakeStartFrame_)continue;
            const double beat=pluginTakeBeatAt(std::uint64_t(event.projectFrame));
            if(!pluginTake_->capture(event,beat))status_="Automation take invalid; discard or stop recording";
            if(pluginWriteMode_!=0)setTakeParameterRead(event.parameter,pluginTake_->readsParameter(event.parameter));
        }
        if(recording && pluginTake_->failed()){
            if(pluginTakeBus_==SIZE_MAX)engine_.setNativeTouchReadGuard(pluginTakeChannel_,false);
            else engine_.setEffectNativeTouchReadGuard(pluginTakeBus_,pluginTakeSlot_,false);
            for(auto id:pluginTakeParameters_)setTakeParameterRead(id,true);
        }
    };
    for(std::size_t channel=0;channel<document_.channels.size();++channel)
        drain(engine_.instrument(channel),pluginTake_ && pluginTakeOutput_ && pluginTakeBus_==SIZE_MAX && channel==pluginTakeChannel_);
    for(std::size_t bus=0;bus<document_.mixer.size();++bus)
        for(std::size_t slot=0;slot<document_.mixer[bus].effects.size();++slot)
            drain(engine_.effect(bus,slot),pluginTake_ && pluginTakeOutput_ && pluginTakeBus_==bus && pluginTakeSlot_==slot);
}
void AppShell::finishPluginAutomationTake(bool keep){
    if(!pluginTake_)return;
    pluginAutomationTick();
    const auto end=pluginAutomationBeat();
    if(eqTakeBus_==SIZE_MAX){if(pluginTakeBus_==SIZE_MAX)engine_.setNativeTouchReadGuard(pluginTakeChannel_,false);
        else engine_.setEffectNativeTouchReadGuard(pluginTakeBus_,pluginTakeSlot_,false);}
    auto take=std::move(pluginTake_);pluginTakeTempo_.reset();
    for(auto id:pluginTakeParameters_)setTakeParameterRead(id,true);
    pluginTakeParameters_.clear();
    if(eqTakeBus_!=SIZE_MAX){engine_.updateMix(document_);eqTakeBus_=SIZE_MAX;}
    if(!keep){status_="Automation take discarded";return;}
    try{
        auto next=take->finish(document_,end);
        if(next==document_){status_="Automation take empty; project unchanged";return;}
        const auto before=document_;
        document_=std::move(next);history_.commit(before,document_);editCommitted_=true;
        refreshSaveState();preparedDocument_.reset();
        recoveryWriter_.submit(document_,user_/"recovery.cwv");
        status_="Automation take recorded; Undo removes the take";
    }catch(const std::exception &e){status_=e.what();}
}
}
