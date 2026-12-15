// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/ReleaseCheck.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "platform/Process.h"
#include <array>
#include <charconv>
#include <compare>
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
// A letter advances the release itself. Each release has its own preview stages.
struct Version {
    enum class Stage { Snapshot, Alpha, Beta, Rc, Stable };
    std::array<unsigned,3> number{};
    unsigned letter = 0;
    Stage stage = Stage::Stable;
    unsigned sequence = 0;
    auto operator<=>(const Version &) const = default;
};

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
    Version parts;
    for (std::size_t i = 0; i < parts.number.size(); ++i) {
        if (i) {
            if (!text.starts_with('.')) return {};
            text.remove_prefix(1);
        }
        if (!read(parts.number[i])) return {};
    }
    if (text.empty()) return parts;
    // Read complete names so alpha and beta cannot be mistaken for a and b.
    const auto word = [&]() {
        const auto count = text.find_first_not_of("abcdefghijklmnopqrstuvwxyz");
        auto name = text.substr(0,count);
        text.remove_prefix(name.size());
        return name;
    };
    auto name = word();
    if (name.size() == 1) {
        parts.letter = unsigned(name.front() - 'a') + 1;
        if (text.empty()) return parts;
        name = {};
    }
    if (name.empty()) {
        if (!text.starts_with('-')) return {};
        text.remove_prefix(1);
        name = word();
    }
    if (name == "snapshot") parts.stage = Version::Stage::Snapshot;
    else if (name == "alpha") parts.stage = Version::Stage::Alpha;
    else if (name == "beta") parts.stage = Version::Stage::Beta;
    else if (name == "rc") parts.stage = Version::Stage::Rc;
    else return {};
    if (text.empty()) return parts;
    if (text.starts_with('.')) text.remove_prefix(1);
    if (!read(parts.sequence) || !text.empty()) return {};
    return parts;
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
