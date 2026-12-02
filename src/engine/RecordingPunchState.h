// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>
namespace cw {
// One GUI request producer, one audio boundary producer, one checkpoint reader.
// Published boundary entries are immutable for this recording's lifetime.
class RecordingPunchState {
    std::array<std::uint64_t,1024> boundaries_{};
    std::atomic<unsigned> count_{0},request_{0};
    std::atomic<bool> finalized_{false};
    void append(std::uint64_t frame) noexcept {
        const auto count=count_.load(std::memory_order_relaxed);
        if(count>=boundaries_.size())return;
        boundaries_[count]=count?std::max(frame,boundaries_[count-1]):frame;
        count_.store(count+1,std::memory_order_release);
    }
public:
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    bool open() const noexcept {return (count_.load(std::memory_order_acquire)&1)!=0;}
    bool pending() const noexcept {return request_.load(std::memory_order_acquire)!=0;}
    unsigned segments() const noexcept {return (count_.load(std::memory_order_acquire)+1)/2;}
    bool request(bool in) noexcept {
        if(finalized_.load(std::memory_order_acquire) || open()==in || count_.load(std::memory_order_acquire)>=boundaries_.size())return false;
        unsigned empty=0;if(!request_.compare_exchange_strong(empty,in?1u:2u,std::memory_order_acq_rel))return false;
        if(finalized_.load(std::memory_order_acquire)){request_.store(0,std::memory_order_release);return false;}
        return true;
    }
    void apply(std::uint64_t frame) noexcept {
        const auto command=request_.load(std::memory_order_acquire);
        if(!command)return;
        if(!finalized_.load(std::memory_order_acquire) && open()!=(command==1))append(frame);
        // Completion is published only after the immutable boundary is visible.
        request_.store(0,std::memory_order_release);
    }
    void close(std::uint64_t frame) noexcept {
        finalized_.store(true,std::memory_order_release);
        if(open())append(frame);
        request_.store(0,std::memory_order_release);
    }
    // Worker/GUI only. Filter a concurrently published future suffix to the
    // captured prefix supplied by the checkpoint, without changing audio state.
    std::vector<std::uint64_t> snapshot(std::uint64_t captured) const {
        const auto count=count_.load(std::memory_order_acquire);std::vector<std::uint64_t> result;result.reserve(count);
        for(unsigned i=0;i<count && boundaries_[i]<=captured;++i)result.push_back(boundaries_[i]);return result;
    }
};
} // namespace cw
