// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace cw {
class SettingsFileWriteLock {
#ifdef _WIN32
    HANDLE file_=INVALID_HANDLE_VALUE;
#else
    int file_=-1;
#endif
public:
    SettingsFileWriteLock(std::filesystem::path path,const char *openError,const char *busyError) {
        path += ".lock";
#ifdef _WIN32
        file_=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file_==INVALID_HANDLE_VALUE)
            throw std::runtime_error(GetLastError()==ERROR_SHARING_VIOLATION?busyError:openError);
#else
        file_=open(path.c_str(),O_RDWR|O_CREAT|O_CLOEXEC,0600);
        if(file_<0)throw std::runtime_error(openError);
        if(flock(file_,LOCK_EX|LOCK_NB)!=0){
            close(file_);
            throw std::runtime_error(busyError);
        }
#endif
    }
    ~SettingsFileWriteLock() {
#ifdef _WIN32
        CloseHandle(file_);
#else
        close(file_);
#endif
    }
    SettingsFileWriteLock(const SettingsFileWriteLock &)=delete;
    SettingsFileWriteLock &operator=(const SettingsFileWriteLock &)=delete;
};
}
