// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Linux MIDI input through kernel raw MIDI devices (/dev/snd/midiC*D*). This
// needs neither libasound nor its headers; hardware keyboards appear here.
#include "platform/MidiInputPort.h"
#include "core/MidiRecordingClock.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <stdexcept>
#include <thread>
#include <unistd.h>
namespace cw {
namespace {
std::uint64_t nowNs() {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::filesystem::path devicePath(unsigned id) {
    return "/dev/snd/midiC" + std::to_string(id >> 8) + "D" + std::to_string(id & 255);
}
std::string deviceName(unsigned card, unsigned device) {
    std::ifstream info("/proc/asound/card" + std::to_string(card) + "/midi" + std::to_string(device));
    std::string name;
    if(info && std::getline(info, name) && !name.empty())return name;
    std::ifstream id("/proc/asound/card" + std::to_string(card) + "/id");
    if(id && std::getline(id, name) && !name.empty())return name + " MIDI " + std::to_string(device + 1);
    return "MIDI " + std::to_string(card) + ":" + std::to_string(device);
}
} // namespace
struct MidiInputPort::Impl {
    int fd = -1;
    MidiInputDispatch messages;
    MidiSysExInput sysExMessages;
    bool loopback=false;
    std::uint64_t epochNs = 0;
    std::atomic<bool> running{true};
    std::thread reader;
    // Running-status parser state.
    unsigned status = 0, expected = 0, count = 0;
    std::array<unsigned, 2> data{};
    bool sysex = false;
    void byte(unsigned char b) {
        if(b >= 0xf8)return; // realtime bytes may interleave anywhere
        if(sysex || b==0xf0 || b==0xf7){
            const auto stamp=nowNs();
            messages.deliverSysEx(sysExMessages,{&b,1},std::uint32_t((stamp-epochNs)/1000000),stamp);
            status=count=0; // System common cancels running status, even after F7.
            sysex=b!=0xf7 && (b<0x80 || b==0xf0);
            if(b<0x80 || b==0xf0 || b==0xf7)return;
        }
        if(b & 0x80) {
            sysex = false;
            if(b >= 0xf0) {status = 0;return;} // system common: not used
            status = b;count = 0;
            const unsigned type = b & 0xf0;
            expected = type == 0xc0 || type == 0xd0 ? 1 : 2;
            return;
        }
        if(sysex || !status)return;
        data[count++] = b;
        if(count < expected)return;
        count = 0;
        const auto stamp=nowNs();const auto millis=std::uint32_t((stamp-epochNs)/1000000);
        messages.deliver({std::uint32_t(status) | std::uint32_t(data[0]) << 8 | std::uint32_t(expected > 1 ? data[1] : 0) << 16,millis,stamp});
    }
    void run() {
        unsigned char buffer[256];
        while(running.load(std::memory_order_acquire)) {
            pollfd p{fd, POLLIN, 0};
            const int ready = ::poll(&p, 1, 100);
            if(ready < 0) {
                if(errno == EINTR)continue;
                break;
            }
            if(!ready)continue;
            const bool fault=(p.revents&(POLLERR|POLLHUP|POLLNVAL))!=0;
            if(!(p.revents&POLLIN)){
                if(fault)break;
                continue;
            }
            const auto n = ::read(fd, buffer, sizeof(buffer));
            if(n < 0) {
                if(errno==EINTR || (errno==EAGAIN && !fault))continue;
                break;
            }
            if(!n)break;
            for(ssize_t i = 0; i < n; ++i)byte(buffer[i]);
        }
        if(running.load(std::memory_order_acquire))messages.fail(sysExMessages);
    }
    void stopReceiving() noexcept {
        running.store(false, std::memory_order_release);
        if(reader.joinable())reader.join();
        if(fd >= 0){::close(fd);fd=-1;}
        sysExMessages.endStream();
    }
    ~Impl(){stopReceiving();}
};
std::vector<MidiDevice> MidiInputPort::devices() {
    std::vector<MidiDevice> result;
    std::error_code error;
    if(!std::filesystem::is_directory("/dev/snd", error))return result;
    for(const auto &entry : std::filesystem::directory_iterator("/dev/snd", error)) {
        const auto name = entry.path().filename().string();
        unsigned card = 0, device = 0;
        if(name.rfind("midiC", 0) != 0 || std::sscanf(name.c_str(), "midiC%uD%u", &card, &device) != 2 || card > 255 || device > 255)continue;
        result.push_back({card << 8 | device, deviceName(card, device)});
    }
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {return a.id < b.id;});
    return result;
}
MidiInputPort::MidiInputPort(unsigned id) : impl_(std::make_unique<Impl>()) {
    const auto path = devicePath(id);
    impl_->fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if(impl_->fd < 0)throw std::runtime_error("MIDI input: cannot open " + path.string() + ": " + std::strerror(errno));
    impl_->epochNs = nowNs();
    impl_->reader = std::thread([impl = impl_.get()] {impl->run();});
}
MidiInputPort::~MidiInputPort(){impl_->messages.setSink(nullptr,nullptr);}
void MidiInputPort::stopReceiving() noexcept {impl_->stopReceiving();}
std::optional<std::uint32_t> MidiInputPort::pop() {
    auto m=impl_->messages.pop();return m?std::optional<std::uint32_t>(m->packed):std::nullopt;
}
std::optional<MidiStampedMessage> MidiInputPort::popStamped(){return impl_->messages.pop();}
MidiInputPort::MidiInputPort():impl_(std::make_unique<Impl>()){impl_->loopback=true;}
std::unique_ptr<MidiInputPort> MidiInputPort::createLoopback(){return std::unique_ptr<MidiInputPort>(new MidiInputPort);}
bool MidiInputPort::inject(MidiStampedMessage m) noexcept {
    return impl_->loopback && impl_->running.load(std::memory_order_acquire) && impl_->messages.deliver(m);
}
std::optional<MidiSysExMessage> MidiInputPort::popSysEx(){return impl_->sysExMessages.pop();}
unsigned MidiInputPort::takeSysExErrors() noexcept {return impl_->sysExMessages.takeErrors();}
bool MidiInputPort::injectSysEx(std::span<const std::uint8_t> bytes,std::uint32_t millis,std::uint64_t ns,bool error,std::uint64_t completedAt) noexcept {
    if(!impl_->loopback || !impl_->running.load(std::memory_order_acquire))return false;
    return impl_->messages.deliverSysEx(impl_->sysExMessages,bytes,millis,ns,error,completedAt);
}
void MidiInputPort::setAudioSink(MidiInputDispatch::Sink sink,void *target,std::uint64_t generation) noexcept {impl_->messages.setSink(sink,target,generation);}
bool MidiInputPort::takeFailure() {
    return impl_->messages.takeFailure();
}
} // namespace cw
