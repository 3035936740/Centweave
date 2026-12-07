// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/ScorePreview.h"

#include "core/Paths.h"
#include "core/PatternEdit.h"
#include "instruments/sampler/SampleFileReader.h"
#include "platform/MiniaudioConfig.h"
#include "ui/ScoreMp4.h"
#include <samplerate.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace cw {
namespace {
namespace fs = std::filesystem;
constexpr int blockFrames = 4096;
using StereoBlock = std::array<float, blockFrames * 2>;
constexpr auto writeError = "Cannot write the preview soundtrack.";
constexpr auto readError = "Cannot decode the preview soundtrack.";

// Both the player and MP4 encoder read this same seekable, stereo 48 kHz file.
template<class Read>
std::uint64_t writeStereoWave(const fs::path &path, int rate, Read read) {
    SF_INFO info{};
    info.format = SF_FORMAT_RF64 | SF_FORMAT_FLOAT;
    info.channels = 2;
    info.samplerate = scoreMp4SampleRate;
#ifdef _WIN32
    auto *file = sf_wchar_open(path.c_str(), SFM_WRITE, &info);
#else
    auto *file = sf_open(path.c_str(), SFM_WRITE, &info);
#endif
    std::unique_ptr<SNDFILE, decltype(&sf_close)> wave(file, sf_close);
    if (!wave) throw std::runtime_error(writeError);
    sf_command(file, SFC_RF64_AUTO_DOWNGRADE, nullptr, SF_TRUE);
    std::uint64_t total = 0;
    const auto append = [&](const float *data, long frames) {
        if (sf_writef_float(file, data, frames) != frames) throw std::runtime_error(writeError);
        total += frames;
    };
    int error = 0;
    std::unique_ptr<SRC_STATE, decltype(&src_delete)> converter(
        rate == scoreMp4SampleRate ? nullptr : src_new(SRC_SINC_MEDIUM_QUALITY, 2, &error), src_delete);
    if (error) throw std::runtime_error(readError);
    StereoBlock input, output;
    long frames;
    do {
        frames = read(input);
        if (!std::all_of(input.begin(), input.begin() + frames * 2, [](float v) { return std::isfinite(v); }))
            throw std::runtime_error(readError);
        if (!converter) {
            append(input.data(), frames);
            continue;
        }
        SRC_DATA block{};
        block.data_in = input.data();
        block.input_frames = frames;
        block.end_of_input = frames < blockFrames;
        block.src_ratio = double(scoreMp4SampleRate) / rate;
        block.data_out = output.data();
        block.output_frames = blockFrames;
        do {
            if (src_process(converter.get(), &block)) throw std::runtime_error(readError);
            if (block.input_frames && !block.input_frames_used && !block.output_frames_gen)
                throw std::runtime_error(readError);
            append(output.data(), block.output_frames_gen);
            block.data_in += 2 * block.input_frames_used;
            block.input_frames -= block.input_frames_used;
        } while (block.input_frames || (block.end_of_input && block.output_frames_gen));
    } while (frames == blockFrames);
    if (total < 2) throw std::runtime_error(readError);
    if (sf_close(wave.release()) != 0) throw std::runtime_error(writeError);
    return total;
}

std::uint64_t prepareSoundtrack(const fs::path &source, const fs::path &wave) {
    ma_decoder decoder;
    const auto config = ma_decoder_config_init(ma_format_f32, 2, 0);
#ifdef _WIN32
    const auto result = ma_decoder_init_file_w(source.c_str(), &config, &decoder);
#else
    const auto result = ma_decoder_init_file(source.c_str(), &config, &decoder);
#endif
    if (result == MA_SUCCESS) {
        std::unique_ptr<ma_decoder, decltype(&ma_decoder_uninit)> close(&decoder, ma_decoder_uninit);
        return writeStereoWave(wave, decoder.outputSampleRate, [&](StereoBlock &out) {
            ma_uint64 count = 0;
            const auto status = ma_decoder_read_pcm_frames(&decoder, out.data(), blockFrames, &count);
            if (status != MA_SUCCESS && status != MA_AT_END) throw std::runtime_error(readError);
            return static_cast<long>(count);
        });
    }
    // The existing sample reader also accepts AIFF and the project's other import formats.
    SampleFileReader reader(source);
    return writeStereoWave(wave, reader.info().sampleRate, [&](StereoBlock &out) {
        const auto count = std::min<std::uint64_t>(blockFrames, reader.info().frames - reader.position());
        reader.read(std::span(out).first(2 * std::size_t(count)));
        return static_cast<long>(count);
    });
}

void removeSoundtrack(const fs::path &wave) noexcept {
    std::error_code ec;
    fs::remove(wave, ec);
    fs::remove(wave.parent_path(), ec);
}
}

ScorePreviewSoundtrack::ScorePreviewSoundtrack(const fs::path &path)
    : source(fs::absolute(path)), wave(fs::temp_directory_path() / ("centweave-score-audio-" + newId()) / "soundtrack.wav") {
    if (!fs::create_directory(wave.parent_path())) throw std::runtime_error(writeError);
    try {
        seconds = double(prepareSoundtrack(source, wave)) / scoreMp4SampleRate;
    } catch (...) {
        removeSoundtrack(wave);
        throw;
    }
}

ScorePreviewSoundtrack::~ScorePreviewSoundtrack() { removeSoundtrack(wave); }

Document ScorePreviewSoundtrack::playbackDocument(double length) const {
    Document doc;
    doc.bpm = 60.;
    auto &channel = doc.channels.front();
    channel.kind = "sampler";
    channel.asset = pathToUtf8(wave);
    channel.sampler.attack = channel.sampler.decay = channel.sampler.release = 0;
    channel.sampler.sustain = 1;
    auto &part = doc.patterns.front();
    part.arrangementOnly = true;
    bindAudioClipChannel(part, channel.id);
    part.notes.push_back({newId(), {}, Beat::fromDouble(seconds), Pitch{}, 1, channel.id});
    auto &clip = doc.clips.front();
    clip.audioSource = clip.channelScoped = true;
    clip.channelId = channel.id;
    clip.length = Beat::fromDouble(length);
    return doc;
}
}
