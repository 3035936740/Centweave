// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>
namespace cw {
// Audio-owner clock for shared auxiliary history. Capacity alone is not
// evidence that samples have actually been recorded since the last reset.
class LatencyHistoryWindow {
    std::uint32_t capacity_=0,available_=0;
  public:
    void prepare(std::uint32_t capacity) noexcept {capacity_=capacity;available_=0;}
    void reset() noexcept {available_=0;}
    void advance(std::uint32_t frames) noexcept {available_+=std::min(capacity_-available_,frames);}
    std::uint32_t capacityFrames() const noexcept {return capacity_;}
    std::uint32_t availableFrames() const noexcept {return available_;}
    bool canRead(std::uint32_t delay) const noexcept {return delay<=available_;}
};
// Audio-owner tap into shared history; no storage, allocation or SDK access.
// The reader advances once per stereo frame, independently of callback size.
class LatencyHistoryTap {
    std::uint32_t delay_=0,previous_=0,remaining_=0,length_=0;
  public:
    void prepare(std::uint32_t frames) noexcept {delay_=previous_=frames;remaining_=length_=0;}
    void reset() noexcept {previous_=delay_;remaining_=length_=0;}
    std::uint32_t delayFrames() const noexcept {return delay_;}
    std::uint32_t previousFrames() const noexcept {return previous_;}
    bool transitioning() const noexcept {return remaining_!=0;}
    float mix() const noexcept {return remaining_?float(length_-remaining_+1)/float(length_):1.f;}
    void advance(std::uint32_t frames=1) noexcept {remaining_-=std::min(remaining_,frames);}
    bool canSetDelay(std::uint32_t frames,const LatencyHistoryWindow &history,std::uint32_t fade=64) const noexcept {
        return frames==delay_ || (frames<=480000 && fade<=480000 && !remaining_ && history.canRead(frames) && history.canRead(delay_));
    }
    bool setDelay(std::uint32_t frames,const LatencyHistoryWindow &history,std::uint32_t fade=64) noexcept {
        if(!canSetDelay(frames,history,fade))return false;
        retargetPrepared(frames,fade);
        return true;
    }
    // With pre-zeroed storage the engine can also fade from startup silence.
    // The graph owner must validate the new tap against the ring capacity.
    void retargetPrepared(std::uint32_t frames,std::uint32_t fade=64) noexcept {
        if(frames==delay_)return;
        previous_=delay_;delay_=frames;remaining_=length_=fade;
    }
};
// Owned by the processing thread after prepare(); control-thread changes require
// a stopped engine or an explicit audio-thread handoff.
class LatencyDelay {
    std::vector<float> ring_;
    std::size_t write_ = 0;
    std::uint32_t delay_ = 0, oldDelay_ = 0, history_ = 0;
    std::uint32_t fadeRemaining_ = 0, fadeLength_ = 0;

  public:
    // Preparation allocates; reserveFrames is opt-in to avoid multiplying an
    // arbitrary reserve across every source output and mixer path.
    void prepare(std::uint32_t frames, std::uint32_t reserveFrames = 0) {
        const auto capacity = std::max(frames, reserveFrames);
        if (capacity > 480000)
            throw std::runtime_error("Plugin latency exceeds supported 480000 samples");
        ring_.assign(std::size_t(capacity) * 2, 0);
        write_ = 0;
        delay_ = oldDelay_ = frames;
        history_ = fadeRemaining_ = fadeLength_ = 0;
    }
    void reset() {
        // Until the first wrap only the prefix has ever been overwritten.
        std::fill_n(ring_.begin(), std::min(ring_.size(), 2 * std::size_t(history_)), 0.f);
        write_ = 0;
        oldDelay_ = delay_;
        history_ = fadeRemaining_ = fadeLength_ = 0;
    }
    std::uint32_t capacityFrames() const noexcept {
        return static_cast<std::uint32_t>(ring_.size() / 2);
    }
    std::uint32_t delayFrames() const noexcept { return delay_; }
    bool transitioning() const noexcept { return fadeRemaining_ != 0; }
    // For coordinated graph edits using pre-zeroed, continuously written
    // storage. The caller validates capacity before publishing the edit.
    void retargetPrepared(std::uint32_t frames,std::uint32_t fadeFrames=0) noexcept {
        if(frames==delay_)return;
        oldDelay_=delay_;delay_=frames;
        fadeRemaining_=fadeLength_=fadeFrames;
    }
    // Allocation-free. Refuse missing history instead of treating unrecorded
    // input as silence. The caller must coordinate all paths in a graph; this
    // primitive alone does not change transport or automation latency.
    bool canSetDelay(std::uint32_t frames, std::uint32_t fadeFrames = 64) const noexcept {
        return frames == delay_ || (frames <= capacityFrames() && frames <= history_ && !fadeRemaining_ && fadeFrames <= 480000);
    }
    bool setDelay(std::uint32_t frames, std::uint32_t fadeFrames = 64) noexcept {
        if (!canSetDelay(frames, fadeFrames))return false;
        if (frames == delay_)return true;
        oldDelay_ = delay_;
        delay_ = frames;
        fadeLength_ = fadeRemaining_ = fadeFrames;
        return true;
    }
    // A stable tap at least one block behind the write cursor is independent
    // of this block's input. Pair readAhead() with remember() of the same size.
    bool canReadAhead(unsigned frames) const noexcept {
        return frames && !fadeRemaining_ && delay_>=frames;
    }
    // Distinct from recorded history. Before the first write both taps
    // can only return the zero padding installed by prepare() or reset().
    bool startsWithPadding(unsigned frames) const noexcept {
        return history_==0 && canReadAhead(frames);
    }
    void readAhead(float *stereo,unsigned frames) const noexcept {
        const auto size=ring_.size();
        const auto tap=(write_+size-std::size_t(delay_)*2)%size;
        const auto length=std::size_t(frames)*2;
        const auto first=std::min(length,size-tap);
        std::copy_n(ring_.data()+tap,first,stereo);
        std::copy_n(ring_.data(),length-first,stereo+first);
    }
    // Record unprocessed input in a standby ring while the active tap keeps playing.
    void remember(const float *stereo, int frames) noexcept {
        if(ring_.empty() || frames<=0)return;
        const auto capacity=capacityFrames(),count=std::uint32_t(frames);
        const auto retained=std::min(capacity,count);
        const auto skipped=count-retained;
        if(skipped)write_=(write_+std::size_t(skipped%capacity)*2)%ring_.size();
        const auto *input=stereo+std::size_t(skipped)*2;
        const auto length=std::size_t(retained)*2;
        const auto first=std::min(length,ring_.size()-write_);
        std::copy_n(input,first,ring_.data()+write_);
        std::copy_n(input+first,length-first,ring_.data());
        write_+=length;
        if(write_>=ring_.size())write_-=ring_.size();
        history_+=std::min(capacity-history_,count);
    }
    bool hasPreparedHistory() const noexcept {return history_>=delay_;}
    void swapHistory(LatencyDelay &standby) noexcept {
        ring_.swap(standby.ring_);
        std::swap(write_,standby.write_);
        std::swap(history_,standby.history_);
    }
    void process(float *stereo, int frames) noexcept {
        if (ring_.empty() || frames <= 0)
            return;
        const auto capacity = capacityFrames();
        if (!fadeRemaining_ && !delay_) {
            remember(stereo,frames);
            return;
        }
        if (!fadeRemaining_ && delay_ == capacity) {
            for (int i = 0; i < frames; ++i) {
                std::swap(stereo[2 * i], ring_[write_]);
                std::swap(stereo[2 * i + 1], ring_[write_ + 1]);
                write_ += 2;
                if (write_ == ring_.size())
                    write_ = 0;
            }
        } else if (!fadeRemaining_) {
            // Read old audio before writing each input sample. Bounding the
            // run by both wrap points keeps short-delay feedback within the
            // chunk correct without checking ring boundaries per frame.
            const auto size = ring_.size();
            auto tap = (write_ + size - std::size_t(delay_) * 2) % size;
            auto remaining = std::size_t(frames) * 2;
            while (remaining) {
                const auto count = std::min({remaining, size - tap, size - write_});
                for (std::size_t i = 0; i < count; ++i) {
                    const auto input = stereo[i];
                    stereo[i] = ring_[tap + i];
                    ring_[write_ + i] = input;
                }
                stereo += count;
                remaining -= count;
                tap += count;
                write_ += count;
                if (tap == size) tap = 0;
                if (write_ == size) write_ = 0;
            }
        } else {
            auto tap = (write_ + ring_.size() - std::size_t(delay_) * 2) % ring_.size();
            auto oldTap = (write_ + ring_.size() - std::size_t(oldDelay_) * 2) % ring_.size();
            for (int i = 0; i < frames; ++i) {
                const float left = stereo[2 * i], right = stereo[2 * i + 1];
                float outLeft = delay_ ? ring_[tap] : left;
                float outRight = delay_ ? ring_[tap + 1] : right;
                if (fadeRemaining_) {
                    const float mix = float(fadeLength_ - fadeRemaining_ + 1) / float(fadeLength_);
                    const float priorLeft = oldDelay_ ? ring_[oldTap] : left;
                    const float priorRight = oldDelay_ ? ring_[oldTap + 1] : right;
                    outLeft = priorLeft + (outLeft - priorLeft) * mix;
                    outRight = priorRight + (outRight - priorRight) * mix;
                    --fadeRemaining_;
                }
                ring_[write_] = left;
                ring_[write_ + 1] = right;
                stereo[2 * i] = outLeft;
                stereo[2 * i + 1] = outRight;
                write_ += 2;
                tap += 2;
                oldTap += 2;
                if (write_ == ring_.size()) write_ = 0;
                if (tap == ring_.size()) tap = 0;
                if (oldTap == ring_.size()) oldTap = 0;
            }
        }
        history_ += std::min(capacity - history_, static_cast<std::uint32_t>(frames));
    }
};
} // namespace cw
