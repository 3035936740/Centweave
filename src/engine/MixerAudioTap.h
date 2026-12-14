// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace cw {
enum class MixerTapPoint : unsigned {Eq, Compressor, Delay, Reverb};

template<unsigned WindowFrames>
class StereoAudioTap {
  public:
    static constexpr unsigned frames = WindowFrames;
    using Stereo = std::array<float, frames * 2>;
    struct Source {std::uint32_t ticket;unsigned bus;MixerTapPoint point;};

    void select(unsigned bus, MixerTapPoint point) noexcept {
        const unsigned code = bus < 33 ? 1 + bus * 4 + unsigned(point) : 0;
        const auto prior = request_.load(std::memory_order_relaxed);
        if ((prior & 255) != code)
            request_.store(((prior & ~255u) + 256u) | code, std::memory_order_release);
    }
    Source source() const noexcept {
        const auto ticket = request_.load(std::memory_order_acquire);
        const unsigned code = ticket & 255;
        return {ticket, code ? (code - 1) / 4 : 33,
                code ? MixerTapPoint((code - 1) % 4) : MixerTapPoint::Eq};
    }
    void write(Source source, const float *stereo, unsigned count) noexcept {
        if (source.ticket != writing_) {
            writing_ = source.ticket;
            first_ = end_;
        }
        for (unsigned i = 0; i < count; ++i) {
            const auto pos = ((end_ + i) % capacity) * 2;
            for (unsigned channel = 0; channel < 2; ++channel)
                samples_[pos + channel].store(stereo[i * 2 + channel], std::memory_order_relaxed);
        }
        end_ += count;
        firstPublished_.store(first_, std::memory_order_relaxed);
        endPublished_.store(end_, std::memory_order_release);
        published_.store(writing_, std::memory_order_release);
    }
    bool read(Stereo &out, unsigned *validFrames = nullptr) const noexcept {
        const auto ticket = request_.load(std::memory_order_acquire);
        if (!(ticket & 255) || published_.load(std::memory_order_acquire) != ticket) return false;
        const auto end = endPublished_.load(std::memory_order_acquire);
        const auto first = firstPublished_.load(std::memory_order_relaxed);
        if (end < first) return false;
        const auto count = std::min<std::uint64_t>(frames, end - first);
        if (validFrames) *validFrames = unsigned(count);
        std::fill_n(out.begin(), (frames - count) * 2, 0.f);
        for (std::uint64_t i = 0; i < count; ++i) {
            const auto pos = ((end - count + i) % capacity) * 2;
            for (unsigned channel = 0; channel < 2; ++channel)
                out[(frames - count + i) * 2 + channel] = samples_[pos + channel].load(std::memory_order_relaxed);
        }
        const auto after = endPublished_.load(std::memory_order_acquire);
        return after - end < capacity - frames && request_.load(std::memory_order_acquire) == ticket;
    }

  private:
    static constexpr unsigned capacity = frames * 2;
    static_assert(std::atomic<float>::is_always_lock_free);
    std::array<std::atomic<float>, capacity * 2> samples_{};
    std::atomic<std::uint32_t> request_{0}, published_{0};
    std::atomic<std::uint64_t> firstPublished_{0}, endPublished_{0};
    std::uint32_t writing_ = 0;
    std::uint64_t first_ = 0, end_ = 0;
};
using MixerAudioTap = StereoAudioTap<4096>;
using OutputAudioTap = StereoAudioTap<32768>;
}
