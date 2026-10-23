// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <string_view>
namespace cw {
enum class Language { Chinese, English };
const char *localized(const char *english, Language);
} // namespace cw
