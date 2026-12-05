// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "extensions/ExtensionJournal.h"
#include "core/Model.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cw::extensions {
namespace fs = std::filesystem;
namespace {
struct Entry {
    std::uint32_t running;
    std::array<char, 81> id;
    std::array<char, 24> phase;
    std::array<char, 513> callback;
};

template<std::size_t N>
void saveField(std::array<char, N> &target, std::string_view value) {
    const auto size = std::min(N - 1, value.size());
    if (size) std::memcpy(target.data(), value.data(), size);
    target[size] = '\0';
}

template<std::size_t N>
std::string_view loadField(const std::array<char, N> &field) {
    return {field.data(), std::size_t(std::ranges::find(field, '\0') - field.begin())};
}
} // namespace

struct ExtensionJournal::Session {
    Entry *entry = nullptr;
    bool locked = false;
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
#else
    int file = -1;
#endif

    Session(const fs::path &path, bool create) {
#ifdef _WIN32
        file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        OVERLAPPED start{};
        locked = LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &start);
        if (!locked) return;
#else
        file = open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | (create ? O_CREAT | O_EXCL : 0), 0600);
        if (file < 0) return;
        locked = flock(file, LOCK_EX | LOCK_NB) == 0;
#endif
    }
    void map(bool create) {
#ifdef _WIN32
        LARGE_INTEGER size{};
        if (!create && (!GetFileSizeEx(file, &size) || size.QuadPart != sizeof(Entry))) return;
        mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, sizeof(Entry), nullptr);
        if (mapping) entry = static_cast<Entry *>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Entry)));
#else
        struct stat info {};
        if (create ? ftruncate(file, sizeof(Entry)) != 0 :
            (fstat(file, &info) != 0 || info.st_size != sizeof(Entry))) return;
        void *bytes = mmap(nullptr, sizeof(Entry), PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
        if (bytes != MAP_FAILED) entry = static_cast<Entry *>(bytes);
#endif
        if (create && entry) new (entry) Entry{};
    }
    void unmap() {
#ifdef _WIN32
        if (entry) UnmapViewOfFile(entry);
        if (mapping) { CloseHandle(mapping); mapping = nullptr; }
#else
        if (entry) munmap(entry, sizeof(Entry));
#endif
        entry = nullptr;
    }
    ~Session() {
        unmap();
#ifdef _WIN32
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
        if (file >= 0) close(file);
#endif
    }
    std::atomic_ref<std::uint32_t> running() const { return std::atomic_ref(entry->running); }
};

ExtensionJournal::ExtensionJournal(fs::path directory) : directory_(std::move(directory)) {}
ExtensionJournal::~ExtensionJournal() {
    if (!session_) return;
    session_->unmap();
    std::error_code ignored;
    fs::remove(path_, ignored);
}

ExtensionJournal::Scope::Scope(ExtensionJournal &owner, std::string_view id, std::string_view phase,
                              std::string_view callback) : owner_(owner) {
    if (!owner.session_) {
        fs::create_directories(owner.directory_);
        auto pending = owner.directory_ / (newId() + ".tmp");
        owner.path_ = pending;
        owner.path_.replace_extension(".run");
        auto session = std::make_unique<Session>(pending, true);
        bool published = false;
        try {
            if (!session->locked) throw std::runtime_error("Could not start extension crash tracking.");
            fs::rename(pending, owner.path_);
            published = true;
            session->map(true);
            if (!session->entry) throw std::runtime_error("Could not start extension crash tracking.");
        } catch (...) {
            session.reset();
            std::error_code ignored;
            fs::remove(published ? owner.path_ : pending, ignored);
            throw;
        }
        owner.session_ = std::move(session);
    }
    auto &entry = *owner.session_->entry;
    saveField(entry.id, id);
    saveField(entry.phase, phase);
    saveField(entry.callback, callback);
    // Shared mappings remain available after a process exits abruptly.
    owner.session_->running().store(1, std::memory_order_seq_cst);
}
ExtensionJournal::Scope::~Scope() {
    owner_.session_->running().store(0, std::memory_order_seq_cst);
}

void ExtensionJournal::recover(const std::function<void(std::string_view, std::string_view, std::string_view, std::string_view)> &save) {
    fs::create_directories(directory_);
    for (const auto &file : fs::directory_iterator(directory_)) {
        const auto &path = file.path();
        if (path == path_ || path.extension() != ".run" || !fs::is_regular_file(file.symlink_status())) continue;
        Session abandoned(path, false);
        if (!abandoned.locked) continue;
        abandoned.map(false);
        if (!abandoned.entry) continue;
        if (abandoned.running().load(std::memory_order_acquire) == 1) {
            const auto &entry = *abandoned.entry;
            save(loadField(entry.id), loadField(entry.phase), loadField(entry.callback),
                 "Centweave exited unexpectedly while this extension was executing.");
            abandoned.running().store(0, std::memory_order_seq_cst);
        }
        abandoned.unmap();
        std::error_code ignored;
        fs::remove(path, ignored);
    }
}
} // namespace cw::extensions
