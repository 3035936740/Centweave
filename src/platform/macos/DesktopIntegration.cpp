// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "core/Paths.h"
#include "platform/Process.h"
#include <stdexcept>

namespace cw {
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind) {
    return std::nullopt; // Use the in-app file browser.
}

void openFolder(const std::filesystem::path &folder) {
    if(!std::filesystem::is_directory(folder))throw std::runtime_error("Recording folder is unavailable");
    const auto result=runProcess("/usr/bin/open",{pathToUtf8(std::filesystem::absolute(folder))},5000);
    if(!result.started || result.exitCode!=0)throw std::runtime_error("Cannot open folder: "+pathToUtf8(folder));
}
} // namespace cw
