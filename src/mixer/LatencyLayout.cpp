// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "mixer/LatencyLayout.h"
#include "mixer/LatencyDelay.h"
#include <array>
#include <functional>
#include <algorithm>
#include <stdexcept>
namespace cw {
bool applyLatencyRetarget(std::span<const LatencyRetarget> changes,std::uint32_t fadeFrames) noexcept {
    return applyLatencyRetarget(changes,std::span<const LatencyHistoryRetarget>{},fadeFrames);
}
bool applyLatencyRetarget(std::span<const LatencyRetarget> changes,std::span<const LatencyHistoryRetarget> history,std::uint32_t fadeFrames) noexcept {
    // 32 sources x 32 outputs + 33 bus/limiter pairs + one input path.
    std::array<LatencyDelay *,1091> owners{};
    // 33 buses x 8 effect slots x at most 31 auxiliary inputs.
    std::array<LatencyHistoryTap *,8184> taps{};
    if(changes.size()>owners.size() || history.size()>taps.size())return false;
    for(std::size_t i=0;i<changes.size();++i){const auto &change=changes[i];if(!change.delay || !change.delay->canSetDelay(change.frames,fadeFrames))return false;owners[i]=change.delay;}
    std::sort(owners.begin(),owners.begin()+changes.size(),std::less<LatencyDelay *>{});
    if(std::adjacent_find(owners.begin(),owners.begin()+changes.size())!=owners.begin()+changes.size())return false;
    for(std::size_t i=0;i<history.size();++i){const auto &change=history[i];if(!change.tap || !change.history || !change.tap->canSetDelay(change.frames,*change.history,fadeFrames))return false;taps[i]=change.tap;}
    std::sort(taps.begin(),taps.begin()+history.size(),std::less<LatencyHistoryTap *>{});
    if(std::adjacent_find(taps.begin(),taps.begin()+history.size())!=taps.begin()+history.size())return false;
    // Same processing owner, no intervening process/reset: readiness cannot
    // change between validation and commit. No allocation or SDK access.
    for(const auto &change:changes)(void)change.delay->setDelay(change.frames,fadeFrames);
    for(const auto &change:history)(void)change.tap->setDelay(change.frames,*change.history,fadeFrames);
    return true;
}
std::uint32_t latencyHistoryCapacity(std::uint32_t delay,std::uint32_t reserve){
    if(delay>480000 || reserve>480000)throw std::invalid_argument("Invalid latency history capacity");
    return std::uint32_t(std::min(std::uint64_t(480000),std::uint64_t(delay)+reserve));
}
LatencyStoragePlan planLatencyStorage(const LatencyLayout &layout,std::span<const std::uint32_t> outputs,std::uint32_t reserve,std::uint64_t budget){
    if(outputs.size()!=layout.sourceDelays.size() || outputs.size()>32 || layout.busDelays.empty() || layout.busDelays.size()>33 || layout.busDelays.size()!=layout.limiterDelays.size() || reserve>480000)throw std::invalid_argument("Invalid latency storage dimensions");
    LatencyStoragePlan result;
    auto capacity=[&](std::uint32_t delay,std::uint32_t count){if(delay>480000 || !count || count>32)throw std::invalid_argument("Invalid latency storage path");const auto frames=latencyHistoryCapacity(delay,reserve);const auto bytes=std::uint64_t(frames)*2*sizeof(float)*count;if(bytes>budget-result.bytes)throw std::runtime_error("Primary latency history exceeds memory budget");result.bytes+=bytes;result.pathCount+=count;return frames;};
    for(std::size_t i=0;i<outputs.size();++i)result.sourceCapacity.push_back(capacity(layout.sourceDelays[i],outputs[i]));
    for(auto delay:layout.busDelays)result.busCapacity.push_back(capacity(delay,1));
    for(auto delay:layout.limiterDelays)result.limiterCapacity.push_back(capacity(delay,1));
    result.inputCapacity=capacity(layout.sourceBudget,1);return result;
}
AuxiliaryHistoryStorage planAuxiliaryHistoryStorage(std::uint32_t delay,std::uint32_t reserve,std::uint32_t block,std::uint32_t sources,std::uint64_t budget){
    if(delay>480000 || reserve>480000 || !block || block>256 || sources>32)throw std::invalid_argument("Invalid auxiliary history dimensions");
    AuxiliaryHistoryStorage result;result.delayCapacity=std::uint32_t(std::min(std::uint64_t(480000),std::uint64_t(delay)+reserve));result.historyFrames=result.delayCapacity+block;
    result.bytes=std::uint64_t(result.historyFrames)*2*sizeof(float)*sources;
    if(result.bytes>budget)throw std::runtime_error("Plugin auxiliary delay memory budget exceeded");return result;
}
LatencyLayout planLatency(std::span<const std::uint32_t> sources,std::span<const LatencyBus> buses,
                          std::uint32_t minimumSourceBudget){
    constexpr std::uint32_t limit=480000;
    if(sources.size()>32 || buses.empty() || buses.size()>33)throw std::invalid_argument("Invalid latency graph dimensions");
    LatencyLayout result;
    result.sourceBudget=minimumSourceBudget;
    for(const auto latency:sources){if(latency>limit)throw std::runtime_error("Plugin latency exceeds supported 480000 samples");result.sourceBudget=std::max(result.sourceBudget,latency);}
    std::vector<std::uint32_t> chain(buses.size());
    for(std::size_t bus=0;bus<buses.size();++bus){
        if(buses[bus].effects.size()>8)throw std::invalid_argument("Invalid latency effect slot count");
        if(buses[bus].lookahead>limit)throw std::runtime_error("Plugin latency exceeds supported 480000 samples");
        std::uint64_t sum=0;
        for(const auto latency:buses[bus].effects){
            if(latency>limit)throw std::runtime_error("Plugin latency exceeds supported 480000 samples");
            sum+=latency;if(sum>limit)throw std::runtime_error("Effect chain latency exceeds limit");
        }
        chain[bus]=std::uint32_t(sum);
        if(bus){result.insertBudget=std::max(result.insertBudget,chain[bus]);result.insertLookahead=std::max(result.insertLookahead,buses[bus].lookahead);}
    }
    result.masterLookahead=buses[0].lookahead;
    const auto total=std::uint64_t(result.sourceBudget)+result.insertBudget+result.insertLookahead+chain[0]+result.masterLookahead;
    if(total>limit)throw std::runtime_error("Total plugin latency exceeds limit");
    result.total=std::uint32_t(total);
    result.sourceDelays.reserve(sources.size());for(const auto latency:sources)result.sourceDelays.push_back(result.sourceBudget-latency);
    result.busDelays.resize(buses.size());result.limiterDelays.resize(buses.size());result.eqInputs.resize(buses.size());result.effectInputs.resize(buses.size());result.auxiliaryDelays.resize(buses.size());
    for(std::size_t bus=0;bus<buses.size();++bus){
        result.busDelays[bus]=bus?result.insertBudget-chain[bus]:result.insertBudget+result.insertLookahead;
        result.limiterDelays[bus]=bus?result.insertLookahead-buses[bus].lookahead:0;
        result.eqInputs[bus]=bus?result.sourceBudget+result.insertBudget:result.total-result.masterLookahead;
        auto upstream=result.sourceBudget+(bus?0:result.insertBudget+result.insertLookahead);
        auto &inputs=result.effectInputs[bus];inputs.reserve(buses[bus].effects.size());
        auto &auxiliary=result.auxiliaryDelays[bus];auxiliary.reserve(buses[bus].effects.size());
        for(const auto latency:buses[bus].effects){inputs.push_back(upstream);auxiliary.push_back(upstream-result.sourceBudget);upstream+=latency;}
    }
    return result;
}
}
