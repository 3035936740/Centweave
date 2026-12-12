// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SampleAsset.h"
#include <sndfile.h>
#include <span>

namespace cw {
struct DecodedSampleFile;
// Blocking decoder for audio preparation. Mono input expands to interleaved stereo.
class SampleFileReader {
    friend struct SampleAsset;
    SampleFileReader(const std::filesystem::path &,const std::atomic<bool> *waveformCancel);
    std::shared_ptr<const DecodedSampleFile> decoded_;
    std::unique_ptr<SNDFILE,decltype(&sf_close)> file_{nullptr,&sf_close};
    SampleFileInfo info_;
    std::uint64_t position_=0;
public:
    explicit SampleFileReader(const std::filesystem::path &);
    const SampleFileInfo &info() const {return info_;}
    std::uint64_t position() const {return position_;}
    void seek(std::uint64_t frame,const std::atomic<bool> *cancel=nullptr);
    void read(std::span<float> stereo);
};
}
