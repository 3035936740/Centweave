// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/Vst3ModulePath.h"
#include <optional>
namespace cw {
struct PluginModuleSignature {
    std::filesystem::path binary;std::uintmax_t size=0;std::filesystem::file_time_type time{};
    bool operator==(const PluginModuleSignature &)const=default;
};
// Same binary selection as the loader, including VST3 directory bundles.
// This is an invalidation signature, not a cryptographic content identity.
inline std::optional<PluginModuleSignature> pluginModuleSignature(const std::filesystem::path &path){
    std::error_code error;std::filesystem::path binary;
    try{binary=vst3ModuleBinary(path);}catch(const std::exception &){return {};}
    if(!std::filesystem::is_regular_file(binary,error) || error)return {};
    const auto size=std::filesystem::file_size(binary,error);if(error)return {};
    const auto time=std::filesystem::last_write_time(binary,error);if(error)return {};
    binary=std::filesystem::absolute(binary,error).lexically_normal();if(error)return {};
    return PluginModuleSignature{binary,size,time};
}
}
