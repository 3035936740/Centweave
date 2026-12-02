// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
namespace cw::probe {
struct Allocations {
    std::atomic<std::uint64_t> allocations{0},deallocations{0},bytes{0};
    // Diagnostics only: fail exactly this zero-based allocation attempt on
    // threads entered into this probe. Disabled for ordinary RT counters.
    std::atomic<std::uint64_t> failAt{UINT64_MAX};
};
void enter(Allocations *) noexcept;
void leave() noexcept;
}
