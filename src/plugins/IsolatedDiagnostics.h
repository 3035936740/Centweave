// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace cw {
struct IsolatedStartupTiming {
    double launchMs=0,replyMs=0,pluginMs=0,workerSetupMs=0,clientMs=0,bridgeSetupMs=0;
    bool bridgePreallocated=false;
    double metadataMs=0,restoreMs=0,inputOriginMs=0;
};
struct IsolatedDiagnostics {
    std::uint64_t submitted=0,completed=0,pending=0,maxRoundTripNs=0,maxQueueNs=0;
    std::uint64_t failureClock=0,failureDue=0,failureQueued=0,failureRoundTripNs=0;
    std::uint32_t bridgeFrames=0,failure=0;
    bool failureLatched=false;
};
}
