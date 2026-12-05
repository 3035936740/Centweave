// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <optional>

namespace cw {
inline constexpr char sharedMidiPitchStatus[] =
    "CLAP MIDI pitch bend (assumes +/-2 semitones). Simultaneous notes share a bend. Conflicting notes are skipped.";

// MIDI 1 pitch bend cannot identify an individual note. Treat even different
// input channels as sharing a bend because ordinary instruments may be omni.
// Keep pedal-held keys in that lease until their controller releases them.
class ClapMidiPitch {
    struct Channel {
        std::bitset<128> pressed, damperHeld, sostenutoKeys, sostenutoHeld;
        int bend = 8192;
        bool sentBend = false;
        bool sounding() const { return pressed.any() || damperHeld.any() || sostenutoHeld.any(); }
        void release(const std::bitset<128> &keys, bool damper) {
            if (damper) damperHeld |= keys;
            sostenutoHeld |= keys & sostenutoKeys;
            pressed &= ~keys;
        }
    };
    std::array<Channel,16> channels_{};
    int lastBend_ = -1;
    unsigned damper_ = 0, sostenuto_ = 0;

    void damper(unsigned bit, bool down) {
        if(down){
            damper_|=bit;
            for(auto &state:channels_)state.damperHeld|=state.sostenutoHeld;
        }else{
            damper_&=~bit;
            if(!damper_)for(auto &state:channels_)state.damperHeld.reset();
        }
    }
    void sostenuto(unsigned bit, bool down) {
        if(down){
            if(!(sostenuto_&bit))for(auto &state:channels_){
                state.sostenutoKeys|=state.pressed|state.damperHeld;
                state.sostenutoHeld|=state.damperHeld;
            }
            sostenuto_|=bit;
        }else{
            sostenuto_&=~bit;
            if(!sostenuto_)for(auto &state:channels_){
                state.sostenutoKeys.reset();
                state.sostenutoHeld.reset();
            }
        }
    }

    std::optional<int> soundingBend() const {
        for(const auto &state:channels_)
            if(state.sounding())return state.bend;
        return {};
    }
    bool compatible(unsigned channel, int bend, std::optional<int> moving = {}) const {
        for(unsigned i=0;i<channels_.size();++i){
            const auto &state=channels_[i];
            if(!state.sounding() || state.bend==bend)continue;
            if(i!=channel || !moving || !state.pressed.test(*moving) || state.pressed.count()!=1 ||
               state.damperHeld.any() || state.sostenutoHeld.any())return false;
        }
        return true;
    }
    static std::optional<int> wheel(double semitones, int key) {
        const double offset=semitones-key;
        if(!std::isfinite(offset) || std::abs(offset)>2)return {};
        return std::clamp(int(std::lround(8192+4096*offset)),0,16383);
    }

public:
    struct Note { int key, bend; };
    std::optional<Note> note(unsigned channel, double semitones, double velocity) const {
        if(velocity<=0 || !std::isfinite(semitones))return {};
        std::size_t pressed=0;
        for(const auto &state:channels_)pressed+=state.pressed.count();
        if(pressed>=128)return {};
        const auto current=soundingBend();
        const double offset=current?(*current-8192)/4096.:0;
        const int key=int(std::clamp(std::round(semitones-offset),0.,127.));
        const auto bend=wheel(semitones,key);
        if(!bend || channels_[channel].pressed.test(key) || !compatible(channel,*bend))return {};
        return Note{key,*bend};
    }
    std::optional<int> retune(unsigned channel,int key,double semitones) const {
        const auto bend=wheel(semitones,key);
        if(!bend || !channels_[channel].pressed.test(key) || !compatible(channel,*bend,key))return {};
        return bend;
    }
    bool needsBend(unsigned channel,int bend) const {
        return lastBend_!=bend || !channels_[channel].sentBend || channels_[channel].bend!=bend;
    }
    void setBend(unsigned channel,int bend) {
        auto &state=channels_[channel];
        state.bend=bend;
        state.sentBend=true;
        lastBend_=bend;
    }
    void noteOn(unsigned channel, Note note) {
        channels_[channel].pressed.set(note.key);
        setBend(channel,note.bend);
    }
    void noteOff(unsigned channel,int key) {
        std::bitset<128> released;
        released.set(key);
        channels_[channel].release(released,damper_!=0);
    }
    std::optional<int> bendAfterControllerReset() const {
        const auto bend=soundingBend();
        return bend==8192?std::nullopt:bend;
    }
    bool needsCenter(unsigned channel) const {
        return channels_[channel].sentBend && channels_[channel].bend!=8192;
    }
    void reset() { channels_={};lastBend_=-1;damper_=sostenuto_=0; }
    void control(unsigned channel,unsigned controller,unsigned value) {
        auto &state=channels_[channel];
        // An omni receiver may apply a pedal to keys on every MIDI channel.
        const auto bit=1u<<channel;
        if(controller==64){
            damper(bit,value>=64);
        }else if(controller==66){
            sostenuto(bit,value>=64);
        }else if(controller==120){
            state.pressed.reset();state.damperHeld.reset();
            state.sostenutoHeld.reset();state.sostenutoKeys.reset();
        }else if(controller==121){
            lastBend_=-1;
            damper(bit,false);sostenuto(bit,false);
            if(!state.sounding()){state.bend=8192;state.sentBend=false;}
        }else if(controller>=123){
            state.release(state.pressed,damper_!=0);
        }
    }
};
} // namespace cw
