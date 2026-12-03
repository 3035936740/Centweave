// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInputDispatch.h"
#include <array>

namespace cw {
struct MidiByteStamp {
    std::uint32_t millis;
    std::uint64_t timestampNs;
    std::uint64_t arrivalNs=0;
};

// MIDI 1.0 input bytes may split messages, carry running status, and
// interleave realtime bytes with either channel messages or SysEx.
class MidiByteStream {
    unsigned status_=0, expected_=0, count_=0;
    std::array<std::uint8_t,2> data_{};
    bool sysEx_=false;
public:
    template<class Clock>
    void receive(std::uint8_t byte,MidiInputDispatch &messages,MidiSysExInput &sysEx,Clock stamp) noexcept {
        if(byte>=0xf8)return;
        if(sysEx_ || byte==0xf0 || byte==0xf7){
            const auto time=stamp();
            messages.deliverSysEx(sysEx,{&byte,1},time.millis,time.timestampNs,false,time.arrivalNs);
            status_=count_=0;
            sysEx_=byte!=0xf7 && (byte<0x80 || byte==0xf0);
            if(byte<0x80 || byte==0xf0 || byte==0xf7)return;
        }
        if(byte&0x80){
            if(byte>=0xf0){status_=count_=0;return;}
            status_=byte;count_=0;
            const auto type=byte&0xf0;
            expected_=type==0xc0 || type==0xd0 ? 1 : 2;
            return;
        }
        if(!status_)return;
        data_[count_++]=byte;
        if(count_!=expected_)return;
        count_=0;
        const auto time=stamp();
        const auto packed=std::uint32_t(status_) | std::uint32_t(data_[0])<<8 |
                          std::uint32_t(expected_>1?data_[1]:0)<<16;
        messages.deliver({packed,time.millis,time.timestampNs});
    }
};
} // namespace cw
