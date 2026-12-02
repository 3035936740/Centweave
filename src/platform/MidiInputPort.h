// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInputDispatch.h"
#include "core/MidiSysEx.h"
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
namespace cw {
struct MidiDevice {
    unsigned id;
    std::string name;
    std::string deviceInterface{};
};
#ifdef _WIN32
class WinMidiPortError final:public std::runtime_error {
public:
    const std::string operation;
    const unsigned portId,result;
    WinMidiPortError(std::string operation,unsigned portId,unsigned result,const std::string &driverMessage);
};
struct MidiLoopbackTiming {
    double medianMs=0, spreadMs=0;
    std::array<double,9> samplesMs{};
};
std::vector<MidiDevice> midiLoopbackOutputs();
MidiLoopbackTiming measureMidiLoopback(const MidiDevice &input,const MidiDevice &output);
struct MidiSysExLoopbackSample {
    unsigned bytes=0;
    double completionMs=0;
};
std::array<MidiSysExLoopbackSample,3> measureMidiSysExLoopback(const MidiDevice &input,const MidiDevice &output);
#endif
class MidiInputPort {
    struct Impl;
    std::unique_ptr<Impl> impl_;
    MidiInputPort();
#ifdef _WIN32
    MidiInputPort(unsigned id,const MidiDevice *expected);
#endif

  public:
    static std::vector<MidiDevice> devices();
    explicit MidiInputPort(unsigned id);
#ifdef _WIN32
    explicit MidiInputPort(const MidiDevice &,bool requireUnique=false);
#endif
    ~MidiInputPort();
    void stopReceiving() noexcept; // Owner thread. Closes the device and preserves the input queues.
    std::optional<std::uint32_t> pop();
    std::optional<MidiStampedMessage> popStamped();
    bool takeFailure();
    void setAudioSink(MidiInputDispatch::Sink,void *,std::uint64_t generation=0) noexcept;
    // Deterministic diagnostic input through the same dispatch as the physical callback.
    static std::unique_ptr<MidiInputPort> createLoopback();
    bool inject(MidiStampedMessage) noexcept; // Only loopback ports accept injection.
    std::optional<MidiSysExMessage> popSysEx();
    unsigned takeSysExErrors() noexcept;
    bool injectSysEx(std::span<const std::uint8_t>,std::uint32_t driverMillis,
                     std::uint64_t timestampNs,bool driverError=false,std::uint64_t completedAtNs=0) noexcept;
};
} // namespace cw
