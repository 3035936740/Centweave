// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include <array>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
namespace cw {
namespace {
void checkCancel(const std::atomic<bool> *cancel) {
    if (cancel && cancel->load(std::memory_order_relaxed))
        throw std::runtime_error("Resource collection cancelled; original project preserved");
}
void copyVerified(const std::filesystem::path &source, const std::filesystem::path &target,
                  const std::atomic<bool> *cancel) {
    std::ifstream input(source, std::ios::binary);
    std::ofstream output(target, std::ios::binary);
    if (!input || !output)
        throw std::runtime_error("Cannot open resource: " + pathToUtf8(source));
    std::array<char, 65536> buffer;
    while (input) {
        checkCancel(cancel);
        input.read(buffer.data(), buffer.size());
        output.write(buffer.data(), input.gcount());
        if (!output)
            throw std::runtime_error("Resource copy failed; check free disk space");
    }
    if (!input.eof())
        throw std::runtime_error("Resource read failed");
    output.close();
    if (!output)
        throw std::runtime_error("Resource flush failed");
    std::ifstream original(source, std::ios::binary), copied(target, std::ios::binary);
    std::array<char, 65536> second;
    while (original) {
        checkCancel(cancel);
        original.read(buffer.data(), buffer.size());
        copied.read(second.data(), second.size());
        if (original.gcount() != copied.gcount() ||
            !std::equal(buffer.begin(), buffer.begin() + original.gcount(), second.begin()))
            throw std::runtime_error("Resource verification failed or source changed during copy");
    }
    if (!original.eof() || !copied.eof())
        throw std::runtime_error("Resource verification read failed");
}
} // namespace
std::filesystem::path collectProject(const Document &document, const std::filesystem::path &folder,
                                     const std::filesystem::path &resourceBase,
                                     const std::atomic<bool> *cancel) {
    validate(document);
    checkCancel(cancel);
    const auto destination = std::filesystem::absolute(folder).lexically_normal();
    if (destination.filename().empty() || std::filesystem::exists(destination) ||
        !std::filesystem::is_directory(destination.parent_path()))
        throw std::runtime_error("Choose a new resource folder in an existing directory");
    const auto staging = destination.parent_path() / (".centweave-collect-" + newId());
    if (!std::filesystem::create_directory(staging))
        throw std::runtime_error("Cannot create resource staging folder");
    struct Cleanup {
        std::filesystem::path owned, parent;
        bool committed = false;
        ~Cleanup() {
            // Only the newly created sibling staging directory belongs to this operation.
            if (!committed && owned.is_absolute() && owned.parent_path() == parent &&
                pathToUtf8(owned.filename()).starts_with(".centweave-collect-")) {
                std::error_code error;
                std::filesystem::remove_all(owned, error);
            }
        }
    } cleanup{staging, destination.parent_path()};
    std::filesystem::create_directory(staging / "project-assets");
    Document portable = document;
    std::map<std::filesystem::path, std::string> copied;
    nlohmann::json resources = nlohmann::json::array(), plugins = nlohmann::json::array();
    auto absolute = [&](const std::string &reference) {
        auto p = pathFromUtf8(reference);
        return std::filesystem::absolute(p.is_relative() ? resourceBase / p : p).lexically_normal();
    };
    for (auto &channel : portable.channels) {
        checkCancel(cancel);
        if (channel.kind == "sampler" || channel.kind == "sf2") {
            const auto source = absolute(channel.asset);
            if (!std::filesystem::is_regular_file(source))
                throw std::runtime_error("Missing resource for " + channel.name + ": " +
                                         pathToUtf8(source));
            const auto canonical = std::filesystem::canonical(source);
            auto found = copied.find(canonical);
            if (found != copied.end()) {
                channel.asset = found->second;
                continue;
            }
            const auto relative =
                std::filesystem::path("project-assets") /
                (std::to_string(copied.size() + 1) + "-" + pathToUtf8(source.filename()));
            copyVerified(source, staging / relative, cancel);
            channel.asset = pathToUtf8(relative);
            copied.emplace(canonical, channel.asset);
            resources.push_back({{"file", channel.asset},
                                 {"source", pathToUtf8(source)},
                                 {"bytes", std::filesystem::file_size(staging / relative)}});
        } else if (!channel.asset.empty()) {
            channel.asset = pathToUtf8(absolute(channel.asset));
            plugins.push_back(channel.asset);
        }
    }
    for (auto &strip : portable.mixer)
        for (auto &effect : strip.effects) {
            effect.asset = pathToUtf8(absolute(effect.asset));
            plugins.push_back(effect.asset);
        }
    auto cc0 = resourceBase / "resources/soundfonts/CC0-1.0.txt";
    if (std::filesystem::is_regular_file(cc0))
        copyVerified(cc0, staging / "CC0-1.0.txt", cancel);
    nlohmann::json manifest = {
        {"resources", resources},
        {"externalPlugins", plugins},
        {"notes",
         "Only samples and SoundFonts are collected. Plugins must be installed separately. User "
         "assets retain their original licenses; collection grants no redistribution rights."}};
    std::ofstream metadata(staging / "resources.json", std::ios::binary);
    metadata << manifest.dump(2);
    metadata.close();
    if (!metadata)
        throw std::runtime_error("Cannot write resource manifest");
    saveProject(portable, staging / "Project.cwv");
    auto loaded = loadProject(staging / "Project.cwv");
    for (auto &channel : loaded.channels)
        if ((channel.kind == "sf2" || channel.kind == "sampler") &&
            !std::filesystem::is_regular_file(pathFromUtf8(channel.asset)))
            throw std::runtime_error("Collected project resource validation failed");
    checkCancel(cancel);
    if (std::filesystem::exists(destination))
        throw std::runtime_error("Destination already exists");
    std::filesystem::rename(staging, destination);
    cleanup.committed = true;
    return destination / "Project.cwv";
}
} // namespace cw
