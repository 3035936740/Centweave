// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "core/Paths.h"
#include "platform/Process.h"
#include <stdexcept>
#include <thread>
namespace cw {
// The built-in browser is used everywhere except Windows; it needs no portal,
// zenity or D-Bus and works over remote X11 sessions.
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind) {
    return std::nullopt;
}
void openFolder(const std::filesystem::path &folder) {
    if(!std::filesystem::is_directory(folder))throw std::runtime_error("Recording folder is unavailable");
    const auto opener = findExecutable("xdg-open");
    if(opener.empty())throw std::runtime_error("xdg-open is not installed; folder: " + pathToUtf8(folder));
    std::thread([opener, folder] {runProcess(opener, {pathToUtf8(std::filesystem::absolute(folder))}, 10000);}).detach();
}
} // namespace cw
