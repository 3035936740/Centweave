// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <string_view>

namespace cw {
// Recognize both keyboard input and the multiplication sign used on link labels.
inline std::string_view ratioProductSign(std::string_view text) {
    for(auto i=text.find_first_of("*×＊");i!=text.npos;i=text.find_first_of("*×＊",i+1)) {
        const auto tail=text.substr(i);
        if(tail.starts_with('*'))return tail.substr(0,1);
        if(tail.starts_with("×"))return tail.substr(0,2);
        if(tail.starts_with("＊"))return tail.substr(0,3);
    }
    return {};
}
} // namespace cw
