// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include <memory>
#include <string>
#include <vector>
namespace cw {
struct MidiDevice {
    unsigned id;
    std::string name;
};
class WinMidiInput {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    static std::vector<MidiDevice> devices();
    explicit WinMidiInput(unsigned id);
    ~WinMidiInput();
    std::optional<std::uint32_t> pop();
    std::optional<MidiStampedMessage> popStamped();
    bool takeFailure();
};
} // namespace cw
