// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/DirectSourceRender.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>

namespace cw {
// Only the audio owner updates this estimate. Use an odd sampling interval
// to visit every phase of DSP work repeated every 2, 4, 8... blocks. Timing
// may move the join point without changing any plugin call or event.
struct MasterInsertSchedule {
    using Clock=std::chrono::steady_clock;
    using Timings=std::array<Clock::duration,8>;
    std::array<unsigned,8> micros{};
    unsigned sampleCounter=0;
    std::size_t split=0,shortGroupSlots=0;
    // Note and loop boundaries can split a 256-frame request in two.
    // Only overlap short spans once a full span has shown enough work
    // on both sides to justify the extra handoff.
    bool canStage(std::size_t slots,int count) const noexcept {
        return count>=160 || (count>=96 && shortGroupSlots==slots && split && split<slots);
    }
    bool sample() noexcept {return (sampleCounter++%17)==0;}
    void update(const Timings &elapsed,std::size_t slots,int frames) noexcept {
        unsigned total=0;
        for(std::size_t i=0;i<slots;++i){
            // Normalize for a full 256-frame segment, discount a single
            // preemption and keep the estimate bounded even after a stall.
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(elapsed[i]).count();
            auto now=unsigned(std::clamp<std::int64_t>(us,0,10000))*256/unsigned(frames);
            auto &cost=micros[i];
            cost=cost?(3*cost+std::min(now,3*cost+16)+2)/4:now;
            total+=cost;
        }
        unsigned best=0,current=0,prefix=0;
        auto candidate=split;
        for(std::size_t i=1;i<slots;++i){
            prefix+=micros[i-1];
            const auto overlap=std::min(prefix,total-prefix);
            if(split==i)current=overlap;
            if(overlap>best){best=overlap;candidate=i;}
        }
        // Avoid dispatching a very light chain, or changing the boundary
        // repeatedly when neighboring choices have similar cost.
        if(best<(split?40u:60u))split=0;
        else if(best>current+current/8)split=candidate;
        // When both stages are expensive, let the second one start one
        // existing automation tick earlier. With lighter chains the extra
        // handoffs cost more than the overlap. Debounce the threshold.
        const auto overlap=split==candidate?best:current;
        shortGroupSlots=split && overlap>=(shortGroupSlots==slots?320u:400u)?slots:0;
    }
};

// A long automated master chain already has exact sub-block boundaries.
// Publish a prefix only after its last upstream slot has finished. The
// consumer never touches the suffix the producer is still writing. There
// is no queued audio or new control tick across device callbacks.
template<class Render,class Advance>
static void renderMasterStages(DirectSourceRender &worker, MasterInsertSchedule &schedule, std::size_t slots,
                               std::uint64_t frame, int count, std::array<float,512> &scratch, Render &render,Advance &advance) {
    using Clock=MasterInsertSchedule::Clock;
    assert(slots>=2 && slots<=schedule.micros.size() && count>=96 && count<=256);
    const auto split=schedule.sampleCounter && schedule.split<slots?schedule.split:slots/2;
    const int group=schedule.sampleCounter && schedule.split==split &&
        schedule.shortGroupSlots==slots ? 32 : 64;
    const bool time=schedule.sample();
    MasterInsertSchedule::Timings elapsed{};
    // Every slot, including its timing entry, has exactly one owner.
    const auto process=[&](std::size_t i,std::array<float,512> &wet,int begin,int end){
        const auto start=time?Clock::now():Clock::time_point{};
        render(0,i,wet,begin,end);
        if(time)elapsed[i]+=Clock::now()-start;
    };
    if(!split){
        for(std::size_t i=0;i<slots;++i){
            process(i,scratch,0,count);
            advance();
        }
        if(time)schedule.update(elapsed,slots,count);
        return;
    }
    std::atomic<int> ready{0};
    auto consume=[&](std::size_t,std::array<float,512> &wet){
        for(int at=0;at<count;){
            ready.wait(at,std::memory_order_acquire);
            const int end=ready.load(std::memory_order_acquire);
            if(end<0)return;
            for(auto i=split;i<slots;++i)process(i,wet,at,end);
            at=end;
        }
    };
    DirectSourceRender::Block job;
    try{
        for(int at=0;at<count;){
            // The last group can be short. All others end on the same
            // 32-frame grid used by the per-slot automation renderer.
            const int end=std::min(count,at+group-int((frame+at)%32));
            for(std::size_t i=0;i<split;++i)process(i,scratch,at,end);
            ready.store(end,std::memory_order_release);
            if(!at)job.beginTask(worker,consume,0);
            else ready.notify_one();
            advance();
            at=end;
        }
    }catch(...){
        // Unblock the consumer before Block joins it on unwind.
        ready.store(-1,std::memory_order_release);
        ready.notify_one();
        throw;
    }
    job.collect();
    if(time)schedule.update(elapsed,slots,count);
}
} // namespace cw
