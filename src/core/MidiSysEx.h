// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiSysExData.h"
#include <array>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <thread>

namespace cw {
// Includes F0/F7. Bounded intentionally: larger dumps are rejected, never truncated.
struct MidiSysExMessage {
    static constexpr unsigned maximumBytes = maxMidiSysExBytes;
    std::array<std::uint8_t, maximumBytes> bytes{};
    unsigned size = 0;
    std::uint32_t driverMillis = 0;
    std::uint64_t timestampNs = 0; // Zero if the complete packet is for raw export only.
    std::uint64_t inputOrder = 0;
    std::uint64_t completedAtNs = 0;
};
enum MidiSysExError : unsigned {
    SysExMalformed=1, SysExTooLarge=2, SysExOverflow=4,
    SysExDriverError=8, SysExConcurrentProducer=16, SysExInvalidTimestamp=32
};
// One GUI consumer. Producers are admitted without waiting; contention is reported.
// Storage and parsing never allocate or call an instrument from a driver callback.
class MidiSysExInput {
    static constexpr unsigned slots=17; // 16 complete messages
    std::array<MidiSysExMessage,slots> queue_{};
    MidiSysExMessage partial_{};
    std::uint64_t lastPayloadNs_=0;
    std::atomic<unsigned> read_{0},write_{0},errors_{0};
    std::atomic_flag producer_=ATOMIC_FLAG_INIT;
    std::atomic<bool> interrupted_{false};
    enum class Framing {Idle,Receiving,Discarding};
    Framing framing_=Framing::Idle;
    bool ended_=false;
    void discardPartial() noexcept {framing_=Framing::Discarding;partial_.size=0;}
    void error(unsigned value) noexcept {errors_.fetch_or(value,std::memory_order_relaxed);}
public:
    void receive(std::span<const std::uint8_t> bytes,std::uint32_t millis,
                 std::uint64_t ns,bool driverError=false,std::atomic<std::uint64_t> *order=nullptr,std::uint64_t completedAt=0) noexcept {
        if(producer_.test_and_set(std::memory_order_acquire)){
            interrupted_.store(true,std::memory_order_release);error(SysExConcurrentProducer);return;
        }
        if(ended_){producer_.clear(std::memory_order_release);return;}
        if(interrupted_.exchange(false,std::memory_order_acq_rel))discardPartial();
        // Real-time bytes can appear between chunks of a SysEx message.
        // Only a chunk with payload needs a timestamp.
        const bool missingPayloadTimestamp=!ns && std::any_of(bytes.begin(),bytes.end(),
            [](std::uint8_t byte){return byte<0xf8;});
        const bool rawOnly=missingPayloadTimestamp && completedAt && !driverError;
        if(driverError || missingPayloadTimestamp){
            discardPartial();error(driverError?SysExDriverError:SysExInvalidTimestamp);
        }
        // A complete message framed entirely in one returned buffer can
        // still be exported. Uncertain fragments cannot join another buffer.
        if(!driverError && (!missingPayloadTimestamp || rawOnly))for(auto byte:bytes){
            if(byte>=0xf8)continue; // Real-time messages do not belong to the SysEx payload.
            if(byte==0xf0){
                if(framing_==Framing::Receiving)error(SysExMalformed);
                framing_=Framing::Receiving;partial_.size=0;
                partial_.driverMillis=millis;partial_.timestampNs=ns;lastPayloadNs_=ns;
                partial_.bytes[partial_.size++]=byte;continue;
            }
            if(framing_!=Framing::Receiving){
                // A fragment without F0 is an input loss. Following fragments
                // of an already rejected message need no second diagnosis.
                if(framing_==Framing::Idle)error(SysExMalformed);
                framing_=byte==0xf7?Framing::Idle:Framing::Discarding;
                continue;
            }
            if(byte>=0x80 && byte!=0xf7){
                error(SysExMalformed);discardPartial();continue;
            }
            if(ns<lastPayloadNs_){
                error(SysExInvalidTimestamp);discardPartial();
                if(byte==0xf7)framing_=Framing::Idle;
                continue;
            }
            lastPayloadNs_=ns;
            if(partial_.size==MidiSysExMessage::maximumBytes){
                error(SysExTooLarge);discardPartial();
                if(byte==0xf7)framing_=Framing::Idle;
                continue;
            }
            partial_.bytes[partial_.size++]=byte;
            if(byte!=0xf7)continue;
            framing_=Framing::Idle;
            if(interrupted_.exchange(false,std::memory_order_acq_rel)){partial_.size=0;continue;}
            if(partial_.size<3 || (partial_.bytes[1]==0 && partial_.size<5)){error(SysExMalformed);continue;}
            const auto write=write_.load(std::memory_order_relaxed),next=(write+1)%slots;
            if(next==read_.load(std::memory_order_acquire)){error(SysExOverflow);continue;}
            auto &out=queue_[write];out.size=partial_.size;
            out.inputOrder=order?order->fetch_add(1,std::memory_order_relaxed)+1:0;
            out.driverMillis=partial_.driverMillis;out.timestampNs=partial_.timestampNs;
            out.completedAtNs=std::max(ns,completedAt);
            for(unsigned i=0;i<out.size;++i)out.bytes[i]=partial_.bytes[i];
            write_.store(next,std::memory_order_release);
        }
        if(rawOnly && framing_==Framing::Receiving)discardPartial();
        if(interrupted_.exchange(false,std::memory_order_acq_rel))discardPartial();
        producer_.clear(std::memory_order_release);
    }
    std::optional<MidiSysExMessage> pop() noexcept {
        const auto read=read_.load(std::memory_order_relaxed);
        if(read==write_.load(std::memory_order_acquire))return {};
        auto out=queue_[read];read_.store((read+1)%slots,std::memory_order_release);return out;
    }
    unsigned takeErrors() noexcept {return errors_.exchange(0,std::memory_order_acq_rel);}
    // Called after the device has stopped returning buffers. Keep the queue readable.
    void endStream() noexcept {
        while(producer_.test_and_set(std::memory_order_acquire))std::this_thread::yield();
        ended_=true;
        if(framing_==Framing::Receiving){discardPartial();error(SysExDriverError);}
        producer_.clear(std::memory_order_release);
    }
};
} // namespace cw
