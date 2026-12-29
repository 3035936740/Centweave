// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/ScalaExport.h"
#include "core/ExternalTuning.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
namespace cw {
namespace {
std::string tuningFileExtension(const std::filesystem::path &path) {
    auto extension=pathToUtf8(path.extension());
    for(auto &ch:extension)if(ch>='A' && ch<='Z')ch+=('a'-'A');
    return extension;
}
}
PatternPitchGrid &AppShell::patternPitchGrid(const std::string &patternId) {
    const auto pattern = std::ranges::find(document_.patterns, patternId, &Pattern::id);
    if (pattern == document_.patterns.end() || !pattern->pitchGrid)
        throw std::runtime_error("Pattern pitch grid is unavailable.");
    return *pattern->pitchGrid;
}
void AppShell::exportTuningFile(const std::filesystem::path &path, const std::string &patternId) {
    const bool mapping=tuningFileExtension(path)==".kbm";
    const auto *grid = patternId.empty() ? nullptr : &patternPitchGrid(patternId);
    const auto &scale=grid?grid->scale:document_.tuning;
    if(mapping && !scale.keyboardMapping)throw std::runtime_error("No keyboard mapping to export");
    const auto text = mapping ? serializeKeyboardMapping(*scale.keyboardMapping)
                              : grid ? serializeScala(grid->scale, grid->edo) : serializeScala(document_);
    writeScalaFile(path, text);
}
void AppShell::writeScalaFile(const std::filesystem::path &path, const std::string &text) {
    if(std::filesystem::exists(path)) throw std::runtime_error("Output exists; choose a new filename");
    auto temporary=path;temporary+=std::string(".")+newId()+".tmp";
    struct Cleanup { std::filesystem::path p;~Cleanup(){std::error_code ec;std::filesystem::remove(p,ec);} } cleanup{temporary};
    std::ofstream file(temporary,std::ios::binary);file.write(text.data(),std::streamsize(text.size()));file.close();
    if(!file) throw std::runtime_error("Cannot write Scala file");
    std::filesystem::rename(temporary,path);
}
std::string AppShell::readScalaFile(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 1024 * 1024)
        throw std::runtime_error("Tuning file exceeds 1 MiB");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read tuning file");
    return std::string((std::istreambuf_iterator<char>(file)), {});
}
TuningScale AppShell::readTuningScale(const std::filesystem::path &path) {
    const auto extension=tuningFileExtension(path);
    const auto contents=readScalaFile(path);
    const auto name=pathToUtf8(path.stem());
    if(extension==".tun")return parseAnaMarkTun(contents,name);
    if(extension==".swi")return parseSonicWeaveInterchange(contents,name);
    return parseScala(contents);
}
void AppShell::clearGridSettings(const std::string &patternId) {
    tuningBuilder_={};
    if (patternId.empty()) {
        document_.appearance={};
        document_.scaleBuildSource.reset();
    } else if (auto it=std::ranges::find(document_.patterns,patternId,&Pattern::id);it!=document_.patterns.end()) {
        it->appearance={};
        it->scaleBuildSource.reset();
    }
}
void AppShell::importTuningFile(const std::filesystem::path &path, const std::string &patternId) {
    auto before = document_;
    if (tuningFileExtension(path)==".kbm") {
        if (!patternId.empty())
            throw std::runtime_error("Keyboard mapping is set at project level.");
        importKeyboardMapping(document_, readScalaFile(path));
    } else {
        auto &target = patternId.empty() ? document_.tuning : patternPitchGrid(patternId).scale;
        auto scale = readTuningScale(path);
        if(!scale.keyboardMapping)scale.rootCents=target.rootCents;
        scale.equalRows=target.equalRows;
        target = std::move(scale);
    }
    clearGridSettings(patternId);
    changed(before);
    status_ = L("Tuning imported; existing notes unchanged.");
}
void AppShell::auditionKey(int key, double velocity) {
    if (!frequencyView() && document_.tuning.keyboardMapping) {
        if (auto hz = mappedKeyHz(document_.tuning, key)) {
            keyboardOn(*hz,velocity,true);
            activeKey_ = keyboardId_ ? key : -1;
            if (keyboardId_) {
                char message[100];
                std::snprintf(message, sizeof(message), L("KBM key %d: %.4f Hz"), key, *hz);
                status_ = message;
            }
        } else {
            keyboardOff();
            activeKey_ = key;
            status_ = L("Unmapped keyboard key; no sound.");
        }
    } else {
        keyboardOn(document_.referenceHz * std::exp2((key - 69) / 12.),velocity,true);
        activeKey_ = keyboardId_ ? key : -1;
    }
}
} // namespace cw
