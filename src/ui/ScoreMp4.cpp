// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/ScoreMp4.h"

#include "ui/ScorePreview.h"

#include <sndfile.h>
extern "C" {
#include <cmnMemory.h>
#include <minih264e.h>
#include <minimp4.h>
#include <voAAC.h>

void cw_mp4_trim_audio(MP4E_mux_t *, int track, unsigned skip, unsigned duration);
void cw_mp4_discard(MP4E_mux_t *);
void cw_aac_input_shift(void *handle, int shift);
}

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace cw {
namespace {
constexpr int audioChannels = 2;
constexpr unsigned aacFrameSize = 1024;
// VisualOn's AAC-LC analysis bank introduces 1600 samples of priming.
constexpr unsigned aacDelay = 1600;
constexpr unsigned videoClock = 90000;
constexpr auto videoError = "Cannot encode MP4 video.";
constexpr auto audioError = "Cannot encode MP4 audio.";
constexpr auto muxError = "Cannot write MP4 output.";

struct Mp4Output {
    std::ofstream &file;
    int64_t nextOffset = 0;
};

int writeMp4Bytes(int64_t offset, const void *data, size_t size, void *token) {
    auto &out = *static_cast<Mp4Output *>(token);
    if (out.nextOffset != offset) out.file.seekp(offset);
    out.file.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    out.nextOffset = offset + static_cast<int64_t>(size);
    return out.file ? 0 : MP4E_STATUS_FILE_WRITE_ERROR;
}

struct AlignedDelete {
    void operator()(void *ptr) const { ::operator delete(ptr, std::align_val_t(64)); }
};
using AlignedBuffer = std::unique_ptr<void, AlignedDelete>;

AlignedBuffer makeBuffer(std::size_t bytes) {
    return AlignedBuffer(::operator new(bytes, std::align_val_t(64)));
}

struct Rgb {
    int r, g, b;
    explicit Rgb(std::uint32_t pixel)
        : r(int((pixel >> 16) & 255)), g(int((pixel >> 8) & 255)), b(int(pixel & 255)) {}
};

// The calling export thread handles the first slice. Keep the other workers for the whole movie.
class FrameWorkers {
    using Job = void (*)(void *);
    struct Worker {
        std::binary_semaphore ready{0}, done{0};
        Job job = nullptr;
        void *data = nullptr;
        std::thread thread;

        Worker() : thread([this] {
            for (;;) {
                ready.acquire();
                if (!job) return;
                job(data);
                done.release();
            }
        }) {}
        ~Worker() {
            job = nullptr;
            ready.release();
            thread.join();
        }
    };
public:
    static constexpr int capacity = std::max(1, H264E_MAX_THREADS);

    FrameWorkers(int width, int height) {
        const int byArea = int(std::clamp<std::int64_t>(std::int64_t(width) * height / (320 * 180), 1, capacity));
        const int target = std::min({byArea, int(std::max(1u, std::thread::hardware_concurrency())), 1 + (height - 1) / 16});
        for (; count_ < target; ++count_) {
            try { workers_[count_ - 1].emplace(); }
            catch (const std::system_error &) { break; }
        }
    }
    int count() const { return count_; }
    void run(Job job, void **data, int count) {
        for (int i = 1; i < count; ++i) {
            auto &worker = *workers_[i - 1];
            worker.job = job;
            worker.data = data[i];
            worker.ready.release();
        }
        job(data[0]);
        for (int i = 1; i < count; ++i) workers_[i - 1]->done.acquire();
    }
private:
    int count_ = 1;
    std::array<std::optional<Worker>, capacity - 1> workers_;
};

void convertRows(const std::uint32_t *pixels, int width, int first, int end, const H264E_io_yuv_t &frame) {
    // BT.601 limited-range YUV with one averaged chroma sample per 2x2 block.
    const auto luma = [](Rgb c) { return (66 * c.r + 129 * c.g + 25 * c.b + 128) / 256 + 16; };
    for (int y = first; y < end; y += 2) {
        const auto *top = pixels + std::size_t(y) * width;
        const auto *bottom = top + width;
        auto *y0 = frame.yuv[0] + std::size_t(y) * frame.stride[0];
        auto *y1 = y0 + frame.stride[0];
        auto *u = frame.yuv[1] + std::size_t(y / 2) * frame.stride[1];
        auto *v = frame.yuv[2] + std::size_t(y / 2) * frame.stride[2];
        for (int x = 0; x < width; x += 2) {
            const Rgb a(top[x]), b(top[x + 1]), c(bottom[x]), d(bottom[x + 1]);
            y0[x] = luma(a);
            y0[x + 1] = luma(b);
            y1[x] = luma(c);
            y1[x + 1] = luma(d);
            const int r = a.r + b.r + c.r + d.r;
            const int g = a.g + b.g + c.g + d.g;
            const int blue = a.b + b.b + c.b + d.b;
            u[x / 2] = (131584 - 38 * r - 74 * g + 112 * blue) / 1024;
            v[x / 2] = (131584 + 112 * r - 94 * g - 18 * blue) / 1024;
        }
    }
}

void convertToYuv(std::span<const std::uint32_t> pixels, int width, int height,
                  const H264E_io_yuv_t &frame, FrameWorkers &workers) {
    struct Band { const std::uint32_t *pixels; int width, first, end; const H264E_io_yuv_t *frame; };
    std::array<Band, FrameWorkers::capacity> bands;
    std::array<void *, FrameWorkers::capacity> jobs;
    const int count = workers.count(), pairs = height / 2;
    for (int i = 0; i < count; ++i) {
        bands[i] = {pixels.data(), width, 2 * (pairs * i / count), 2 * (pairs * (i + 1) / count), &frame};
        jobs[i] = &bands[i];
    }
    workers.run([](void *data) {
        const auto &b = *static_cast<const Band *>(data);
        convertRows(b.pixels, b.width, b.first, b.end, *b.frame);
    }, jobs.data(), count);
}

// A plugin mix can exceed full scale in the floating-point intermediate.
// Choose one reversible scale for both channels and all AAC windows. The
// encoder restores the level in the bitstream, including for quiet mixes.
int aacInputShift(SNDFILE *wave, std::uint64_t start, std::uint64_t frames,
                  std::uint64_t available, const std::atomic<bool> &cancel) {
    if (!frames) return 0;
    constexpr double threshold = 1. / 128;
    std::array<float, 4096 * audioChannels> buffer;
    double filePeak = 0;
    const bool known = sf_command(wave, SFC_GET_SIGNAL_MAX, &filePeak, sizeof filePeak) == SF_TRUE &&
                       std::isfinite(filePeak) && filePeak > 0;
    // A full-file peak bounds a selection, but a loud passage outside it
    // must never reduce the precision of the selected passage.
    double peak = 0;
    if (known && !start && frames == available) {
        peak = filePeak;
        frames = 0;
    }
    while (frames && !(known && filePeak <= 1 && peak >= threshold)) {
        if (cancel.load()) throw std::runtime_error("Export cancelled");
        const auto count = static_cast<sf_count_t>(std::min<std::uint64_t>(frames, buffer.size() / audioChannels));
        if (sf_readf_float(wave, buffer.data(), count) != count)
            throw std::runtime_error(audioError);
        for (sf_count_t i = 0; i < count * audioChannels; ++i)
            peak = std::max(peak, double(std::abs(buffer[i])));
        frames -= count;
    }
    if (sf_seek(wave, sf_count_t(start), SEEK_SET) != sf_count_t(start))
        throw std::runtime_error(audioError);
    int shift = 0;
    while (peak > 1 && shift > -8) {
        peak *= .5;
        --shift;
    }
    if (peak == 0 || peak >= threshold) return shift;
    while (shift < 8 && peak <= .25f) {
        peak *= 2;
        ++shift;
    }
    return shift;
}

struct AacEncoder {
    VO_AUDIO_CODECAPI api{};
    VO_MEM_OPERATOR memory{};
    VO_HANDLE handle = nullptr;

    ~AacEncoder() { if (handle) api.Uninit(handle); }

    void initialize(int bitrate) {
        if (voGetAACEncAPI(&api) != VO_ERR_NONE)
            throw std::runtime_error(audioError);
        memory.Alloc = cmnMemAlloc;
        memory.Copy = cmnMemCopy;
        memory.Free = cmnMemFree;
        memory.Set = cmnMemSet;
        memory.Check = cmnMemCheck;
        VO_CODEC_INIT_USERDATA user{};
        user.memflag = VO_IMF_USERMEMOPERATOR;
        user.memData = &memory;
        if (api.Init(&handle, VO_AUDIO_CodingAAC, &user) != VO_ERR_NONE)
            throw std::runtime_error(audioError);
        AACENC_PARAM config{};
        config.sampleRate = scoreMp4SampleRate;
        config.bitRate = bitrate;
        config.nChannels = audioChannels;
        config.adtsUsed = 0;
        if (api.SetParam(handle, VO_PID_AAC_ENCPARAM, &config) != VO_ERR_NONE)
            throw std::runtime_error(audioError);
    }

    void write(MP4E_mux_t *mux, int track, std::array<std::int16_t, aacFrameSize * audioChannels> &pcm) {
        std::array<unsigned char, 2048> packet{};
        VO_CODECBUFFER input{};
        input.Buffer = reinterpret_cast<unsigned char *>(pcm.data());
        input.Length = sizeof(pcm);
        VO_CODECBUFFER output{};
        output.Buffer = packet.data();
        output.Length = packet.size();
        VO_AUDIO_OUTPUTINFO info{};
        if (api.SetInputData(handle, &input) != VO_ERR_NONE ||
            api.GetOutputData(handle, &output, &info) != VO_ERR_NONE || !output.Length)
            throw std::runtime_error(audioError);
        if (MP4E_put_sample(mux, track, packet.data(), output.Length, aacFrameSize, MP4E_SAMPLE_RANDOM_ACCESS))
            throw std::runtime_error(muxError);
    }
};
}

void writeScoreMp4(const std::filesystem::path &output, const std::filesystem::path &audio,
                   const ScorePreviewSettings &settings, double contentSeconds, ScorePreviewRange range,
                   const std::atomic<bool> &cancel, std::atomic<float> &progress, std::atomic<double> &position,
                   const std::function<std::span<const std::uint32_t>(double, bool)> &renderFrame) {
    const int width = settings.width, height = settings.height, fps = settings.fps;
    if (width < 2 || height < 2 || ((width | height) & 1) || fps <= 0)
        throw std::runtime_error(videoError);
    const double requestedFrames = std::ceil(range.length() * fps - 1e-9);
    // minimp4 writes version-zero media headers with 32-bit durations.
    if (!std::isfinite(requestedFrames) || requestedFrames < 1 ||
        requestedFrames * videoClock / fps >= std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("Video exceeds the MP4 encoder duration limit.");
    const auto frames = static_cast<std::uint64_t>(requestedFrames);
    const auto audioFrames = (frames * scoreMp4SampleRate + fps / 2) / fps;

    SF_INFO audioInfo{};
#ifdef _WIN32
    auto *source = sf_wchar_open(audio.c_str(), SFM_READ, &audioInfo);
#else
    auto *source = sf_open(audio.c_str(), SFM_READ, &audioInfo);
#endif
    std::unique_ptr<SNDFILE, decltype(&sf_close)> wav(source, sf_close);
    if (!wav || audioInfo.samplerate != scoreMp4SampleRate || audioInfo.channels != audioChannels)
        throw std::runtime_error(audioError);

    const int quality = std::clamp(settings.quality, 0, 2);
    FrameWorkers workers(width, height);
    H264E_create_param_t config{};
    config.width = width;
    config.height = height;
    config.gop = 2 * fps;
    config.const_input_flag = 1;
    config.enableNEON = 1;
#if H264E_MAX_THREADS > 1
    if (workers.count() > 1) {
        config.max_threads = workers.count();
        config.token = &workers;
        config.run_func_in_thread = [](void *token, void (*job)(void *), void **data, int count) {
            static_cast<FrameWorkers *>(token)->run(job, data, count);
        };
    }
#endif
#if H264E_SVC_API
    config.num_layers = 1;
#endif
    int encoderBytes = 0, scratchBytes = 0;
    if (H264E_sizeof(&config, &encoderBytes, &scratchBytes))
        throw std::runtime_error(videoError);
    auto encoder = makeBuffer(encoderBytes), scratch = makeBuffer(scratchBytes);
    auto *video = static_cast<H264E_persist_t *>(encoder.get());
    if (H264E_init(video, &config))
        throw std::runtime_error(videoError);

    const int stride = (width + 31) & ~31;
    const auto lumaBytes = std::size_t(stride) * height;
    auto yuvStorage = makeBuffer(lumaBytes * 3 / 2);
    auto *yuv = static_cast<unsigned char *>(yuvStorage.get());
    H264E_io_yuv_t image{{yuv, yuv + lumaBytes, yuv + lumaBytes * 5 / 4},
                        {stride, stride / 2, stride / 2}};
    H264E_run_param_t run{};
    run.encode_speed = H264E_SPEED_BALANCED;
    constexpr std::array qp{33, 26, 20};
    run.qp_min = run.qp_max = qp[quality];

    AacEncoder aac;
    constexpr std::array audioBitrate{128000, 160000, 192000};
    aac.initialize(audioBitrate[quality]);
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    if (!file)
        throw std::runtime_error(muxError);
    Mp4Output stream{file};
    std::unique_ptr<MP4E_mux_t, decltype(&cw_mp4_discard)> mux(MP4E_open(0, 0, &stream, writeMp4Bytes), cw_mp4_discard);
    if (!mux)
        throw std::runtime_error(muxError);

    mp4_h26x_writer_t videoTrack{};
    mp4_h26x_write_init(&videoTrack, mux.get(), width, height, 0);
    const auto closeVideoTrack = std::unique_ptr<mp4_h26x_writer_t, decltype(&mp4_h26x_write_close)>(
        &videoTrack, mp4_h26x_write_close);
    if (videoTrack.mux_track_id < 0)
        throw std::runtime_error(muxError);
    MP4E_track_t audioTrack{};
    audioTrack.object_type_indication = MP4_OBJECT_TYPE_AUDIO_ISO_IEC_14496_3;
    audioTrack.track_media_kind = e_audio;
    audioTrack.time_scale = scoreMp4SampleRate;
    audioTrack.default_duration = aacFrameSize;
    audioTrack.u.a.channelcount = audioChannels;
    audioTrack.language[0] = 'u';
    audioTrack.language[1] = 'n';
    audioTrack.language[2] = 'd';
    const int audioTrackId = MP4E_add_track(mux.get(), &audioTrack);
    constexpr unsigned char audioConfig[]{0x11, 0x90}; // AAC-LC, 48 kHz, stereo
    if (audioTrackId < 0 || MP4E_set_dsi(mux.get(), audioTrackId, audioConfig, sizeof(audioConfig)))
        throw std::runtime_error(muxError);
    cw_mp4_trim_audio(mux.get(), audioTrackId, aacDelay, static_cast<unsigned>(audioFrames));

    // Trim the already rendered mix, retaining voices, delays and pedal
    // history across the in point. Intro silence belongs to the timeline.
    const auto frameAt=[](double seconds){return std::uint64_t(std::llround(seconds*scoreMp4SampleRate));};
    const auto firstFrame=frameAt(range.start),intro=frameAt(settings.intro);
    const auto silenceFrames=intro>firstFrame?intro-firstFrame:0;
    const auto skip=firstFrame>intro?firstFrame-intro:0;
    const auto available=std::uint64_t(audioInfo.frames);
    if(skip && skip<available && sf_seek(wav.get(),sf_count_t(skip),SEEK_SET)!=sf_count_t(skip))
        throw std::runtime_error(audioError);
    // A fractional final video frame must never leak audio past the out point.
    const auto audioEnd=std::min({audioFrames,frameAt(range.end)-firstFrame,silenceFrames+available-std::min(skip,available)});
    const auto shift = aacInputShift(wav.get(), skip, audioEnd - std::min(audioEnd, silenceFrames), available, cancel);
    cw_aac_input_shift(aac.handle, shift);
    const double inputScale = std::ldexp(1., shift);
    const double outro = settings.outroFadeLength(contentSeconds);
    std::uint64_t audioCursor = 0;
    const auto writeAudioThrough = [&](std::uint64_t target) {
        while (audioCursor < target) {
            if (cancel.load()) throw std::runtime_error("Export cancelled");
            std::array<std::int16_t, aacFrameSize * audioChannels> pcm{};
            const auto first = std::max(audioCursor, silenceFrames);
            const auto end = std::min(audioCursor + aacFrameSize, audioEnd);
            if (first < end) {
                std::array<float, aacFrameSize * audioChannels> samples{};
                const auto count = sf_readf_float(wav.get(), samples.data(), end - first);
                if (count != static_cast<sf_count_t>(end - first))
                    throw std::runtime_error(audioError);
                for (sf_count_t i = 0; i < count; ++i) {
                    const double seconds = double(skip + first - silenceFrames + i) / scoreMp4SampleRate;
                    double gain = settings.volumeFadeIn ? std::min(1., seconds / scorePreviewAudioFadeIn) : 1.;
                    if (outro > 0.)
                        gain *= std::clamp((contentSeconds - seconds) / outro, 0., 1.);
                    const auto dst = (first - audioCursor + i) * audioChannels;
                    for (int ch = 0; ch < audioChannels; ++ch)
                        pcm[dst + ch] = std::int16_t(std::lround(std::clamp(
                            samples[i * audioChannels + ch] * gain * inputScale, -1., 1.) * 32767.));
                }
            }
            aac.write(mux.get(), audioTrackId, pcm);
            audioCursor += aacFrameSize;
        }
    };
    for (std::uint64_t frame = 0; frame < frames; ++frame) {
        if (cancel.load()) throw std::runtime_error("Export cancelled");
        const double presentationTime = double(frame) / fps;
        convertToYuv(renderFrame(presentationTime, frame + 1 == frames), width, height, image, workers);
        unsigned char *packet = nullptr;
        int bytes = 0;
        if (H264E_encode(video, static_cast<H264E_scratch_t *>(scratch.get()), &run, &image, &packet, &bytes) || bytes <= 0)
            throw std::runtime_error(videoError);
        const auto ticks = (frame + 1) * videoClock / fps - frame * videoClock / fps;
        if (mp4_h26x_write_nal(&videoTrack, packet, bytes, static_cast<unsigned>(ticks)))
            throw std::runtime_error(muxError);
        writeAudioThrough((frame + 1) * scoreMp4SampleRate / fps);
        position.store(presentationTime, std::memory_order_relaxed);
        progress = std::lerp(scorePreviewAudioProgressShare, .97f, float(frame + 1) / float(frames));
    }
    writeAudioThrough(audioFrames + aacDelay);
    if (MP4E_close(mux.release()))
        throw std::runtime_error(muxError);
    file.close();
    if (!file)
        throw std::runtime_error(muxError);
}
}
