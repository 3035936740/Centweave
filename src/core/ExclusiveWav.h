// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <stdexcept>
#include <utility>
#include <sndfile.h>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

namespace cw {
// Non-realtime writer. The Windows build of libsndfile closes a HANDLE,
// not the CRT descriptor used by _wopen. Keep the descriptor ourselves
// and close it only after libsndfile has finished writing the WAV header.
class ExclusiveWav {
    int fd_ = -1;
    SNDFILE *file_ = nullptr;
public:
    ExclusiveWav() = default;
    ExclusiveWav(const ExclusiveWav &) = delete;
    ExclusiveWav &operator=(const ExclusiveWav &) = delete;
    ~ExclusiveWav() { close(); }

    void open(const std::filesystem::path &path, unsigned rate, unsigned channels,
              const char *createError = "Cannot exclusively create recording WAV",
              const char *formatError = "Cannot create recording WAV") {
        if (fd_ >= 0) throw std::logic_error("WAV writer is already open");
#ifdef _WIN32
        fd_ = _wopen(path.c_str(), _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
                     _S_IREAD | _S_IWRITE);
#else
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
        if (fd_ < 0) throw std::runtime_error(createError);
        SF_INFO info{};
        info.samplerate = int(rate);
        info.channels = int(channels);
        info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
        file_ = sf_open_fd(fd_, SFM_WRITE, &info, SF_FALSE);
        if (!file_) {
            close();
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
            throw std::runtime_error(formatError);
        }
    }

    SNDFILE *get() const noexcept { return file_; }
    bool close() noexcept {
        const bool flushed = !file_ || sf_close(std::exchange(file_, nullptr)) == 0;
        if (fd_ < 0) return flushed;
        const auto fd = std::exchange(fd_, -1);
#ifdef _WIN32
        return _close(fd) == 0 && flushed;
#else
        return ::close(fd) == 0 && flushed;
#endif
    }
};
} // namespace cw
