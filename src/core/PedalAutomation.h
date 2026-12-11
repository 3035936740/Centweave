// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <string_view>

namespace cw {
struct PedalAutomationTarget {
    std::string_view key;
    const char *label;
    unsigned controller;
};

inline constexpr std::array pianoPedals{
    PedalAutomationTarget{"pedal:sustain","Sustain pedal (CC64)",64},
    PedalAutomationTarget{"pedal:sostenuto","Sostenuto pedal (CC66)",66},
    PedalAutomationTarget{"pedal:soft","Soft pedal (CC67)",67},
};

inline const PedalAutomationTarget *pedalAutomationTarget(std::string_view key) {
    const auto found=std::ranges::find(pianoPedals,key,&PedalAutomationTarget::key);
    return found==pianoPedals.end()?nullptr:&*found;
}

}
