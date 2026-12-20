// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/Vst3PianoWheels.h"
#include <unordered_map>

namespace cw {
// Called only while preparing stopped instruments. Count different physical
// wheel values, not notes or keys: re-strikes and calibrated unisons can share.
// The merge is linear in the two ordered event streams. Keep only live keys
// and at most 16 bends for the current damper stroke.
inline bool needsPedalPitchReserve(const RenderPlan &plan,std::size_t channel,
                                   const PluginPitchAdjustment &trim) {
    if(trim.mts || plan.events.size()<=16)return false;
    auto control=[channel](const auto &e){
        return e.channel==channel && !e.address.channel && !e.pluginProgramReceiver &&
            !e.kind && e.messageKind==MidiControlKind::Controller;
    };
    if(std::ranges::none_of(plan.midiEvents,[&](const auto &e){
        return control(e) && e.controller==64 && e.value>=64;
    }))return false;
    std::unordered_map<std::uint64_t,unsigned> live;
    std::array<unsigned,16> held{};
    std::size_t count=0;
    bool down=false;
    auto full=[&](unsigned bend){
        if(std::find(held.begin(),held.begin()+count,bend)!=held.begin()+count)return false;
        if(count==held.size())return true;
        held[count++]=bend;
        return false;
    };
    auto next=plan.midiEvents.begin();
    for(const auto &note:plan.events){
        if(note.channel!=channel || note.expression || note.pitch || note.pluginProgramReceiver)continue;
        while(next!=plan.midiEvents.end() && next->frame<=note.frame){
            const auto &e=*next++;
            if(e.channel!=channel || e.address.channel || e.pluginProgramReceiver)continue;
            if(e.kind==2 || (control(e) && (e.controller==120 || e.controller==121 ||
                                          (e.controller==64 && e.value<64)))){
                down=false;
                count=0;
                if(e.kind==2 || e.controller==120)live.clear();
            }else if(!down && control(e) && e.controller==64 && e.value>=64){
                down=true;
                for(const auto &[id,bend]:live)if(full(bend))return true;
            }
        }
        if(!note.on){live.erase(note.id);continue;}
        if(!note.fixedPitch || note.midi.channel || !(note.hz>0))continue;
        const double midi=69+12*std::log2(note.hz/440);
        const auto key=Vst3PianoWheels::nearestKey(midi);
        if(!(key>=0 && key<=127))continue;
        const auto bend=Vst3PianoWheels::wheel(trim.offset(midi+trim.keyOffset(unsigned(key))-key),2);
        if(!bend)continue;
        if(down && full(*bend))return true;
        live[note.id]=*bend;
    }
    return false;
}
} // namespace cw
