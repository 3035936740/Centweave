// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Midi2.h"
#include <array>
#include <stdexcept>
#include <vector>

namespace cw {
// M2-116 MIDI Clip File. Dispatch already has tick order and private lanes.
// Write directly in that order so events at equal ticks stay together.
class MidiClipWriter {
    struct Lane {
        unsigned bank=0,parameter=16383,nrpn=16383,data=0;
        bool bankPending=false,registered=true;
    };
    std::array<Lane,256> lanes_{};
    std::vector<unsigned char> data_;
    std::uint32_t last_=0;

    void word(std::uint32_t value) {
        for(int shift=24;shift>=0;shift-=8)data_.push_back(static_cast<unsigned char>(value>>shift));
    }
    void delta(std::uint32_t tick) {
        if(tick<last_)throw std::runtime_error("MIDI event time moved backwards");
        while(tick-last_>0xfffff){
            word(0x004fffff);word(0); // 20-bit Delta Clockstamp, NOOP
            last_+=0xfffff;
        }
        word(0x00400000|(tick-last_));
        last_=tick;
    }
    void packet(std::uint32_t tick,std::uint32_t first,std::uint32_t second=0) {
        delta(tick);
        word(first);word(second);word(0);word(0);
    }
  public:
    void begin() {
        data_={'S','M','F','2','C','L','I','P'};
        delta(0);word(0x00300000|960);
        packet(0,0xf0200000);
    }
    const std::vector<unsigned char> &finish() {
        packet(last_,0xf0210000);
        return data_;
    }
    void timing(std::uint32_t tick,const std::vector<unsigned char> &message) {
        if(message[1]==0x51){
            const unsigned micros=(message[3]<<16)|(message[4]<<8)|message[5];
            packet(tick,0xd0100000,micros*100);
        }else if(message[1]==0x58){
            packet(tick,0xd0100001,(unsigned(message[3])<<24)|(message[4]<<16)|(message[6]<<8));
        }else throw std::runtime_error("This meter cannot be encoded in a MIDI Clip.");
    }
    void send(std::uint32_t tick,std::size_t group,midi2::Message event) {
        if(group>=16)throw std::runtime_error("MIDI 2.0 export exceeds 16 groups.");
        delta(tick);
        word(event.first|(std::uint32_t(group)<<24));
        word(event.second);
    }
    // Bank select is part of Program Change in MIDI 2.0. Combine Data Entry
    // with the most recent RPN/NRPN, rather than emitting reserved CCs.
    void channel(std::uint32_t tick,std::size_t group,const std::vector<unsigned char> &event) {
        const unsigned channel=event[0]&15, a=event[1], b=event.size()>2?event[2]:0;
        if(group>=16)throw std::runtime_error("MIDI 2.0 export exceeds 16 groups.");
        auto &lane=lanes_[group*16+channel];
        const auto emit=[&](midi2::Message m){send(tick,group,m);};
        const auto setByte=[](unsigned &value,bool msb,unsigned byte){
            value=msb ? (byte<<7)|(value&127) : (value&0x3f80)|byte;
        };
        switch(event[0]&0xf0){
        case 0x80:case 0x90:
            // Note On with velocity zero in the source is a release.
            emit({0x40800000u|(channel<<16)|(a<<8),midi2::control(channel,1,b).second&0xffff0000u});
            return;
        case 0xd0:emit({0x40d00000u|(channel<<16),midi2::control(channel,1,a).second});return;
        case 0xc0:{
            auto pc=midi2::program(channel,a);
            if(lane.bankPending){
                pc.first|=1;
                pc.second|=((lane.bank>>7)<<8)|(lane.bank&127);
                lane.bankPending=false;
            }
            emit(pc);
            return;
        }
        case 0xb0:break;
        default:throw std::runtime_error("Unexpected MIDI Clip event");
        }
        switch(a){
        case 0:case 32:setByte(lane.bank,a==0,b);lane.bankPending=true;return;
        case 101:case 100:setByte(lane.parameter,a==101,b);lane.registered=true;return;
        case 99:case 98:setByte(lane.nrpn,a==99,b);lane.registered=false;return;
        case 6:case 38:case 96:case 97:{
            const auto id=lane.registered?lane.parameter:lane.nrpn;
            if(id==16383)return;
            const auto status=(lane.registered?0x40200000u:0x40300000u)|(channel<<16)|((id>>7)<<8)|(id&127);
            if(a==96 || a==97)emit({status+0x200000u,a==96?1u:UINT32_MAX});
            else {
                setByte(lane.data,a==6,b);
                unsigned value=lane.data<<18;
                if(lane.data>8192){
                    const auto low=lane.data&8191;
                    value|=(low<<5)|(low>>8);
                }
                emit({status,value});
            }
            return;
        }
        case 121:lane.parameter=lane.nrpn=16383;lane.data=0;break;
        case 88:throw std::runtime_error("MIDI velocity prefixes require MIDI 1.0 compatible export.");
        }
        emit(midi2::control(channel,a,b));
    }
};
} // namespace cw
