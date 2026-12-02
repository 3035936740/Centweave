// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>
namespace cw {
// Immutable IDs after prepare. One audio producer, one main-thread consumer.
// Latest values coalesce per parameter, so a slow GUI cannot fill an event queue.
class ParameterFeedback {
    struct Slot {
        std::atomic<double> value{0};
        std::atomic<bool> pending{false};
        // These are read only by the detached processor's control owner.
        std::uint64_t authoredSerial=0;
        double authoredValue=0;
        std::uint64_t processedAuthoredSerial=0;
    };
    std::vector<std::uint32_t> ids_;
    std::unique_ptr<Slot[]> slots_;
public:
    static_assert(std::atomic<double>::is_always_lock_free);
    void prepare(std::span<const std::uint32_t> ids){
        if(ids.size()>16384)throw std::invalid_argument("Too many plugin feedback parameters");
        ids_.assign(ids.begin(),ids.end());std::sort(ids_.begin(),ids_.end());
        ids_.erase(std::unique(ids_.begin(),ids_.end()),ids_.end());
        slots_=std::make_unique<Slot[]>(ids_.size());
    }
    bool publish(std::uint32_t id,double value,std::uint64_t authoredSerial=0){
        if(!std::isfinite(value) || value<0 || value>1)return false;
        const auto found=std::lower_bound(ids_.begin(),ids_.end(),id);
        if(found==ids_.end() || *found!=id)return false;
        auto &slot=slots_[found-ids_.begin()];
        if(authoredSerial)slot.processedAuthoredSerial=authoredSerial;
        slot.value.store(value,std::memory_order_relaxed);
        slot.pending.store(true,std::memory_order_release);
        return true;
    }
    void settleAuthoredEdit(std::uint32_t id,std::uint64_t serial,double value) noexcept {
        const auto found=std::lower_bound(ids_.begin(),ids_.end(),id);
        if(found==ids_.end() || *found!=id)return;
        auto &slot=slots_[found-ids_.begin()];
        slot.authoredSerial=serial;
        slot.authoredValue=value;
    }
    bool settledAuthoredValue(std::uint32_t id,std::uint64_t serial,double &value) const noexcept {
        const auto found=std::lower_bound(ids_.begin(),ids_.end(),id);
        if(found==ids_.end() || *found!=id)return false;
        const auto &slot=slots_[found-ids_.begin()];
        if(!serial || slot.authoredSerial!=serial)return false;
        value=slot.authoredValue;
        return true;
    }
    bool processedAuthoredEdit(std::uint32_t id,std::uint64_t serial) const noexcept {
        const auto found=std::lower_bound(ids_.begin(),ids_.end(),id);
        return serial && found!=ids_.end() && *found==id && slots_[found-ids_.begin()].processedAuthoredSerial==serial;
    }
    void clear(){
        for(std::size_t i=0;i<ids_.size();++i){
            slots_[i].pending.store(false);
            slots_[i].authoredSerial=0;
            slots_[i].processedAuthoredSerial=0;
        }
    }
    template<class Consumer> bool drain(Consumer consume){
        bool success=true;
        for(std::size_t i=0;i<ids_.size();++i){
            auto &slot=slots_[i];if(!slot.pending.exchange(false,std::memory_order_acquire))continue;
            try {if(!consume(ids_[i],slot.value.load(std::memory_order_relaxed))){slot.pending.store(true,std::memory_order_release);success=false;}}
            catch(...){slot.pending.store(true,std::memory_order_release);throw;}
        }
        return success;
    }
};
}
