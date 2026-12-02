// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInputDispatch.h"
#include "core/MidiRecordingClock.h"
#include "platform/MidiInputPort.h"
#include <algorithm>
#include <numeric>
#include <random>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

namespace cw {
inline const MidiDevice *findWinMidiDevice(const MidiDevice &selected,std::span<const MidiDevice> devices,
                                          bool requireUnique) noexcept {
    const MidiDevice *match=nullptr,*selectedId=nullptr;
    unsigned count=0;
    for(const auto &device:devices){
        if(device.name!=selected.name || device.deviceInterface!=selected.deviceInterface)continue;
        ++count;
        match=&device;
        if(device.id==selected.id)selectedId=&device;
    }
    if(count==1)return match;
    // For ordinary input the user can pick an explicitly numbered alias.
    // A calibration must identify both ends without relying on that number.
    return requireUnique?nullptr:selectedId;
}
inline constexpr std::uint64_t winMidiTimestampQuantumNs=1000000;
inline bool winMidiAuditionInputWithinWindow(const MidiStampedMessage &message,std::uint64_t armedAt,
                                            std::uint64_t listenNs) noexcept {
    // Use host receipt for both ends of the half-open window. The driver's
    // millisecond quantization can still place a fresh event just before arming.
    return armedAt && message.receivedAtNs>=armedAt && message.receivedAtNs-armedAt<listenNs &&
        message.timestampNs &&
        (message.timestampNs>=armedAt || armedAt-message.timestampNs<=winMidiTimestampQuantumNs);
}
inline constexpr std::uint64_t midiLoopbackReplyWindowNs=250000000;
template<class Generator>
auto makeMidiLoopbackChallenge(Generator &entropy) {
    std::array<unsigned,128> values{};
    std::iota(values.begin(),values.end(),0u);
    std::array<std::uint32_t,MidiLoopbackTiming{}.samplesMs.size()> challenge{};
    for(unsigned i=0;i<challenge.size();++i){
        // Draw without replacement so a late reply cannot match a later shot.
        const auto selected=std::uniform_int_distribution<unsigned>(i,127)(entropy);
        std::swap(values[i],values[selected]);
        challenge[i]=0xbfu | (119u<<8) | (values[i]<<16);
    }
    return challenge;
}
inline std::optional<double> midiLoopbackReplyMs(const MidiStampedMessage &reply,
                                                 std::uint32_t expected, std::uint64_t sent) noexcept {
    if ((reply.packed & 0xffffffu) != expected || !reply.timestampNs || !reply.receivedAtNs ||
        reply.receivedAtNs < sent || reply.receivedAtNs-sent >= midiLoopbackReplyWindowNs)
        return {};
    if (reply.timestampNs < sent) {
        // The WinMM clock reports whole milliseconds.
        if (sent-reply.timestampNs > winMidiTimestampQuantumNs)
            return {};
        return 0.;
    }
    // Host receipt decides whether the reply met the cutoff. A valid
    // quantized timestamp can extend past it by less than one millisecond.
    if (reply.timestampNs>reply.receivedAtNs && reply.timestampNs-reply.receivedAtNs>winMidiTimestampQuantumNs)
        return {};
    return double(reply.timestampNs-sent)/1e6;
}

template<class Pop,class Clock,class Wait>
std::optional<double> waitForMidiLoopbackReply(std::uint32_t expected,std::uint64_t sent,
                                             Pop pop,Clock now,Wait wait) {
    // A delayed polling thread can still consume a reply that reached WinMM
    // before the deadline. Bound the final drain even during continuous input.
    for(unsigned expiredReads=0;expiredReads<MidiMessageQueue::maxPending;){
        const bool expired=now()-sent>=midiLoopbackReplyWindowNs;
        if(expired)++expiredReads;
        if(const auto reply=pop()){
            if(const auto delay=midiLoopbackReplyMs(*reply,expected,sent))return delay;
        }else{
            if(expired)break;
            wait();
        }
    }
    return {};
}

// Shared by the WinMM callback and its driver-notification regression test.
inline bool dispatchWinMidiShortInput(unsigned event, std::uint32_t packed,
                                     std::uint32_t millis, std::uint64_t epochNs,
                                     std::uint64_t nowNs, MidiInputDispatch &messages, MidiSysExInput &sysEx) noexcept {
    // MOREDATA is a load warning carrying the same valid packed event and
    // timestamp as DATA, not evidence that this event was lost or malformed.
    if (event == MIM_DATA || event == MIM_MOREDATA) {
        if (!epochNs) return true; // Ignore payloads before the driver clock starts.
        const auto status=packed&0xffu;
        // SysEx is handled by the long-buffer callback. The app does not use
        // other system messages for audition or recording.
        if(status>=0xf0u)return true;
        const auto type=status&0xf0u;
        const bool oneDataByte=type==0xc0u || type==0xd0u;
        if(status<0x80u || (packed&0x8000u) || (!oneDataByte && (packed&0x800000u))){
            messages.fail(sysEx);
            return true;
        }
        const auto ns = midiDriverTimestampNs(epochNs, millis, nowNs);
        if (ns) messages.deliver({.packed=packed & (oneDataByte?0xffffu:0xffffffu),
                                  .driverMillis=millis,.timestampNs=ns,.receivedAtNs=nowNs});
        else messages.fail(sysEx);
    } else if (event == MIM_ERROR) {
        if (epochNs) messages.fail(sysEx);
    } else return false;
    return true;
}
} // namespace cw
