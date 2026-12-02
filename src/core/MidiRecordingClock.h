// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginEventClock.h"
#include <array>
#include <memory>
namespace cw {
// Audio producer, GUI reader. Fixed history; no allocation or blocking.
class MidiRecordingClock {
public:
    // Retain over 100 ms even at 384 kHz with 32-frame device callbacks.
    static constexpr unsigned historyBlocks=2048;
private:
    using History=std::array<PluginEventClock,historyBlocks>;
    std::unique_ptr<History> blocks_=std::make_unique<History>();
    std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> sessionStart_{0},firstNs_{0};
public:
    void clear() noexcept { // Device stopped.
        firstNs_.store(0,std::memory_order_release);
        // Keep callback sequences monotonic across device sessions.
        sessionStart_.store(written_.load(std::memory_order_relaxed),std::memory_order_release);
    }
    void publish(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t ns,
                 std::uint64_t spanNs=0,double deviceFrameNs=0,double devicePhaseNs=0) noexcept {
        const auto count=written_.load(std::memory_order_relaxed);
        if(count==sessionStart_.load(std::memory_order_relaxed))
            firstNs_.store(ns,std::memory_order_release);
        (*blocks_)[count%historyBlocks].publish(frame,frames,rate,ns,count+1,spanNs,deviceFrameNs,devicePhaseNs);
        written_.store(count+1,std::memory_order_release);
    }
    std::uint64_t firstTimestamp() const noexcept {return firstNs_.load(std::memory_order_acquire);}
    bool latestBlock(PluginEventClock::Snapshot &result) const noexcept {
        const auto session=sessionStart_.load(std::memory_order_acquire);
        const auto count=written_.load(std::memory_order_acquire);
        if(count<=session)return false;
        PluginEventClock::Snapshot block;
        if(!(*blocks_)[(count-1)%historyBlocks].snapshot(block) || block.sequence!=count ||
           sessionStart_.load(std::memory_order_acquire)!=session)return false;
        result=block;
        return true;
    }
    static constexpr std::int64_t awaitingCallback=-3;
    static constexpr std::int64_t callbackGap=-4;
    // With permitWait, distinguish a pending callback from a confirmed gap.
    // -1 denotes missing/stale history; -2 denotes pre-roll or an inactive block.
    std::int64_t frameAt(std::uint64_t ns,bool permitWait=false) const noexcept {
        const auto session=sessionStart_.load(std::memory_order_acquire);
        const auto count=written_.load(std::memory_order_acquire);
        if(count<=session)return -1;
        const auto currentSession=[&](std::int64_t result){
            return sessionStart_.load(std::memory_order_acquire)==session?result:-1;
        };
        PluginEventClock::Snapshot next{};bool haveNext=false;
        for(std::uint64_t i=0;i<std::min<std::uint64_t>(count-session,historyBlocks);++i){
            const auto sequence=count-i;
            const auto &block=(*blocks_)[(sequence-1)%historyBlocks];
            PluginEventClock::Snapshot previous{};
            // A coherent snapshot can still belong to a newer ring turn.
            if(!block.snapshot(previous) || previous.sequence!=sequence)return -1;
            if(!previous.frames || !std::isfinite(previous.rate) || previous.rate<=0)return -1;
            if(ns>=previous.ns){
                if(previous.spanNs){
                    // The device published the sample window. Never spread a
                    // missing callback or an early callback across this block.
                    const auto elapsed=ns-previous.ns;
                    if(elapsed>=previous.spanNs){
                        if(permitWait && haveNext && ns<next.ns)return currentSession(callbackGap);
                        // A short device block can be smaller than the driver
                        // clock's precision. Let the caller bound the wait;
                        // a later callback will establish a sample or a gap.
                        if(permitWait && !haveNext)
                            return currentSession(awaitingCallback);
                        return -1;
                    }
                    if(previous.frame<0)return currentSession(-2);
                    const auto offset=previous.deviceFrameNs>0?
                        PluginEventClock::nearestDeviceOffset(elapsed,previous.deviceFrameNs,previous.devicePhaseNs):
                        std::floor(static_cast<long double>(elapsed)*previous.rate/1e9L+.5L);
                    if(offset<previous.frames){
                        if(offset>static_cast<long double>(INT64_MAX-previous.frame))return -1;
                        return currentSession(previous.frame+std::int64_t(offset));
                    }
                    // The live dispatcher rounds the last half-sample onto
                    // the next callback. Only record it after verifying that
                    // the actual device and project clocks continue there.
                    if(!haveNext)return currentSession(permitWait?awaitingCallback:-1);
                    if(next.ns-previous.ns!=previous.spanNs)return currentSession(permitWait?callbackGap:-1);
                    if(next.frame<0)return currentSession(-2);
                    if(next.frame<previous.frame || std::uint64_t(next.frame-previous.frame)!=previous.frames)return -1;
                    return currentSession(next.frame);
                }
                if(haveNext && next.ns>previous.ns && ns<next.ns){
                    const auto nominal=double(previous.frames)*1e9/previous.rate;
                    const auto interval=double(next.ns-previous.ns);
                    if(next.rate==previous.rate && interval>=nominal*.5 && interval<=nominal*2){
                        if(previous.frame<0)return currentSession(-2);
                        // An inactive successor marks the end of the active
                        // interval, even if the callback arrived early or late.
                        const bool contiguous=next.frame>=previous.frame &&
                            std::uint64_t(next.frame-previous.frame)==previous.frames;
                        if(next.frame<0 || contiguous){
                            const auto delta=std::min<std::uint64_t>(previous.frames-1,
                                std::uint64_t(double(ns-previous.ns)/interval*double(previous.frames)));
                            if(delta>std::uint64_t(INT64_MAX-previous.frame))return -1;
                            return currentSession(previous.frame+std::int64_t(delta));
                        }
                    }
                }
                const auto offset=double(ns-previous.ns)*previous.rate/1e9;
                if(offset>double(previous.frames)){
                    if(permitWait){
                        if(haveNext && ns<next.ns)return currentSession(callbackGap);
                        if(!haveNext && offset<=2.*double(previous.frames))
                            return currentSession(awaitingCallback);
                    }
                    return -1;
                }
                if(previous.frame<0)return currentSession(-2);
                return currentSession(PluginEventClock::frameAt(previous,ns,true));
            }
            next=previous;haveNext=true;
        }
        return -1;
    }
};
inline std::uint64_t midiDriverTimestampNs(std::uint64_t epoch,std::uint32_t millis,std::uint64_t now) noexcept {
    if(now<epoch)return 0;
    constexpr std::uint64_t wrap=1ull<<32;
    constexpr std::uint64_t nsPerMillisecond=1000000;
    // Select the latest matching stamp within the existing one-millisecond
    // tolerance, including when that tolerance reaches into the next cycle.
    const auto latest=(now-epoch)/nsPerMillisecond+1;
    auto candidate=(latest/wrap)*wrap+millis;
    if(candidate>latest){if(candidate<wrap)return 0;candidate-=wrap;}
    if(candidate>(UINT64_MAX-epoch)/nsPerMillisecond)return 0;
    return epoch+candidate*nsPerMillisecond;
}
}
