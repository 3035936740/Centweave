// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#include <cstdint>
namespace cw {
// Construct and destroy on the same worker audio thread, before processing starts.
// Flags: 1 registration, 2 High priority, 4 registration unavailable. Not a success guarantee.
class RealtimeScheduling {
    HANDLE task_=nullptr;std::uint32_t flags_=4;
public:
    RealtimeScheduling() noexcept {DWORD index=0;task_=AvSetMmThreadCharacteristicsW(L"Pro Audio",&index);if(task_){flags_=1;if(AvSetMmThreadPriority(task_,AVRT_PRIORITY_HIGH))flags_|=2;}}
    ~RealtimeScheduling(){if(task_)AvRevertMmThreadCharacteristics(task_);}
    RealtimeScheduling(const RealtimeScheduling &)=delete;
    RealtimeScheduling &operator=(const RealtimeScheduling &)=delete;
    std::uint32_t flags() const noexcept {return flags_;}
};
}
