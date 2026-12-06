// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Model.h"
#include <algorithm>
#include <cmath>
extern "C" {
FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void);
FLUIDSYNTH_API int cw_fluid_midi_state_valid(const void *,size_t);
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *,int,void *,size_t);
FLUIDSYNTH_API int cw_fluid_write_midi_state(fluid_synth_t *,int,const void *,size_t);
FLUIDSYNTH_API int cw_fluid_retarget_midi_state(fluid_synth_t *,int,const void *,size_t,float,float,int,int);
}
namespace cw {
bool Sf2Instrument::validControlState(std::span<const std::uint8_t> b) const noexcept {
    if(b.size()!=12+cw_fluid_midi_state_size() || b[0]!='C' || b[1]!='W' || b[2]!='S' || b[3]!='P' || (b[4]!=1 && b[4]!=2) || b[5]>128 || b[9]>128 || (b[4]==1 && (b[5] || b[9])) || (b[4]==2 && !b[5] && !b[9]))return false;
    const int bank=b[6]+(int(b[7])<<8),program=b[8],pending=b[10]+(int(b[11])<<8);
    return bank<=16383 && program<=127 && pending<=16383 && hasPreset(bank,program) && cw_fluid_midi_state_valid(b.data()+12,b.size()-12)==FLUID_OK;
}
void Sf2Instrument::retargetSlot(std::size_t i,std::span<const std::uint8_t> state,std::int64_t pressureReset,std::int64_t brightnessReset) noexcept {
    if(state.empty())state=defaultMidiState_;auto &slot=slots_[i];
    slot.pressure=combineExpression(slot.pressureFrame>=pressureReset?slot.authoredPressure:-1,int(state[5])-1,false);
    slot.brightness=combineExpression(slot.brightnessFrame>=brightnessReset?slot.authoredBrightness:-1,int(state[9])-1,true);
    const double cents=1200*std::log2(slot.hz/standardHz(slot.key)),coarse=std::clamp(std::round(cents/100),-120.,120.);
    if(cw_fluid_retarget_midi_state(synth_,int(i),state.data()+12,state.size()-12,float(coarse),float(cents-coarse*100),slot.pressure,slot.brightness)!=FLUID_OK)controllerError_=true;
    else {applyTone(int(i));if(slot.noteVolume!=1.)applyNoteVolume(i);if(slot.notePan!=0.)applyNotePan(i);}
}
void Sf2Instrument::retargetSlotFromController(std::size_t i) noexcept {
    const auto &c=controllers_[slots_[i].state];retargetScratch_[5]=std::uint8_t(c.masterPressure+1);retargetScratch_[9]=std::uint8_t(c.masterBrightness+1);retargetScratch_[4]=(retargetScratch_[5] || retargetScratch_[9])?2:1;if(cw_fluid_read_midi_state(synth_,128+int(slots_[i].state),retargetScratch_.data()+12,retargetScratch_.size()-12)!=FLUID_OK){controllerError_=true;return;}retargetSlot(i,retargetScratch_,c.pressureReset,c.brightnessReset);
}
void Sf2Instrument::setPlaybackExpression(std::uint64_t id,unsigned type,double value,std::int64_t frame){
    if(!std::isfinite(value) || value<0 || value>1 || (type!=1 && type!=2)){controllerError_=true;return;}
    for(std::size_t i=0;i<slots_.size();++i){auto &s=slots_[i];if(!id || s.id!=id || s.noteOffSent)continue;const auto &c=controllers_[s.state];const int v=int(std::lround(value*127));
        const auto reset=type==1?c.pressureReset:c.brightnessReset;int &effective=type==1?s.pressure:s.brightness;const bool hadOverride=effective>=0;
        if(type==1){s.authoredPressure=v;s.pressureFrame=frame;}else{s.authoredBrightness=v;s.brightnessFrame=frame;}
        effective=combineExpression(frame>=reset?v:-1,type==1?c.masterPressure:c.masterBrightness,type==2);
        if(effective>=0){const auto result=type==1?fluid_synth_channel_pressure(synth_,int(i),effective):fluid_synth_cc(synth_,int(i),74,effective);if(result!=FLUID_OK)controllerError_=true;}
        else if(hadOverride)retargetSlotFromController(i);
    }
}
bool Sf2Instrument::prepareMidiControlEdits(std::span<const MidiControlEdit> edits) const {
    std::size_t available=std::count_if(controllers_.begin(),controllers_.end(),[](const auto &c){return !c.active;}),needed=0;
    for(const auto &e:edits){if(e.address.channel>15 || (!e.state.empty() && !validControlState(e.state)))return false;
        const bool found=std::any_of(controllers_.begin(),controllers_.end(),[&](const auto &c){return c.active && c.address==e.address;});
        if(e.state.empty()){if(found)++available;}else if(!found)++needed;
    }return needed<=available;
}
void Sf2Instrument::applyMidiControlEdits(std::span<const MidiControlEdit> edits){
    for(const auto &e:edits)if(e.state.empty()){const auto i=controller(e.address,false);if(i<controllers_.size())controllers_[i].active=false;}
    for(const auto &e:edits)if(!e.state.empty()){
        const auto i=controller(e.address,true);if(i==controllers_.size()){controllerError_=true;continue;}const auto b=e.state;const int bank=b[6]+(int(b[7])<<8),program=b[8],pending=b[10]+(int(b[11])<<8),channel=128+int(i);
        if(fluid_synth_program_select(synth_,channel,soundFontId_,bank,program)!=FLUID_OK || cw_fluid_write_midi_state(synth_,channel,b.data()+12,b.size()-12)!=FLUID_OK || fluid_synth_bank_select(synth_,channel,pending)!=FLUID_OK){controllerError_=true;continue;}
        controllers_[i].bank=bank;controllers_[i].program=program;controllers_[i].masterPressure=int(b[5])-1;controllers_[i].masterBrightness=int(b[9])-1;
        controllers_[i].pressureReset=e.pressureReset;controllers_[i].brightnessReset=e.brightnessReset;
        for(std::size_t j=0;j<slots_.size();++j)if(slots_[j].id && slots_[j].state==i && slots_[j].generation==controllers_[i].generation)retargetSlot(j,b,e.pressureReset,e.brightnessReset);
    }
}
void Sf2Instrument::bindPlaybackVoice(std::uint64_t id,const PlaybackVoiceIdentity &identity){
    Slot *latest=nullptr;for(auto &s:slots_)if(id && s.id==id && !s.noteOffSent && (!latest || s.age>latest->age))latest=&s;if(latest)latest->playback=identity;
}
std::size_t Sf2Instrument::playbackVoices(std::span<PlaybackVoiceRef> out) const noexcept {
    std::array<fluid_voice_t *,512> voices{};std::array<bool,128> active{};fluid_synth_get_voicelist(synth_,voices.data(),int(voices.size()),-1);
    for(auto *v:voices)if(v && fluid_voice_is_playing(v)){const auto channel=fluid_voice_get_channel(v);if(channel>=0 && channel<128)active[std::size_t(channel)]=true;}
    std::size_t count=0;for(std::size_t i=0;i<slots_.size();++i){const auto &s=slots_[i];if(s.id && s.playback.valid && active[i]){if(count<out.size())out[count]={s.id,s.age,s.playback,s.midi,s.noteOffSent};++count;}}return count;
}
bool Sf2Instrument::preparePlaybackTailEdits(std::span<const PlaybackTailEdit> edits) const noexcept {
    for(const auto &e:edits)if(!e.id || !e.instance || e.address.channel>15 || (!e.state.empty() && !validControlState(e.state)))return false;return true;
}
void Sf2Instrument::applyPlaybackTailEdits(std::span<const PlaybackTailEdit> edits) noexcept {
    for(const auto &e:edits)for(std::size_t i=0;i<slots_.size();++i){auto &s=slots_[i];if(s.id!=e.id || s.age!=e.instance || !s.noteOffSent)continue;
        if(e.killed){fluid_synth_all_sounds_off(synth_,int(i));s={};break;}
        retargetSlot(i,e.state,e.pressureReset,e.brightnessReset);s.midi=e.address;const auto index=e.bind?controller(e.address,false):controllers_.size();s.state=index<controllers_.size()?index:0;s.generation=index<controllers_.size()?controllers_[index].generation:0;break;
    }
}
}
