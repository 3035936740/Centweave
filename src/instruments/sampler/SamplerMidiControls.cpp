// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerInstrument.h"
#include <algorithm>
#include <stdexcept>
namespace cw {
bool SamplerInstrument::supportsMidiController(unsigned cc) const {
    return ControlState::supports(cc);
}
std::size_t SamplerInstrument::controller(MidiControlAddress address,bool create) {
    if(address.channel>15)return controllers_.size();
    for(std::size_t i=0;i<controllers_.size();++i)if(controllers_[i].active && controllers_[i].address==address)return i;
    if(create)for(std::size_t i=0;i<controllers_.size();++i)if(!controllers_[i].active){
        controllers_[i]={address,{},++controllerGeneration_,true};return i;
    }
    return controllers_.size();
}
bool SamplerInstrument::controlledBy(const Voice &voice,std::size_t index) const {
    return voice.id && voice.controller==index && voice.controllerGeneration==controllers_[index].generation;
}
void SamplerInstrument::applyControls(Voice &voice,const ControlState &state) {
    const double volume=double(state.volume)/100,expression=double(state.expression)/127;
    const int pressure=std::max(voice.memberPressure,state.masterPressure);
    const int brightness=std::clamp(voice.memberBrightness+(state.masterBrightness<0?64:state.masterBrightness)-64,0,127);
    const double gain=volume*volume*expression*expression*(1+.5*pressure/127);
    voice.tone=.75*(brightness-64)/64;
    // Stereo balance: unity at 64, never boost a side; preserve original L/R.
    voice.ccLeft=gain*(state.pan<=64?1:double(127-state.pan)/63);
    voice.ccRight=gain*(state.pan>=64?1:double(state.pan)/64);
}
bool SamplerInstrument::setPlaybackMasterExpression(MidiControlAddress address,double value,bool brightness) {
    const auto index=controller(address,false);
    if(index==controllers_.size() || !controllers_[index].values.setMaster(value,brightness))return false;
    for(auto &voice:voices_)if(controlledBy(voice,index) && voice.stage!=Stage::Release)
        applyControls(voice,controllers_[index].values);
    return true;
}
bool SamplerInstrument::setMemberExpression(std::uint64_t id,double value,bool brightness) {
    if(!id || !std::isfinite(value) || value<0 || value>1)return false;
    for(auto &voice:voices_)if(voice.id==id && !voice.keyReleased && !voice.editTail &&
        voice.controller<controllers_.size() && controlledBy(voice,voice.controller)){
        (brightness?voice.memberBrightness:voice.memberPressure)=int(std::lround(value*127));
        applyControls(voice,controllers_[voice.controller].values);
        return true;
    }
    return false;
}
bool SamplerInstrument::beginMidiControls(MidiControlAddress address) {
    if(controller(address,true)<controllers_.size())return true;
    controllerError_=true;return false;
}
void SamplerInstrument::startRelease(Voice &voice) {
    if(!voice.id || voice.stage==Stage::Release)return;
    voice.keyReleased=true;voice.sostenuto=false;
    if(voice.shape.releaseFrames==0){voice.id=0;return;}
    voice.releaseStart=voice.envelope;voice.envelopeFrame=0;voice.stage=Stage::Release;
}
void SamplerInstrument::releaseIfUnheld(Voice &voice) {
    if(!voice.id || !voice.keyReleased || voice.stage==Stage::Release)return;
    if(voice.controller<controllers_.size()){
        const auto &state=controllers_[voice.controller];
        if(state.active && state.generation==voice.controllerGeneration && (state.values.sustain>=64 || (state.values.sostenuto>=64 && voice.sostenuto)))return;
    }
    startRelease(voice);
}
bool SamplerInstrument::hasPedalHeldVoice(std::uint64_t context) const noexcept {
    return std::any_of(voices_.begin(),voices_.end(),[context](const auto &voice){
        return voice.id && voice.midi.context==context && voice.keyReleased && voice.stage!=Stage::Release;
    });
}
bool SamplerInstrument::controlChange(MidiControlAddress address,unsigned cc,unsigned value) {
    if(!supportsMidiController(cc) || value>127 || address.channel>15){controllerError_=true;return false;}
    if(!beginMidiControls(address))return false;
    const auto index=controller(address,false);auto &state=controllers_[index].values;
    const bool capture=cc==66 && state.sostenuto<64 && value>=64;
    state.apply(cc,value);
    for(auto &voice:voices_)if(controlledBy(voice,index)){
        if(cc==120){voice.id=0;continue;}
        if(cc==121){voice.memberPressure=0;voice.memberBrightness=64;}
        if(capture && !voice.keyReleased && voice.stage!=Stage::Release)voice.sostenuto=true;
        if((cc==66 && value<64) || cc==121)voice.sostenuto=false;
        if(cc==123)voice.keyReleased=true;
        applyControls(voice,state);
        releaseIfUnheld(voice);
    }
    return true;
}
void SamplerInstrument::endMidiControls(MidiControlAddress address) {
    const auto index=controller(address,false);if(index==controllers_.size())return;
    // Release tails retain cached gain; a recycled control slot has a new generation.
    for(auto &voice:voices_)if(controlledBy(voice,index))startRelease(voice);
    controllers_[index].active=false;
}
void SamplerInstrument::clearMidiControls(bool playbackOnly) {
    for(auto &state:controllers_)if(state.active && (!playbackOnly || state.address.context))endMidiControls(state.address);
    controllerError_=false;
}
std::vector<std::uint8_t> SamplerInstrument::midiControlState(MidiControlAddress address) const {
    for(const auto &state:controllers_)if(state.active && state.address==address){const auto &v=state.values;
        const auto bytes=v.bytes();return {bytes.begin(),bytes.begin()+v.encodedSize()};
    }
    throw std::runtime_error("Sampler controller context not active");
}
bool SamplerInstrument::restoreMidiControlState(MidiControlAddress address,std::span<const std::uint8_t> bytes) {
    const auto parsed=ControlState::parse(bytes);if(address.channel>15 || !parsed){
        controllerError_=true;return false;
    }
    // Check capacity before ending an existing context or altering any voice.
    if(controller(address,false)==controllers_.size() && std::none_of(controllers_.begin(),controllers_.end(),[](const auto &state){return !state.active;})){
        controllerError_=true;return false;
    }
    endMidiControls(address);if(!beginMidiControls(address))return false;
    controllers_[controller(address,false)].values=*parsed;return true;
}
bool SamplerInstrument::prepareMidiControlEdits(std::span<const MidiControlEdit> edits) const {
    std::size_t available=std::count_if(controllers_.begin(),controllers_.end(),[](const auto &s){return !s.active;}),needed=0;
    for(const auto &e:edits){if(e.address.channel>15 || (!e.state.empty() && !ControlState::parse(e.state)))return false;
        const auto found=std::find_if(controllers_.begin(),controllers_.end(),[&](const auto &s){return s.active && s.address==e.address;});
        if(e.state.empty()){if(found!=controllers_.end())++available;}else if(found==controllers_.end())++needed;
    }
    return needed<=available;
}
void SamplerInstrument::applyMidiControlEdits(std::span<const MidiControlEdit> edits){
    // Do not call endMidiControls: voice gates are reconciled after all snapshots.
    for(const auto &e:edits)if(e.state.empty()){const auto i=controller(e.address,false);if(i<controllers_.size())controllers_[i].active=false;}
    for(const auto &e:edits)if(!e.state.empty()){
        const auto i=controller(e.address,true);if(i==controllers_.size()){controllerError_=true;continue;}
        controllers_[i].values=*ControlState::parse(e.state);
        for(auto &voice:voices_)if(controlledBy(voice,i))applyControls(voice,controllers_[i].values);
    }
}
bool SamplerInstrument::inheritAuditionControls(const SamplerInstrument &previous,std::uint64_t scope) noexcept {
    for(const auto &old:previous.controllers_){
        if(!old.active || old.address.context!=scope)continue;
        const auto index=controller(old.address,true);
        if(index==controllers_.size())return false;
        controllers_[index].values=old.values;
    }
    return true;
}
bool SamplerInstrument::hasVoiceInScope(std::uint64_t scope) const noexcept {
    return std::ranges::any_of(voices_,[scope](const auto &voice){return voice.id && voice.midi.context==scope;});
}
bool SamplerInstrument::canStageAuditionNotes(std::size_t count) const noexcept {
    return std::size_t(std::ranges::count_if(voices_,[](const auto &voice){return !voice.id;}))>=count;
}
bool SamplerInstrument::restoreMidiNoteState(std::uint64_t id,bool released,bool sostenuto) {
    for(auto &voice:voices_)if(id && voice.id==id && voice.stage!=Stage::Release && voice.controller<controllers_.size()){
        const auto &state=controllers_[voice.controller];
        if(!state.active || state.generation!=voice.controllerGeneration)continue;
        voice.sostenuto=sostenuto && state.values.sostenuto>=64;
        if(released)noteOff(id);return true;
    }
    return false;
}
}
