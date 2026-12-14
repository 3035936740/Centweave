// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sf2/Sf2Instrument.h"
#include <stdexcept>
extern "C" {
FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void);
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *,int,void *,size_t);
FLUIDSYNTH_API int cw_fluid_channel_matches_state(fluid_synth_t *,int,const void *,size_t);
}
namespace cw {
// Test-only probe: read the native channel, not the adapter's cached decisions.
// The pinned process-local C state starts with cc[128], then channel_pressure.
struct Sf2ExpressionTestAccess {
    static fluid_synth_t *native(Sf2Instrument &s){return s.synth_;}
    static bool controllerStateMatches(const Sf2Instrument &source,MidiControlAddress address,
                                       std::span<const std::uint8_t> expected){
        constexpr std::size_t header=12;
        const auto actual=source.midiControlState(address);
        if(actual.size()<=header || expected.size()!=actual.size() ||
           !std::equal(expected.begin(),expected.begin()+header,actual.begin()))return false;
        for(std::size_t i=0;i<source.controllers_.size();++i){
            const auto &state=source.controllers_[i];
            if(state.active && state.address==address)
                return cw_fluid_channel_matches_state(source.synth_,128+int(i),expected.data()+header,
                    expected.size()-header)==FLUID_OK;
        }
        return false;
    }
    static float controllerGenerator(const Sf2Instrument &source,MidiControlAddress address,int generator){
        for(std::size_t i=0;i<source.controllers_.size();++i){
            const auto &state=source.controllers_[i];
            if(state.active && state.address==address)
                return fluid_synth_get_gen(source.synth_,128+int(i),generator);
        }
        throw std::runtime_error("SF2 controller scope not active");
    }
    struct Binding {bool found=false,bound=false,reused=false,released=false;unsigned layers=0;int volume=-1;};
    static Binding binding(IInstrument &instrument,std::uint64_t id,std::uint64_t instance=0){
        auto &source=dynamic_cast<Sf2Instrument &>(instrument);
        const Sf2Instrument::Slot *found=nullptr;
        for(const auto &slot:source.slots_)if(slot.id==id && (!instance || slot.age==instance)){if(found)throw std::runtime_error("Binding probe requires a unique playback instance");found=&slot;}
        if(!found)return {};
        const auto &row=source.controllers_.at(found->state);
        const bool bound=row.active && row.generation==found->generation;
        const auto layers=source.physicalNoteLayers(id,found->age);
        int volume=-1;fluid_synth_get_cc(source.synth_,int(found-source.slots_.data()),7,&volume);
        return {true,bound,row.active && !bound,found->releasing && found->noteOffSent,layers.value_or(0),volume};
    }

    // A released voice can still be audible, but the public note setters
    // intentionally address only held notes. Drive the reference tail directly.
    static bool writeReleased(IInstrument &instrument,std::uint64_t id,unsigned type,int value){
        auto &source=dynamic_cast<Sf2Instrument &>(instrument);
        for(std::size_t i=0;i<source.slots_.size();++i){
            const auto &slot=source.slots_[i];
            if(slot.id==id && slot.noteOffSent && source.physicalNoteLayers(id,slot.age).value_or(0))
                return (type==1?fluid_synth_channel_pressure(source.synth_,int(i),value)
                               :fluid_synth_cc(source.synth_,int(i),74,value))==FLUID_OK;
        }
        return false;
    }

    static std::array<unsigned,2> read(IInstrument &instrument,std::uint64_t id,std::uint64_t instance=0){
        auto &source=dynamic_cast<Sf2Instrument &>(instrument);std::size_t slot=source.slots_.size();
        for(std::size_t i=0;i<source.slots_.size();++i)if(source.slots_[i].id==id && (!instance || source.slots_[i].age==instance) && (slot==source.slots_.size() || source.slots_[i].age>source.slots_[slot].age))slot=i;
        if(slot==source.slots_.size())throw std::runtime_error("Expression probe voice missing");
        std::vector<unsigned char> bytes(cw_fluid_midi_state_size());if(bytes.size()<129 || cw_fluid_read_midi_state(source.synth_,int(slot),bytes.data(),bytes.size())!=FLUID_OK)throw std::runtime_error("Native expression probe failed");return {bytes[128],bytes[74]};
    }
};
}
