// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string>
#include <cstdint>
namespace cw {
struct LatencyDeviceKey {
    std::string input,output,inputName,outputName;
    unsigned rate=48000,channels=1,requestedBuffer=256,actualBuffer=256,inputRate=48000,outputRate=48000;
    bool operator==(const LatencyDeviceKey &) const = default;
};
struct LatencyProfile {
    LatencyDeviceKey device;
    std::int64_t advanceFrames=0;
    bool measured=false,enabled=true;
};
LatencyProfile loadLatencyProfile(const std::filesystem::path &);
void saveLatencyProfile(const std::filesystem::path &,const LatencyProfile &);
}
