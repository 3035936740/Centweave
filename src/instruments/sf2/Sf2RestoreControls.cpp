// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include <algorithm>
extern "C" {
FLUIDSYNTH_API int cw_fluid_prepare_shadow(fluid_synth_t *,int,int,int,int,int,const void *,size_t,void *,size_t);
FLUIDSYNTH_API int cw_fluid_commit_shadow(fluid_synth_t *,const void *,size_t);
}
namespace cw {
bool Sf2Instrument::prepareRestoreControls(std::span<const MidiControlEdit> edits) noexcept {
    if(edits.size()>256 || !restoreShadowStride_ || restoreShadowScratch_.size()!=128*restoreShadowStride_ ||
       restoreControlBytes_.size()!=128*retargetScratch_.size())return false;
    restoreControllers_=controllers_;restoreControlsChanged_.fill(false);restoreControllerGeneration_=controllerGeneration_;
    for(std::size_t i=0;i<edits.size();++i){
        const auto &e=edits[i];if(e.address.channel>15 || (!e.state.empty() && !validControlState(e.state)))return false;
        for(std::size_t j=0;j<i;++j)if(edits[j].address==e.address)return false;
    }
    // Retire first, then reserve new contexts, irrespective of edit ordering.
    // Only the private prospective table changes during this phase.
    for(const auto &e:edits)if(e.state.empty())for(std::size_t i=0;i<128;++i){
        auto &c=restoreControllers_[i];if(c.active && c.address==e.address){c.active=false;restoreControlsChanged_[i]=true;break;}
    }
    for(const auto &e:edits)if(!e.state.empty()){
        std::size_t i=0;for(;i<128;++i)if(restoreControllers_[i].active && restoreControllers_[i].address==e.address)break;
        if(i==128){
            for(i=0;i<128;++i)if(!restoreControllers_[i].active)break;
            if(i==128 || restoreControllerGeneration_==UINT64_MAX)return false;
            restoreControllers_[i]={e.address,++restoreControllerGeneration_,true};
        }
        auto &c=restoreControllers_[i];const auto b=e.state;
        c.bank=b[6]+(int(b[7])<<8);c.program=b[8];c.masterPressure=int(b[5])-1;c.masterBrightness=int(b[9])-1;c.pressureReset=e.pressureReset;c.brightnessReset=e.brightnessReset;
        restoreControlsChanged_[i]=true;
        std::copy(b.begin(),b.end(),restoreControlBytes_.begin()+i*retargetScratch_.size());
        if(cw_fluid_prepare_shadow(synth_,128+int(i),soundFontId_,c.bank,c.program,b[10]+(int(b[11])<<8),
            b.data()+12,b.size()-12,restoreShadowScratch_.data()+i*restoreShadowStride_,restoreShadowStride_)!=FLUID_OK)return false;
    }
    return true;
}
void Sf2Instrument::commitRestoreControls() noexcept {
    for(std::size_t i=0;i<128;++i)if(restoreControlsChanged_[i] && restoreControllers_[i].active){
        if(cw_fluid_commit_shadow(synth_,restoreShadowScratch_.data()+i*restoreShadowStride_,restoreShadowStride_)!=FLUID_OK)controllerError_.store(true,std::memory_order_release);
    }
    controllers_=restoreControllers_;controllerGeneration_=restoreControllerGeneration_;
    // Existing voices retain preset, phase and hold ownership. As with normal
    // control edits, MIDI gate/tail changes are a separate caller operation.
    // Imported voices are not in slots_ yet and keep their prepared DSP state.
    for(std::size_t i=0;i<slots_.size();++i){const auto &slot=slots_[i];
        if(!slot.id || slot.state>=128 || !restoreControlsChanged_[slot.state])continue;
        const auto &context=controllers_[slot.state];
        if(context.active && slot.generation==context.generation)retargetSlot(i,
            {restoreControlBytes_.data()+slot.state*retargetScratch_.size(),retargetScratch_.size()},context.pressureReset,context.brightnessReset);
    }
}
}
