// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/sf2/Sf2Velocity.h"
#include <algorithm>
#include <cmath>
extern "C" FLUIDSYNTH_API int cw_fluid_state_cc(const void *,size_t,unsigned,int *);
namespace cw {
bool Sf2Instrument::prepareRestoreGates(std::span<const MidiVoiceEdit> gates,std::span<const PlaybackTailEdit> tails,std::size_t pendingCount,std::span<const std::uint64_t> exhausted) noexcept {
    restoreGateCount_=restoreTailCount_=0;
    if(gates.size()>4096 || tails.size()>4096 || restoreGateEdits_.size()!=128 || restoreTailEdits_.size()!=128 || restoreTailBytes_.size()!=128*retargetScratch_.size())return false;
    if(gates.empty() && tails.empty())return true;
    auto context=[&](MidiControlAddress address){std::size_t i=0;for(;i<128;++i)if(restoreControllers_[i].active && restoreControllers_[i].address==address)break;return i;};
    auto cc=[&](std::size_t state,unsigned number){int value=-1;
        if(restoreControlsChanged_[state]){const auto *b=restoreControlBytes_.data()+state*retargetScratch_.size();cw_fluid_state_cc(b+12,retargetScratch_.size()-12,number,&value);}
        else fluid_synth_get_cc(synth_,128+int(state),int(number),&value);
        return value;
    };
    std::array<std::uint64_t,8192> ids{};
    for(const auto &e:gates){
        if(!e.id || e.address.channel>15 || (e.after.active && e.after.killed) ||
           (e.after.active && e.pitch && (!std::isfinite(e.hz) || e.hz<=0 || e.hz>=sampleRate_*.5)) ||
           (e.playback.valid && !std::isfinite(e.playback.sourceBeat)))return false;
        auto hash=(e.id*std::uint64_t(11400714819323198485ull))&8191;
        while(ids[hash] && ids[hash]!=e.id)hash=(hash+1)&8191;
        if(ids[hash])return false;ids[hash]=e.id;
        const auto state=e.after.active?context(e.address):128;
        if(e.after.active && (state==128 || (e.after.sostenuto && cc(state,66)<64) ||
           (e.after.released && !e.after.sostenuto && cc(state,64)<64)))return false;
        PendingRestore *imported=nullptr;
        for(std::size_t n=0;n<pendingCount;++n)
            if(!restorePending_[n].historicalTail && restorePending_[n].restored.id==e.id){
                imported=&restorePending_[n];
                break;
            }
        if(imported){auto &slot=imported->restored;
            if(e.after.killed || (e.after.active && (slot.noteOffSent || slot.releasing!=e.after.released || slot.sostenuto!=e.after.sostenuto || slot.midi!=e.address)) ||
               (!e.after.active && (!slot.releasing || !slot.noteOffSent)) ||
               (e.after.active && e.pitch && std::abs(slot.hz-e.hz)>std::max(1.,std::abs(e.hz))*1e-12) ||
               (e.velocityChanged && sf2OnsetVelocity(e.velocity)!=slot.onsetVelocity))return false;
            slot.playback=e.playback;continue; // Prepared DSP already contains this note's gate history.
        }
        if(!e.after.killed && std::find(exhausted.begin(),exhausted.end(),e.id)!=exhausted.end()){
            // Only the owning replay packet can supply zero-layer proof. Do
            // not keep a sounding old recipe when the new history is silent.
            const auto channel=restoreTarget(e.id,e.playback);if(!channel)return false;
            if(*channel!=SIZE_MAX)restoreExhaustedStops_[*channel]=true;
            continue;
        }
        bool found=false;
        for(const auto &slot:slots_)if(slot.id==e.id && !slot.noteOffSent){
            found=true;
            if(e.after.active && (!e.preserve || (e.velocityChanged && sf2OnsetVelocity(e.velocity)!=slot.onsetVelocity) ||
               (e.pitch && std::abs(1200*std::log2(e.hz/(440*std::exp2((slot.key-69)/12.))))>12000)))return false;
        }
        if(!found){if(e.after.active && (!e.preserve || !e.before.active || e.velocityChanged) && std::find(exhausted.begin(),exhausted.end(),e.id)==exhausted.end())return false;continue;}
        if(restoreGateCount_==128)return false;restoreGateEdits_[restoreGateCount_++]=e;
    }
    std::array<bool,128> occupied{};
    for(const auto &e:tails){
        if(!e.id || !e.instance || e.address.channel>15 || (!e.state.empty() && !validControlState(e.state)) || (e.bind && context(e.address)==128))return false;
        for(std::size_t j=0;j<128;++j){const auto &slot=slots_[j];if(slot.id!=e.id || slot.age!=e.instance)continue;
            if(e.fadeOut){restoreExhaustedStops_[j]=true;break;}
            bool eligible=slot.noteOffSent;
            if(!eligible)for(std::size_t n=0;n<restoreGateCount_;++n){const auto &g=restoreGateEdits_[n];if(g.id==slot.id && !g.after.active && !g.after.killed){eligible=true;break;}}
            if(!eligible)continue;
            if(occupied[j] || restoreTailCount_==128)return false;occupied[j]=true;
            auto copy=e;const auto n=restoreTailCount_++;
            if(!e.state.empty()){auto *out=restoreTailBytes_.data()+n*retargetScratch_.size();std::copy(e.state.begin(),e.state.end(),out);copy.state={out,e.state.size()};}
            restoreTailEdits_[n]=copy;break;
        }
    }
    return true;
}
}
