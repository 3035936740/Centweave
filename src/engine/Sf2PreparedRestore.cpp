// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2PreparedRestore.h"
#include "engine/MidiGateTimeline.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>
#include <stdexcept>
namespace cw {
Sf2PreparedRestore::Sf2PreparedRestore(PlaybackCursorSnapshot anchor,std::uint64_t frame,bool consumed,std::uint32_t currentOnlyMask):anchor_(anchor),frame_(frame),currentOnlyMask_(currentOnlyMask),consumed_(consumed){
    if(!anchor.accepting || anchor.mode!=PlaybackCursorMode::Playing || !std::isfinite(anchor.sampleRate) || anchor.sampleRate<=0 ||
       frame<anchor.frame || frame>std::uint64_t(INT64_MAX) || (anchor.loop && frame>=anchor.loopEnd))throw std::invalid_argument("Invalid SF2 restore clock");
}
void Sf2PreparedRestore::includeChannel(std::size_t channel){
    if(state()!=State::Prepared || channel>=32)throw std::invalid_argument("Invalid SF2 restore channel ownership");
    if(!(mask_&(std::uint32_t(1)<<channel))){channels_[channel].filtered.resize(128);channels_[channel].exhaustedIds.resize(128);}
    mask_|=std::uint32_t(1)<<channel;
}
void Sf2PreparedRestore::prepareBoundaryMix(const RenderPlan &old,const RenderPlan &next,
    const PlaybackCancellation &cancel){
    if(state()!=State::Prepared)throw std::logic_error("Cannot prepare MIDI controls on a queued SF2 restore");
    if(consumed_)return;
    const auto collect=[&](const auto &events,bool outgoing){
        std::map<std::tuple<std::size_t,std::uint64_t,unsigned>,Sf2Instrument::BoundaryMix> levels;
        auto at=std::lower_bound(events.begin(),events.end(),frame_,
            [](const auto &event,auto frame){return event.frame<frame;});
        for(;at!=events.end() && at->frame==frame_;++at){
            cancel.check();
            const auto &event=*at;
            if(event.kind!=0 || event.messageKind!=MidiControlKind::Controller ||
               event.channel>=32 || !(mask_&(std::uint32_t(1)<<event.channel)))continue;
            if(!Sf2Instrument::supportsBoundaryModulator(event.controller))continue;
            auto &level=levels[{event.channel,event.address.context,event.address.channel}];
            level.address=event.address;
            // No audio is rendered between equal-frame messages. Keep the
            // final controller values in the order of their last dispatch.
            auto &controllers=level.controllers;
            std::erase_if(controllers,[&](std::uint16_t cc){return unsigned(cc>>8)==event.controller;});
            controllers.push_back(std::uint16_t((event.controller<<8)|event.value));
        }
        for(auto &[key,level]:levels){
            auto &entry=channels_[std::get<0>(key)];
            (outgoing?entry.oldMix:entry.newMix).push_back(std::move(level));
        }
    };
    collect(old.midiEvents,true);
    collect(next.midiEvents,false);
}
void Sf2PreparedRestore::addDonor(std::size_t channel,std::unique_ptr<Sf2HistoryReplay> donor,std::span<const Note> notes){
    if(state()!=State::Prepared || channel>=32 || !donor || donor->instrument().sampleRate()!=anchor_.sampleRate || donor->instrument().cachedNativeFrames()!=0 || notes.size()>128)throw std::invalid_argument("Invalid SF2 prepared donor");
    auto &entry=channels_[channel];if(entry.notes.size()+entry.exhausted.size()+entry.released.size()+notes.size()>128)throw std::invalid_argument("SF2 restore note capacity exceeded");
    std::vector<Sf2Instrument::RestoreRequest> requests,exhausted;requests.reserve(notes.size());exhausted.reserve(notes.size());
    std::vector<Channel::ReleasedSilence> released;released.reserve(notes.size());
    for(const auto &note:notes){
        if(!note.id || note.frameBias<0 || std::uint64_t(note.frameBias)>std::uint64_t(INT64_MAX)-frame_ || donor->position()!=frame_+std::uint64_t(note.frameBias))throw std::invalid_argument("SF2 donor clock differs from adoption frame");
        const auto sameTarget=[&](const auto &request){
            return request.id==note.id && request.targetTailInstance==note.targetTailInstance;
        };
        const auto sameCurrent=[&](const auto &request){return !note.targetTailInstance && request.id==note.id;};
        if(std::any_of(entry.notes.begin(),entry.notes.end(),sameTarget) ||
           std::any_of(requests.begin(),requests.end(),sameTarget) ||
           std::any_of(entry.exhausted.begin(),entry.exhausted.end(),sameCurrent) ||
           std::any_of(exhausted.begin(),exhausted.end(),sameCurrent) ||
           std::any_of(entry.released.begin(),entry.released.end(),sameCurrent) ||
           std::any_of(released.begin(),released.end(),sameCurrent))
            throw std::invalid_argument("Duplicate SF2 restore target");
        if(note.releasedSilence){
            if(note.exhausted || note.targetTailInstance || !note.replaceExisting || !donor->releasedNoteSilent(note.id))throw std::invalid_argument("SF2 donor physical state does not match its restore request");
            released.push_back({donor.get(),note.id});continue;
        }
        Sf2NoteRecipe recipe;if(!donor->instrument().captureNoteRecipe(note.id,note.instance,recipe))throw std::invalid_argument("SF2 donor note recipe unavailable");
        const auto layers=donor->instrument().physicalNoteLayers(note.id,recipe.instance);if(!layers || (note.exhausted?(*layers!=0 || recipe.noteOffSent || !donor->uniqueNoteOnset(note.id)):*layers==0))throw std::invalid_argument("SF2 donor physical state does not match its restore request");
        if(note.targetTailInstance){
            if(!anchor_.loop || !note.replaceExisting || note.exhausted || !recipe.noteOffSent ||
               !recipe.playback.valid || recipe.playback.iteration>=anchor_.transportIteration)
                throw std::invalid_argument("Invalid SF2 historical tail donor");
        }else{
            for(auto &slot:donor->instrument().slots_)if(slot.id==note.id && slot.age==recipe.instance)
                slot.playback.iteration=anchor_.transportIteration;
        }
        (note.exhausted?exhausted:requests).push_back({&donor->instrument(),note.id,recipe.instance,
            note.frameBias,note.replaceExisting,note.targetTailInstance});
    }
    includeChannel(channel);entry.notes.reserve(entry.notes.size()+requests.size());entry.exhausted.reserve(entry.exhausted.size()+exhausted.size());entry.released.reserve(entry.released.size()+released.size());entry.donors.reserve(entry.donors.size()+1);
    entry.donors.push_back(std::move(donor));entry.notes.insert(entry.notes.end(),requests.begin(),requests.end());entry.exhausted.insert(entry.exhausted.end(),exhausted.begin(),exhausted.end());
    entry.released.insert(entry.released.end(),released.begin(),released.end());
}
std::size_t Sf2PreparedRestore::historicalTailCount() const noexcept {
    std::size_t count=0;
    for(const auto &channel:channels_)
        count+=std::count_if(channel.notes.begin(),channel.notes.end(),
            [](const auto &request){return request.targetTailInstance!=0;});
    return count;
}
bool Sf2PreparedRestore::matches(const PlaybackPlanUpdate::AdoptionTime &time) const noexcept {
    const auto &a=time.anchor;return frame_==time.frame && a.epoch==anchor_.epoch && a.generation==anchor_.generation &&
        a.sampleRate==anchor_.sampleRate && a.transportIteration==anchor_.transportIteration && a.loop==anchor_.loop && a.loopStart==anchor_.loopStart && a.loopEnd==anchor_.loopEnd;
}
bool Sf2PreparedRestore::compatible(const PlaybackPlanUpdate &update) const noexcept {
    if(currentOnlyMask_&~update.sf2CurrentIterationMask)return false;
    for(std::size_t channel=0;channel<32;++channel)for(const auto *notes:{&channels_[channel].notes,&channels_[channel].exhausted})for(const auto &note:*notes){
        const auto found=std::lower_bound(update.deltas.begin(),update.deltas.end(),note.id,[](const auto &delta,auto id){return delta.id<id;});
        if(found==update.deltas.end() || found->id!=note.id || !found->midiGateEdit || found->after.on.id!=note.id || found->after.on.channel!=channel)return false;
        if(note.targetTailInstance){
            Sf2NoteRecipe recipe;
            if(!note.source->captureNoteRecipe(note.id,note.instance,recipe) ||
               recipe.playback.scope!=found->after.on.playback.scope)
                return false;
        }
        if(notes==&channels_[channel].exhausted){const auto gate=midiGateAt(found->after.gates,frame_,consumed_);if(!gate.active || gate.killed)return false;}
    }
    for(std::size_t channel=0;channel<32;++channel)for(const auto &note:channels_[channel].released){
        const auto found=std::lower_bound(update.deltas.begin(),update.deltas.end(),note.id,[](const auto &delta,auto id){return delta.id<id;});
        if(found==update.deltas.end() || found->id!=note.id || !found->midiGateEdit || found->after.on.id!=note.id || found->after.on.channel!=channel)return false;
        const auto gate=midiGateAt(found->after.gates,frame_,consumed_);if(gate.active || gate.killed)return false;
    }
    return true;
}
bool Sf2PreparedRestore::markQueued() noexcept {auto expected=State::Prepared;return mask_ && state_.compare_exchange_strong(expected,State::Queued,std::memory_order_acq_rel);}
void Sf2PreparedRestore::unqueue() noexcept {auto expected=State::Queued;state_.compare_exchange_strong(expected,State::Prepared,std::memory_order_acq_rel);}
void Sf2PreparedRestore::clearReceivers() noexcept {
    for(std::size_t i=32;i-->0;)if(receivers_[i]){receivers_[i]->rollbackRestoreNotesAtBoundary();receivers_[i]=nullptr;}
}
void Sf2PreparedRestore::rollback() noexcept {reject(Error::Import);}
bool Sf2PreparedRestore::reject(Error error) noexcept {clearReceivers();error_.store(error,std::memory_order_relaxed);state_.store(State::Rejected,std::memory_order_release);return false;}
bool Sf2PreparedRestore::stage(std::span<IInstrument *const> sources,std::span<const View> views,std::uint64_t epoch,std::uint64_t frame,bool consumed) noexcept {
    if(state()!=State::Queued || epoch!=anchor_.epoch || frame!=frame_ || consumed!=consumed_)return reject(Error::Clock);
    if(sources.size()>32 || views.size()!=sources.size() || (std::uint64_t(mask_)>>sources.size()))return reject(Error::Receiver);
    // Validate every owner/asset before staging any recipient. Donors remain
    // private to the packet and are not advanced or destroyed on this thread.
    for(std::size_t i=0;i<sources.size();++i)if(mask_&(std::uint32_t(1)<<i)){
        auto *receiver=dynamic_cast<Sf2Instrument *>(sources[i]);
        if(!receiver || receiver->sampleRate()!=anchor_.sampleRate || receiver->cachedNativeFrames()!=0 || receiver->restoreNotesStaged())return reject(Error::Receiver);
        for(const auto &donor:channels_[i].donors)if(!receiver->sameSoundFontContent(donor->instrument()) || donor->instrument().cachedNativeFrames()!=0)return reject(Error::Donor);
    }
    for(std::size_t i=0;i<sources.size();++i)if(mask_&(std::uint32_t(1)<<i)){
        auto &entry=channels_[i];auto *receiver=static_cast<Sf2Instrument *>(sources[i]);std::size_t count=0;
        for(const auto &note:entry.notes){
            if(note.targetTailInstance && !receiver->physicalNoteLayers(note.id,note.targetTailInstance).value_or(0))
                continue; // History may have naturally finished during preparation.
            const bool exists=std::any_of(receiver->slots_.begin(),receiver->slots_.end(),[&](const auto &slot){return slot.id==note.id;});
            if(!exists || note.replaceExisting)entry.filtered[count++]=note;
        }
        const auto &view=views[i];
        std::size_t endedCount=0;for(const auto &note:entry.exhausted){
            Sf2NoteRecipe recipe;if(!note.source->captureNoteRecipe(note.id,note.instance,recipe) || recipe.noteOffSent || note.source->physicalNoteLayers(note.id,note.instance)!=0)return reject(Error::Donor);
            if(note.replaceExisting || !receiver->physicalNoteLayers(note.id).value_or(0))entry.exhaustedIds[endedCount++]=note.id;
        }
        for(const auto &note:entry.released){
            if(!note.source || !note.source->instrument().silentReleasedNoteState(note.id))return reject(Error::Donor);
            entry.exhaustedIds[endedCount++]=note.id;
        }
        auto *idleHistory=entry.donors.size()==1?&entry.donors[0]->instrument():nullptr;
        // A complete score replay does not describe unrelated preview voices
        // or older runtime instances. Do not transfer its free-pool history
        // merely because two different active voice sets have the same size.
        if(idleHistory)for(const auto &slot:receiver->slots_)if(slot.id){
            const auto live=receiver->physicalNoteLayers(slot.id,slot.age).value_or(0);if(!live)continue;
            Sf2NoteRecipe source;if(!idleHistory->captureNoteRecipe(slot.id,0,source) || source.playback.scope!=slot.playback.scope || source.playback.iteration!=slot.playback.iteration || idleHistory->physicalNoteLayers(slot.id,source.instance)!=live){idleHistory=nullptr;break;}
        }
        auto stage=[&](std::size_t requests){
            return receiver->stageRestoreWithExhausted({entry.filtered.data(),requests},view.controls,
                view.gates,view.tails,{entry.exhaustedIds.data(),endedCount},idleHistory,entry.oldMix,entry.newMix);
        };
        if(!stage(count)){
            // A still-active historical tail can exhaust the spare native
            // channels. Retry the required update while leaving that tail live.
            const auto end=std::remove_if(entry.filtered.begin(),entry.filtered.begin()+count,
                [](const auto &request){return request.targetTailInstance!=0;});
            const auto required=std::size_t(end-entry.filtered.begin());
            if(required==count || !stage(required))return reject(Error::Import);
            count=required;
        }
        entry.applied=count;
        if(std::any_of(entry.filtered.begin(),entry.filtered.begin()+count,
            [](const auto &note){return note.targetTailInstance!=0;}))
            appliedHistoricalTails_|=std::uint32_t(1)<<i;
        entry.ended=endedCount;
        entry.alignedIdle=idleHistory!=nullptr;
        receivers_[i]=receiver;
    }
    state_.store(State::Staged,std::memory_order_release);return true;
}
bool Sf2PreparedRestore::captureLoopAdoption(std::size_t channel,const PlaybackCursorSnapshot &start,
    Sf2LoopDirectEdits &record) const noexcept {
    const auto bit=std::uint32_t(1)<<channel;
    if(state()!=State::Complete || !(scoreReplayMask_&currentOnlyMask_&bit) ||
       anchor_.generation!=start.generation || anchor_.transportIteration!=start.transportIteration ||
       anchor_.replayOrigin!=Sf2ReplayOrigin::Loop || anchor_.replayFrame!=start.frame ||
       anchor_.frame<start.frame || anchor_.cachedFrames[channel]>=64 ||
       (anchor_.cachedFrames[channel]+(anchor_.frame-start.frame)%64)%64!=start.cachedFrames[channel])
        return false;
    const auto &entry=channels_[channel];
    if(entry.donors.empty() || !record.exhausted.fits(entry.ended))return false;
    const auto *score=&entry.donors.front()->instrument();
    std::array<Sf2LoopDirectEdits::Restore,Sf2LoopDirectEdits::capacity> requests;
    std::size_t count=0;
    for(std::size_t index=0;index<entry.applied;++index){
        const auto &note=entry.filtered[index];
        if(note.targetTailInstance)continue; // Belongs to a different pass.
        if(note.source!=score || note.sourceFrameBias!=0)return false;
        requests[count++]={note.id,note.replaceExisting};
    }
    if(!record.restores.fits(count))return false;
    record.restores.append(channel,{requests.data(),count});
    record.exhausted.append(channel,{entry.exhaustedIds.data(),entry.ended});
    record.restoredMask|=bit;
    if(entry.alignedIdle)record.idleHistoryMask|=bit;
    return true;
}
bool Sf2PreparedRestore::replayLoopAdoption(Sf2Instrument &receiver,Sf2Instrument &donor,
    const Sf2LoopDirectEdits &record,std::size_t channel,std::span<const PlaybackTailEdit> tails) noexcept {
    const auto restored=record.restores.at(channel);
    std::array<Sf2Instrument::RestoreRequest,Sf2LoopDirectEdits::capacity> requests;
    for(std::size_t index=0;index<restored.size();++index){
        const auto &request=restored[index];
        Sf2NoteRecipe recipe;
        if(!donor.captureNoteRecipe(request.id,0,recipe) ||
           !donor.physicalNoteLayers(recipe.id,recipe.instance).value_or(0))
            return false;
        requests[index]={&donor,request.id,recipe.instance,0,request.replaceExisting};
    }
    auto *idle=(record.idleHistoryMask&(std::uint32_t(1)<<channel))?&donor:nullptr;
    if(!receiver.stageRestoreWithExhausted({requests.data(),restored.size()},record.controls.at(channel),
        record.voices.at(channel),tails,record.exhausted.at(channel),idle))
        return false;
    receiver.commitRestoreNotesAtBoundary();
    return true;
}
void Sf2PreparedRestore::commit() noexcept {
    if(state()!=State::Staged){reject(Error::Import);return;}
    for(auto *&receiver:receivers_)if(receiver){receiver->commitRestoreNotesAtBoundary();receiver=nullptr;}
    state_.store(State::Complete,std::memory_order_release);
}
}
