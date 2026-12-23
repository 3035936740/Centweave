// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>

namespace cw {
struct ScorePreviewSettings;
struct ScorePreviewRange;
inline constexpr int scoreMp4SampleRate = 48000;
void writeScoreMp4(const std::filesystem::path &output, const std::filesystem::path &audio,
                   const ScorePreviewSettings &, double contentSeconds, ScorePreviewRange,
                   const std::atomic<bool> &cancel, std::atomic<float> &progress, std::atomic<double> &position,
                   const std::function<std::span<const std::uint32_t>(double, bool)> &renderFrame);
}
