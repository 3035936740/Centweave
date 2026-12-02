// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace cw::tempoTrace {
enum class Stage : std::size_t { Analysis, Preliminary, Prediction, Synthesis, Input, Output, Mix, BusMix, Count };
inline constexpr std::array stageNames{"analysis", "preliminary", "prediction", "synthesis", "input", "output", "mix", "busMix"};
static_assert(stageNames.size()==static_cast<std::size_t>(Stage::Count));

struct StageTimes {
    std::uint64_t nanoseconds=0;
    unsigned steps=0, lanes=0;
};
using Callback=std::array<StageTimes,stageNames.size()>;
struct PrimingTimes {
    StageTimes reset, history, preRoll;
};

// A probe binds one preallocated row on the audio callback thread.
inline thread_local Callback *callback=nullptr;
inline thread_local PrimingTimes *priming=nullptr;
inline thread_local unsigned lane=8;

struct VoiceScope {
    unsigned previous=lane;
    explicit VoiceScope(unsigned index) noexcept { lane=index<8?index:8; }
    ~VoiceScope() { lane=previous; }
};

class StageScope {
    using Clock=std::chrono::steady_clock;
    StageTimes *times_;
    Clock::time_point start_;
public:
    explicit StageScope(StageTimes *times) noexcept
        :times_(times),start_(times_?Clock::now():Clock::time_point{}) {}
    explicit StageScope(Stage stage) noexcept
        :StageScope(callback?&(*callback)[static_cast<std::size_t>(stage)]:nullptr) {}
    ~StageScope() { finish(); }
    void finish() noexcept {
        if(!times_)return;
        const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start_);
        times_->nanoseconds+=static_cast<std::uint64_t>(elapsed.count());
        ++times_->steps;
        times_->lanes|=1u<<lane;
        times_=nullptr;
    }
};
}
