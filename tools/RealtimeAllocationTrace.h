// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
namespace cw::probe {
struct Allocations {std::atomic<std::uint64_t> allocations{0},deallocations{0},bytes{0};};
void enter(Allocations *) noexcept;
void leave() noexcept;
}
