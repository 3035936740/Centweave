// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/MidiSysExData.h"
#include <algorithm>
namespace cw {
inline std::size_t remainingProjectSysExBytes(const Document &d){
    std::size_t left=maxProjectSysExBytes;
    for(const auto &p:d.patterns)for(const auto &e:p.midiSysEx){
        if(e.bytes.size()>left)throw std::invalid_argument("Project SysEx byte limit exceeded");left-=e.bytes.size();
    }return left;
}
bool hasScheduledSysEx(const Document &);
} // namespace cw
