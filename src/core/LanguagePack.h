// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Localization.h"
#include <filesystem>
#include <vector>

namespace cw {
struct LanguageFont {
    std::string file;
    int face = 0;
};

struct LanguagePack {
    std::string locale, title;
    bool bundled = false;
    std::vector<LanguageFont> fonts;
    std::shared_ptr<const TranslationTable> translations;
};

std::string normalizedLocale(std::string_view);
LanguagePack readLanguagePack(const std::filesystem::path &, std::string *validatedBytes = nullptr);
}
