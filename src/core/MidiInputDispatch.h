// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include "core/MidiSysEx.h"
#include <thread>
namespace cw {
// Driver callbacks never wait. The GUI disables admission and waits for existing
// readers before changing a sink or destroying its target. Sequential consistency
// makes admission and the reader count one ordered lifetime handshake.
class MidiInputDispatch {
public:
    using Sink=bool(*)(void *,const MidiStampedMessage &) noexcept;
private:
    MidiMessageQueue messages_;
    std::atomic_flag delivering_=ATOMIC_FLAG_INIT;
    std::atomic<bool> enabled_{false};
    std::atomic<unsigned> readers_{0};
    Sink sink_=nullptr;
    void *target_=nullptr;
    std::uint64_t generation_=0;
    std::atomic<std::uint64_t> inputOrder_{0};
public:
    void setSink(Sink sink,void *target,std::uint64_t generation=0) noexcept {
        enabled_.store(false,std::memory_order_seq_cst);
        while(readers_.load(std::memory_order_seq_cst))std::this_thread::yield();
        sink_=sink;target_=target;generation_=generation;
        enabled_.store(sink!=nullptr,std::memory_order_seq_cst);
    }
    bool deliver(MidiStampedMessage message) noexcept {
        // Keep accepted raw and recording copies in the same order even if a
        // driver invokes callbacks concurrently. Contention fails explicitly.
        if(delivering_.test_and_set(std::memory_order_acquire)){fail();return false;}
        message.inputOrder=inputOrder_.fetch_add(1,std::memory_order_relaxed)+1;
        message.audioRouted=false;message.routeGeneration=0;
        readers_.fetch_add(1,std::memory_order_seq_cst);
        bool routed=false;
        if(enabled_.load(std::memory_order_seq_cst)){
            message.audioRouted=true;message.routeGeneration=generation_;
            routed=sink_(target_,message);
            if(!routed)messages_.fail();
        }
        const bool accepted=messages_.pushStamped(message);
        if(!accepted && message.audioRouted)sink_(target_,{}); // Emergency cancellation, not a MIDI byte.
        readers_.fetch_sub(1,std::memory_order_seq_cst);
        delivering_.clear(std::memory_order_release);
        return accepted && (!message.audioRouted || routed);
    }
    std::optional<MidiStampedMessage> pop() noexcept {return messages_.popStamped();}
    bool deliverSysEx(MidiSysExInput &target,std::span<const std::uint8_t> bytes,
                      std::uint32_t millis,std::uint64_t ns,bool error=false,std::uint64_t completedAt=0) noexcept {
        if(delivering_.test_and_set(std::memory_order_acquire)){fail(target);return false;}
        target.receive(bytes,millis,ns,error,&inputOrder_,completedAt);
        delivering_.clear(std::memory_order_release);return true;
    }
    void fail() noexcept {
        messages_.fail();
        readers_.fetch_add(1,std::memory_order_seq_cst);
        if(enabled_.load(std::memory_order_seq_cst))sink_(target_,{});
        readers_.fetch_sub(1,std::memory_order_seq_cst);
    }
    void fail(MidiSysExInput &target) noexcept {
        // Retire any partial dump before reporting input loss. If parsing is
        // concurrent, receive marks that parser as interrupted without waiting.
        target.receive({},0,0,true);
        fail();
    }
    bool takeFailure() noexcept {return messages_.takeFailure();}
};
} // namespace cw
