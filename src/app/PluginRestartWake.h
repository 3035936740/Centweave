// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginRenderPipeline.h"
#include <SDL3/SDL.h>
#include <atomic>
#include <chrono>
#include <thread>

namespace cw {
// Let the control owner poll between completed frames while a plugin settles.
class PluginRestartFrameSchedule {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto frameInterval = std::chrono::milliseconds(16);

    explicit PluginRestartFrameSchedule(Clock::time_point now) noexcept : deadline_(now) {}

    bool defer(Clock::time_point now, bool needsService, bool needsUi) noexcept {
        if (!needsService || needsUi || now >= deadline_) return false;
        deferred_ = true;
        return true;
    }

    void frameCompleted(Clock::time_point now) noexcept {
        deadline_ = now + frameInterval;
        deferred_ = false;
    }

    bool overdue(Clock::time_point now) const noexcept {return deferred_ && now >= deadline_;}

    double waitLimit(Clock::time_point now, double seconds) const noexcept {
        if (deferred_) {
            const auto untilFrame = std::chrono::duration<double>(deadline_ - now).count();
            if (untilFrame < seconds) return untilFrame;
        }
        return seconds;
    }

private:
    Clock::time_point deadline_;
    bool deferred_ = false;
};

// Own this on the SDL thread and keep it alive until the plugin owners stop.
class PluginRestartWake {
public:
    PluginRestartWake() : type_(SDL_RegisterEvents(1)) {
        if (type_) {
            state_.store(State::Idle, std::memory_order_release);
            relay_ = std::thread(deliver, type_);
            setPluginRestartWakeup(signal);
        }
    }
    ~PluginRestartWake() {
        if (type_) {
            setPluginRestartWakeup(nullptr);
            state_.store(State::Stopped, std::memory_order_release);
            state_.notify_one();
            relay_.join();
        }
    }
    PluginRestartWake(const PluginRestartWake &) = delete;
    PluginRestartWake &operator=(const PluginRestartWake &) = delete;

    Uint32 type() const noexcept { return type_; }

private:
    enum class State : unsigned { Idle, Pending, Stopped };

    static void signal() noexcept {
        auto idle = State::Idle;
        if (state_.compare_exchange_strong(idle, State::Pending, std::memory_order_release, std::memory_order_relaxed))
            state_.notify_one();
    }

    static void deliver(Uint32 type) noexcept {
        for (;;) {
            state_.wait(State::Idle, std::memory_order_acquire);
            auto pending = State::Pending;
            if (!state_.compare_exchange_strong(pending, State::Idle, std::memory_order_acquire, std::memory_order_relaxed))
                return;
            SDL_Event event{};
            event.type = type;
            SDL_PushEvent(&event);
        }
    }

    Uint32 type_;
    std::thread relay_;
    inline static std::atomic<State> state_{State::Stopped};
};
}
