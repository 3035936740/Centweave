// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include <cstdint>
namespace cw {
struct LatencyDeviceKey {
    std::string input,output,inputName,outputName;
    unsigned rate=48000,channels=1,requestedBuffer=256,actualBuffer=256,inputRate=48000,outputRate=48000;
    bool operator==(const LatencyDeviceKey &) const = default;
    bool matchesConfiguration(const LatencyDeviceKey &other) const noexcept {
        return input == other.input && output == other.output &&
               rate == other.rate && channels == other.channels &&
               requestedBuffer == other.requestedBuffer && actualBuffer == other.actualBuffer &&
               inputRate == other.inputRate && outputRate == other.outputRate;
    }
};
struct LatencyProfile {
    LatencyDeviceKey device;
    std::int64_t advanceFrames=0;
    bool measured=false,enabled=true;
};
using LatencyProfiles = std::vector<LatencyProfile>;
const LatencyProfile *findLatencyProfile(const LatencyProfiles &,const LatencyDeviceKey &) noexcept;
LatencyProfiles loadLatencyProfiles(const std::filesystem::path &);
void saveLatencyProfile(const std::filesystem::path &,LatencyProfiles &,LatencyProfile);
void setLatencyProfileEnabled(const std::filesystem::path &,LatencyProfiles &,const LatencyDeviceKey &,bool);
}
