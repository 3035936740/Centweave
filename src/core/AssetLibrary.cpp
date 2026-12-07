// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AssetLibrary.h"
#include "core/InstrumentNames.h"
#include "core/Paths.h"
#include <algorithm>
#include <cctype>
namespace cw {
std::string assetKind(const std::filesystem::path &path) {
    auto ext = pathToUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".wav" || ext == ".flac" || ext == ".ogg" || ext == ".mp3" || ext == ".aif" || ext == ".aiff")
        return "sampler";
    if (ext == ".sf2")
        return "sf2";
    return {};
}
bool isMidiFile(const std::filesystem::path &path) {
    auto extension = pathToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {return char(std::tolower(c));});
    return extension == ".mid" || extension == ".midi";
}
std::string instrumentAssetName(const std::filesystem::path &file) {
    if (file.filename() == pathFromUtf8(Channel::defaultPianoAsset).filename()) return Channel::defaultPianoName;
    if (file.filename() == "MuseScore_General.sf2") return "MuseScore General";
    return pathToUtf8(file.stem());
}
std::vector<AssetEntry> listAssets(const std::filesystem::path &root) {
    std::vector<AssetEntry> entries;
    for (auto &item : std::filesystem::directory_iterator(root)) {
        std::error_code error;
        bool dir = item.is_directory(error);
        if (error)
            continue;
        if (dir || ((isMidiFile(item.path()) || !assetKind(item.path()).empty()) && item.is_regular_file(error)))
            entries.push_back({item.path(), dir});
    }
    std::sort(entries.begin(), entries.end(), [](auto &a, auto &b) {
        if (a.directory != b.directory)
            return a.directory;
        return pathToUtf8(a.path.filename()) < pathToUtf8(b.path.filename());
    });
    return entries;
}
namespace {
std::size_t setAsset(Document &next, const std::filesystem::path &file,
                     std::optional<std::size_t> replace) {
    auto kind = assetKind(file);
    if (kind.empty() || !std::filesystem::is_regular_file(file))
        throw std::invalid_argument("Select an existing audio or SF2 file");
    std::size_t index = replace ? *replace : next.channels.size();
    if (replace && index >= next.channels.size())
        throw std::invalid_argument("Instrument channel no longer exists");
    if (!replace) {
        if (next.channels.size() >= 32)
            throw std::invalid_argument("32-channel playback limit reached.");
        Channel channel;
        channel.id = newId();
        channel.mixer = int(index + 1);
        while (next.mixer.size() <= index + 1)
            next.mixer.push_back(MixerStrip{});
        next.channels.push_back(channel);
    }
    auto &channel = next.channels[index];
    channel.asset = pathToUtf8(std::filesystem::absolute(file));
    channel.kind = kind;
    if(kind!="sf2")channel.sf2Tone={};
    channel.recordedTakes.reset();
    channel.pluginState.clear();channel.pluginOutputRoutes.clear();channel.pluginOutputIds.clear();channel.vst3OutputIdentities.clear();
    if (replace) channel.name = pathToUtf8(file.stem());
    else {
        const auto existing = std::span<const Channel>(next.channels).first(index);
        channel.name = uniqueInstrumentName(existing, instrumentAssetName(file));
    }
    channel.bank = 0;
    channel.preset = 0;
    channel.sampler.startSeconds = 0;
    channel.sampler.endSeconds = 0;
    return index;
}
}
std::size_t assignAsset(Document &document, const std::filesystem::path &file,
                        std::optional<std::size_t> replace) {
    auto next = document;
    const auto index = setAsset(next, file, replace);
    validate(next);
    document = std::move(next);
    return index;
}
std::size_t appendAssets(Document &document, std::span<const std::filesystem::path> files) {
    if (files.empty())
        throw std::invalid_argument("Select an existing audio or SF2 file");
    auto next = document;
    for (const auto &file : files)
        setAsset(next, file, std::nullopt);
    validate(next);
    const auto index = next.channels.size() - 1;
    document = std::move(next);
    return index;
}
} // namespace cw
