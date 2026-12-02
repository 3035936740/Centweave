// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "platform/windows/WinMidiShortInput.h"
#include <atomic>
#include <chrono>

namespace cw {
// Control-thread diagnostic. Sends the universal, read-only device inquiry.
void sendMidiIdentityRequest(const MidiDevice &output);

// An invalid long buffer is input loss, just like a short-message driver
// error. Retire both the incomplete SysEx and the active audition state.
inline void dispatchWinMidiLongInput(MidiInputDispatch &messages,MidiSysExInput &sysEx,
                                    std::span<const std::uint8_t> bytes,std::uint32_t millis,
                                    std::uint64_t timestamp,std::uint64_t now,bool driverError) noexcept {
    if(driverError)messages.fail(sysEx);
    else messages.deliverSysEx(sysEx,bytes,millis,timestamp,false,now);
}
enum class WinMidiInputPhase {Receiving,Draining,DriverClosed,Closed};

template<class Buffers>
void dispatchWinMidiInputCallback(std::atomic<WinMidiInputPhase> &state,unsigned event,DWORD_PTR data,
                                  std::uint32_t millis,std::uint64_t epoch,std::uint64_t now,
                                  MidiInputDispatch &messages,MidiSysExInput &sysEx,Buffers &buffers) noexcept {
    if(event==MIM_CLOSE){
        const auto previous=state.exchange(WinMidiInputPhase::DriverClosed,std::memory_order_acq_rel);
        if(previous==WinMidiInputPhase::Receiving && epoch)messages.fail(sysEx);
        return;
    }
    const auto phase=state.load(std::memory_order_acquire);
    if(phase==WinMidiInputPhase::Closed || phase==WinMidiInputPhase::DriverClosed)return;
    if(phase==WinMidiInputPhase::Receiving &&
       dispatchWinMidiShortInput(event,static_cast<std::uint32_t>(data),millis,epoch,now,messages,sysEx))return;
    if(event!=MIM_LONGDATA && event!=MIM_LONGERROR)return;
    const auto *header=reinterpret_cast<const MIDIHDR *>(data);
    for(auto &buffer:buffers)if(header==&buffer.header){
        const auto recorded=static_cast<std::size_t>(header->dwBytesRecorded);
        const auto driverError=event==MIM_LONGERROR || recorded>buffer.bytes.size();
        // Reset returns empty buffers too. Only payload or errors go through
        // the parser, which may still be finishing a packet during shutdown.
        if(epoch && (recorded || driverError)){
            const auto ns=midiDriverTimestampNs(epoch,millis,now);
            dispatchWinMidiLongInput(messages,sysEx,
                {reinterpret_cast<const std::uint8_t *>(buffer.bytes.data()),std::min(recorded,buffer.bytes.size())},
                millis,ns,now,driverError);
        }
        // Publish the return only after the last read of the driver buffer.
        buffer.returned.store(true,std::memory_order_release);
        return;
    }
    if(epoch)messages.fail(sysEx);
}
// The recycler has joined. Stop/reset may still return SysEx payloads.
// A retained handle means the driver may own callback or buffer storage.
struct WinMidiInputCloseCalls {
    decltype(&midiInStop) stop=midiInStop;
    decltype(&midiInReset) reset=midiInReset;
    decltype(&midiInUnprepareHeader) unprepare=midiInUnprepareHeader;
    decltype(&midiInClose) close=midiInClose;
};
template<class Buffers,class Driver=WinMidiInputCloseCalls>
bool closeWinMidiInput(HMIDIIN &handle,Buffers &buffers,
                      const std::atomic<WinMidiInputPhase> &state,Driver driver={}) noexcept {
    const auto driverClosed=[&]{
        if(state.load(std::memory_order_acquire)!=WinMidiInputPhase::DriverClosed)return false;
        handle=nullptr;
        return true;
    };
    if(!handle || driverClosed())return true;
    const auto stopped=driver.stop(handle);
    if(driverClosed())return true;
    const auto reset=driver.reset(handle);
    if(driverClosed())return true;
    bool released=true;
    for(auto &buffer:buffers)if(buffer.prepared){
        const auto result=driver.unprepare(handle,&buffer.header,sizeof(MIDIHDR));
        if(driverClosed())return true;
        if(result==MMSYSERR_NOERROR)buffer.prepared=false;
        else released=false;
    }
    if(!released)return false;
    const auto result=driver.close(handle);
    if(driverClosed())return true;
    if(result!=MMSYSERR_NOERROR)return false;
    handle=nullptr;
    return stopped==MMSYSERR_NOERROR && reset==MMSYSERR_NOERROR;
}
// State is owned by the buffer recycler, never by a WinMM callback.
class WinMidiLongBufferRetry {
    using Clock=std::chrono::steady_clock;
    Clock::time_point retryAt_=Clock::time_point::min();
    unsigned retries_=0;
public:
    bool ready(Clock::time_point now) const noexcept {return now>=retryAt_;}

    // True leaves the returned buffer in the recycler's queue.
    bool handleResult(MMRESULT result,Clock::time_point now,std::atomic<WinMidiInputPhase> &state,
                      MidiInputDispatch &messages,MidiSysExInput &sysEx) noexcept {
        if(result==MIDIERR_NOTREADY && retries_<4){
            if(!retries_)sysEx.receive({},0,0,true);
            retryAt_=now+std::chrono::milliseconds(1u<<retries_);
            ++retries_;
            return true;
        }
        retries_=0;
        retryAt_=Clock::time_point::min();
        // An already queued buffer will come back through its callback.
        if(result==MMSYSERR_NOERROR || result==MIDIERR_STILLPLAYING)return false;
        // Stop submitting buffers and short events, but let stop/reset return
        // any remaining long messages. MIM_CLOSE already reports its own loss.
        auto receiving=WinMidiInputPhase::Receiving;
        if(state.compare_exchange_strong(receiving,WinMidiInputPhase::Draining,std::memory_order_acq_rel) ||
           receiving==WinMidiInputPhase::Draining)messages.fail(sysEx);
        return false;
    }
};

template<class Buffers,class Submit>
bool recycleWinMidiLongBuffers(Buffers &buffers,std::atomic<WinMidiInputPhase> &state,
                              std::chrono::steady_clock::time_point now,MidiInputDispatch &messages,
                              MidiSysExInput &sysEx,Submit submit) noexcept {
    for(auto &buffer:buffers){
        if(state.load(std::memory_order_acquire)!=WinMidiInputPhase::Receiving)return false;
        if(!buffer.retry.ready(now) || !buffer.returned.exchange(false,std::memory_order_acq_rel))continue;
        // The driver writes the byte count when it returns the buffer.
        const auto result=submit(&buffer.header);
        if(buffer.retry.handleResult(result,now,state,messages,sysEx))
            buffer.returned.store(true,std::memory_order_release);
    }
    return state.load(std::memory_order_acquire)==WinMidiInputPhase::Receiving;
}
} // namespace cw
