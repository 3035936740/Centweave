// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SampleFileReader.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace cw {
class SpectralSourceHash {
    std::uint64_t hash_ = 14695981039346656037ull;
    void appendWord(std::uint32_t);
public:
    explicit SpectralSourceHash(int sampleRate);
    void append(std::span<const float> stereo);
    std::string finish() const;
};

// Reads sequential selected ranges and optionally hashes the complete decoded
// source in the same pass, including audio outside the selection.
class SpectralFileSource {
    SampleFileReader reader_;
    std::optional<SpectralSourceHash> hash_;
    const std::atomic<bool> *cancel_;

    void advance(std::uint64_t first);
    void decode(std::span<float> stereo);
public:
    SpectralFileSource(const std::filesystem::path &, bool hash,
                       const std::atomic<bool> *cancel = nullptr);
    int sampleRate() const { return reader_.info().sampleRate; }
    std::uint64_t frames() const { return reader_.info().frames; }
    void read(std::uint64_t first, std::span<float> stereo);
    std::string fingerprint();
};
}
