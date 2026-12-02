// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include <algorithm>
#include <limits>
extern "C" {
FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void);
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *,int,void *,size_t);
FLUIDSYNTH_API int cw_fluid_write_midi_state(fluid_synth_t *,int,const void *,size_t);
FLUIDSYNTH_API int cw_fluid_same_channel_state(fluid_synth_t *,int,fluid_synth_t *,int);
FLUIDSYNTH_API int cw_fluid_channel_matches_state(fluid_synth_t *,int,const void *,size_t);
FLUIDSYNTH_API int cw_fluid_empty_channel_capacity(fluid_synth_t *,int,fluid_synth_t *,int,int);
FLUIDSYNTH_API int cw_fluid_flush_owner_events(fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_transfer_fresh_channel_voices(fluid_synth_t *,int,fluid_synth_t *,int);
FLUIDSYNTH_API int cw_fluid_reclaim_stopped_channel(fluid_synth_t *,int);
FLUIDSYNTH_API int cw_fluid_capture_idle_buffers(fluid_synth_t *,void *,size_t);
FLUIDSYNTH_API int cw_fluid_restore_idle_buffers(fluid_synth_t *,const void *,size_t);
FLUIDSYNTH_API int cw_fluid_align_idle_buffers(fluid_synth_t *,fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_preview_channel_quantum(fluid_synth_t *,int,float *,int);
FLUIDSYNTH_API int cw_fluid_preview_pitched_channel_quantum(fluid_synth_t *,int,float *,int,float,float);
FLUIDSYNTH_API int cw_fluid_is_preview_controller(unsigned int);
FLUIDSYNTH_API int cw_fluid_preview_controllers_quantum(fluid_synth_t *,int,float *,int,const float *,
    const fluid_synth_t *,int,int,int,const std::uint16_t *,std::size_t);
}
namespace cw {
bool Sf2Instrument::supportsBoundaryModulator(unsigned cc) noexcept {
    return cw_fluid_is_preview_controller(cc)!=0;
}
std::optional<std::size_t> Sf2Instrument::restoreTarget(std::uint64_t id,const PlaybackVoiceIdentity &identity) const noexcept {
    if(!id)return {};
    std::size_t active=SIZE_MAX,tail=SIZE_MAX;bool ambiguousTail=false;
    for(std::size_t i=0;i<slots_.size();++i){const auto &slot=slots_[i];if(slot.id!=id)continue;
        if(identity.valid!=slot.playback.valid || (identity.valid &&
           (identity.scope!=slot.playback.scope || identity.iteration!=slot.playback.iteration)))continue;
        if(!slot.noteOffSent){if(active!=SIZE_MAX)return {};active=i;}
        else {if(tail!=SIZE_MAX)ambiguousTail=true;tail=i;}
    }
    if(active!=SIZE_MAX)return active;
    if(ambiguousTail)return {};
    return tail; // SIZE_MAX is an absent target; nullopt is ambiguous.
}
bool Sf2Instrument::restoreNoteAtBoundary(Sf2Instrument &source,std::uint64_t id,
    std::uint64_t instance,std::int64_t bias) noexcept {
    const RestoreRequest request{&source,id,instance,bias};
    return restoreNotesAtBoundary(std::span<const RestoreRequest>(&request,1));
}
bool Sf2Instrument::restoreNotesAtBoundary(std::span<const RestoreRequest> requests,std::span<const MidiControlEdit> controls,std::span<const MidiVoiceEdit> gates,std::span<const PlaybackTailEdit> tails) noexcept {
    if(!stageRestoreNotesAtBoundary(requests,controls,gates,tails))return false;
    commitRestoreNotesAtBoundary();return true;
}
bool Sf2Instrument::stageRestoreNotesAtBoundary(std::span<const RestoreRequest> requests,std::span<const MidiControlEdit> controls,std::span<const MidiVoiceEdit> gates,std::span<const PlaybackTailEdit> tails) noexcept {
    return stageRestoreWithExhausted(requests,controls,gates,tails,{});
}
bool Sf2Instrument::stageRestoreWithExhausted(std::span<const RestoreRequest> requests,std::span<const MidiControlEdit> controls,std::span<const MidiVoiceEdit> gates,std::span<const PlaybackTailEdit> tails,std::span<const std::uint64_t> exhausted,Sf2Instrument *idleHistory,
    std::span<const BoundaryMix> oldMix,std::span<const BoundaryMix> newMix) noexcept {
    if(idleHistory && (idleHistory==this || !sameSoundFontContent(*idleHistory)))return false;
    if(restoreStaged_ || restoreFadeOffset_<64 || restorePending_.size()!=slots_.size() || requests.size()>slots_.size() || clock_>UINT64_MAX-requests.size())return false;
    restoreFadePending_.fill(0);
    restoreExhaustedStops_.fill(false);
    if(!requests.empty() || !controls.empty() || !gates.empty() || !tails.empty()){const auto cache=cachedNativeFrames();if(!cache || *cache || !synchronizeNativeBoundary())return false;}
    if(!prepareRestoreControls(controls))return false;
    if(requests.empty()){
        if(!prepareRestoreGates(gates,tails,0,exhausted))return false;
        const bool work=!controls.empty() || !gates.empty() || !tails.empty();
        if(work && cw_fluid_capture_idle_buffers(synth_,restoreRollbackScratch_.data(),restoreRollbackScratch_.size())!=FLUID_OK)return false;
        restoreCount_=restoreTouched_=0;restoreSnapshot_=work;restoreStaged_=true;
        if((work && idleHistory && cw_fluid_align_idle_buffers(synth_,idleHistory->synth_)==FLUID_FAILED) || !prepareRestoreFade(gates,oldMix,newMix)){
            rollbackRestoreNotesAtBoundary();return false;
        }
        return true;
    }
    const auto bytes=cw_fluid_midi_state_size();
    if(retargetScratch_.size()<12+bytes)return false;
    auto &pending=restorePending_;
    std::array<bool,128> reserved{};
    // Validate all recipes/contexts and reserve distinct, previously empty
    // private channels before sending a native event. Native free capacity is
    // checked again as each original onset is provisionally instantiated.
    for(std::size_t n=0;n<requests.size();++n){
        const auto &request=requests[n];auto *source=request.source;const auto bias=request.sourceFrameBias;
        if(!source || source==this || !request.id || bias<0 || !sameSoundFontContent(*source) || sampleRate_!=source->sampleRate_)return false;
        if(request.targetTailInstance && !request.replaceExisting)return false;
        for(std::size_t previous=0;previous<n;++previous)
            if(requests[previous].id==request.id && requests[previous].targetTailInstance==request.targetTailInstance)
                return false;
        auto &item=pending[n];item={};item.source=source;item.fadeRequested=request.replaceExisting;
        item.historicalTail=request.targetTailInstance!=0;
        for(std::size_t i=0;i<source->slots_.size();++i)if(source->slots_[i].id==request.id && (!request.instance || source->slots_[i].age==request.instance)){
            if(item.from)return false;item.from=&source->slots_[i];item.sourceChannel=i;
        }
        const auto *from=item.from;
        if(!from || from->state>=source->controllers_.size())return false;
        const auto &origin=source->controllers_[from->state];
        const bool bound=origin.active && origin.generation==from->generation;
        if((!bound && (!from->releasing || !from->noteOffSent)) ||
           (bound && origin.address!=from->midi) || !hasPreset(from->onsetBank,from->onsetPreset))return false;
        if(item.historicalTail){
            if(bound || !from->playback.valid)return false;
            const auto target=std::find_if(slots_.begin(),slots_.end(),[&](const auto &slot){
                return slot.id==request.id && slot.age==request.targetTailInstance;
            });
            if(target==slots_.end() || !target->noteOffSent || !target->playback.valid ||
               target->playback.scope!=from->playback.scope || target->playback.iteration!=from->playback.iteration)
                return false;
            const auto &control=controllers_[target->state];
            if(control.active && control.generation==target->generation)return false;
            item.replacedChannel=std::size_t(target-slots_.begin());
        }else if(request.replaceExisting){
            const auto target=restoreTarget(request.id,from->playback);if(!target)return false;
            item.replacedChannel=*target;
        }else for(const auto &slot:slots_)if(slot.id==request.id)return false;
        for(std::size_t previous=0;item.replacedChannel!=SIZE_MAX && previous<n;++previous)
            if(pending[previous].replacedChannel==item.replacedChannel)return false;
        auto translate=[bias](std::int64_t &v){
            if(v==INT64_MIN || v==INT64_MAX)return true;
            if(v<INT64_MIN+bias)return false;v-=bias;return true;
        };
        item.restored=*from;
        if(!translate(item.restored.pressureFrame) || !translate(item.restored.brightnessFrame))return false;
        if(bound){
            std::size_t state=0;for(;state<128;++state)if(restoreControllers_[state].active && restoreControllers_[state].address==from->midi)break;
            if(state==128)return false;const auto &context=restoreControllers_[state];
            auto pressureReset=origin.pressureReset,brightnessReset=origin.brightnessReset;
            if(context.bank!=origin.bank || context.program!=origin.program || context.masterPressure!=origin.masterPressure || context.masterBrightness!=origin.masterBrightness || !translate(pressureReset) || !translate(brightnessReset) ||
               pressureReset!=context.pressureReset || brightnessReset!=context.brightnessReset)return false;
            if(restoreControlsChanged_[state]){
                if(cw_fluid_channel_matches_state(source->synth_,128+int(from->state),restoreControlBytes_.data()+state*retargetScratch_.size()+12,retargetScratch_.size()-12)!=FLUID_OK)return false;
            }else if(cw_fluid_same_channel_state(synth_,128+int(state),source->synth_,128+int(from->state))!=FLUID_OK)return false;
            item.restored.state=state;item.restored.generation=context.generation;
        }else{
            // Released DSP owns a complete private channel snapshot. Do not
            // reopen its retired context or bind it to a reused generation.
            item.restored.state=0;item.restored.generation=0;
        }
        auto channel=slots_.size();
        for(std::size_t i=0;i<slots_.size();++i)if(!slots_[i].id && !reserved[i] &&
           cw_fluid_empty_channel_capacity(synth_,int(i),source->synth_,int(item.sourceChannel),from->onsetVoiceCount)==FLUID_OK){channel=i;break;}
        if(channel==slots_.size())return false;
        reserved[channel]=true;item.channel=channel;
    }
    if(!prepareRestoreGates(gates,tails,requests.size(),exhausted))return false;
    if(cw_fluid_capture_idle_buffers(synth_,restoreRollbackScratch_.data(),restoreRollbackScratch_.size())!=FLUID_OK)return false;
    restoreCount_=requests.size();restoreTouched_=0;restoreSnapshot_=restoreStaged_=true;
    auto rollback=[&]{rollbackRestoreNotesAtBoundary();return false;};
    for(std::size_t n=0;n<requests.size();++n){
        auto &item=pending[n];auto &source=*item.source;const auto *from=item.from;const auto channel=int(item.channel);
        // Reserve the full original onset layer count, not just surviving DSP
        // layers. This prevents native voice stealing during provisional start.
        if(cw_fluid_empty_channel_capacity(synth_,channel,source.synth_,int(item.sourceChannel),from->onsetVoiceCount)!=FLUID_OK)return rollback();
        if(cw_fluid_read_midi_state(source.synth_,int(item.sourceChannel),retargetScratch_.data()+12,bytes)!=FLUID_OK)return rollback();
        ++restoreTouched_;
        if(fluid_synth_program_select(synth_,channel,soundFontId_,from->onsetBank,from->onsetPreset)!=FLUID_OK ||
           cw_fluid_write_midi_state(synth_,channel,retargetScratch_.data()+12,bytes)!=FLUID_OK)return rollback();
        // Zone selection uses the original tuning, key and velocity, even if
        // the prepared voice has subsequently glided across several keys.
        fluid_synth_set_gen(synth_,channel,GEN_COARSETUNE,from->onsetCoarse);
        fluid_synth_set_gen(synth_,channel,GEN_FINETUNE,from->onsetFine);
        const auto started=fluid_synth_noteon(synth_,channel,from->key,from->onsetVelocity);
        const auto flushed=cw_fluid_flush_owner_events(synth_);
        if(started!=FLUID_OK || flushed!=FLUID_OK ||
           cw_fluid_write_midi_state(synth_,channel,retargetScratch_.data()+12,bytes)!=FLUID_OK ||
           cw_fluid_transfer_fresh_channel_voices(synth_,channel,source.synth_,int(item.sourceChannel))!=FLUID_OK)return rollback();
    }
    if(idleHistory && cw_fluid_align_idle_buffers(synth_,idleHistory->synth_)==FLUID_FAILED)return rollback();
    if(!prepareRestoreFade(gates,oldMix,newMix))return rollback();
    // Commit needs only the copied registry slots; keep donor ownership on
    // the worker side after taking the preview.
    for(std::size_t n=0;n<restoreCount_;++n){pending[n].from=nullptr;pending[n].source=nullptr;}
    return true;
}
bool Sf2Instrument::prepareRestoreFade(std::span<const MidiVoiceEdit> gates,
    std::span<const BoundaryMix> oldMix,std::span<const BoundaryMix> newMix) noexcept {
    // The pending events still belong to the transport cursor. Project
    // their first-block effects onto the two preview copies only.
    const MidiVoiceEdit::Boundary unchanged{};
    const auto preview=[&](std::size_t channel,float *output,const Sf2Instrument &owner,const Slot &slot,
                           const MidiVoiceEdit::Boundary &boundary,std::span<const BoundaryMix> mix){
        const auto &context=owner.controllers_[slot.state];
        const bool bound=context.active && context.generation==slot.generation && context.address==slot.midi;
        std::span<const std::uint16_t> shared;
        if(bound && !mix.empty()){
            const auto level=std::lower_bound(mix.begin(),mix.end(),slot.midi,[](const auto &entry,auto address){
                return std::pair{entry.address.context,entry.address.channel}<std::pair{address.context,address.channel};
            });
            if(level!=mix.end() && level->address==slot.midi)shared=level->controllers;
        }
        const auto hz=boundary.hz;
        const bool pitched=!slot.noteOffSent && std::isfinite(hz) && hz>0 && hz<sampleRate_*.5;
        const auto [coarse,fine]=pitched?pitchGenerators(owner.synth_,slot,hz):std::pair{0.f,0.f};
        const auto expression=[&](bool brightness){
            const auto value=boundary.expression[brightness];
            if(value<0 || slot.noteOffSent)return -1;
            const auto reset=brightness?context.brightnessReset:context.pressureReset;
            const auto master=brightness?context.masterBrightness:context.masterPressure;
            const auto effective=combineExpression(boundary.stamp[brightness]>=reset?value:-1,master,brightness);
            const auto previous=brightness?slot.brightness:slot.pressure;
            return effective<0 && previous>=0?-2:effective; // Revert to the controller shadow.
        };
        const auto pressure=expression(false),brightness=expression(true);
        if(!shared.empty() || pressure!=-1 || brightness!=-1){
            const float tuning[]{coarse,fine};
            return cw_fluid_preview_controllers_quantum(synth_,int(channel),output,64,pitched?tuning:nullptr,
                owner.synth_,128+int(slot.state),pressure,brightness,shared.data(),shared.size())==FLUID_OK;
        }
        if(pitched)return cw_fluid_preview_pitched_channel_quantum(synth_,int(channel),output,64,coarse,fine)==FLUID_OK;
        return cw_fluid_preview_channel_quantum(synth_,int(channel),output,64)==FLUID_OK;
    };
    const auto gateFor=[&](std::uint64_t id){
        return std::find_if(gates.begin(),gates.end(),[&](const auto &gate){return gate.id==id;});
    };
    for(std::size_t n=0;n<restoreCount_;++n){const auto &item=restorePending_[n];if(!item.fadeRequested)continue;
        const auto gate=item.historicalTail?gates.end():gateFor(item.restored.id);
        const auto &oldBoundary=gate==gates.end()?unchanged:gate->oldBoundary;
        const auto &newBoundary=gate==gates.end()?unchanged:gate->newBoundary;
        std::array<float,128> oldStem{},newStem{};
        if((item.replacedChannel!=SIZE_MAX && !preview(item.replacedChannel,oldStem.data(),*this,slots_[item.replacedChannel],oldBoundary,oldMix)) ||
           !preview(item.channel,newStem.data(),*item.source,*item.from,newBoundary,newMix))return false;
        for(std::size_t i=0;i<128;++i){
            restoreFadePending_[i]+=(oldStem[i]-newStem[i])*float(63-i/2)/64.f;
            if(!std::isfinite(oldStem[i]) || !std::isfinite(newStem[i]) || !std::isfinite(restoreFadePending_[i]))return false;
        }
    }
    for(std::size_t channel=0;channel<slots_.size();++channel)if(restoreExhaustedStops_[channel]){
        std::array<float,128> oldStem{};
        const auto &slot=slots_[channel];
        const auto gate=gateFor(slot.id);
        const auto &boundary=gate!=gates.end() && slot.playback.iteration==gate->playback.iteration?gate->oldBoundary:unchanged;
        if(!preview(channel,oldStem.data(),*this,slot,boundary,oldMix))return false;
        for(std::size_t i=0;i<128;++i){
            restoreFadePending_[i]+=oldStem[i]*float(63-i/2)/64.f;
            if(!std::isfinite(oldStem[i]) || !std::isfinite(restoreFadePending_[i]))return false;
        }
    }
    return true;
}
void Sf2Instrument::commitRestoreNotesAtBoundary() noexcept {
    if(!restoreStaged_){controllerError_.store(true,std::memory_order_release);return;}
    commitRestoreControls();
    applyMidiVoiceEdits({restoreGateEdits_.data(),restoreGateCount_});
    applyPlaybackTailEdits({restoreTailEdits_.data(),restoreTailCount_});
    bool replacement=false;
    for(std::size_t channel=0;channel<slots_.size();++channel)if(restoreExhaustedStops_[channel]){
        if(fluid_synth_all_sounds_off(synth_,int(channel))!=FLUID_OK)controllerError_.store(true,std::memory_order_release);
        slots_[channel]={};replacement=true;
    }
    for(std::size_t n=0;n<restoreCount_;++n){auto &item=restorePending_[n];
        replacement=replacement || item.fadeRequested;
        if(item.replacedChannel!=SIZE_MAX){
            // Channels were validated and exclusively owned throughout stage.
            // Keep the stopped native controls until FluidSynth reclaims them.
            if(fluid_synth_all_sounds_off(synth_,int(item.replacedChannel))!=FLUID_OK)controllerError_.store(true,std::memory_order_release);
            slots_[item.replacedChannel]={};replacement=true;
        }
        item.restored.age=++clock_;slots_[item.channel]=item.restored;
    }
    if(replacement){restoreFade_=restoreFadePending_;restoreFadeOffset_=0;}
    restoreExhaustedStops_.fill(false);
    restoreCount_=restoreTouched_=0;restoreSnapshot_=restoreStaged_=false;
}
void Sf2Instrument::rollbackRestoreNotesAtBoundary() noexcept {
    if(!restoreStaged_)return;
    // No committed registry slot points at these channels. Reclaim native
    // voices without advancing any audio, then restore idle pan-ramp history.
    for(std::size_t i=0;i<restoreTouched_;++i){
        const auto channel=int(restorePending_[i].channel);
        fluid_synth_all_sounds_off(synth_,channel);
        if(cw_fluid_flush_owner_events(synth_)!=FLUID_OK ||
           cw_fluid_reclaim_stopped_channel(synth_,channel)!=FLUID_OK)controllerError_.store(true,std::memory_order_release);
    }
    if(restoreSnapshot_ && cw_fluid_restore_idle_buffers(synth_,restoreRollbackScratch_.data(),restoreRollbackScratch_.size())!=FLUID_OK)controllerError_.store(true,std::memory_order_release);
    for(std::size_t n=0;n<restoreCount_;++n){restorePending_[n].from=nullptr;restorePending_[n].source=nullptr;}
    restoreFadePending_.fill(0);
    restoreExhaustedStops_.fill(false);
    restoreCount_=restoreTouched_=0;restoreSnapshot_=restoreStaged_=false;
}
}
