// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/windows/WinMidiInput.h"
#include "core/Paths.h"
#define NOMINMAX
#include <windows.h>

#include <mmsystem.h>
#include <stdexcept>
#include <chrono>
#include "core/MidiRecordingClock.h"
namespace cw {
struct WinMidiInput::Impl {
    HMIDIIN handle = nullptr;
    MidiMessageQueue messages;
    std::uint64_t epochNs=0;
    static void CALLBACK callback(HMIDIIN, UINT event, DWORD_PTR context, DWORD_PTR data,
                                  DWORD_PTR timestamp) {
        auto *self = reinterpret_cast<Impl *>(context);
        if (event == MIM_DATA)
            self->messages.push(static_cast<std::uint32_t>(data),static_cast<std::uint32_t>(timestamp));
        else if (event == MIM_ERROR || event == MIM_MOREDATA)
            self->messages.fail();
    }
    ~Impl() {
        if (handle) {
            midiInStop(handle);
            midiInReset(handle);
            midiInClose(handle);
        }
    }
};
static void checkMidi(MMRESULT result) {
    if (result == MMSYSERR_NOERROR)
        return;
    wchar_t text[256]{};
    midiInGetErrorTextW(result, text, 256);
    throw std::runtime_error("MIDI input: " + pathToUtf8(std::filesystem::path(text)));
}
std::vector<MidiDevice> WinMidiInput::devices() {
    std::vector<MidiDevice> result;
    for (UINT id = 0; id < midiInGetNumDevs(); ++id) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(id, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
            result.push_back({id, pathToUtf8(std::filesystem::path(caps.szPname))});
    }
    return result;
}
WinMidiInput::WinMidiInput(unsigned id) : impl_(std::make_unique<Impl>()) {
    checkMidi(midiInOpen(&impl_->handle, id, reinterpret_cast<DWORD_PTR>(&Impl::callback),
                         reinterpret_cast<DWORD_PTR>(impl_.get()),
                         CALLBACK_FUNCTION | MIDI_IO_STATUS));
    impl_->epochNs=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    checkMidi(midiInStart(impl_->handle));
}
WinMidiInput::~WinMidiInput() = default;
std::optional<std::uint32_t> WinMidiInput::pop() {
    return impl_->messages.pop();
}
std::optional<MidiStampedMessage> WinMidiInput::popStamped(){
    auto message=impl_->messages.popStamped();if(message){const auto now=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());message->timestampNs=midiDriverTimestampNs(impl_->epochNs,message->driverMillis,now);}return message;
}
bool WinMidiInput::takeFailure() {
    return impl_->messages.takeFailure();
}
} // namespace cw
