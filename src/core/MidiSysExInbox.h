// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiSysEx.h"
#include <filesystem>
#include <stdexcept>
#include <vector>
namespace cw {
// GUI-owned capture inbox, separate from the musical document until timestamped
// recording/replay is implemented. Export preserves raw bytes, not timing.
class MidiSysExInbox {
    std::vector<MidiSysExMessage> messages_;
    static void validate(const MidiSysExMessage &m){
        if(m.size>m.maximumBytes || !validMidiSysExData({m.bytes.data(),m.size}))
            throw std::invalid_argument("Invalid complete SysEx message");
    }
public:
    static constexpr unsigned maximumMessages=64;
    bool accept(const MidiSysExMessage &message){
        validate(message);
        if(messages_.size()==maximumMessages)return false;
        messages_.push_back(message);return true;
    }
    const auto &messages() const noexcept {return messages_;}
    void clear() noexcept {messages_.clear();}
    void save(const std::filesystem::path &path) const;
};
} // namespace cw
