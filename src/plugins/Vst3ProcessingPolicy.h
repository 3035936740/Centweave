// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <pluginterfaces/base/funknown.h>
namespace cw {
// Steinberg's AudioEffect base implements this state notification as a no-op
// returning kNotImplemented. This exception does not apply to setupProcessing,
// setActive or process: those operations must still report success.
inline bool vst3ProcessingNotificationAccepted(Steinberg::tresult result) noexcept {
    return result==Steinberg::kResultOk || result==Steinberg::kNotImplemented;
}
}
