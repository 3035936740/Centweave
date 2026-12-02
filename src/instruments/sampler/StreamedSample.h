// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
namespace cw {
class StreamedSample {
    struct Impl;
    std::unique_ptr<Impl> impl_;
  public:
    static constexpr std::size_t pageFrames=8192,pageCount=256;
    static constexpr std::size_t cacheBytes=pageFrames*pageCount*2*sizeof(float);
    StreamedSample(const std::filesystem::path &,bool offline);
    ~StreamedSample();
    StreamedSample(const StreamedSample &)=delete;
    StreamedSample &operator=(const StreamedSample &)=delete;
    std::uint64_t frames() const;
    int sampleRate() const;
    // Single audio producer. Never waits/allocates/reads files in realtime mode.
    bool readFrame(std::uint64_t,float &,float &,int &hint) noexcept;
    void request(std::uint64_t first,std::uint64_t end) noexcept;
    bool readyRange(std::uint64_t first,std::uint64_t end) const noexcept;
    // Before publication or device stopped; only a non-processing owner may wait for the disk worker.
    void warm(std::uint64_t first,std::uint64_t end,bool pin=false);
    // Exclusive owner, before the prepared stream is published to audio.
    void startRealtime();
    bool realtime() const noexcept;
    std::uint64_t underruns() const noexcept;
    bool failed() const noexcept;
};
}
