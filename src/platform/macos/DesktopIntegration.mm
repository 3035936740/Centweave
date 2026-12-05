// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#include "platform/LocalFileOperation.h"
#include "core/Paths.h"
#include "platform/Process.h"
#import <Foundation/Foundation.h>
#include <stdexcept>

namespace cw {
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind, const std::filesystem::path &) {
    return std::nullopt; // Use the in-app file browser.
}

void openFolder(const std::filesystem::path &folder) {
    if(!std::filesystem::is_directory(folder))throw std::runtime_error("Recording folder is unavailable");
    const auto result=runProcess("/usr/bin/open",{pathToUtf8(std::filesystem::absolute(folder))},5000);
    if(!result.started || result.exitCode!=0)throw std::runtime_error("Cannot open folder: "+pathToUtf8(folder));
}

bool fileContextMenuAvailable() noexcept { return false; }

FileContextMenuResult showFileContextMenu(const std::filesystem::path &) {
    return FileContextMenuResult::Dismissed;
}

void revealInFileManager(const std::filesystem::path &path) {
    const auto absolute = localFileOperationPath(path);
    if (std::filesystem::is_directory(absolute)) {
        openFolder(absolute);
        return;
    }
    const auto result = runProcess("/usr/bin/open", {"-R", pathToUtf8(absolute)}, 5000);
    if (!result.started || result.exitCode != 0) throw std::runtime_error("Cannot select the file in Finder");
}

void moveToRecycleBin(const std::filesystem::path &path) {
    const auto absolute = recyclableLocalPath(path);
    const bool directory = std::filesystem::is_directory(absolute);
    @autoreleasepool {
        NSURL *item = [NSURL fileURLWithFileSystemRepresentation:absolute.c_str() isDirectory:directory relativeToURL:nil];
        if (!item) throw std::runtime_error("File or folder is unavailable");
        NSError *error = nil;
        if (![[NSFileManager defaultManager] trashItemAtURL:item resultingItemURL:nil error:&error])
            throw std::runtime_error("This item could not be moved to the Recycle Bin");
    }
}
} // namespace cw
