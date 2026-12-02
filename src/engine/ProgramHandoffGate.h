// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
namespace cw {
// A failed audio handoff reserves the next visit. Neither owner waits; an
// already-entered control callback finishes normally. Cancel on the control
// owner after publication has been withdrawn, before resuming GUI visits.
class ProgramHandoffGate {
    std::atomic<unsigned> visitor_{0};
    std::atomic<bool> wanted_{false};
public:
    bool tryControlVisit()noexcept{
        if(wanted_.load(std::memory_order_acquire))return false;
        unsigned idle=0;return visitor_.compare_exchange_strong(idle,1,std::memory_order_acquire);
    }
    void leaveControlVisit()noexcept{visitor_.store(0,std::memory_order_release);}
    bool tryHandoff()noexcept{
        unsigned idle=0;if(visitor_.compare_exchange_strong(idle,2,std::memory_order_acquire))return true;
        wanted_.store(true,std::memory_order_release);return false;
    }
    void cancelHandoff()noexcept{wanted_.store(false,std::memory_order_release);}
    void leaveHandoff()noexcept{cancelHandoff();visitor_.store(0,std::memory_order_release);}
};
static_assert(std::atomic<unsigned>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
}
