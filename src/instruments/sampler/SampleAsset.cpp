// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sampler/StreamedSample.h"
#include <cmath>
#include <sndfile.h>
#include <stdexcept>
#include <array>
#include <algorithm>
namespace cw {
std::vector<float> SampleAsset::waveform(const std::filesystem::path &path,std::size_t bins,const std::atomic<bool> *cancel,std::uint64_t firstFrame,std::uint64_t frameCount){
    if(bins<1 || bins>4096)throw std::invalid_argument("Invalid waveform bin count");
    const auto metadata=inspect(path);if(firstFrame>=metadata.frames || (frameCount && frameCount>metadata.frames-firstFrame))throw std::invalid_argument("Invalid waveform source range");const auto frames=frameCount?frameCount:metadata.frames-firstFrame;SF_INFO info{};
#ifdef _WIN32
    auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);
#else
    auto *file=sf_open(path.c_str(),SFM_READ,&info);
#endif
    if(!file)throw std::runtime_error("Cannot open waveform source");
    struct Close {SNDFILE *file;~Close(){sf_close(file);}} close{file};
    if(info.frames!=sf_count_t(metadata.frames) || info.channels!=metadata.channels || info.samplerate!=metadata.sampleRate)throw std::runtime_error("Waveform source changed during open");
    if(firstFrame && sf_seek(file,sf_count_t(firstFrame),SEEK_SET)!=sf_count_t(firstFrame))throw std::runtime_error("Cannot seek waveform source");
    std::array<float,16384> buffer{};std::vector<float> result(bins,0);std::uint64_t offset=0;
    while(offset<frames){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Waveform loading cancelled");
        const auto count=sf_count_t(std::min<std::uint64_t>(8192,frames-offset));
        if(sf_readf_float(file,buffer.data(),count)!=count)throw std::runtime_error("Incomplete waveform decode");
        for(sf_count_t i=0;i<count;++i){const auto left=buffer[std::size_t(i)*info.channels],right=buffer[std::size_t(i)*info.channels+(info.channels==2?1:0)];
            if(!std::isfinite(left) || !std::isfinite(right))throw std::runtime_error("Non-finite sample data");
            const auto bin=std::min(bins-1,std::size_t((offset+std::uint64_t(i))*bins/frames));result[bin]=std::max(result[bin],std::max(std::abs(left),std::abs(right)));
        }offset+=std::uint64_t(count);
    }return result;
}
SampleFileInfo SampleAsset::inspect(const std::filesystem::path &path){
    SF_INFO info{};
#ifdef _WIN32
    auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);
#else
    auto *file=sf_open(path.c_str(),SFM_READ,&info);
#endif
    if(!file)throw std::runtime_error("Cannot inspect audio file");sf_close(file);
    if(info.channels<1 || info.channels>2 || info.samplerate<8000 || info.samplerate>384000 || info.frames<2 || info.frames>(sf_count_t(1)<<48))throw std::runtime_error("Audio requires mono/stereo at 8-384 kHz and at least two frames");
    return {std::uint64_t(info.frames),info.samplerate,info.channels,info.seekable!=0};
}
SampleAsset SampleAsset::loadForPlayback(const std::filesystem::path &path,bool offline,SampleLoadMode mode){
    const auto info=inspect(path);
    if(mode==SampleLoadMode::Memory || (mode==SampleLoadMode::Automatic && info.frames<=1048576))return load(path);
    SampleAsset result;result.stream=std::make_shared<StreamedSample>(path,offline);result.sampleRate=result.stream->sampleRate();result.streamedFrames=result.stream->frames();return result;
}
bool SampleAsset::readFrame(std::size_t index,float &left,float &right,int &hint) const noexcept {
    if(stream)return stream->readFrame(index,left,right,hint);
    if(index>=frames()){left=right=0;return false;}left=stereo[index*2];right=stereo[index*2+1];return true;
}
SampleAsset SampleAsset::load(const std::filesystem::path &path) {
    SF_INFO info{};
#ifdef _WIN32
    auto *file = sf_wchar_open(path.c_str(), SFM_READ, &info);
#else
    auto *file = sf_open(path.c_str(), SFM_READ, &info);
#endif
    if (!file)
        throw std::runtime_error("Cannot load sample: " + path.string());
    struct Close {
        SNDFILE *f;
        ~Close() {
            sf_close(f);
        }
    } close{file};
    if (info.channels < 1 || info.channels > 2 || info.samplerate < 8000 ||
        info.samplerate > 384000 || info.frames < 2 || info.frames > 33554432)
        throw std::runtime_error(
            "Sample requires mono/stereo, 8-384 kHz, 2+ frames and at most 256 MiB decoded stereo");
    std::vector<float> source(static_cast<size_t>(info.frames) * info.channels);
    if (sf_readf_float(file, source.data(), info.frames) != info.frames)
        throw std::runtime_error("Incomplete sample decode");
    SampleAsset result;
    result.sampleRate = info.samplerate;
    result.stereo.resize(static_cast<size_t>(info.frames) * 2);
    for (std::size_t i = 0; i < static_cast<size_t>(info.frames); ++i) {
        auto l = source[i * info.channels],
             r = source[i * info.channels + (info.channels == 2 ? 1 : 0)];
        if (!std::isfinite(l) || !std::isfinite(r))
            throw std::runtime_error("Non-finite sample data");
        result.stereo[2 * i] = l;
        result.stereo[2 * i + 1] = r;
    }
    return result;
}
} // namespace cw
