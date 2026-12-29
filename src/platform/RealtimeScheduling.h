// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <bit>
#include <cstdint>
#include <optional>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#else
#include <pthread.h>
#include <sched.h>
#endif
namespace cw {
// Construct and destroy on the same worker audio thread, before processing starts.
// Flags: 1 registration, 2 High priority, 4 registration unavailable. Not a success guarantee.
#ifdef _WIN32
class RealtimeScheduling {
    HANDLE task_=nullptr;std::uint32_t flags_=4;
public:
    RealtimeScheduling() noexcept {DWORD index=0;task_=AvSetMmThreadCharacteristicsW(L"Pro Audio",&index);if(task_){flags_=1;if(AvSetMmThreadPriority(task_,AVRT_PRIORITY_HIGH))flags_|=2;}}
    ~RealtimeScheduling(){if(task_)AvRevertMmThreadCharacteristics(task_);}
    RealtimeScheduling(const RealtimeScheduling &)=delete;
    RealtimeScheduling &operator=(const RealtimeScheduling &)=delete;
    std::uint32_t flags() const noexcept {return flags_;}
};
#else
// POSIX: request SCHED_FIFO when the user has rtprio rights; otherwise keep the
// default policy and report registration as unavailable.
class RealtimeScheduling {
    int policy_=SCHED_OTHER;sched_param previous_{};bool changed_=false;std::uint32_t flags_=4;
public:
    RealtimeScheduling() noexcept {
        if(pthread_getschedparam(pthread_self(),&policy_,&previous_)!=0)return;
        sched_param wanted{};const int top=sched_get_priority_max(SCHED_FIFO);wanted.sched_priority=top>2?top/2:1;
        if(pthread_setschedparam(pthread_self(),SCHED_FIFO,&wanted)==0){changed_=true;flags_=3;}
    }
    ~RealtimeScheduling(){if(changed_)pthread_setschedparam(pthread_self(),policy_,&previous_);}
    RealtimeScheduling(const RealtimeScheduling &)=delete;
    RealtimeScheduling &operator=(const RealtimeScheduling &)=delete;
    std::uint32_t flags() const noexcept {return flags_;}
};
#endif

// Shared WASAPI, compensated playback only. Limit high-priority work to
// the two ends of the PCM handoff and at most the first two render lanes.
// Keep room for the driver, plugin helpers, UI and other applications.
struct PlaybackDeadline {
    static constexpr unsigned threadLimit(unsigned available,unsigned frames,unsigned rate) noexcept {
        if(available<8 || !frames || !rate || std::uint64_t(frames)*1000>std::uint64_t(rate)*6)return 0;
        return available>=12?4u:2u;
    }
#ifdef _WIN32
    static unsigned forEndpoint(unsigned frames,unsigned rate) noexcept {
        DWORD_PTR allowed=0,system=0;
        if(!GetProcessAffinityMask(GetCurrentProcess(),&allowed,&system))return 0;
        return threadLimit(std::popcount(allowed),frames,rate);
    }
    // Only touched by the thread whose priority is being changed. Never
    // promote an MMCSS worker, change process class, or retry an OS call
    // on every audio block. A failed request leaves normal scheduling.
    bool apply(bool enable) noexcept {
        if(enable==requested_)return raised_;
        requested_=enable;
        const auto thread=GetCurrentThread();
        if(enable){
            if(GetThreadPriority(thread)==THREAD_PRIORITY_HIGHEST &&
               GetPriorityClass(GetCurrentProcess())==NORMAL_PRIORITY_CLASS)
                raised_=SetThreadPriority(thread,THREAD_PRIORITY_TIME_CRITICAL)!=0;
        }else if(raised_){
            if(GetThreadPriority(thread)==THREAD_PRIORITY_TIME_CRITICAL)
                SetThreadPriority(thread,THREAD_PRIORITY_HIGHEST);
            raised_=false;
        }
        return raised_;
    }
private:
    bool requested_=false,raised_=false;
#endif
};

// Only for private render lanes. Putting every parallel DSP job in
// Pro Audio can stall the whole dependency chain at once under load.
// Keep the compensated mixer on high-priority ordinary threads. Never
// change the calling device thread or the application's priority class.
class MixThreadScheduling {
    std::optional<RealtimeScheduling> realtime_;
#ifdef _WIN32
    int previous_=THREAD_PRIORITY_ERROR_RETURN;
    PlaybackDeadline deadline_;
#endif
public:
    explicit MixThreadScheduling(bool parallel) noexcept {
#ifdef _WIN32
        if(parallel){
            auto thread=GetCurrentThread();
            const auto before=GetThreadPriority(thread);
            if(before!=THREAD_PRIORITY_ERROR_RETURN && SetThreadPriority(thread,THREAD_PRIORITY_HIGHEST)){
                previous_=before;
                return;
            }
        }
#else
        (void)parallel;
#endif
        realtime_.emplace();
    }
    bool shortPeriod(bool enabled) noexcept {
#ifdef _WIN32
        return previous_!=THREAD_PRIORITY_ERROR_RETURN && deadline_.apply(enabled);
#else
        (void)enabled;
        return false;
#endif
    }
    ~MixThreadScheduling(){
#ifdef _WIN32
        if(previous_!=THREAD_PRIORITY_ERROR_RETURN)SetThreadPriority(GetCurrentThread(),previous_);
#endif
    }
};
}
