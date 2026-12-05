// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/LanguagePack.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace cw {
namespace {
constexpr bool letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
constexpr bool digit(char c) {return c >= '0' && c <= '9';}
constexpr char lower(char c) {return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c;}

bool packText(std::string_view s, std::size_t maximum, bool multiline = false) {
    return !s.empty() && s.size() <= maximum && std::ranges::none_of(s, [multiline](unsigned char c) {
        return c < 32 && (!multiline || (c != '\n' && c != '\r' && c != '\t'));
    });
}

std::vector<std::string_view> percentTokens(std::string_view s) {
    std::vector<std::string_view> result;
    for (std::size_t i = 0; (i = s.find('%', i)) != s.npos;) {
        auto end = i + 1;
        while (end < s.size() && std::string_view("0123456789-+ #0.'$*hljztLIw").find(s[end]) != s.npos) ++end;
        if (end < s.size() && std::string_view("diuoxXaAeEfFgGcCsSpn%").find(s[end]) != s.npos) ++end;
        else end = i + 1;
        result.push_back(s.substr(i, end - i));
        i = end;
    }
    return result;
}

bool fontFilename(std::string_view name) {
    if (!packText(name, 128) || name.front() == '.' || name.find("..") != name.npos) return false;
    for (char c : name)
        if (!(letter(c) || digit(c) || c == ' ' || c == '.' || c == '-' || c == '_')) return false;
    std::string extension(name.substr(name.find_last_of('.') == name.npos ? name.size() : name.find_last_of('.')));
    std::ranges::transform(extension, extension.begin(), lower);
    return extension == ".ttf" || extension == ".otf" || extension == ".ttc" || extension == ".otc";
}
}

std::string normalizedLocale(std::string_view input) {
    if (input.empty() || input.size() > 63) return {};
    std::string result;
    bool first = true;
    std::size_t length = 0;
    for (char c : input) {
        if (c == '-' || c == '_') {
            if (!length || (first && length < 2)) return {};
            first = false;
            result += '-';
            length = 0;
        } else {
            if (++length > 8 || (!letter(c) && (first || !digit(c)))) return {};
            result += lower(c);
        }
    }
    return !length || (first && length < 2) ? std::string{} : result;
}

LanguagePack readLanguagePack(const std::filesystem::path &path, std::string *validatedBytes) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto size = stream.tellg();
    if (size <= 0 || size > 2 * 1024 * 1024) throw std::runtime_error("Cannot read language pack (2 MiB limit).");
    std::string bytes(std::size_t(size), '\0');
    stream.seekg(0);
    if (!stream.read(bytes.data(), std::streamsize(bytes.size()))) throw std::runtime_error("Cannot read language pack (2 MiB limit).");
    try {
        const auto json = nlohmann::json::parse(bytes);
        const auto &version = json.at("formatVersion");
        if (!version.is_number_integer() || version != 1)
            throw std::runtime_error("Unsupported language pack format.");
        LanguagePack pack;
        pack.locale = normalizedLocale(json.at("locale").get<std::string>());
        pack.title = json.at("title").get<std::string>();
        if (pack.locale.empty() || pack.locale == "auto" || pack.locale == "en" || pack.locale == "zh" ||
            !packText(pack.title, 128))
            throw std::runtime_error("Invalid or reserved language pack locale or title.");
        if (const auto it = json.find("font"); it != json.end()) {
            if (!it->is_array() || it->size() > 12) throw std::runtime_error("Invalid language pack font list.");
            for (const auto &entry : *it) {
                LanguageFont font;
                if (entry.is_string()) font.file = entry.get<std::string>();
                else {
                    font.file = entry.at("file").get<std::string>();
                    if (const auto face = entry.find("face"); face != entry.end()) {
                        if (!face->is_number_integer() || *face < 0 || *face > 255)
                            throw std::runtime_error("Invalid language pack font list.");
                        font.face = face->get<int>();
                    }
                }
                if (!fontFilename(font.file)) throw std::runtime_error("Invalid language pack font list.");
                pack.fonts.push_back(std::move(font));
            }
        }
        const auto &entries = json.at("translations");
        if (!entries.is_object() || entries.size() > 12000)
            throw std::runtime_error("Invalid language pack translations.");
        auto dictionary = std::make_shared<TranslationTable>();
        for (const auto &[key, value] : entries.items()) {
            const auto &text = value.get_ref<const std::string &>();
            if (!packText(key, 4096, true) || (!text.empty() && !packText(text, 8192, true)))
                throw std::runtime_error("Invalid language pack translations.");
            if (text.empty()) continue;
            if (percentTokens(key) != percentTokens(text))
                throw std::runtime_error("Language pack changes format placeholders: " + key);
            dictionary->emplace(key, text);
        }
        pack.translations = std::move(dictionary);
        if (validatedBytes) *validatedBytes = std::move(bytes);
        return pack;
    } catch (const nlohmann::json::exception &) {
        throw std::runtime_error("Invalid language pack JSON.");
    }
}
}
