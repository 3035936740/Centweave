// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>
namespace cw {
// A control-owner snapshot: disabled effect slots have zero latency. No SDK
// access or audio ownership is needed to calculate a replacement layout.
struct LatencyBus {
    std::vector<std::uint32_t> effects;
    std::uint32_t lookahead=0;
};
struct LatencyLayout {
    std::uint32_t sourceBudget=0,insertBudget=0,insertLookahead=0,masterLookahead=0,total=0;
    std::vector<std::uint32_t> sourceDelays,busDelays,limiterDelays,eqInputs;
    std::vector<std::vector<std::uint32_t>> effectInputs;
    // Delay from the pre-insert source-aligned tap to each effect input.
    std::vector<std::vector<std::uint32_t>> auxiliaryDelays;
};
class LatencyDelay;
class LatencyHistoryTap;
class LatencyHistoryWindow;
struct LatencyRetarget {LatencyDelay *delay=nullptr;std::uint32_t frames=0;};
struct LatencyHistoryRetarget {LatencyHistoryTap *tap=nullptr;const LatencyHistoryWindow *history=nullptr;std::uint32_t frames=0;};
// Processing-owner only. Caller prepares descriptors off RT. Switches taps,
// not SDK lifecycle, transport, automation or auxiliary-input metadata.
bool applyLatencyRetarget(std::span<const LatencyRetarget>,std::uint32_t fadeFrames=64) noexcept;
// Joint primary/auxiliary preflight; failure changes neither set of taps.
// Metadata, SDK lifecycle and transport still belong to the enclosing graph transaction.
bool applyLatencyRetarget(std::span<const LatencyRetarget>,std::span<const LatencyHistoryRetarget>,std::uint32_t fadeFrames=64) noexcept;
inline constexpr std::uint32_t primaryHistoryReserveFrames=2048;
inline constexpr std::uint64_t primaryHistoryByteBudget=128ull*1024*1024;
struct PrimaryLatencyHistory {
    std::uint64_t bytes=0;
    std::array<std::uint64_t,32> sourceBytes{};
    void replaceSource(std::size_t channel,std::uint64_t next) noexcept {
        bytes=bytes-sourceBytes[channel]+next;
        sourceBytes[channel]=next;
    }
};
std::uint32_t latencyHistoryCapacity(std::uint32_t delay,std::uint32_t reserve);
struct LatencyStoragePlan {
    std::vector<std::uint32_t> sourceCapacity,busCapacity,limiterCapacity;
    std::uint32_t inputCapacity=0,pathCount=0;
    std::uint64_t bytes=0;
};
// Preparation only. Validate the complete primary delay allocation first.
LatencyStoragePlan planLatencyStorage(const LatencyLayout &,std::span<const std::uint32_t> outputCounts,
    std::uint32_t reserveFrames,std::uint64_t byteBudget);
struct AuxiliaryHistoryStorage {std::uint32_t delayCapacity=0,historyFrames=0;std::uint64_t bytes=0;};
AuxiliaryHistoryStorage planAuxiliaryHistoryStorage(std::uint32_t delay,std::uint32_t reserve,
    std::uint32_t blockFrames,std::uint32_t sourceCount,std::uint64_t byteBudget);
// Preparation only; validates every prefix and total before audio allocation.
LatencyLayout planLatency(std::span<const std::uint32_t> sources,std::span<const LatencyBus> buses,
                          std::uint32_t minimumSourceBudget=0);
}
