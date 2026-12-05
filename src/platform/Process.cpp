// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/Process.h"
#include "core/Paths.h"
#include <chrono>
#include <cstdlib>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
extern char **environ;
#endif
namespace cw {
#ifdef _WIN32
std::filesystem::path currentExecutable() {
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    buffer.resize(length);
    return std::filesystem::path(buffer);
}
std::filesystem::path findExecutable(const std::string &name) {
    auto wide = pathFromUtf8(name).wstring();
    if(std::filesystem::path(wide).extension().empty())wide += L".exe";
    std::wstring buffer(32768, L'\0');
    const auto length = SearchPathW(nullptr, wide.c_str(), nullptr, DWORD(buffer.size()), buffer.data(), nullptr);
    if(!length || length >= buffer.size())return {};
    buffer.resize(length);
    return std::filesystem::path(buffer);
}
// Quotes one argument following the CommandLineToArgvW rules.
static std::wstring quoteArgument(const std::wstring &argument) {
    if(!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)return argument;
    std::wstring quoted = L"\"";
    for(std::size_t i = 0;; ++i) {
        std::size_t slashes = 0;
        while(i < argument.size() && argument[i] == L'\\') {++i;++slashes;}
        if(i == argument.size()) {quoted.append(slashes * 2, L'\\');break;}
        if(argument[i] == L'"')quoted.append(slashes * 2 + 1, L'\\');
        else quoted.append(slashes, L'\\');
        quoted.push_back(argument[i]);
    }
    return quoted + L"\"";
}
ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments,
                         std::uint32_t timeoutMs, const std::atomic<bool> *cancel) {
    ProcessResult result;
    std::wstring command = quoteArgument(program.wstring());
    for(const auto &argument : arguments)command += L" " + quoteArgument(pathFromUtf8(argument).wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
        return result;
    result.started = true;
    const auto start = GetTickCount64();
    for(;;) {
        if(WaitForSingleObject(process.hProcess, 50) != WAIT_TIMEOUT)break;
        const bool cancelled = cancel && cancel->load();
        const bool expired = timeoutMs && GetTickCount64() - start >= timeoutMs;
        if(cancelled || expired) {
            result.cancelled = cancelled;result.timedOut = expired && !cancelled;
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            break;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    result.exitCode = int(code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}
std::uint64_t currentProcessId() {return GetCurrentProcessId();}
std::uint64_t currentThreadId() {return GetCurrentThreadId();}
SharedLibrary::SharedLibrary(const std::filesystem::path &path) {
    handle_ = LoadLibraryW(path.c_str());
}
void *SharedLibrary::symbol(const char *name) const {
    return handle_ ? reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(handle_), name)) : nullptr;
}
void SharedLibrary::reset() {
    if(handle_)FreeLibrary(static_cast<HMODULE>(handle_));
    handle_ = nullptr;
}
bool SharedLibrary::pin() const noexcept {
    HMODULE pinned = nullptr;
    return handle_ && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                        reinterpret_cast<LPCWSTR>(handle_), &pinned);
}
void *SharedLibrary::loadedSymbol(const std::filesystem::path &path, const char *name) {
    const auto module = GetModuleHandleW(path.c_str());
    return module ? reinterpret_cast<void *>(GetProcAddress(module, name)) : nullptr;
}
#else
std::filesystem::path currentExecutable() {
    std::error_code error;
#ifdef __APPLE__
    std::string buffer(1024, '\0');
    auto size=std::uint32_t(buffer.size());
    if(_NSGetExecutablePath(buffer.data(),&size)!=0){
        buffer.resize(size);
        if(_NSGetExecutablePath(buffer.data(),&size)!=0)return {};
    }
    const auto path=pathFromUtf8(buffer.c_str());
    auto canonical=std::filesystem::canonical(path,error);
    return error?path:canonical;
#else
    auto path = std::filesystem::read_symlink("/proc/self/exe", error);
    return error ? std::filesystem::path{} : path;
#endif
}
std::filesystem::path findExecutable(const std::string &name) {
    if(name.find('/') != std::string::npos)return access(name.c_str(), X_OK) == 0 ? std::filesystem::path(name) : std::filesystem::path{};
    const char *paths = std::getenv("PATH");
    std::string list = paths ? paths : "/usr/local/bin:/usr/bin:/bin";
    std::size_t start = 0;
    while(start <= list.size()) {
        const auto end = std::min(list.find(':', start), list.size());
        auto directory = list.substr(start, end - start);
        if(directory.empty())directory = ".";
        const auto candidate = std::filesystem::path(directory) / name;
        if(access(candidate.c_str(), X_OK) == 0 && !std::filesystem::is_directory(candidate))return candidate;
        start = end + 1;
    }
    return {};
}
ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments,
                         std::uint32_t timeoutMs, const std::atomic<bool> *cancel) {
    ProcessResult result;
    std::vector<std::string> storage{program.string()};
    storage.insert(storage.end(), arguments.begin(), arguments.end());
    std::vector<char *> argv;
    for(auto &argument : storage)argv.push_back(argument.data());
    argv.push_back(nullptr);
    pid_t child = 0;
    if(posix_spawn(&child, program.c_str(), nullptr, nullptr, argv.data(), environ) != 0)return result;
    result.started = true;
    const auto start = std::chrono::steady_clock::now();
    int status = 0;
    for(;;) {
        const auto done = waitpid(child, &status, WNOHANG);
        if(done == child)break;
        if(done < 0 && errno != EINTR) {status = -1;break;}
        const bool cancelled = cancel && cancel->load();
        const bool expired = timeoutMs && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(timeoutMs);
        if(cancelled || expired) {
            result.cancelled = cancelled;result.timedOut = expired && !cancelled;
            kill(child, SIGKILL);
            while(waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    result.exitCode = status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return result;
}
std::uint64_t currentProcessId() {return std::uint64_t(getpid());}
std::uint64_t currentThreadId() {
#ifdef __linux__
    return std::uint64_t(syscall(SYS_gettid));
#elif defined(__APPLE__)
    std::uint64_t id=0;
    pthread_threadid_np(nullptr,&id);
    return id;
#else
    return std::uint64_t(reinterpret_cast<std::uintptr_t>(pthread_self()));
#endif
}
SharedLibrary::SharedLibrary(const std::filesystem::path &path) {
    handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}
void *SharedLibrary::symbol(const char *name) const {
    return handle_ ? dlsym(handle_, name) : nullptr;
}
void SharedLibrary::reset() {
    if(handle_)dlclose(handle_);
    handle_ = nullptr;
}
void *SharedLibrary::loadedSymbol(const std::filesystem::path &path, const char *name) {
    void *module = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if(!module)return nullptr;
    void *found = dlsym(module, name);
    dlclose(module); // balances the RTLD_NOLOAD reference
    return found;
}
#endif
SharedLibrary &SharedLibrary::operator=(SharedLibrary &&other) noexcept {
    if(this != &other) {reset();handle_ = other.handle_;other.handle_ = nullptr;}
    return *this;
}
SharedLibrary::~SharedLibrary() {reset();}
} // namespace cw
