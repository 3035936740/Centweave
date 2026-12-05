// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <string_view>
namespace cw {
using TranslationTable = std::map<std::string, std::string, std::less<>>;

class Language {
  public:
    enum Builtin {Chinese, English};
    Language(Builtin builtin) : builtin_(builtin) {}
    explicit Language(std::shared_ptr<const TranslationTable> translations) : translations_(std::move(translations)) {}
    bool operator==(const Language &) const = default;
    const TranslationTable *external() const {return translations_.get();}
  private:
    Builtin builtin_ = English;
    std::shared_ptr<const TranslationTable> translations_;
};

const char *localized(const char *english, const Language &);
inline std::string bilingualLabel(std::string_view english, std::string_view translated) {
    std::string label(translated);
    if(translated != english)label.append(" · ").append(english);
    return label;
}
} // namespace cw
