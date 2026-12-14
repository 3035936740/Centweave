// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sampler/SampleFileReader.h"
#include "instruments/sampler/StreamedSample.h"
#include "core/Paths.h"
#include "core/Model.h"
#include "platform/Process.h"
#include <chrono>
#include <charconv>
#include <cstring>
#include <fstream>
#include <optional>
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
    std::optional<std::uint64_t> presentationFrames;
    ~DecodedSampleFile() {
        if (directory.empty()) return;
        std::error_code error;
        std::filesystem::remove(directory / "audio.wav", error);
        std::filesystem::remove(directory / "stream.ogg", error);
        std::filesystem::remove(directory / "stream.txt", error);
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

std::string sampleExtension(const std::filesystem::path &path) {
    auto extension = pathToUtf8(path.extension());
    std::ranges::transform(extension, extension.begin(),
                           [](unsigned char c) { return char(std::tolower(c)); });
    return extension;
}

void checkWaveformCancelled(const std::atomic<bool> *cancel) {
    if (cancel && cancel->load(std::memory_order_relaxed))
        throw std::runtime_error("Waveform loading cancelled");
}

// AAC decoders can return a full final packet beyond the MP4 edit list.
// Only remove that padding when the audio stream uses an exact sample clock.
std::optional<std::uint64_t> m4aFrameCount(const std::filesystem::path &source,
                                            const std::filesystem::path &metadata,
                                            const std::atomic<bool> *cancel) {
    const auto probe=findExecutable("ffprobe");
    if(probe.empty())return {};
    const auto result=runProcess(probe,{"-v","error","-protocol_whitelist","file","-select_streams","a:0",
        "-show_entries","stream=codec_name,sample_rate,time_base,start_pts,duration_ts",
        "-of","default=noprint_wrappers=1","-o",pathToUtf8(metadata),pathToUtf8(source)},10000,cancel);
    checkWaveformCancelled(cancel);
    if(!result.started || result.exitCode || result.timedOut || result.cancelled)return {};
    std::ifstream in(metadata);
    std::string line,rate,clock;
    bool aac=false,startsAtZero=false;
    std::uint64_t frames=0;
    while(std::getline(in,line)){
        if(line=="codec_name=aac")aac=true;
        if(line=="start_pts=0")startsAtZero=true;
        if(line.starts_with("sample_rate="))rate=line.substr(12);
        if(line.starts_with("time_base="))clock=line.substr(10);
        if(line.starts_with("duration_ts=")){
            const auto end=line.data()+line.size();
            const auto parsed=std::from_chars(line.data()+12,end,frames);
            if(parsed.ec!=std::errc{} || parsed.ptr!=end)return {};
        }
    }
    if(!aac || !startsAtZero || rate.empty() || clock!="1/"+rate || frames<2)return {};
    return frames;
}

// Some sample libraries store an Ogg Vorbis stream inside a RIFF/WAVE data
// chunk. Only try this path after the regular WAV decoder declined the file.
struct WavePayload {
    std::streamoff offset;
    std::uint32_t bytes;
};
std::uint32_t little32(const unsigned char *p) {
    return p[0] | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}
std::optional<WavePayload> waveVorbis(const std::filesystem::path &path,const std::atomic<bool> *cancel) {
    std::ifstream in(path,std::ios::binary | std::ios::ate);
    const std::streamoff size=in.tellg();
    if(size<12)return {};
    in.seekg(0);
    unsigned char header[12];
    if(!in.read(reinterpret_cast<char *>(header),12) || std::memcmp(header,"RIFF",4) ||
       std::memcmp(header+8,"WAVE",4))return {};
    const auto end=std::streamoff(little32(header+4))+8;
    if(end>size)return {};
    bool vorbis=false;
    for(std::streamoff pos=12;pos+8<=end;){
        checkWaveformCancelled(cancel);
        in.seekg(pos);
        if(!in.read(reinterpret_cast<char *>(header),8))return {};
        const auto length=little32(header+4);
        pos+=8;
        if(length>end-pos)return {};
        if(!std::memcmp(header,"fmt ",4)){
            if(length<16 || !in.read(reinterpret_cast<char *>(header),2))return {};
            vorbis=header[0]==0x4f && header[1]==0x67;
        }else if(!std::memcmp(header,"data",4) && vorbis){
            return WavePayload{pos,length};
        }
        pos+=std::streamoff(length)+(length&1);
    }
    return {};
}

// A second logical stream can carry non-audio data. Copy only complete pages
// of the first Vorbis stream, preserving their original CRC and granule positions.
void extractWaveVorbis(const std::filesystem::path &path,WavePayload payload,
                       const std::filesystem::path &output,const std::atomic<bool> *cancel) {
    std::ifstream in(path,std::ios::binary);
    in.seekg(payload.offset);
    std::ofstream out(output,std::ios::binary);
    std::optional<std::uint32_t> serial;
    std::vector<unsigned char> page(27+255+255*255);
    auto read=[&](std::size_t offset,std::size_t count){
        if(count>payload.bytes || !in.read(reinterpret_cast<char *>(page.data()+offset),std::streamsize(count)))
            throw std::runtime_error("Cannot open sample source audio");
        payload.bytes-=std::uint32_t(count);
    };
    while(payload.bytes){
        checkWaveformCancelled(cancel);
        read(0,27);
        if(std::memcmp(page.data(),"OggS",4) || page[4]!=0)break;
        const auto header=27u+page[26];
        read(27,page[26]);
        unsigned bytes=0;
        for(unsigned i=27;i<header;++i)bytes+=page[i];
        read(header,bytes);
        const auto id=little32(page.data()+14);
        if(!serial && (page[5]&2) && bytes>=7 && !std::memcmp(page.data()+header,"\x01vorbis",7))serial=id;
        if(!serial || id!=*serial)continue;
        if(!out.write(reinterpret_cast<const char *>(page.data()),header+bytes))break;
        if(page[5]&4){
            out.close();
            if(out)return;
            break;
        }
    }
    throw std::runtime_error("Cannot open sample source audio");
}

std::shared_ptr<const DecodedSampleFile> decodeCompressedSample(const std::filesystem::path &input,
                                                                std::optional<WavePayload> payload,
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
    if (ffmpeg.empty()) throw std::runtime_error("Decoding this audio file requires FFmpeg on PATH");
    auto decoded = std::make_shared<DecodedSampleFile>();
    auto temp = std::filesystem::temp_directory_path() /
        ("centweave-decode-" + std::to_string(currentProcessId()) + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(temp))
        throw std::runtime_error("Cannot create a temporary audio directory");
    decoded->directory = std::move(temp);
    checkWaveformCancelled(cancel);
    auto encoded=source;
    if(payload){
        encoded=decoded->directory / "stream.ogg";
        extractWaveVorbis(source,*payload,encoded,cancel);
    }
    const auto result = runProcess(ffmpeg, {"-nostdin", "-hide_banner", "-loglevel", "error",
        "-n", "-protocol_whitelist", "file", "-i", pathToUtf8(encoded), "-map", "0:a:0",
        "-c:a", "pcm_f32le", "-rf64", "auto", pathToUtf8(decoded->directory / "audio.wav")}, 60000, cancel);
    checkWaveformCancelled(cancel);
    if (!result.started || result.exitCode != 0 || result.timedOut || result.cancelled)
        throw std::runtime_error("Cannot decode compressed audio with FFmpeg");
    if(sampleExtension(input)==".m4a")
        decoded->presentationFrames=m4aFrameCount(source,decoded->directory/"stream.txt",cancel);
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
    if (!file_) {
        const auto payload=waveVorbis(path,waveformCancel);
        const auto ext=sampleExtension(path);
        if(!payload && ext!=".ogg" && ext!=".mp3" && ext!=".flac" && ext!=".m4a" && ext!=".wv")
            throw std::runtime_error("Cannot open sample source audio");
        decoded_ = decodeCompressedSample(path,payload,waveformCancel);
        file_.reset(openSample(decoded_->directory / "audio.wav", info));
    }
    if (!file_) throw std::runtime_error("Cannot open sample source audio");
    info_=sampleInfo(info);
    if(decoded_ && decoded_->presentationFrames){
        const auto frames=*decoded_->presentationFrames;
        if(frames<info_.frames && info_.frames-frames<1024)info_.frames=frames;
    }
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
