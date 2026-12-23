// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string_view>

namespace cw {
inline constexpr std::string_view factoryPluginPlatform=CW_FACTORY_PLUGIN_PLATFORM;
inline const auto factoryPluginDirectory=std::filesystem::path("resources/preset-plugins")/factoryPluginPlatform;
struct FactoryPlugin {
    const char *name, *file;
    bool effect;
};
inline constexpr FactoryPlugin factoryPlugins[]{
    {"Chiptune Synth", "ChiptuneSynth.clap", false},
    {"PlainOldSynth", "PlainOldSynth.clap", false},
    {"Oiko Wow", "Oiko Wow.clap", true},
    {"Oiko Weft", "Oiko Weft.vst3", true}
};
inline const FactoryPlugin *factoryPluginAt(const std::filesystem::path &path, const std::filesystem::path &base) {
    if(factoryPluginPlatform.empty() || path.empty() || path.parent_path()!=base/factoryPluginDirectory)return nullptr;
    for(const auto &plugin:factoryPlugins)if(path.filename()==plugin.file)return &plugin;
    return nullptr;
}
} // namespace cw
