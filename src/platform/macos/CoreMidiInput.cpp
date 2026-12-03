// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/MidiInputPort.h"
#include "platform/MidiByteStream.h"
#include <CoreAudio/HostTime.h>
#include <CoreMIDI/CoreMIDI.h>
#include <chrono>
#include <cstddef>

namespace cw {
namespace {
std::uint64_t nowNs() noexcept {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string stringProperty(MIDIObjectRef object,CFStringRef key) {
    struct Value {
        CFStringRef ref=nullptr;
        ~Value(){if(ref)CFRelease(ref);}
    } value;
    if(MIDIObjectGetStringProperty(object,key,&value.ref)!=noErr || !value.ref)return {};
    const auto length=CFStringGetMaximumSizeForEncoding(CFStringGetLength(value.ref),kCFStringEncodingUTF8);
    if(length<0)return {};
    std::string text(std::size_t(length)+1,'\0');
    if(!CFStringGetCString(value.ref,text.data(),CFIndex(text.size()),kCFStringEncodingUTF8))return {};
    text.resize(std::char_traits<char>::length(text.c_str()));
    return text;
}

bool online(MIDIEndpointRef endpoint) {
    SInt32 offline=0;
    return endpoint && (MIDIObjectGetIntegerProperty(endpoint,kMIDIPropertyOffline,&offline)!=noErr || !offline);
}

void checkMidi(OSStatus status,const char *operation) {
    if(status!=noErr)throw std::runtime_error(std::string("Core MIDI ")+operation+" failed ("+std::to_string(status)+")");
}
} // namespace

struct MidiInputPort::Impl {
    MIDIClientRef client=0;
    MIDIPortRef port=0;
    MIDIEndpointRef source=0;
    std::uint64_t epochNs=nowNs();
    MidiInputDispatch messages;
    MidiSysExInput sysExMessages;
    MidiByteStream stream;
    std::atomic<bool> running{true};
    std::atomic<unsigned> receivers{0};
    bool loopback=false;

    static void receive(const MIDIPacketList *list,void *context,void *) noexcept {
        auto &self=*static_cast<Impl *>(context);
        self.receivers.fetch_add(1,std::memory_order_seq_cst);
        if(self.running.load(std::memory_order_seq_cst)){
            const auto host=AudioGetCurrentHostTime();
            const auto arrival=nowNs();
            auto *packet=&list->packet[0];
            for(UInt32 i=0;i<list->numPackets;++i){
                const auto age=packet->timeStamp && packet->timeStamp<host ?
                    AudioConvertHostTimeToNanos(host-packet->timeStamp) : 0;
                const auto stamp=age<arrival ? arrival-age : arrival;
                const auto elapsed=stamp>self.epochNs ? stamp-self.epochNs : 0;
                // Core MIDI permits packet payloads larger than the inline array.
                const auto *data=reinterpret_cast<const std::uint8_t *>(packet)+offsetof(MIDIPacket,data);
                for(const auto byte:std::span(data,packet->length))
                    self.stream.receive(byte,self.messages,self.sysExMessages,[&]{
                        return MidiByteStamp{std::uint32_t(elapsed/1000000),stamp,arrival};
                    });
                if(i+1<list->numPackets)packet=MIDIPacketNext(packet);
            }
        }
        self.receivers.fetch_sub(1,std::memory_order_seq_cst);
    }

    static void notify(const MIDINotification *note,void *context) noexcept {
        auto &self=*static_cast<Impl *>(context);
        if(note->messageID==kMIDIMsgObjectRemoved && note->messageSize>=sizeof(MIDIObjectAddRemoveNotification)){
            const auto &removed=*reinterpret_cast<const MIDIObjectAddRemoveNotification *>(note);
            if(removed.child==self.source && self.running.exchange(false,std::memory_order_seq_cst))
                self.messages.fail(self.sysExMessages);
        }
    }

    void stopReceiving() noexcept {
        running.store(false,std::memory_order_seq_cst);
        if(port){MIDIPortDispose(port);port=0;}
        if(client){MIDIClientDispose(client);client=0;}
        while(receivers.load(std::memory_order_seq_cst))std::this_thread::yield();
        sysExMessages.endStream();
    }

    ~Impl(){stopReceiving();}
};

std::vector<MidiDevice> MidiInputPort::devices() {
    std::vector<MidiDevice> result;
    const auto count=MIDIGetNumberOfSources();
    for(ItemCount i=0;i<count;++i){
        const auto source=MIDIGetSource(i);
        if(!online(source))continue;
        auto name=stringProperty(source,kMIDIPropertyDisplayName);
        if(name.empty())name=stringProperty(source,kMIDIPropertyName);
        if(name.empty())name="MIDI "+std::to_string(source);
        SInt32 uniqueId=0;
        std::string identity;
        if(MIDIObjectGetIntegerProperty(source,kMIDIPropertyUniqueID,&uniqueId)==noErr && uniqueId)
            identity="coremidi:"+std::to_string(uniqueId);
        result.push_back({unsigned(source),std::move(name),std::move(identity)});
    }
    return result;
}

MidiInputPort::MidiInputPort(unsigned id):impl_(std::make_unique<Impl>()) {
    const auto count=MIDIGetNumberOfSources();
    for(ItemCount i=0;i<count;++i){
        const auto source=MIDIGetSource(i);
        if(source==id && online(source)){impl_->source=source;break;}
    }
    if(!impl_->source)throw std::runtime_error("Core MIDI input source is unavailable");
    checkMidi(MIDIClientCreate(CFSTR("Centweave"),Impl::notify,impl_.get(),&impl_->client),"client creation");
    // Use the MIDI 1.0 packet API to keep the same byte stream as the other backends.
    checkMidi(MIDIInputPortCreate(impl_->client,CFSTR("Centweave Input"),Impl::receive,impl_.get(),&impl_->port),"input port creation");
    checkMidi(MIDIPortConnectSource(impl_->port,impl_->source,nullptr),"input connection");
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
bool MidiInputPort::takeFailure(){return impl_->messages.takeFailure();}
} // namespace cw
