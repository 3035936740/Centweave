// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/MidiInputPort.h"
#include "core/Paths.h"
#define NOMINMAX
#include <windows.h>

#include <mmsystem.h>
#include <mmddk.h>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <utility>
#include "core/MidiRecordingClock.h"
#include "platform/windows/WinMidiLongInput.h"
namespace cw {
WinMidiPortError::WinMidiPortError(std::string operation,unsigned portId,unsigned result,const std::string &driverMessage):
    std::runtime_error("MIDI #"+std::to_string(portId)+" / "+operation+" / WinMM "+std::to_string(result)+
                       (driverMessage.empty()?"":" - "+driverMessage)),
    operation(std::move(operation)),portId(portId),result(result){}
namespace {
std::uint64_t midiClockNs() noexcept {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::string midiDeviceInterface(auto message,auto device) {
    ULONG bytes = 0;
    if (message(device, DRV_QUERYDEVICEINTERFACESIZE, reinterpret_cast<DWORD_PTR>(&bytes), 0) != MMSYSERR_NOERROR ||
        bytes < sizeof(wchar_t) || bytes > 32768 || bytes % sizeof(wchar_t))
        return {};
    std::wstring interfaceName(bytes / sizeof(wchar_t), L'\0');
    if (message(device, DRV_QUERYDEVICEINTERFACE, reinterpret_cast<DWORD_PTR>(interfaceName.data()), bytes) != MMSYSERR_NOERROR)
        return {};
    const auto end = interfaceName.find(L'\0');
    if (end == std::wstring::npos || end == 0) return {};
    interfaceName.resize(end);
    return pathToUtf8(std::filesystem::path(interfaceName));
}
[[noreturn]] void changedMidiPort(){
    throw std::runtime_error("The selected MIDI port changed or is ambiguous. Refresh devices and try again.");
}
unsigned resolveMidiDeviceId(const MidiDevice &selected,std::span<const MidiDevice> devices,bool requireUnique){
    const auto *match=findWinMidiDevice(selected,devices,requireUnique);
    if(!match)changedMidiPort();
    return match->id;
}
void checkWinMidi(MMRESULT result,const char *operation,unsigned portId,bool output=false){
    if(result==MMSYSERR_NOERROR)return;
    wchar_t text[256]{};
    if(output)midiOutGetErrorTextW(result,text,256);
    else midiInGetErrorTextW(result,text,256);
    throw WinMidiPortError(operation,portId,result,pathToUtf8(std::filesystem::path(text)));
}
unsigned openMidiLoopbackOutput(HMIDIOUT &handle,const MidiDevice &selected,DWORD_PTR callback,DWORD_PTR context,DWORD mode){
    const auto id=resolveMidiDeviceId(selected,midiLoopbackOutputs(),true);
    checkWinMidi(midiOutOpen(&handle,id,callback,context,mode),"midiOutOpen",id,true);
    UINT actualId=0;
    MIDIOUTCAPSW caps{};
    checkWinMidi(midiOutGetID(handle,&actualId),"midiOutGetID",id,true);
    checkWinMidi(midiOutGetDevCapsW(reinterpret_cast<UINT_PTR>(handle),&caps,sizeof(caps)),"midiOutGetDevCapsW",actualId,true);
    if(caps.wTechnology!=MOD_MIDIPORT || pathToUtf8(std::filesystem::path(caps.szPname))!=selected.name ||
       midiDeviceInterface(midiOutMessage,reinterpret_cast<HMIDIOUT>(UINT_PTR(actualId)))!=selected.deviceInterface)
        changedMidiPort();
    return actualId;
}
class SysExProbeOutput {
    struct State {
        HMIDIOUT handle=nullptr;
        HANDLE completed=nullptr;
        MIDIHDR header{};
        std::array<std::uint8_t,maxMidiSysExBytes> bytes{};
        unsigned portId=0;
        bool prepared=false,queued=false;
    };
    std::unique_ptr<State> state_=std::make_unique<State>();
    static void CALLBACK callback(HMIDIOUT,UINT event,DWORD_PTR context,DWORD_PTR buffer,DWORD_PTR){
        auto &state=*reinterpret_cast<State *>(context);
        if(event==MOM_DONE && buffer==reinterpret_cast<DWORD_PTR>(&state.header))SetEvent(state.completed);
    }
public:
    SysExProbeOutput()=default;
    SysExProbeOutput(const SysExProbeOutput &)=delete;
    SysExProbeOutput &operator=(const SysExProbeOutput &)=delete;
    void open(const MidiDevice &selected){
        auto &state=*state_;
        state.completed=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!state.completed)throw std::runtime_error("Could not create MIDI SysEx output completion event.");
        state.portId=openMidiLoopbackOutput(state.handle,selected,reinterpret_cast<DWORD_PTR>(&callback),
                                           reinterpret_cast<DWORD_PTR>(&state),CALLBACK_FUNCTION);
    }
    ~SysExProbeOutput(){
        auto &state=*state_;
        if(state.handle){
            if(state.queued)midiOutReset(state.handle);
            const bool unprepared=!state.prepared ||
                midiOutUnprepareHeader(state.handle,&state.header,sizeof(MIDIHDR))==MMSYSERR_NOERROR;
            // A failed driver must not retain a pointer to freed callback or
            // buffer storage. This probe runs in a short-lived CLI process.
            if(!unprepared || midiOutClose(state.handle)!=MMSYSERR_NOERROR){
                (void)state_.release();return;
            }
        }
        if(state.completed)CloseHandle(state.completed);
    }
    std::uint64_t send(std::span<const std::uint8_t> bytes){
        auto &state=*state_;
        state.header={};
        state.header.lpData=reinterpret_cast<LPSTR>(state.bytes.data());
        state.header.dwBufferLength=DWORD(bytes.size());
        std::copy(bytes.begin(),bytes.end(),state.bytes.begin());
        checkWinMidi(midiOutPrepareHeader(state.handle,&state.header,sizeof(MIDIHDR)),"midiOutPrepareHeader",state.portId,true);
        state.prepared=true;
        const auto sent=midiClockNs();
        checkWinMidi(midiOutLongMsg(state.handle,&state.header,sizeof(MIDIHDR)),"midiOutLongMsg",state.portId,true);
        state.queued=true;
        return sent;
    }
    bool completed(){
        auto &state=*state_;
        if(!state.queued)return true;
        const auto status=WaitForSingleObject(state.completed,0);
        if(status==WAIT_TIMEOUT)return false;
        if(status!=WAIT_OBJECT_0)throw std::runtime_error("Could not wait for MIDI SysEx output completion.");
        state.queued=false;
        checkWinMidi(midiOutUnprepareHeader(state.handle,&state.header,sizeof(MIDIHDR)),"midiOutUnprepareHeader",state.portId,true);
        state.prepared=false;
        return true;
    }
};
}
struct MidiInputPort::Impl {
    HMIDIIN handle = nullptr;
    MidiInputDispatch messages;
    MidiSysExInput sysex;
    struct LongBuffer {
        MIDIHDR header{};
        std::array<char,4096> bytes{};
        std::atomic<bool> returned{false};
        WinMidiLongBufferRetry retry;
        bool prepared=false;
    };
    std::array<LongBuffer,16> longBuffers;
    std::atomic<WinMidiInputPhase> phase{WinMidiInputPhase::Receiving};
    std::atomic<unsigned> callbacks{0};
    std::jthread recycler;
    bool loopback=false;
    std::atomic<std::uint64_t> epochNs{0};
    static void CALLBACK callback(HMIDIIN, UINT event, DWORD_PTR context, DWORD_PTR data,
                                  DWORD_PTR timestamp) {
        auto *self = reinterpret_cast<Impl *>(context);
        self->callbacks.fetch_add(1,std::memory_order_acq_rel);
        struct CallbackExit {
            std::atomic<unsigned> &count;
            ~CallbackExit(){count.fetch_sub(1,std::memory_order_release);}
        } exit{self->callbacks};
        const auto epoch=self->epochNs.load(std::memory_order_acquire);
        dispatchWinMidiInputCallback(self->phase,event,data,static_cast<std::uint32_t>(timestamp),
            epoch,epoch?midiClockNs():0,self->messages,self->sysex,self->longBuffers);
    }
    void stopReceiving() noexcept {
        auto receiving=WinMidiInputPhase::Receiving;
        phase.compare_exchange_strong(receiving,WinMidiInputPhase::Draining,std::memory_order_acq_rel);
        recycler.request_stop();
        if(recycler.joinable())recycler.join(); // No requeue races stop/reset/close.
        bool closed=closeWinMidiInput(handle,longBuffers,phase);
        if(phase.exchange(WinMidiInputPhase::Closed,std::memory_order_acq_rel)==WinMidiInputPhase::DriverClosed){
            handle=nullptr;
            closed=true;
        }
        // The terminal notification may have woken the GUI before returning.
        while(callbacks.load(std::memory_order_acquire))std::this_thread::yield();
        if(!closed)messages.fail(sysex);
        sysex.endStream();
    }
    static void dispose(std::unique_ptr<Impl> &self) noexcept {
        self->messages.setSink(nullptr,nullptr);
        self->stopReceiving();
        // A final failure must leave the driver-owned buffers and callback
        // context valid until process exit, even after a failed open.
        if(self->handle)(void)self.release();
    }
};
std::vector<MidiDevice> MidiInputPort::devices() {
    std::vector<MidiDevice> result;
    for (UINT id = 0; id < midiInGetNumDevs(); ++id) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(id, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
            result.push_back({id,pathToUtf8(std::filesystem::path(caps.szPname)),
                midiDeviceInterface(midiInMessage,reinterpret_cast<HMIDIIN>(UINT_PTR(id)))});
    }
    return result;
}
MidiInputPort::MidiInputPort(unsigned id):MidiInputPort(id,nullptr){}
MidiInputPort::MidiInputPort(const MidiDevice &selected,bool requireUnique):
    MidiInputPort(resolveMidiDeviceId(selected,devices(),requireUnique),&selected){}
MidiInputPort::MidiInputPort(unsigned id,const MidiDevice *expected):impl_(std::make_unique<Impl>()){
    try {
        checkWinMidi(midiInOpen(&impl_->handle, id, reinterpret_cast<DWORD_PTR>(&Impl::callback),
                             reinterpret_cast<DWORD_PTR>(impl_.get()),
                             CALLBACK_FUNCTION | MIDI_IO_STATUS),"midiInOpen",id);
        const auto checkInputOpen=[&]{
            if(impl_->phase.load(std::memory_order_acquire)==WinMidiInputPhase::DriverClosed)
                checkWinMidi(MMSYSERR_INVALHANDLE,"MIM_CLOSE during MIDI setup",id);
        };
        checkInputOpen();
        if(expected){
            UINT actualId=0;
            MIDIINCAPSW caps{};
            checkWinMidi(midiInGetID(impl_->handle,&actualId),"midiInGetID",id);
            checkWinMidi(midiInGetDevCapsW(reinterpret_cast<UINT_PTR>(impl_->handle),&caps,sizeof(caps)),"midiInGetDevCapsW",actualId);
            if(pathToUtf8(std::filesystem::path(caps.szPname))!=expected->name ||
               midiDeviceInterface(midiInMessage,reinterpret_cast<HMIDIIN>(UINT_PTR(actualId)))!=expected->deviceInterface)
                changedMidiPort();
            id=actualId;
        }
        for(auto &buffer:impl_->longBuffers){
            buffer.header.lpData=buffer.bytes.data();buffer.header.dwBufferLength=DWORD(buffer.bytes.size());
            checkWinMidi(midiInPrepareHeader(impl_->handle,&buffer.header,sizeof(MIDIHDR)),"midiInPrepareHeader",id);
            buffer.prepared=true;
            checkWinMidi(midiInAddBuffer(impl_->handle,&buffer.header,sizeof(MIDIHDR)),"midiInAddBuffer",id);
        }
        impl_->recycler=std::jthread([self=impl_.get()](std::stop_token stop){
            while(!stop.stop_requested() &&
                  self->phase.load(std::memory_order_acquire)==WinMidiInputPhase::Receiving){
                if(!recycleWinMidiLongBuffers(self->longBuffers,self->phase,std::chrono::steady_clock::now(),
                        self->messages,self->sysex,[self](MIDIHDR *header)noexcept{
                            return midiInAddBuffer(self->handle,header,sizeof(MIDIHDR));
                        }))return;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        // midiInStart may dispatch input before returning. Publish the epoch
        // before calling it, after opening the driver and preparing its buffers.
        checkInputOpen();
        impl_->epochNs.store(midiClockNs(),std::memory_order_release);
        checkWinMidi(midiInStart(impl_->handle),"midiInStart",id);
        checkInputOpen();
    }catch(...){Impl::dispose(impl_);throw;}
}
MidiInputPort::~MidiInputPort(){Impl::dispose(impl_);}
void MidiInputPort::stopReceiving() noexcept {impl_->stopReceiving();}
std::optional<std::uint32_t> MidiInputPort::pop() {
    auto m=impl_->messages.pop();return m?std::optional<std::uint32_t>(m->packed):std::nullopt;
}
std::optional<MidiStampedMessage> MidiInputPort::popStamped(){return impl_->messages.pop();}
MidiInputPort::MidiInputPort():impl_(std::make_unique<Impl>()){impl_->loopback=true;}
std::unique_ptr<MidiInputPort> MidiInputPort::createLoopback(){return std::unique_ptr<MidiInputPort>(new MidiInputPort);}
bool MidiInputPort::inject(MidiStampedMessage m) noexcept {
    return impl_->loopback && impl_->phase.load(std::memory_order_acquire)==WinMidiInputPhase::Receiving && impl_->messages.deliver(m);
}
std::optional<MidiSysExMessage> MidiInputPort::popSysEx(){return impl_->sysex.pop();}
unsigned MidiInputPort::takeSysExErrors() noexcept {return impl_->sysex.takeErrors();}
bool MidiInputPort::injectSysEx(std::span<const std::uint8_t> bytes,std::uint32_t millis,std::uint64_t ns,bool error,std::uint64_t completedAt) noexcept {
    if(!impl_->loopback || impl_->phase.load(std::memory_order_acquire)!=WinMidiInputPhase::Receiving)return false;
    return impl_->messages.deliverSysEx(impl_->sysex,bytes,millis,ns,error,completedAt);
}
void MidiInputPort::setAudioSink(MidiInputDispatch::Sink sink,void *target,std::uint64_t generation) noexcept {impl_->messages.setSink(sink,target,generation);}
bool MidiInputPort::takeFailure() {
    return impl_->messages.takeFailure();
}
std::vector<MidiDevice> midiLoopbackOutputs() {
    std::vector<MidiDevice> result;
    for(UINT id=0;id<midiOutGetNumDevs();++id){
        MIDIOUTCAPSW caps{};
        if(midiOutGetDevCapsW(id,&caps,sizeof(caps))==MMSYSERR_NOERROR && caps.wTechnology==MOD_MIDIPORT)
            result.push_back({id,pathToUtf8(std::filesystem::path(caps.szPname)),
                midiDeviceInterface(midiOutMessage,reinterpret_cast<HMIDIOUT>(UINT_PTR(id)))});
    }
    return result;
}
MidiLoopbackTiming measureMidiLoopback(const MidiDevice &selectedInput,const MidiDevice &selectedOutput) {
    using namespace std::chrono_literals;
    std::random_device entropy;
    const auto challenge=makeMidiLoopbackChallenge(entropy);
    MidiInputPort input(selectedInput,true); // Dedicated probe, with no audition or project sink.
    struct Output {
        HMIDIOUT handle=nullptr;
        ~Output(){if(handle)midiOutClose(handle);}
    } output;
    const auto outputId=openMidiLoopbackOutput(output.handle,selectedOutput,0,0,CALLBACK_NULL);
    MidiLoopbackTiming result;
    for(unsigned i=0;i<challenge.size();++i){
        const auto packed=challenge[i];
        const auto sent=midiClockNs();
        checkWinMidi(midiOutShortMsg(output.handle,packed),"midiOutShortMsg",outputId,true);
        const auto delay=waitForMidiLoopbackReply(packed,sent,[&]{
            if(input.takeFailure())throw std::runtime_error("MIDI loopback input overflow or driver error.");
            return input.popStamped();
        },midiClockNs,[]{std::this_thread::sleep_for(1ms);});
        if(!delay)throw std::runtime_error("MIDI loopback timed out. No matching message returned. Check the physical MIDI OUT-to-IN connection and selected ports.");
        result.samplesMs[i]=*delay;
        std::this_thread::sleep_for(20ms);
    }
    auto samples=result.samplesMs;
    std::sort(samples.begin(),samples.end());
    result.medianMs=samples[samples.size()/2];result.spreadMs=samples.back()-samples.front();
    return result;
}
void sendMidiIdentityRequest(const MidiDevice &selectedOutput){
    constexpr std::array<std::uint8_t,6> request{0xf0,0x7e,0x7f,0x06,0x01,0xf7};
    SysExProbeOutput output;
    output.open(selectedOutput);
    const auto sent=output.send(request);
    while(!output.completed()){
        if(midiClockNs()-sent>=1000000000ull)
            throw std::runtime_error("MIDI device inquiry timed out waiting for output completion.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

std::array<MidiSysExLoopbackSample,3> measureMidiSysExLoopback(const MidiDevice &selectedInput,const MidiDevice &selectedOutput){
    using namespace std::chrono_literals;
    MidiInputPort input(selectedInput,true);
    SysExProbeOutput output;output.open(selectedOutput);
    std::array<MidiSysExLoopbackSample,3> result{{{16},{maxMidiSysExBytes},{23}}};
    const auto nonce=midiClockNs();
    for(std::size_t i=0;i<result.size();++i){
        auto &sample=result[i];
        std::vector<std::uint8_t> bytes(sample.bytes);
        bytes.front()=0xf0;bytes[1]=0x7d;bytes[2]=std::uint8_t(i);
        for(unsigned j=0;j<9;++j)bytes[3+j]=std::uint8_t((nonce>>(7*j))&0x7f);
        for(std::size_t j=12;j+1<bytes.size();++j)bytes[j]=std::uint8_t((j*31+i)&0x7f);
        bytes.back()=0xf7;
        const auto sent=output.send(bytes);
        // DIN MIDI needs about 5.25 seconds for a full 16 KiB packet.
        const auto budgetNs=1000000000ull+std::uint64_t(bytes.size())*450000ull;
        bool received=false;
        while(midiClockNs()-sent<budgetNs){
            const auto errors=input.takeSysExErrors();
            if(input.takeFailure() || errors)
                throw std::runtime_error("MIDI SysEx input failed (error flags "+std::to_string(errors)+").");
            if(const auto reply=input.popSysEx();reply && reply->timestampNs && reply->completedAtNs>=sent &&
               reply->size==bytes.size() && std::equal(bytes.begin(),bytes.end(),reply->bytes.begin())){
                sample.completionMs=double(reply->completedAtNs-sent)/1e6;
                received=true;
            }
            if(output.completed() && received)break;
            std::this_thread::sleep_for(1ms);
        }
        if(!output.completed())
            throw std::runtime_error("MIDI SysEx output completion timed out for "+std::to_string(sample.bytes)+" bytes.");
        if(!received)
            throw std::runtime_error("MIDI SysEx output completed but no matching "+std::to_string(sample.bytes)+"-byte packet returned.");
    }
    return result;
}
} // namespace cw
