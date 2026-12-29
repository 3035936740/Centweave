// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace cw {
class IInstrument;

enum class HostPitchMode { Resample, KeepTime };

// Host-owned gates exist even when there is no VST3 parameter for the CC.
constexpr bool hostPitchGate(unsigned cc) noexcept {
    return cc==64 || cc==66 || cc==120 || cc==121 || cc==123;
}

// Per-channel metadata in the host snapshot, never in the native chunk. Keep the
// user's native route (and any older trims) alongside it for exact opt-out.
struct HostPitchConfig {
    static constexpr unsigned maxRealtimeVoices=32, maxOfflineVoices=128;
    HostPitchMode mode=HostPitchMode::Resample;
    unsigned voices=8;
    // Measured pitch at an unbent key relative to A440/12-EDO, in cents.
    double centre=0;
    std::array<double,128> keyOffsets{};
    bool operator==(const HostPitchConfig &) const=default;
    bool valid() const noexcept {
        if((mode!=HostPitchMode::Resample && mode!=HostPitchMode::KeepTime) ||
           !voices || voices>maxRealtimeVoices || !(std::abs(centre)<=100))return false;
        for(double offset:keyOffsets)if(!(std::abs(offset)<=100))return false;
        return true;
    }
    const char *description() const noexcept {
        return mode==HostPitchMode::KeepTime ? "Host pitch · Preserve duration" : "Host pitch · Low latency";
    }
};

struct HostPitchStats {
    std::uint64_t starts=0,stolen=0,rejected=0,faults=0;
    unsigned capacity=0,peak=0;
};

// Sent back with the worker audio. Tokens are new for every attack, so
// a delayed reply cannot erase a later attack with the same project ID.
struct HostPitchVoices {
    std::uint64_t through=0;
    std::array<std::uint64_t,HostPitchConfig::maxOfflineVoices> held{};
    unsigned count=0;
};
void collectHostPitchVoices(const IInstrument &, HostPitchVoices &) noexcept;

struct HostPitchKey {
    double raw,base;
    HostPitchKey(double hz,const HostPitchConfig &config) {
        const int key=int(std::clamp(std::round(69+12*std::log2(hz/440.)),0.,127.));
        raw=440*std::exp2((key-69)/12.);
        base=raw*std::exp2((config.centre+config.keyOffsets[key])/1200.);
    }
};

// An empty option is a native instrument, with no extra processing or latency.
inline bool hasHostPitch(std::string_view state) noexcept {
    return state.starts_with("cwv-plugin-state:") && state.find("\"hostPitch\"")!=state.npos;
}
std::optional<HostPitchConfig> pluginHostPitch(const std::string &state);
std::string pluginStateWithHostPitch(const std::string &state,std::optional<HostPitchConfig> config);
std::optional<HostPitchConfig> activeHostPitch(const IInstrument &plugin) noexcept;
HostPitchStats hostPitchStats(const IInstrument &plugin) noexcept;
void prepareHostPitchOffline(IInstrument &plugin,unsigned count);
// Only for the disposable offline receiver used by the channel pitch test.
// The application thread owns construction on platforms without a worker.
bool setOfflineHostPitchCentre(IInstrument &plugin,double cents) noexcept;
using HostPitchFactory = std::function<std::unique_ptr<IInstrument>()>;
std::unique_ptr<IInstrument> makeHostPitchInstrument(double rate,const HostPitchConfig &config,
    HostPitchFactory create,const std::string &originalState={},const std::atomic<bool> *stop=nullptr);
} // namespace cw
