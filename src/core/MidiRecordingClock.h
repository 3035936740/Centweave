// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEventClock.h"
#include <array>
namespace cw {
// Audio producer, GUI reader. Fixed history; no allocation or blocking.
class MidiRecordingClock {
    std::array<PluginEventClock,256> blocks_;
    std::atomic<unsigned> written_{0};
    std::atomic<std::uint64_t> firstNs_{0};
public:
    void clear() noexcept {written_.store(0,std::memory_order_release);firstNs_.store(0,std::memory_order_release);} // Device stopped.
    void publish(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t ns) noexcept {
        auto count=written_.load(std::memory_order_relaxed);if(!count)firstNs_.store(ns,std::memory_order_release);blocks_[count%blocks_.size()].publish(frame,frames,rate,ns);written_.store(count+1,std::memory_order_release);
    }
    std::uint64_t firstTimestamp() const noexcept {return firstNs_.load(std::memory_order_acquire);}
    // -1: missing/stale history; -2: timestamp belongs to a pre-roll/inactive block.
    std::int64_t frameAt(std::uint64_t ns) const noexcept {
        const auto count=written_.load(std::memory_order_acquire);
        PluginEventClock::Snapshot next{};bool haveNext=false;
        for(unsigned i=0;i<std::min<unsigned>(count,unsigned(blocks_.size()));++i){
            const auto &block=blocks_[(count-1-i)%blocks_.size()];PluginEventClock::Snapshot previous{};
            if(!block.snapshot(previous))return -1;
            if(!previous.frames || !std::isfinite(previous.rate) || previous.rate<=0)return -1;
            if(ns>=previous.ns){
                if(haveNext && next.ns>previous.ns && ns<next.ns){
                    if(previous.frame<0)return -2;
                    const auto nominal=double(previous.frames)*1e9/previous.rate;
                    const auto interval=double(next.ns-previous.ns);
                    // Bridge ordinary callback jitter only across contiguous musical blocks.
                    if(next.frame>=0 && next.rate==previous.rate && previous.frames<=std::uint64_t(std::numeric_limits<std::int64_t>::max()-previous.frame) && next.frame==previous.frame+std::int64_t(previous.frames) && interval>=nominal*.5 && interval<=nominal*2)
                        return previous.frame+std::int64_t(double(ns-previous.ns)/interval*double(previous.frames));
                }
                const auto offset=double(ns-previous.ns)*previous.rate/1e9;
                if(offset>double(previous.frames))return -1;
                if(previous.frame<0)return -2;
                return block.frameAt(ns,true);
            }
            next=previous;haveNext=true;
        }
        return -1;
    }
};
inline std::uint64_t midiDriverTimestampNs(std::uint64_t epoch,std::uint32_t millis,std::uint64_t now) noexcept {
    if(now<epoch)return 0;
    constexpr std::uint64_t wrap=1ull<<32;
    const auto elapsed=(now-epoch)/1000000;auto candidate=(elapsed/wrap)*wrap+millis;
    if(candidate>elapsed+1){if(candidate<wrap)return 0;candidate-=wrap;}
    return epoch+candidate*1000000;
}
}
