// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/ScalaExport.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
namespace cw {
PatternPitchGrid &AppShell::patternPitchGrid(const std::string &patternId) {
    const auto pattern = std::ranges::find(document_.patterns, patternId, &Pattern::id);
    if (pattern == document_.patterns.end() || !pattern->pitchGrid)
        throw std::runtime_error("Pattern pitch grid is unavailable.");
    return *pattern->pitchGrid;
}
void AppShell::exportTuningFile(const std::filesystem::path &path, const std::string &patternId) {
    const bool mapping=path.extension()==L".kbm" || path.extension()==L".KBM";
    if (mapping && (!patternId.empty() || !document_.tuning.keyboardMapping))
        throw std::runtime_error("No keyboard mapping to export");
    const auto *grid = patternId.empty() ? nullptr : &patternPitchGrid(patternId);
    const auto text = mapping ? serializeKeyboardMapping(*document_.tuning.keyboardMapping)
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
        throw std::runtime_error("Scala file exceeds 1 MiB");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read Scala scale");
    return std::string((std::istreambuf_iterator<char>(file)), {});
}
void AppShell::importTuningFile(const std::filesystem::path &path, const std::string &patternId) {
    const auto text = readScalaFile(path);
    auto before = document_;
    if (path.extension() == L".kbm" || path.extension() == L".KBM") {
        if (!patternId.empty())
            throw std::runtime_error("Keyboard mapping is set at project level.");
        importKeyboardMapping(document_, text);
    } else {
        auto &target = patternId.empty() ? document_.tuning : patternPitchGrid(patternId).scale;
        auto scale = parseScala(text);
        scale.rootCents = target.rootCents;
        target = std::move(scale);
    }
    changed(before);
    status_ = L("Tuning imported; existing notes unchanged.");
}
void AppShell::auditionKey(int key) {
    if (!frequencyView() && document_.tuning.keyboardMapping) {
        if (auto hz = mappedKeyHz(document_.tuning, key)) {
            keyboardOn(*hz);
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
        keyboardOn(document_.referenceHz * std::exp2((key - 69) / 12.));
        activeKey_ = keyboardId_ ? key : -1;
    }
}
} // namespace cw
