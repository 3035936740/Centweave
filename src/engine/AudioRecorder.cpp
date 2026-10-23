// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioRecorder.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <sndfile.h>
#include <stdexcept>
#include <thread>
#include <vector>
#include <cstdio>
namespace cw {
struct AudioRecorder::Impl {
    std::vector<float> ring;
    std::size_t capacity;
    unsigned channels, rate;
    std::uint64_t maximum;
    std::atomic<std::uint64_t> written{0}, read{0}, dropped{0};
    std::atomic<std::uint64_t> checkpointed{0};
    std::atomic<bool> checkpointError{false};
    std::array<char,512> checkpointFailure{}; // Written by the disk owner; read only after join.
    void checkpointFailed(const char *text) noexcept {std::snprintf(checkpointFailure.data(),checkpointFailure.size(),"%s",text);checkpointError.store(true);}
    std::unique_ptr<RecordingJournal> journal;
    std::atomic<bool> accepting{true}, done{false}, diskError{false};
    std::atomic<float> peak{0};
    SNDFILE *file = nullptr;
    std::thread worker;
    bool finished = false;
    Impl(std::size_t cap, unsigned ch, unsigned sr, std::uint64_t max)
        : ring(cap * ch), capacity(cap), channels(ch), rate(sr), maximum(max) {}
    void drain() noexcept {
        std::array<float, 8192> buffer{};
        auto lastCheckpoint=std::chrono::steady_clock::now();std::uint64_t lastFrames=0;
        while (!done.load(std::memory_order_acquire) || read.load() < written.load()) {
            auto start = read.load(std::memory_order_relaxed);
            auto end = written.load(std::memory_order_acquire);
            auto count = std::min<std::uint64_t>(4096, end - start);
            if (!count) {
                const auto now=std::chrono::steady_clock::now();
                if(start>lastFrames && now-lastCheckpoint>=std::chrono::milliseconds(250)){
                    sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
                    try{if(sf_error(file)!=SF_ERR_NO_ERROR)throw std::runtime_error("WAV checkpoint failed");journal->checkpoint(start,written.load(),dropped.load(),false);checkpointed.store(start,std::memory_order_release);}catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}
                    lastFrames=start;lastCheckpoint=now;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            for (std::uint64_t i = 0; i < count; ++i)
                for (unsigned c = 0; c < channels; ++c)
                    buffer[i * channels + c] = ring[((start + i) % capacity) * channels + c];
            if (sf_writef_float(file, buffer.data(), sf_count_t(count)) != sf_count_t(count)) {
                diskError.store(true);
                accepting.store(false);
                break;
            }
            read.store(start + count, std::memory_order_release);
            const auto now=std::chrono::steady_clock::now();
            if(!lastFrames || start+count-lastFrames>=rate/4 || now-lastCheckpoint>=std::chrono::milliseconds(250)){
                sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
                try{if(sf_error(file)!=SF_ERR_NO_ERROR)throw std::runtime_error("WAV checkpoint failed");journal->checkpoint(start+count,written.load(std::memory_order_acquire),dropped.load(),false);checkpointed.store(start+count,std::memory_order_release);}
                catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}
                lastFrames=start+count;lastCheckpoint=now;
            }
        }
    }
    void close() noexcept {
        if(finished)return;
        accepting.store(false);
        done.store(true, std::memory_order_release);
        if (worker.joinable())
            worker.join();
        if (file) {
            sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
            if (sf_close(file) != 0)
                diskError.store(true);
            file = nullptr;
        }
        if(journal){try{journal->checkpoint(read.load(),written.load(),dropped.load(),true);checkpointed.store(read.load(),std::memory_order_release);}catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}journal->releaseLock();}
        finished = true;
    }
    ~Impl() {
        close();
    }
};
AudioRecorder::AudioRecorder(const std::filesystem::path &path, unsigned rate, unsigned channels,
                             std::uint64_t maximum, std::size_t queue,const RecordingOrigin &origin) {
    if (rate < 8000 || rate > 384000 || channels < 1 || channels > 2 || !maximum ||
        maximum > 33554432 || queue < 2 || queue > 1048576)
        throw std::runtime_error("Invalid recording settings");
    if (std::filesystem::exists(path))
        throw std::runtime_error("Recording file already exists");
    impl_ = std::make_unique<Impl>(queue, channels, rate, maximum);
    impl_->journal=std::make_unique<RecordingJournal>(path,rate,channels,maximum,origin);
    impl_->file=createRecordingWav(path,rate,channels);
    sf_command(impl_->file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(impl_->file);impl_->journal->initialise();
    auto *state = impl_.get();
    impl_->worker = std::thread([state] { state->drain(); });
}
AudioRecorder::~AudioRecorder() = default;
void AudioRecorder::push(const float *input, unsigned frames) noexcept {
    auto &s = *impl_;
    if (!s.accepting.load(std::memory_order_acquire))
        return;
    auto start = s.written.load(std::memory_order_relaxed);
    auto count = std::min<std::uint64_t>(frames, s.maximum - start);
    if (count > s.capacity - (start - s.read.load(std::memory_order_acquire))) {
        s.dropped.fetch_add(frames);
        s.accepting.store(false);
        return;
    }
    float peak = 0;
    for (std::uint64_t i = 0; i < count; ++i)
        for (unsigned c = 0; c < s.channels; ++c) {
            auto value = input ? input[i * s.channels + c] : 0.f;
            if (!std::isfinite(value))
                value = 0;
            s.ring[((start + i) % s.capacity) * s.channels + c] = value;
            peak = std::max(peak, std::abs(value));
        }
    s.peak.store(peak, std::memory_order_relaxed);
    s.written.store(start + count, std::memory_order_release);
    if (start + count >= s.maximum)
        s.accepting.store(false);
}
void AudioRecorder::endCapture() noexcept {impl_->accepting.store(false,std::memory_order_release);}
void AudioRecorder::finish() {
    if (!impl_->finished)
        impl_->close();
    if (impl_->diskError.load())
        throw std::runtime_error("Recording disk write failed; partial WAV retained");
    if (impl_->dropped.load())
        throw std::runtime_error("Recording buffer overflow; partial WAV retained");
    if(impl_->checkpointError.load())throw std::runtime_error(std::string("Recording checkpoint failed; WAV retained: ")+impl_->checkpointFailure.data());
}
unsigned AudioRecorder::sampleRate() const {
    return impl_->rate;
}
unsigned AudioRecorder::channels() const {
    return impl_->channels;
}
std::uint64_t AudioRecorder::maximumFrames() const { return impl_->maximum; }
std::uint64_t AudioRecorder::frames() const {
    return impl_->written.load();
}
std::uint64_t AudioRecorder::droppedFrames() const {
    return impl_->dropped.load();
}
std::uint64_t AudioRecorder::queuedFrames() const {
    const auto consumed = impl_->read.load(std::memory_order_acquire);
    return impl_->written.load(std::memory_order_acquire) - consumed;
}
bool AudioRecorder::accepting() const {
    return impl_->accepting.load();
}
float AudioRecorder::peak() const {
    return impl_->peak.load();
}
std::uint64_t AudioRecorder::checkpointedFrames() const {return impl_->checkpointed.load(std::memory_order_acquire);}
bool AudioRecorder::recoveryHealthy() const {return !impl_->checkpointError.load();}
} // namespace cw
