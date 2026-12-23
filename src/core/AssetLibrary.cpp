// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AssetLibrary.h"
#include "core/Sf2Catalog.h"
#include <fstream>
#include "core/InstrumentNames.h"
#include "core/Paths.h"
#include <algorithm>
#include <cctype>
namespace cw {
std::string assetKind(const std::filesystem::path &path) {
    auto ext = pathToUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".wav" || ext == ".flac" || ext == ".ogg" || ext == ".mp3" || ext == ".m4a" || ext == ".wv" || ext == ".aif" || ext == ".aiff")
        return "sampler";
    if (ext == ".sf2" || ext == ".sf3") // Both use the same SoundFont channel and preset model.
        return "sf2";
    return {};
}
bool isMidiFile(const std::filesystem::path &path) {
    auto extension = pathToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {return char(std::tolower(c));});
    return extension == ".mid" || extension == ".midi" || extension == ".midi2";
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
unsigned riffNumber(const char *bytes, unsigned count) {
    unsigned value=0;
    for(unsigned i=0;i<count;++i)value|=unsigned(static_cast<unsigned char>(bytes[i]))<<(8*i);
    return value;
}
}
std::vector<Sf2CatalogEntry> readSf2Catalog(const std::filesystem::path &path) {
    // Seek past sample data and read only the preset headers, excluding EOP.
    std::vector<Sf2CatalogEntry> catalog;
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    const auto size=std::streamoff(stream.tellg());
    stream.seekg(0);
    char riff[12];
    if(stream.read(riff,12) && std::string_view(riff,4)=="RIFF" && std::string_view(riff+8,4)=="sfbk" &&
       std::streamoff(riffNumber(riff+4,4))+8==size) {
        for(std::streamoff at=12;at+12<=size;) {
            char chunk[12];
            if(!stream.seekg(at).read(chunk,12))break;
            const auto length=riffNumber(chunk+4,4);
            if(length>size-at-8)break;
            at+=8+std::streamoff(length)+(length%2);
            if(length<12 || std::string_view(chunk,4)!="LIST" || std::string_view(chunk+8,4)!="pdta")continue;
            char table[8];
            if(!stream.read(table,8) || std::string_view(table,4)!="phdr")break;
            const auto bytes=riffNumber(table+4,4);
            if(bytes>length-12 || bytes%38 || bytes<76 || bytes/38>16385)break;
            for(unsigned n=1;n<bytes/38;++n) {
                char entry[38];
                if(!stream.read(entry,38)){catalog.clear();break;}
                const auto program=riffNumber(entry+20,2),bank=riffNumber(entry+22,2);
                if(program>127 || bank>16383)continue;
                std::string name(entry,std::find(entry,entry+20,'\0'));
                for(auto &c:name)if(static_cast<unsigned char>(c)<32 || static_cast<unsigned char>(c)>126)c='?';
                catalog.push_back({int(bank),int(program),std::move(name)});
            }
            break;
        }
        std::ranges::sort(catalog,{},[](const auto &preset){return std::pair{preset.bank,preset.program};});
    }
    return catalog;
}
namespace {
std::size_t setAsset(Document &next, const std::filesystem::path &file,
                     std::optional<std::size_t> replace) {
    auto kind = assetKind(file);
    if (kind.empty() || !std::filesystem::is_regular_file(file))
        throw std::invalid_argument("Select an existing audio or SF2/SF3 file");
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
    if(kind=="sf2"){
        // Prefer 0:0 when present. Drum kits and partial banks may start elsewhere.
        const auto catalog=readSf2Catalog(file);
        if(!catalog.empty()){
            channel.bank=catalog.front().bank;
            channel.preset=catalog.front().program;
        }
    }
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
        throw std::invalid_argument("Select an existing audio or SF2/SF3 file");
    auto next = document;
    for (const auto &file : files)
        setAsset(next, file, std::nullopt);
    validate(next);
    const auto index = next.channels.size() - 1;
    document = std::move(next);
    return index;
}
} // namespace cw
