// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <pluginterfaces/base/funknown.h>
#include <stdexcept>
namespace cw {
inline void checkVst3ComponentStateSync(Steinberg::tresult result) {
    if (result == Steinberg::kResultOk || result == Steinberg::kNotImplemented) return;
    throw std::runtime_error("VST3 controller/component state synchronization failed");
}

inline void checkVst3ControllerSave(Steinberg::tresult result, bool hasBytes) {
    if (result == Steinberg::kResultOk) return;
    if (result == Steinberg::kNotImplemented && !hasBytes) return;
    throw std::runtime_error("VST3 controller state save failed");
}
}
