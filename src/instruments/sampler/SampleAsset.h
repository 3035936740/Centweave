// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <vector>
#include <memory>
#include <cstdint>
#include <atomic>
namespace cw {
struct SampleProcessing;
class StreamedSample;
struct SampleFileInfo {std::uint64_t frames=0;int sampleRate=0,channels=0;bool seekable=false;};
enum class SampleLoadMode {Automatic,Memory,Streaming};
struct SampleAsset {
    std::vector<float> stereo;
    int sampleRate = 0;
    std::shared_ptr<StreamedSample> stream;
    std::uint64_t streamedFrames=0;
    std::size_t frames() const {
        return stream?std::size_t(streamedFrames):stereo.size() / 2;
    }
    static SampleAsset load(const std::filesystem::path &);
    static SampleFileInfo inspect(const std::filesystem::path &);
    static std::vector<float> waveform(const std::filesystem::path &,std::size_t bins=256,const std::atomic<bool> *cancel=nullptr,std::uint64_t firstFrame=0,std::uint64_t frameCount=0);
    static SampleAsset loadForPlayback(const std::filesystem::path &,bool offline=false,SampleLoadMode=SampleLoadMode::Automatic);
    bool readFrame(std::size_t index,float &left,float &right,int &hint) const noexcept;
    void applyProcessing(const std::filesystem::path &, const SampleProcessing &);

private:
    double leftOffset_=0, rightOffset_=0, scale_=1;
    bool swapStereo_=false, processStream_=false;
    void processFrame(float &left, float &right) const noexcept;
};
} // namespace cw
