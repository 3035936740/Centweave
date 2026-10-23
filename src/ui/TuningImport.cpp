// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/ScalaExport.h"
#include <cstdio>
#include <fstream>
namespace cw {
void AppShell::exportTuningFile(const std::filesystem::path &path) {
    const bool mapping=path.extension()==L".kbm" || path.extension()==L".KBM";
    if(mapping && !document_.tuning.keyboardMapping) throw std::runtime_error("No keyboard mapping to export");
    auto text=mapping?serializeKeyboardMapping(*document_.tuning.keyboardMapping):serializeScala(document_);
    if(std::filesystem::exists(path)) throw std::runtime_error("Output exists; choose a new filename");
    auto temporary=path;temporary+=std::string(".")+newId()+".tmp";
    struct Cleanup { std::filesystem::path p;~Cleanup(){std::error_code ec;std::filesystem::remove(p,ec);} } cleanup{temporary};
    std::ofstream file(temporary,std::ios::binary);file.write(text.data(),std::streamsize(text.size()));file.close();
    if(!file) throw std::runtime_error("Cannot write Scala file");
    std::filesystem::rename(temporary,path);
}
void AppShell::importTuningFile(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 1024 * 1024)
        throw std::runtime_error("Scala file exceeds 1 MiB");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Cannot read Scala scale");
    std::string text((std::istreambuf_iterator<char>(file)), {});
    auto before = document_;
    if (path.extension() == L".kbm" || path.extension() == L".KBM")
        importKeyboardMapping(document_, text);
    else {
        auto scale = parseScala(text);
        scale.rootCents = document_.tuning.rootCents;
        document_.tuning = std::move(scale);
    }
    changed(before);
    status_ = L("Tuning imported; existing notes unchanged.");
}
void AppShell::auditionKey(int key) {
    if (!frequency_ && document_.tuning.keyboardMapping) {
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
