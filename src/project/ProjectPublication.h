// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace cw::detail {
// Non-realtime worker only. Publish a verified collection without replacing a
// destination. A scanner/reader may briefly deny delete-sharing on Windows.
inline void publishProjectCollection(const std::filesystem::path &source,const std::filesystem::path &destination,
                                    const std::atomic<bool> *cancel=nullptr,std::atomic<unsigned> *attempts=nullptr){
    for(unsigned attempt=1;;++attempt){
        if(cancel && cancel->load(std::memory_order_acquire))throw std::runtime_error("Resource collection cancelled; original project preserved");
        if(std::filesystem::exists(destination))throw std::runtime_error("Destination already exists");
        if(attempts)attempts->store(attempt,std::memory_order_release);
#ifdef _WIN32
        if(MoveFileExW(source.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH))return;
        const auto error=GetLastError();
        if(error==ERROR_FILE_EXISTS || error==ERROR_ALREADY_EXISTS)throw std::runtime_error("Destination already exists");
        if(attempt>=40 || (error!=ERROR_ACCESS_DENIED && error!=ERROR_SHARING_VIOLATION && error!=ERROR_LOCK_VIOLATION))
            throw std::runtime_error("Cannot publish collected project (Windows error "+std::to_string(error)+"); original project preserved");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
#else
        std::filesystem::rename(source,destination);return;
#endif
    }
}
} // namespace cw::detail
