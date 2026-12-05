// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
namespace cw {
std::filesystem::path currentExecutable();
// Searches PATH; on Windows ".exe" is appended when missing. Empty if not found.
std::filesystem::path findExecutable(const std::string &name);
struct ProcessResult {
    bool started = false, timedOut = false, cancelled = false;
    int exitCode = -1;
};
// Runs a program without a shell or console window and waits for it. A zero
// timeout waits indefinitely; cancellation and timeout terminate the child.
ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments,
                         std::uint32_t timeoutMs = 0, const std::atomic<bool> *cancel = nullptr);
std::uint64_t currentProcessId();
std::uint64_t currentThreadId();
// Dynamically loaded module (DLL, .so, CLAP or VST3 binary).
class SharedLibrary {
  public:
    SharedLibrary() = default;
    explicit SharedLibrary(const std::filesystem::path &path);
    ~SharedLibrary();
    SharedLibrary(SharedLibrary &&other) noexcept : handle_(other.handle_) {other.handle_ = nullptr;}
    SharedLibrary &operator=(SharedLibrary &&other) noexcept;
    SharedLibrary(const SharedLibrary &) = delete;
    SharedLibrary &operator=(const SharedLibrary &) = delete;
    bool loaded() const {return handle_ != nullptr;}
    void *handle() const {return handle_;}
    void *symbol(const char *name) const;
    void reset();
#ifdef _WIN32
    // Retains the image until process exit for callbacks that outlive a plugin object.
    bool pin() const noexcept;
#endif
    // Looks up a symbol in a module that is already loaded by this process.
    static void *loadedSymbol(const std::filesystem::path &path, const char *name);

  private:
    void *handle_ = nullptr;
};
} // namespace cw
