// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BuiltinEffectAutomation.h"
#include "core/EqAutomationTarget.h"
#include <atomic>
#include <memory>
namespace cw {
class BusEffects {
    friend class AudioEngine;
    friend struct PlaybackCursorEngineTestAccess;
    static std::uint32_t plannedLatency(double rate,const MixerStrip &,std::uint32_t automation);
    void releasePrepared() noexcept;
    struct Spatial;
    std::unique_ptr<Spatial> spatial_;
    MixerStrip lastSettings_;
    std::uint32_t preparedAutomation_ = 0, builtinAutomationMask_ = 0;
    BuiltinEffectValues builtinAutomation_{};
    double builtinValue(BuiltinEffectParameter parameter, double fallback) const noexcept {
        return (builtinAutomationMask_ & builtinEffectBit(parameter)) ?
            builtinAutomation_[std::size_t(parameter)] : fallback;
    }
    std::atomic<float> limiterReduction_{0};
    struct Band {
        std::atomic<double> frequency{1000}, gain{0}, q{.707};
        double oldFrequency = -1, oldGain = -100, oldQ = -1;
        std::array<double,3> automation{};unsigned automationMask=0;
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        std::array<double, 2> z1{}, z2{};
        std::array<double,5> target{}, step{};
        int smoothingLeft = 0;
    };
    std::array<Band, maxEqBands> bands_;
    std::atomic<unsigned> eqBandCount_{defaultEqBands};
    std::vector<float> delayBuffer_;
    std::size_t delayWrite_ = 0, delayHistory_ = 0;
    std::atomic<bool> delayEnabled_{false};
    std::atomic<double> delayMs_{375}, delayFeedback_{.3}, delayMix_{.2};
    double sampleRate_ = 48000, envelope_ = 0;
    std::atomic<bool> eq_{false}, comp_{false};
    // Render owner only. A bypass transition discards filter history once.
    bool eqHistoryActive_ = false, eqAutomationActive_ = false;
    void clearEqHistory() noexcept;
    bool beginEq() noexcept {
        if (eq_.load(std::memory_order_relaxed)) return true;
        if (eqHistoryActive_) clearEqHistory();
        return false;
    }
    void processEnabledEq(float *stereo, int frames);
    std::atomic<double> threshold_{-18}, ratio_{4}, attack_{10}, release_{150};
    std::atomic<int> sidechain_{-1};
    std::atomic<float> reduction_{0};

  public:
    BusEffects();
    ~BusEffects();
    void prepare(double sr,const MixerStrip &initial={},std::uint32_t preparedAutomation=0);
    void setBuiltinAutomation(BuiltinEffectParameter parameter,double value) noexcept;
    void clearBuiltinAutomation() noexcept {builtinAutomationMask_=0;}
    void reset(); // Device stopped; recreates optional DSP to clear every upstream buffer.
    using EqReadFlags = std::array<std::atomic<bool>, maxEqBands * 3>;
    void update(const MixerStrip &, const EqReadFlags *eqReads = nullptr);
    bool setEqAutomation(std::size_t band,EqParameter parameter,double value) noexcept;
    bool setEqManualParameter(std::size_t band,EqParameter parameter,double value) noexcept;
    void clearEqAutomation() noexcept {
        if (!eqAutomationActive_) return;
        for (auto &band : bands_) band.automationMask = 0;
        eqAutomationActive_ = false;
    }
    void eq(float *stereo, int frames);
    void delay(float *stereo, int frames);
    void processCompression(float *stereo, int frames, const float *detector);
    void reverb(float *,int);
    void limit(float *,int);
    std::uint32_t latencyFrames() const;
    bool hasPreparedReverb() const noexcept; // Stable until stopped prepare/reset.
    bool hasPreparedLimiter() const noexcept; // Bypass keeps its configured PDC.
    bool canUpdateLimiterLookahead(double ms) const noexcept;
    double activeLimiterLookaheadMs() const noexcept;
    void reclaimLimiterUpdates(); // GUI owner; never destroys DSP on audio.
    float limiterReduction() const {return limiterReduction_.load(std::memory_order_relaxed);}
    int sidechain() const {
        return sidechain_.load(std::memory_order_relaxed);
    }
    float reduction() const {
        return reduction_.load(std::memory_order_relaxed);
    }
};
} // namespace cw
