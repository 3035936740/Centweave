// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PlaybackEvents.h"
#include "engine/PlaybackNoteDispatch.h"
#include "instruments/sf2/Sf2Instrument.h"
#include <memory>

namespace cw {
// Pre-start a large, simultaneous SoundFont attack without advancing its DSP
// clock. The two synths share sample storage, never voices. Only an idle,
// clean receiver can take the prepared state. Otherwise dispatch as usual.
class Sf2PreparedChord {
    static constexpr std::size_t minimum=64;
    std::unique_ptr<Sf2Instrument> spare_;
    std::vector<PlaybackEvent> notes_;
    std::size_t ready_=0;
    bool failed_=false;

    static bool plainOnset(const PlaybackEvent &e) noexcept {
        return e.on && !e.expression && !e.pitch && !e.pluginProgramReceiver &&
            e.midi.context==UINT64_MAX && !e.midi.channel && !e.midiProgram && !e.mpeMember &&
            !e.midiReleased && !e.midiSostenuto && e.elapsedSeconds==0 &&
            e.pitchOriginFrame==std::int64_t(e.frame) && e.frequencySeconds==0;
    }
    bool compatible(const Sf2Instrument &target) const noexcept {
        return target.assetIdentity_==spare_->assetIdentity_ && target.sampleRate_==spare_->sampleRate_ &&
            target.defaultBank_==spare_->defaultBank_ && target.defaultProgram_==spare_->defaultProgram_ &&
            target.tone_==spare_->tone_;
    }
    bool matches(const PlaybackEvents &events,std::size_t start) const noexcept {
        return start<=events.size() && events.size()-start>=notes_.size() &&
            std::equal(notes_.begin(),notes_.end(),events.begin()+start);
    }
public:
    // The control owner calls this only while stopped. One extra instrument
    // at most, and none for ordinary songs, held attacks or offline renders.
    static void prepare(std::unique_ptr<Sf2PreparedChord> &current,const PlaybackEvents &events,
                        std::size_t start,Sf2Instrument &receiver,const std::filesystem::path &path){
        const auto &first=events[start];
        auto end=start;
        while(end<events.size() && end-start<=128){
            const auto &e=events[end];
            if(e.frame!=first.frame || e.channel!=first.channel || !plainOnset(e))break;
            ++end;
        }
        receiver.consumeTone();
        if(end-start<minimum || end-start>128 ||
           receiver.tone_.values[Sf2ToneSettings::reverb] || receiver.tone_.values[Sf2ToneSettings::chorus]){
            current.reset();
            return;
        }
        if(!current || !current->compatible(receiver)){
            auto chord=std::make_unique<Sf2PreparedChord>();
            chord->spare_=std::make_unique<Sf2Instrument>(path,receiver.sampleRate_,receiver.defaultBank_,
                                                          receiver.defaultProgram_,receiver.tone_);
            if(!chord->compatible(receiver)){current.reset();return;}
            current=std::move(chord);
        }
        if(current->failed_ || current->notes_.size()!=end-start || !current->matches(events,start)){
            current->spare_->silence();
            current->spare_->clearMidiControls();
            current->notes_.assign(events.begin()+start,events.begin()+end);
            current->ready_=0;
            current->failed_=false;
        }
        current->prime(128);
        if(current->failed_)current.reset();
    }
    // After a take, re-arm a few keys in each subsequent block. No allocation,
    // loader, locking, rendering or waiting on the audio thread.
    void prime(std::size_t budget) noexcept {
        if(failed_)return;
        while(ready_<notes_.size() && budget--){
            const auto &note=notes_[ready_];
            if(!restorePlaybackNote(*spare_,note,note.frame,spare_->sampleRate_,0)){
                failed_=true;
                return;
            }
            ++ready_;
        }
    }
    std::size_t take(IInstrument &instrument,const PlaybackEvents &events,std::size_t start,
                     std::uint64_t iteration) noexcept {
        if(ready_!=notes_.size() || events[start].id!=notes_.front().id || !matches(events,start))return 0;
        auto *receiver=dynamic_cast<Sf2Instrument *>(&instrument);
        if(!receiver)return 0;
        auto &dst=*receiver;
        dst.consumeTone();
        if(!compatible(dst) || dst.restoreStaged_ || dst.restoreFadeOffset_!=64 ||
           dst.controllerError_.load(std::memory_order_relaxed) ||
           std::ranges::any_of(dst.slots_,[](const auto &v){return v.id!=0;}) ||
           std::ranges::any_of(dst.controllers_,[](const auto &c){return c.active;}) ||
           dst.cachedNativeFrames()!=0u || dst.nativeVoices()!=0)return 0;
        auto &src=*spare_;
        std::swap(dst.settings_,src.settings_);
        std::swap(dst.synth_,src.synth_);
        std::swap(dst.soundFontId_,src.soundFontId_);
        // Preserve monotonic voice identities across loops and live edits.
        dst.controllers_=src.controllers_;
        src.controllers_={};
        for(auto &c:dst.controllers_)if(c.active)c.generation=++dst.controllerGeneration_;
        dst.slots_=src.slots_;
        src.slots_={};
        for(auto &slot:dst.slots_)if(slot.id){
            slot.age=++dst.clock_;
            slot.generation=dst.controllers_[slot.state].generation;
            slot.playback.iteration=iteration;
        }
        ready_=0;
        return notes_.size();
    }
};
} // namespace cw
