// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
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
}
