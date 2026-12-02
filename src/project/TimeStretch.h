// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
namespace cw {
// Blocking worker-only operation. Reads/writes bounded chunks, preserves rate,
// channel count and pitch; commits a new float WAV only after successful close.
void timeStretchFile(const std::filesystem::path &input,const std::filesystem::path &output,
                     std::uint64_t outputFrames,const std::atomic<bool> *cancel=nullptr,
                     std::atomic<float> *progress=nullptr);
}
