// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sampler/SampleFileReader.h"
#include "instruments/sampler/StreamedSample.h"
#include "core/Paths.h"
#include "core/Model.h"
#include "platform/Process.h"
#include <chrono>
#include <cctype>
#include <cmath>
#include <deque>
#include <mutex>
#include <limits>
#include <sndfile.h>
#include <stdexcept>
#include <array>
#include <algorithm>
namespace cw {
struct DecodedSampleFile {
    std::filesystem::path directory;
    ~DecodedSampleFile() {
        if (directory.empty()) return;
        std::error_code error;
        std::filesystem::remove(directory / "audio.wav", error);
        std::filesystem::remove(directory, error);
    }
};
namespace {
SNDFILE *openSample(const std::filesystem::path &path, SF_INFO &info) {
    info = {};
#ifdef _WIN32
    return sf_wchar_open(path.c_str(), SFM_READ, &info);
#else
    return sf_open(path.c_str(), SFM_READ, &info);
#endif
}

bool canDecodeWithFfmpeg(const std::filesystem::path &path) {
    auto extension = pathToUtf8(path.extension());
    std::ranges::transform(extension, extension.begin(),
                           [](unsigned char c) { return char(std::tolower(c)); });
    return extension == ".ogg" || extension == ".mp3";
}

void checkWaveformCancelled(const std::atomic<bool> *cancel) {
    if (cancel && cancel->load(std::memory_order_relaxed))
        throw std::runtime_error("Waveform loading cancelled");
}

std::shared_ptr<const DecodedSampleFile> decodeCompressedSample(const std::filesystem::path &input,
                                                                const std::atomic<bool> *cancel) {
    struct Entry {
        std::filesystem::path source;
        std::uintmax_t size;
        std::filesystem::file_time_type modified;
        std::shared_ptr<const DecodedSampleFile> decoded;
    };
    static std::timed_mutex mutex;
    static std::deque<Entry> cache;
    const auto source = std::filesystem::canonical(input);
    const auto size = std::filesystem::file_size(source);
    const auto modified = std::filesystem::last_write_time(source);
    // The cache lock also serializes decoders. A cancelled waveform must
    // not wait for another source's entire decode before it can exit.
    std::unique_lock lock(mutex, std::defer_lock);
    if (cancel) {
        while (!lock.try_lock_for(std::chrono::milliseconds(20))) checkWaveformCancelled(cancel);
        checkWaveformCancelled(cancel);
    } else lock.lock();
    const auto cached = std::ranges::find_if(cache, [&](const Entry &entry) {
        return entry.source == source && entry.size == size && entry.modified == modified;
    });
    if (cached != cache.end()) {
        auto decoded = cached->decoded;
        std::rotate(cache.begin(), cached, std::next(cached));
        return decoded;
    }

    const auto ffmpeg = findExecutable("ffmpeg");
    if (ffmpeg.empty()) throw std::runtime_error("OGG/MP3 import requires FFmpeg on PATH");
    auto decoded = std::make_shared<DecodedSampleFile>();
    auto temp = std::filesystem::temp_directory_path() /
        ("centweave-decode-" + std::to_string(currentProcessId()) + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(temp))
        throw std::runtime_error("Cannot create a temporary audio directory");
    decoded->directory = std::move(temp);
    checkWaveformCancelled(cancel);
    const auto result = runProcess(ffmpeg, {"-nostdin", "-hide_banner", "-loglevel", "error",
        "-n", "-protocol_whitelist", "file", "-i", pathToUtf8(source), "-map", "0:a:0",
        "-c:a", "pcm_f32le", "-rf64", "auto", pathToUtf8(decoded->directory / "audio.wav")}, 60000, cancel);
    checkWaveformCancelled(cancel);
    if (!result.started || result.exitCode != 0 || result.timedOut || result.cancelled)
        throw std::runtime_error("Cannot decode compressed audio with FFmpeg");
    cache.push_front({source, size, modified, decoded});
    if (cache.size() > 2) cache.pop_back();
    return decoded;
}
SampleFileInfo sampleInfo(const SF_INFO &info){
    if(info.channels<1 || info.channels>2 || info.samplerate<8000 || info.samplerate>384000 || info.frames<2 || info.frames>(sf_count_t(1)<<48))
        throw std::runtime_error("Audio requires mono/stereo at 8-384 kHz and at least two frames");
    return {std::uint64_t(info.frames),info.samplerate,info.channels,info.seekable!=0};
}
}
SampleFileReader::SampleFileReader(const std::filesystem::path &path):SampleFileReader(path,nullptr){}
SampleFileReader::SampleFileReader(const std::filesystem::path &path,const std::atomic<bool> *waveformCancel){
    SF_INFO info{};
    checkWaveformCancelled(waveformCancel);
    file_.reset(openSample(path, info));
    checkWaveformCancelled(waveformCancel);
    if (!file_ && canDecodeWithFfmpeg(path)) {
        decoded_ = decodeCompressedSample(path,waveformCancel);
        file_.reset(openSample(decoded_->directory / "audio.wav", info));
    }
    if (!file_) throw std::runtime_error("Cannot open sample source audio");
    info_=sampleInfo(info);
}
void SampleFileReader::read(std::span<float> stereo){
    const auto count=stereo.size()/2;
    if(stereo.size()%2 || count>info_.frames-position_)throw std::invalid_argument("Invalid sample source read range");
    if(!count)return;
    if(sf_readf_float(file_.get(),stereo.data(),sf_count_t(count))!=sf_count_t(count))
        throw std::runtime_error("Incomplete sample source decode");
    if(info_.channels==1){
        for(auto i=count;i>0;--i){
            const auto value=stereo[i-1];
            stereo[2*(i-1)]=stereo[2*(i-1)+1]=value;
        }
    }
    for(auto value:stereo)if(!std::isfinite(value))throw std::invalid_argument("Non-finite sample data");
    position_+=count;
}
void SampleFileReader::seek(std::uint64_t frame,const std::atomic<bool> *cancel){
    if(frame>info_.frames)throw std::invalid_argument("Invalid sample source seek range");
    if(frame==position_)return;
    if(info_.seekable){
        if(sf_seek(file_.get(),sf_count_t(frame),SEEK_SET)!=sf_count_t(frame))
            throw std::runtime_error("Cannot seek sample source audio");
        position_=frame;
        return;
    }
    if(frame<position_)throw std::runtime_error("Cannot seek back in sample source audio");
    std::array<float,16384> discard;
    while(position_<frame){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Sample source seek cancelled");
        const auto count=std::size_t(std::min<std::uint64_t>(discard.size()/2,frame-position_));
        read(std::span(discard).first(count*2));
    }
}
std::vector<float> SampleAsset::waveform(const std::filesystem::path &path, std::size_t bins,
                                         const std::atomic<bool> *cancel, std::uint64_t firstFrame,
                                         std::uint64_t frameCount) {
    if (bins < 1 || bins > 4096) throw std::invalid_argument("Invalid waveform bin count");
    SampleFileReader reader(path,cancel);
    const auto &info = reader.info();
    if (firstFrame >= info.frames || (frameCount && frameCount > info.frames - firstFrame))
        throw std::invalid_argument("Invalid waveform source range");
    const auto frames = frameCount ? frameCount : info.frames - firstFrame;
    reader.seek(firstFrame, cancel);
    std::array<float, 16384> buffer;
    std::vector<float> result(bins);
    std::uint64_t offset = 0;
    while (offset < frames) {
        checkWaveformCancelled(cancel);
        const auto count = std::size_t(std::min<std::uint64_t>(buffer.size() / 2, frames - offset));
        reader.read(std::span(buffer).first(count * 2));
        for (std::size_t i = 0; i < count; ++i) {
            const auto bin = std::min(bins - 1, std::size_t((offset + i) * bins / frames));
            result[bin] = std::max({result[bin], std::abs(buffer[i * 2]), std::abs(buffer[i * 2 + 1])});
        }
        offset += count;
    }
    checkWaveformCancelled(cancel);
    return result;
}
SampleFileInfo SampleAsset::inspect(const std::filesystem::path &path) {
    return SampleFileReader(path).info();
}
SampleAsset SampleAsset::loadForPlayback(const std::filesystem::path &path, bool offline, SampleLoadMode mode) {
    const auto info = inspect(path);
    if (mode == SampleLoadMode::Memory || (mode == SampleLoadMode::Automatic && info.frames <= 1048576))
        return load(path);
    SampleAsset result;
    result.stream = std::make_shared<StreamedSample>(path, offline);
    result.sampleRate = result.stream->sampleRate();
    result.streamedFrames = result.stream->frames();
    return result;
}
void SampleAsset::applyProcessing(const std::filesystem::path &path,const SampleProcessing &processing) {
    if(processing==SampleProcessing{})return;
    swapStereo_=processing.swapStereo;
    if(processing.removeDc || processing.normalize){
        std::array<double,2> low{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity()};
        std::array<double,2> high{-low[0],-low[1]};
        std::array<double,2> sum{};
        const auto measure=[&](std::span<const float> data){
            for(std::size_t i=0;i<data.size();++i){
                const auto channel=i%2;
                const double sample=data[i];
                if(processing.removeDc)sum[channel]+=sample;
                if(processing.normalize){
                    low[channel]=std::min(low[channel],sample);
                    high[channel]=std::max(high[channel],sample);
                }
            }
        };
        if(stream){
            SampleFileReader reader(path);
            if(reader.info().frames!=frames() || reader.info().sampleRate!=sampleRate)
                throw std::runtime_error("Sample changed during preparation");
            std::array<float,16384> buffer;
            while(reader.position()<reader.info().frames){
                const auto count=std::min<std::uint64_t>(buffer.size()/2,reader.info().frames-reader.position());
                auto block=std::span(buffer).first(std::size_t(count)*2);
                reader.read(block);
                measure(block);
            }
        }else measure(stereo);
        leftOffset_=sum[0]/frames();
        rightOffset_=sum[1]/frames();
        if(processing.normalize){
            const auto peak=std::max({high[0]-leftOffset_,leftOffset_-low[0],
                                     high[1]-rightOffset_,rightOffset_-low[1]});
            if(peak>1e-12)scale_=1./peak;
        }
    }
    if(processing.invertPolarity)scale_=-scale_;
    if(stream)processStream_=true;
    else for(std::size_t i=0;i<stereo.size();i+=2)processFrame(stereo[i],stereo[i+1]);
}
void SampleAsset::processFrame(float &left,float &right) const noexcept {
    left=float((left-leftOffset_)*scale_);
    right=float((right-rightOffset_)*scale_);
    if(swapStereo_)std::swap(left,right);
}
bool SampleAsset::readFrame(std::size_t index, float &left, float &right, int &hint) const noexcept {
    if(stream){
        if(!stream->readFrame(index,left,right,hint))return false;
        if(processStream_)processFrame(left,right);
        return true;
    }
    if (index >= frames()) {
        left = right = 0;
        return false;
    }
    left = stereo[index * 2];
    right = stereo[index * 2 + 1];
    return true;
}
SampleAsset SampleAsset::load(const std::filesystem::path &path) {
    SampleFileReader reader(path);
    const auto &info = reader.info();
    if (info.frames > 33554432)
        throw std::runtime_error("Sample requires at most 256 MiB decoded stereo");
    SampleAsset result;
    result.sampleRate = info.sampleRate;
    result.stereo.resize(std::size_t(info.frames) * 2);
    reader.read(result.stereo);
    return result;
}
} // namespace cw
