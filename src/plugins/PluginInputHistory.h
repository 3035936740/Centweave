// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginInputContinuation.h"
namespace cw {
struct PluginInputHistoryRestore {
    PreparedPluginProgram preset;
    std::vector<std::uint8_t> accepted;
    std::size_t skipped=0;
};
// Control owner, audio stopped. Reconstruct a note-free state from the original
// input baseline. Unavailable declared CC/Programs are retained as rejected
// indices; transport/DSP/metadata errors are fatal, never silently skipped.
PluginInputHistoryRestore restorePluginInputHistory(const std::filesystem::path &,double,int,const std::string &,
    std::span<const PluginPresetControl>,const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512,std::stop_token stop={});
// Control owner only. Preserve every previously accepted command; prepare new
// device suffix commands and retain unavailable suffix messages as non-replay receipts.
PluginInputContinuation appendPluginInputDeviceHistory(const PluginInputContinuation &,std::span<const PluginInputDeviceControl>,
    const std::filesystem::path &,double,int,const std::filesystem::path &worker={},std::uint32_t bridgeFrames=512);
}
