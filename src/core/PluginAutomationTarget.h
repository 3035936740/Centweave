// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <charconv>
#include <optional>
#include <cstdint>
#include <string_view>
namespace cw {
inline std::optional<std::uint32_t> pluginAutomationId(std::string_view text) {
    if(!text.starts_with("plugin:"))return {};
    text.remove_prefix(7);if(text.empty() || (text.size()>1 && text.front()=='0'))return {};
    std::uint32_t value=0;auto result=std::from_chars(text.data(),text.data()+text.size(),value);
    if(result.ec!=std::errc{} || result.ptr!=text.data()+text.size() || value==UINT32_MAX)return {};
    return value;
}
}
