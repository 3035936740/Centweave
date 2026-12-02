// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PluginProgramPreparation.h"
#include <functional>
#include <memory>
namespace cw {
// Control owner only. Caches owned preset data, never live SDK/DSP instances.
// Scope to one playback source generation; source/plugin reload discards it.
class PluginProgramPresetCache {
    struct Impl;std::unique_ptr<Impl> impl_;
public:
    explicit PluginProgramPresetCache(std::size_t payloadBytes=64*1024*1024,std::size_t entries=64);
    ~PluginProgramPresetCache();
    // A preserved receiver may supply a snapshot for subsequent cold refills.
    // Keep these entries separate from ordinary preset-only preparation.
    std::shared_ptr<const PreparedPluginProgram> get(const PluginProgramPreparation &,std::stop_token={},
        const std::function<PreparedPluginProgram()> &preparePreserved={});
    void clear();
    std::uint64_t hits()const;
    std::uint64_t preparations()const;
    std::size_t payloadBytes()const;
};
} // namespace cw
