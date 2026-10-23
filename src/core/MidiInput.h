// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
namespace cw {
struct MidiMessage {
    unsigned status = 0, key = 0, value = 0;
};
inline std::optional<MidiMessage> decodeMidi(std::uint32_t packed) {
    unsigned status = packed & 255, key = (packed >> 8) & 255, value = (packed >> 16) & 255;
    auto type = status & 240;
    if ((type != 128 && type != 144 && type != 176 && type != 160 && type != 208 && type != 224) || key > 127 || value > 127)
        return {};
    return MidiMessage{status, key, type==208?0:value};
}
struct MidiStampedMessage {std::uint32_t packed=0,driverMillis=0;std::uint64_t timestampNs=0;};
class MidiMessageQueue {
    std::array<MidiStampedMessage, 256> values_{};
    std::atomic<unsigned> write_{0}, read_{0};
    std::atomic_flag producer_ = ATOMIC_FLAG_INIT;
    std::atomic<bool> failed_{false};

  public:
    bool push(std::uint32_t value,std::uint32_t driverMillis=0) noexcept {
        if (producer_.test_and_set(std::memory_order_acquire)) {
            failed_ = true;
            return false;
        }
        auto write = write_.load(std::memory_order_relaxed), next = (write + 1) % 256;
        bool accepted = next != read_.load(std::memory_order_acquire);
        if (accepted) {
            values_[write] = {value,driverMillis,0};
            write_.store(next, std::memory_order_release);
        } else
            failed_ = true;
        producer_.clear(std::memory_order_release);
        return accepted;
    }
    std::optional<MidiStampedMessage> popStamped() noexcept {
        auto read = read_.load(std::memory_order_relaxed);
        if (read == write_.load(std::memory_order_acquire))
            return {};
        auto value = values_[read];
        read_.store((read + 1) % 256, std::memory_order_release);
        return value;
    }
    void fail() noexcept {
        failed_.store(true, std::memory_order_release);
    }
    std::optional<std::uint32_t> pop() noexcept {auto value=popStamped();return value?std::optional<std::uint32_t>(value->packed):std::nullopt;}
    bool takeFailure() noexcept {
        return failed_.exchange(false, std::memory_order_acq_rel);
    }
};
struct MidiAction {
    std::uint64_t id;
    unsigned key;
    double velocity;
    bool on;
};
struct MidiExpression {std::uint64_t id;unsigned key;double value;bool brightness;double pitchCents=0;bool pitch=false;};
class MidiPerformance {
    struct Key {
        std::uint64_t id = 0;
        bool released = false;
    };
    std::array<Key, 2048> keys_{};
    std::array<bool, 16> sustain_{};
    struct ChannelPitch {unsigned bend=8192,msb=127,lsb=127,semitones=2,cents=0;};
    std::array<ChannelPitch,16> pitch_{};
    struct ChannelExpression {double pressure=0,brightness=64./127;bool pressureReceived=false,brightnessReceived=false;};
    std::array<ChannelExpression,16> controls_{};
    std::uint64_t counter_ = 1;
    unsigned count_ = 0;

  public:
    using Sink = std::function<void(MidiAction)>;
    using ExpressionSink = std::function<void(MidiExpression)>;
    unsigned voices() const {
        return count_;
    }
    void release(unsigned channel, unsigned key, const Sink &sink) {
        auto &voice = keys_[channel * 128 + key];
        if (voice.id) {
            sink({voice.id, key, 0, false});
            voice = {};
            --count_;
        }
    }
    void panic(const Sink &sink) {
        for (unsigned c = 0; c < 16; ++c)
            for (unsigned k = 0; k < 128; ++k)
                release(c, k, sink);
        sustain_.fill(false);pitch_.fill(ChannelPitch{});controls_.fill(ChannelExpression{});
    }
    void dispatch(MidiMessage message, const Sink &sink, const ExpressionSink &expression = {}) {
        if (message.key > 127 || message.value > 127)
            return;
        unsigned channel = message.status & 15, type = message.status & 240;
        auto &pitch=pitch_[channel];
        auto bendCents=[&]{return (double(pitch.bend)-8192)/8192*(pitch.semitones*100.+pitch.cents);};
        auto sendPitch=[&]{if(expression)for(unsigned k=0;k<128;++k){const auto &voice=keys_[channel*128+k];if(voice.id)expression({voice.id,k,0,false,bendCents(),true});}};
        if(type==224){pitch.bend=message.key|(message.value<<7);sendPitch();return;}
        if(type==176){
            if(message.key==101){pitch.msb=message.value;return;}
            if(message.key==100){pitch.lsb=message.value;return;}
            if((message.key==6 || message.key==38) && pitch.msb==0 && pitch.lsb==0){
                if(message.key==6)pitch.semitones=message.value;
                else if(message.value<=99)pitch.cents=message.value;
                sendPitch();return;
            }
            if(message.key==121){
                pitch.bend=8192;pitch.msb=pitch.lsb=127;sendPitch();controls_[channel]=ChannelExpression{};
                if(expression)for(unsigned k=0;k<128;++k){const auto &voice=keys_[channel*128+k];if(voice.id){expression({voice.id,k,0,false});expression({voice.id,k,64./127,true});}}
            }
        }
        if(type==160 || type==208 || (type==176 && message.key==74)){
            const double value=double(type==208?message.key:message.value)/127;
            if(type==208){controls_[channel].pressure=value;controls_[channel].pressureReceived=true;}
            if(type==176){controls_[channel].brightness=value;controls_[channel].brightnessReceived=true;}
            if(!expression)return;
            if(type==160){const auto &voice=keys_[channel*128+message.key];if(voice.id)expression({voice.id,message.key,value,false});}
            else for(unsigned k=0;k<128;++k){const auto &voice=keys_[channel*128+k];if(voice.id)expression({voice.id,k,value,type==176});}
            return;
        }
        auto &key = keys_[channel * 128 + message.key];
        if (type == 144 && message.value) {
            release(channel, message.key, sink);
            if (count_ >= 32)
                return;
            key.id = (std::uint64_t(1) << 62) | counter_++;
            key.released = false;
            ++count_;
            sink({key.id, message.key, double(message.value) / 127, true});
            if(expression && pitch.bend!=8192)expression({key.id,message.key,0,false,bendCents(),true});
            if(expression){const auto &control=controls_[channel];
                if(control.pressureReceived)expression({key.id,message.key,control.pressure,false});
                if(control.brightnessReceived)expression({key.id,message.key,control.brightness,true});
            }
        } else if (type == 128 || (type == 144 && !message.value)) {
            if (sustain_[channel])
                key.released = true;
            else
                release(channel, message.key, sink);
        } else if (type == 176) {
            if (message.key == 64 || message.key == 121) {
                sustain_[channel] = message.key == 64 && message.value >= 64;
                if (!sustain_[channel])
                    for (unsigned k = 0; k < 128; ++k)
                        if (keys_[channel * 128 + k].released)
                            release(channel, k, sink);
            } else if (message.key == 120 || message.key == 123) {
                for (unsigned k = 0; k < 128; ++k) {
                    if (message.key == 123 && sustain_[channel])
                        keys_[channel * 128 + k].released = true;
                    else
                        release(channel, k, sink);
                }
            }
        }
    }
};
} // namespace cw
