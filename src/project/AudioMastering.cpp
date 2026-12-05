// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/AudioMastering.h"
#include "core/Model.h"
#include <ebur128.h>
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <limits>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
namespace cw {
namespace {
constexpr unsigned blockFrames=4096;
// libebur128 1.2.6 reinitializes process-global histogram constants in init.
// Serialize complete measurements, not just init, so other meters cannot read
// those constants during a write. This wrapper is offline-only, never audio RT.
std::mutex meterMutex;
void require(bool okay,const char *message){if(!okay)throw std::runtime_error(message);}
void checkCancel(const std::atomic<bool> *cancel){if(cancel && cancel->load())throw std::runtime_error("Export cancelled");}
int subtype(WavEncoding encoding){switch(encoding){case WavEncoding::Float32:return SF_FORMAT_FLOAT;case WavEncoding::Pcm16:return SF_FORMAT_PCM_16;case WavEncoding::Pcm24:return SF_FORMAT_PCM_24;}throw std::invalid_argument("Invalid WAV encoding");}
struct AudioFile {
    SNDFILE *file=nullptr;SF_INFO info{};
    AudioFile(const std::filesystem::path &path,int mode,int rate=0,int format=0,int channels=2){
        if(mode==SFM_WRITE){info.channels=channels;info.samplerate=rate;info.format=SF_FORMAT_WAV|format;}
#ifdef _WIN32
        file=sf_wchar_open(path.c_str(),mode,&info);
#else
        file=sf_open(path.c_str(),mode,&info);
#endif
        require(file!=nullptr,"Cannot open mastering audio file");
        if((info.channels!=1 && info.channels!=2) || info.samplerate<8000 || info.samplerate>384000){sf_close(file);file=nullptr;throw std::runtime_error("Mastering requires mono or stereo audio at a supported sample rate");}
    }
    AudioFile(const AudioFile &)=delete;
    ~AudioFile(){if(file)sf_close(file);}
    void close(){auto *closing=file;file=nullptr;require(sf_close(closing)==0,"Mastering audio close failed");}
};
struct Meter {
    ebur128_state *state;
    Meter(unsigned channels,unsigned rate,int mode):state(ebur128_init(channels,rate,mode)){require(state!=nullptr,"Cannot allocate loudness meter");}
    ~Meter(){ebur128_destroy(&state);}
    void add(const float *samples,std::size_t frames){require(ebur128_add_frames_float(state,samples,frames)==EBUR128_SUCCESS,"Loudness analysis failed");}
};
double db(double linear){return 20*std::log10(linear);}
// Quantize exactly once at the final integer boundary. Each channel/sample uses
// two independent 53-bit uniforms; their difference has TPDF width two LSBs.
std::int32_t quantize(double sample,int bits,bool dither,std::mt19937_64 &rng,std::uint64_t &clipped){
    require(std::isfinite(sample),"Nonfinite mastering audio");
    const auto scale=std::int64_t(1)<<(bits-1);
    double value=sample*double(scale);
    if(dither){auto uniform=[&]{return double(rng()>>11)*0x1.0p-53;};const auto first=uniform(),second=uniform();value+=first-second;}
    value=std::round(value);
    if(value < -double(scale) || value > double(scale-1))++clipped;
    return static_cast<std::int32_t>(std::clamp(value,-double(scale),double(scale-1)));
}
std::uint64_t writeProcessed(const std::filesystem::path &source,const std::filesystem::path &target,WavEncoding encoding,const AudioMasteringOptions &options,double gain,const std::atomic<bool> *cancel){
    AudioFile input(source,SFM_READ),output(target,SFM_WRITE,input.info.samplerate,subtype(encoding),input.info.channels);
    std::array<float,blockFrames*2> samples{};std::array<short,blockFrames*2> pcm16{};std::array<int,blockFrames*2> pcm24{};
    std::mt19937_64 rng(options.ditherSeed);std::uint64_t clipped=0;
    for(;;){
        checkCancel(cancel);const auto frames=sf_readf_float(input.file,samples.data(),blockFrames);
        require(frames>=0,"Mastering audio read failed");if(!frames){require(sf_error(input.file)==SF_ERR_NO_ERROR,"Mastering audio read failed");break;}
        for(std::size_t i=0;i<std::size_t(frames)*std::size_t(input.info.channels);++i){const double sample=double(samples[i])*gain;
            if(encoding==WavEncoding::Float32){require(std::isfinite(sample) && std::abs(sample)<=double(std::numeric_limits<float>::max()),"Nonfinite mastering audio");samples[i]=static_cast<float>(sample);}
            else if(encoding==WavEncoding::Pcm16)pcm16[i]=static_cast<short>(quantize(sample,16,options.dither==ExportDither::Tpdf,rng,clipped));
            else pcm24[i]=static_cast<int>(std::int64_t(quantize(sample,24,options.dither==ExportDither::Tpdf,rng,clipped))*256);
        }
        const auto written=encoding==WavEncoding::Float32?sf_writef_float(output.file,samples.data(),frames):encoding==WavEncoding::Pcm16?sf_writef_short(output.file,pcm16.data(),frames):sf_writef_int(output.file,pcm24.data(),frames);
        require(written==frames,"Mastering audio write failed; check available disk space");
    }
    output.close();return clipped;
}
}
void validateMastering(const AudioMasteringOptions &options,WavEncoding encoding){
    (void)subtype(encoding);
    if((options.normalization!=ExportNormalization::None && options.normalization!=ExportNormalization::TruePeak && options.normalization!=ExportNormalization::IntegratedLoudness) ||
       (options.dither!=ExportDither::None && options.dither!=ExportDither::Tpdf) ||
       !std::isfinite(options.targetLufs) || options.targetLufs< -70 || options.targetLufs>0 ||
       !std::isfinite(options.targetPeakDbtp) || options.targetPeakDbtp< -60 || options.targetPeakDbtp>0)
        throw std::invalid_argument("Invalid loudness or dither settings");
    if(options.dither!=ExportDither::None && encoding==WavEncoding::Float32)throw std::invalid_argument("TPDF dither requires 16-bit or 24-bit PCM WAV");
}
AudioMeasurement measureAudioFile(const std::filesystem::path &path,const std::atomic<bool> *cancel){
    std::unique_lock<std::mutex> meterLock(meterMutex,std::defer_lock);
    while(!meterLock.try_lock()){checkCancel(cancel);std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    checkCancel(cancel);
    AudioFile input(path,SFM_READ);Meter loudness(input.info.channels,input.info.samplerate,EBUR128_MODE_I|EBUR128_MODE_HISTOGRAM),
        peak(input.info.channels,input.info.samplerate,EBUR128_MODE_TRUE_PEAK);
    std::array<float,blockFrames*2> samples{};AudioMeasurement result;
    for(;;){
        checkCancel(cancel);const auto frames=sf_readf_float(input.file,samples.data(),blockFrames);
        require(frames>=0,"Loudness audio read failed");if(!frames){require(sf_error(input.file)==SF_ERR_NO_ERROR,"Loudness audio read failed");break;}
        for(std::size_t i=0;i<std::size_t(frames)*std::size_t(input.info.channels);++i)require(std::isfinite(samples[i]),"Nonfinite mastering audio");
        loudness.add(samples.data(),std::size_t(frames));peak.add(samples.data(),std::size_t(frames));result.frames+=std::uint64_t(frames);
    }
    // Flush only the true-peak FIR (49 taps). Silence must not change R128 gating.
    samples.fill(0);peak.add(samples.data(),128);
    double integrated=0;require(ebur128_loudness_global(loudness.state,&integrated)==EBUR128_SUCCESS,"Loudness analysis failed");
    if(std::isfinite(integrated))result.integratedLufs=integrated;
    for(unsigned channel=0;channel<unsigned(input.info.channels);++channel){double value=0;require(ebur128_true_peak(peak.state,channel,&value)==EBUR128_SUCCESS && std::isfinite(value),"True-peak analysis failed");result.truePeak=std::max(result.truePeak,value);}
    return result;
}
AudioMasteringReport masterAudioFile(const std::filesystem::path &source,const std::filesystem::path &output,WavEncoding encoding,const AudioMasteringOptions &options,const std::atomic<bool> *cancel){
    validateMastering(options,encoding);checkCancel(cancel);
    require(!std::filesystem::exists(output),"Output exists; choose a new filename");
    auto temporary=output;temporary+=L".mastering-"+std::filesystem::path(newId()).wstring()+L".tmp";
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}}cleanup{temporary};
    AudioMasteringReport report;report.before=measureAudioFile(source,cancel);
    const bool normalize=options.normalization!=ExportNormalization::None;const double ceiling=std::pow(10.,options.targetPeakDbtp/20.);
    double desired=0,cap=0;
    if(normalize && report.before.truePeak>0){
        cap=options.targetPeakDbtp-db(report.before.truePeak);
        if(options.normalization==ExportNormalization::TruePeak)desired=cap;
        else {require(report.before.integratedLufs.has_value(),"Loudness unavailable; use at least 400 ms of audible audio or choose true-peak normalization");desired=options.targetLufs-*report.before.integratedLufs;}
        report.gainDb=std::min(desired,cap);report.peakLimited=desired>cap+1e-6;
    }
    bool verified=false;
    for(unsigned attempt=0;attempt<6;++attempt){
        report.clippedSamples=writeProcessed(source,temporary,encoding,options,std::pow(10.,report.gainDb/20.),cancel);
        report.after=measureAudioFile(temporary,cancel);require(report.after.frames==report.before.frames,"Mastering changed audio duration");
        if(normalize && report.after.truePeak>ceiling*(1+1e-7)){
            report.gainDb-=db(report.after.truePeak/ceiling)+.01;report.peakLimited=true;continue;
        }
        const bool loudness=options.normalization==ExportNormalization::IntegratedLoudness && report.before.truePeak>0;
        report.targetReached=!loudness || (report.after.integratedLufs && std::abs(*report.after.integratedLufs-options.targetLufs)<=.1);
        if(loudness && !report.targetReached && report.after.integratedLufs && !report.peakLimited && attempt<4){
            const auto candidate=report.gainDb+options.targetLufs-*report.after.integratedLufs;
            report.gainDb=std::min(candidate,cap);report.peakLimited=candidate>cap+1e-6;continue;
        }
        verified=true;break;
    }
    require(verified,"Cannot verify the requested true-peak ceiling");checkCancel(cancel);
    require(!std::filesystem::exists(output),"Output exists; choose a new filename");
    std::filesystem::rename(temporary,output);report.ditherApplied=options.dither==ExportDither::Tpdf;report.completed=true;return report;
}
}
