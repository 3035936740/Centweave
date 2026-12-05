// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "platform/LocalFileOperation.h"
#include "core/Paths.h"
#include "platform/Process.h"
#include <stdexcept>
#include <thread>
namespace cw {
namespace {
// FileManager1 takes a GVariant array of URIs. Escape bytes outside URI path
// characters so file names cannot become GVariant syntax.
std::string fileUri(const std::filesystem::path &path) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string uri = "file://";
    for (const unsigned char c : pathToUtf8(path)) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '-' || c == '.' || c == '_' || c == '~') uri.push_back(char(c));
        else {
            uri.push_back('%');
            uri.push_back(hex[c >> 4]);
            uri.push_back(hex[c & 15]);
        }
    }
    return uri;
}
} // namespace
// The built-in browser is used everywhere except Windows; it needs no portal,
// zenity or D-Bus and works over remote X11 sessions.
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind, const std::filesystem::path &) {
    return std::nullopt;
}
void openFolder(const std::filesystem::path &folder) {
    if(!std::filesystem::is_directory(folder))throw std::runtime_error("Recording folder is unavailable");
    const auto opener = findExecutable("xdg-open");
    if(opener.empty())throw std::runtime_error("xdg-open is not installed; folder: " + pathToUtf8(folder));
    const auto absolute = std::filesystem::absolute(folder);
    std::thread([opener, absolute] {runProcess(opener, {pathToUtf8(absolute)}, 10000);}).detach();
}
bool fileContextMenuAvailable() noexcept { return false; }

FileContextMenuResult showFileContextMenu(const std::filesystem::path &) {
    return FileContextMenuResult::Dismissed;
}

void revealInFileManager(const std::filesystem::path &path) {
    const auto absolute = localFileOperationPath(path);
    if (!std::filesystem::is_directory(absolute)) {
        const auto dbus = findExecutable("gdbus");
        if (!dbus.empty()) {
            const auto reply = runProcess(dbus, {"call", "--session", "--timeout", "2",
                "--dest", "org.freedesktop.FileManager1", "--object-path", "/org/freedesktop/FileManager1",
                "--method", "org.freedesktop.FileManager1.ShowItems", "['" + fileUri(absolute) + "']", "''"}, 2500);
            if (reply.started && reply.exitCode == 0) return;
        }
        openFolder(absolute.parent_path());
    } else openFolder(absolute);
}

void moveToRecycleBin(const std::filesystem::path &path) {
    const auto absolute = recyclableLocalPath(path);
    const auto gio = findExecutable("gio");
    if (gio.empty()) throw std::runtime_error("The system Trash requires gio");
    const auto result = runProcess(gio, {"trash", "--", pathToUtf8(absolute)}, 10000);
    if (!result.started || result.exitCode != 0) throw std::runtime_error("This item could not be moved to the Recycle Bin");
}
} // namespace cw
