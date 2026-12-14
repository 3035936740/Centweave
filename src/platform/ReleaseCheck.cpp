// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/ReleaseCheck.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "platform/Process.h"
#include <array>
#include <charconv>
#include <fstream>
#include <utility>
#include <iterator>
#include <optional>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace cw {
namespace {
using Version = std::array<unsigned, 5>;

std::optional<Version> parseVersion(std::string_view text) {
    if (text.starts_with('v') || text.starts_with('V')) text.remove_prefix(1);
    text = text.substr(0,text.find('+'));
    const auto read = [&](unsigned &part) {
        if (text.empty()) return false;
        const auto [end,error] = std::from_chars(text.data(),text.data()+text.size(),part);
        if (error != std::errc{}) return false;
        text.remove_prefix(std::size_t(end-text.data()));
        return true;
    };
    Version parts{0,0,0,4,0};
    for (std::size_t i = 0; i < 3; ++i) {
        if (i) {
            if (!text.starts_with('.')) return {};
            text.remove_prefix(1);
        }
        if (!read(parts[i])) return {};
    }
    if (text.empty()) return parts;
    if (text.starts_with('-')) text.remove_prefix(1);
    constexpr std::array<std::pair<std::string_view,unsigned>,6> kinds{{
        {"alpha",0}, {"beta",1}, {"rc",3}, {"a",0}, {"b",1}, {"c",2}
    }};
    for (const auto &[name,stage] : kinds) {
        if (!text.starts_with(name)) continue;
        parts[3] = stage;
        text.remove_prefix(name.size());
        if (text.empty()) return parts;
        if (text.starts_with('.')) text.remove_prefix(1);
        if (read(parts[4]) && text.empty()) return parts;
        break;
    }
    return {};
}

std::filesystem::path releaseCurl() {
#ifdef _WIN32
    std::array<wchar_t, MAX_PATH> directory{};
    const auto length = GetSystemDirectoryW(directory.data(),UINT(directory.size()));
    if (length == 0 || length >= directory.size()) return {};
    return std::filesystem::path(directory.data()) / "curl.exe";
#else
    return findExecutable("curl");
#endif
}
}

ReleaseCheck compareReleaseVersions(std::string_view releasesJson, std::string_view installed) {
    using Status = ReleaseCheck::Status;
    const auto current = parseVersion(installed);
    const auto releases = nlohmann::json::parse(releasesJson,nullptr,false);
    if (!current || !releases.is_array()) return {};

    bool hasPublished = false;
    std::optional<Version> latest;
    std::string label;
    for (const auto &release : releases) {
        if (!release.is_object()) continue;
        const auto draft = release.find("draft");
        if (draft != release.end() && (!draft->is_boolean() || draft->get<bool>())) continue;
        hasPublished = true;
        // Existing Centweave releases can use the generic tag "release".
        for (const auto *key : {"tag_name", "name"}) {
            const auto entry = release.find(key);
            if (entry == release.end() || !entry->is_string()) continue;
            const auto &text = entry->get_ref<const std::string &>();
            const auto version = parseVersion(text);
            if (!version) continue;
            if (!latest || *version > *latest) {
                latest = version;
                label = text;
            }
            break;
        }
    }
    if (!latest) return {hasPublished ? Status::UnknownVersion : Status::NoRelease,{}};
    return {*latest > *current ? Status::Available : Status::Current,std::move(label)};
}

ReleaseCheck checkReleaseUpdate(std::string_view installed) {
    try {
        const auto curl = releaseCurl();
        if (curl.empty() || !std::filesystem::is_regular_file(curl)) return {};
        const auto directory = std::filesystem::temp_directory_path() / ("centweave-release-" + newId());
        if (!std::filesystem::create_directory(directory)) return {};
        struct Cleanup {
            std::filesystem::path directory;
            ~Cleanup() {
                std::error_code ec;
                std::filesystem::remove(directory / "releases.json",ec);
                std::filesystem::remove(directory,ec);
            }
        } cleanup{directory};
        const auto response = directory / "releases.json";
        const auto result = runProcess(curl,{"--disable","--silent","--fail","--proto","=https",
            "--max-time","8","--max-filesize","4194304","--header","Accept: application/vnd.github+json",
            "--user-agent","Centweave/" + std::string(installed),"--output",pathToUtf8(response),
            "https://api.github.com/repos/3035936740/Centweave/releases?per_page=30"},10000);
        if (!result.started || result.exitCode != 0 || std::filesystem::file_size(response) > 4194304) return {};
        std::ifstream file(response,std::ios::binary);
        std::string json((std::istreambuf_iterator<char>(file)),{});
        return compareReleaseVersions(json,installed);
    } catch (const std::exception &) {
        return {};
    }
}
}
