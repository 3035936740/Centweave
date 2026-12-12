// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioRecorder.h"
#include "core/ExclusiveWav.h"
#include "engine/RecordingPunchState.h"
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
    // Each count fits 32 bits (a take is capped at 2^25 frames). Publish
    // them together so the disk worker can checkpoint one capture boundary.
    std::atomic<std::uint64_t> captureProgress{0}, read{0}, dropped{0};
    static std::uint64_t capturedFrames(std::uint64_t progress) noexcept {return progress>>32;}
    static std::uint32_t paddedFrames(std::uint64_t progress) noexcept {return std::uint32_t(progress);}
    std::uint64_t capturedFrames() const noexcept {
        return capturedFrames(captureProgress.load(std::memory_order_acquire));
    }
    std::atomic<std::uint64_t> checkpointed{0};
    std::atomic<bool> checkpointError{false};
    std::array<char,512> checkpointFailure{}; // Written by the disk owner; read only after join.
    void checkpointFailed(const char *text) noexcept {std::snprintf(checkpointFailure.data(),checkpointFailure.size(),"%s",text);checkpointError.store(true);}
    std::unique_ptr<RecordingJournal> journal;
    bool manualPunch=false;RecordingPunchState punch;
    void checkpoint(std::uint64_t confirmed,bool closed,const std::optional<RecordingDeviceInterruption> &interruption={}){
        const auto progress=captureProgress.load(std::memory_order_acquire);
        const auto captured=capturedFrames(progress);
        const auto boundaries=manualPunch?punch.snapshot(captured):std::vector<std::uint64_t>{};
        journal->checkpoint(confirmed,captured,dropped.load(),closed,boundaries,paddedFrames(progress),interruption);
    }

    std::atomic<bool> accepting{true}, done{false}, diskError{false};
    std::atomic<float> peak{0};
    ExclusiveWav wav;
    std::thread worker;
    bool finished = false;
    Impl(std::size_t cap, unsigned ch, unsigned sr, std::uint64_t max)
        : ring(cap * ch), capacity(cap), channels(ch), rate(sr), maximum(max) {}
    // A published block fits in one ring. Split at most once so both owners
    // can walk interleaved samples without a division for every frame.
    template<class Visit>
    void ringRuns(std::uint64_t start, std::uint64_t count, Visit visit) noexcept {
        const auto offset = std::size_t(start % capacity) * channels;
        const auto samples = std::size_t(count) * channels;
        const auto first = std::min(samples, ring.size() - offset);
        visit(ring.data() + offset, 0, first);
        if (first < samples)
            visit(ring.data(), first, samples - first);
    }
    void drain() noexcept {
        auto *file = wav.get();
        std::array<float, 8192> buffer{};
        auto lastCheckpoint=std::chrono::steady_clock::now();std::uint64_t lastFrames=0;
        while (!done.load(std::memory_order_acquire) || read.load() < capturedFrames()) {
            auto start = read.load(std::memory_order_relaxed);
            const auto end = capturedFrames();
            auto count = std::min<std::uint64_t>(4096, end - start);
            if (!count) {
                const auto now=std::chrono::steady_clock::now();
                if(start>lastFrames && now-lastCheckpoint>=std::chrono::milliseconds(250)){
                    sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
                    try{if(sf_error(file)!=SF_ERR_NO_ERROR)throw std::runtime_error("WAV checkpoint failed");checkpoint(start,false);checkpointed.store(start,std::memory_order_release);}catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}
                    lastFrames=start;lastCheckpoint=now;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            ringRuns(start, count, [&](const float *source, std::size_t offset, std::size_t samples) {
                std::copy_n(source, samples, buffer.data() + offset);
            });
            if (sf_writef_float(file, buffer.data(), sf_count_t(count)) != sf_count_t(count)) {
                diskError.store(true);
                accepting.store(false);
                break;
            }
            read.store(start + count, std::memory_order_release);
            const auto now=std::chrono::steady_clock::now();
            if(!lastFrames || start+count-lastFrames>=rate/4 || now-lastCheckpoint>=std::chrono::milliseconds(250)){
                sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
                try{if(sf_error(file)!=SF_ERR_NO_ERROR)throw std::runtime_error("WAV checkpoint failed");checkpoint(start+count,false);checkpointed.store(start+count,std::memory_order_release);}
                catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}
                lastFrames=start+count;lastCheckpoint=now;
            }
        }
    }
    void close(const std::optional<RecordingDeviceInterruption> &interruption={}) noexcept {
        if(finished)return;
        accepting.store(false);
        if(manualPunch)punch.close(capturedFrames());
        done.store(true, std::memory_order_release);
        if (worker.joinable())
            worker.join();
        if (auto *file = wav.get()) {
            sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);
            if (!wav.close())
                diskError.store(true);
        }
        if(journal){try{checkpoint(read.load(),true,interruption);checkpointed.store(read.load(),std::memory_order_release);}catch(const std::exception &e){checkpointFailed(e.what());}catch(...){checkpointFailed("Unknown checkpoint error");}journal->releaseLock();}
        finished = true;
    }
    ~Impl() {
        close();
    }
};
AudioRecorder::AudioRecorder(const std::filesystem::path &path, unsigned rate, unsigned channels,
                             std::uint64_t maximum, std::size_t queue,const RecordingOrigin &origin)
    : compensationFrames_(origin.compensationFrames) {
    if (rate < 8000 || rate > 384000 || channels < 1 || channels > 2 || !maximum ||
        maximum > 33554432 || queue < 2 || queue > 1048576)
        throw std::runtime_error("Invalid recording settings");
    if (std::filesystem::exists(path))
        throw std::runtime_error("Recording file already exists");
    impl_ = std::make_unique<Impl>(queue, channels, rate, maximum);
    impl_->manualPunch=bool(origin.punch);
    impl_->journal=std::make_unique<RecordingJournal>(path,rate,channels,maximum,origin);
    impl_->wav.open(path,rate,channels);
    auto *file = impl_->wav.get();
    sf_command(file,SFC_UPDATE_HEADER_NOW,nullptr,0);sf_write_sync(file);impl_->journal->initialise();
    auto *state = impl_.get();
    impl_->worker = std::thread([state] { state->drain(); });
}
AudioRecorder::~AudioRecorder() = default;
void AudioRecorder::push(const float *input, unsigned frames) noexcept {
    auto &s = *impl_;
    if (!s.accepting.load(std::memory_order_acquire))
        return;
    const auto progress=s.captureProgress.load(std::memory_order_relaxed);
    const auto start=Impl::capturedFrames(progress);
    auto count = std::min<std::uint64_t>(frames, s.maximum - start);
    if (count > s.capacity - (start - s.read.load(std::memory_order_acquire))) {
        s.dropped.fetch_add(frames);
        s.accepting.store(false);
        return;
    }
    float peak = 0;
    s.ringRuns(start, count, [&](float *target, std::size_t offset, std::size_t samples) {
        if (!input) {
            std::fill_n(target, samples, 0.f);
            return;
        }
        for (std::size_t i = 0; i < samples; ++i) {
            auto value = input[offset + i];
            if (!std::isfinite(value))
                value = 0;
            target[i] = value;
            peak = std::max(peak, std::abs(value));
        }
    });
    s.peak.store(peak, std::memory_order_relaxed);
    const auto padded=Impl::paddedFrames(progress)+(input?0:count);
    s.captureProgress.store(((start+count)<<32)|padded,std::memory_order_release);
    if (start + count >= s.maximum)
        s.accepting.store(false);
}
void AudioRecorder::endCapture() noexcept {if(impl_->manualPunch)impl_->punch.close(impl_->capturedFrames());impl_->accepting.store(false,std::memory_order_release);}
void AudioRecorder::finish(const std::optional<RecordingDeviceInterruption> &interruption) {
    if (!impl_->finished)
        impl_->close(interruption);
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
    return impl_->capturedFrames();
}
std::uint64_t AudioRecorder::droppedFrames() const {
    return impl_->dropped.load();
}
std::uint64_t AudioRecorder::paddedInputFrames() const {
    return Impl::paddedFrames(impl_->captureProgress.load(std::memory_order_acquire));
}
std::uint64_t AudioRecorder::queuedFrames() const {
    const auto consumed = impl_->read.load(std::memory_order_acquire);
    return impl_->capturedFrames() - consumed;
}
bool AudioRecorder::accepting() const {
    return impl_->accepting.load();
}
float AudioRecorder::peak() const {
    return impl_->peak.load();
}
std::uint64_t AudioRecorder::checkpointedFrames() const {return impl_->checkpointed.load(std::memory_order_acquire);}
bool AudioRecorder::recoveryHealthy() const {return !impl_->checkpointError.load();}
bool AudioRecorder::manualPunch() const noexcept{return impl_->manualPunch;}
bool AudioRecorder::requestPunch(bool in) noexcept{return impl_->manualPunch && impl_->accepting.load(std::memory_order_acquire) && impl_->punch.request(in);}
bool AudioRecorder::punchOpen() const noexcept{return impl_->manualPunch && impl_->punch.open();}
bool AudioRecorder::punchPending() const noexcept{return impl_->manualPunch && impl_->punch.pending();}
unsigned AudioRecorder::punchSegments() const noexcept{return impl_->manualPunch?impl_->punch.segments():0;}
void AudioRecorder::applyPunchRequest(std::uint64_t frame) noexcept{if(impl_->manualPunch)impl_->punch.apply(frame);}
void AudioRecorder::closePunch(std::uint64_t frame) noexcept{if(impl_->manualPunch)impl_->punch.close(frame);}
} // namespace cw
