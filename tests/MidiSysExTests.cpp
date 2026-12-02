// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiSysExInbox.h"
#include "platform/MidiInputPort.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <iostream>
#include <fstream>
#include <algorithm>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include "platform/windows/WinMidiLongInput.h"
#include "platform/windows/WinMidiMpeEvidence.h"
#include "project/MidiSysExCodec.h"
#endif
using namespace cw;
namespace {
void require(bool value,const char *why){if(!value)throw std::runtime_error(why);}
constexpr std::array<std::uint8_t,9> packet{0xf0,0x00,0x21,0x45,1,2,3,4,0xf7};
void same(const MidiSysExMessage &m){
    require(m.size==packet.size() && std::equal(packet.begin(),packet.end(),m.bytes.begin()),"SysEx bytes changed");
}
#ifdef _WIN32
void checkMpeInputEvidence(){
    for(const unsigned manager:{0u,15u}){
        const unsigned first=manager?13u:1u,second=first+1;
        MpeInputZones zones;
        zones.configure(manager,2);
        auto measure=[&](bool mirror,unsigned interval){
            std::vector<MidiStampedMessage> input;
            const auto add=[&](unsigned at,unsigned status,unsigned key,unsigned value=0){
                input.push_back({.packed=status|(key<<8)|(value<<16),.driverMillis=at,
                    .receivedAtNs=1000000ull+std::uint64_t(input.size())*40000000});
            };
            const auto gesture=[&](unsigned at,unsigned source,unsigned pitch,unsigned pressure,unsigned brightness){
                add(at,0xe0u|source,0,pitch);
                add(at,0xd0u|source,pressure);
                add(at,0xb0u|source,74,brightness);
            };
            add(1,0x90u|first,60,100);
            add(2,0x90u|second,60,105);
            gesture(4,manager,80,75,25);
            gesture(5,first,70,25,30);
            if(mirror)gesture(6,second,70,25,30);
            gesture(5+interval,second,54,60,90);
            if(mirror)gesture(6+interval,first,54,60,90);
            add(5+2*interval,0x90u|first,60,0);
            add(6+2*interval,0x80u|second,60,22);
            return inspectWinMidiMpeInput(input,zones,manager);
        };
        const auto passing=measure(false,25);
        require(passing.independentPair()==std::array{first,second} &&
                passing.overlap==((1u<<first)|(1u<<second)) && !passing.held && !passing.collisions &&
                passing.members[first].releases==1 && passing.members[second].releases==1,
                "Two independent same-key MPE gestures did not pass at the driver-time boundary");
        require(!measure(false,24).independentPair() && !measure(true,25).independentPair(),
                "WinMM callback delays made short or mirrored MPE gestures count as independent");
    }
    MpeInputZones zones;
    zones.configure(0,3);
    const std::array splitAxes{
        MidiStampedMessage{.packed=0x643c91,.driverMillis=1},
        MidiStampedMessage{.packed=0x644092,.driverMillis=2},
        MidiStampedMessage{.packed=0x644393,.driverMillis=3},
        MidiStampedMessage{.packed=0x4600e1,.driverMillis=5},
        MidiStampedMessage{.packed=0x3600e2,.driverMillis=35},
        MidiStampedMessage{.packed=0x000cd1,.driverMillis=65},
        MidiStampedMessage{.packed=0x002bd3,.driverMillis=95},
        MidiStampedMessage{.packed=0x104ab2,.driverMillis=125},
        MidiStampedMessage{.packed=0x5b4ab3,.driverMillis=155},
        MidiStampedMessage{.packed=0x003c81,.driverMillis=185},
        MidiStampedMessage{.packed=0x004082,.driverMillis=186},
        MidiStampedMessage{.packed=0x004383,.driverMillis=187},
    };
    const auto split=inspectWinMidiMpeInput(splitAxes,zones,0);
    require(split.members[1].expressions[MpePitch] && split.members[2].expressions[MpePitch] &&
            split.members[1].expressions[MpePressure] && split.members[3].expressions[MpePressure] &&
            split.members[2].expressions[MpeBrightness] && split.members[3].expressions[MpeBrightness] &&
            !split.independentPair(), "Different pairs of MPE member channels satisfied each expression axis");
}
void checkPhysicalIdentityRecovery(std::string_view inputName,std::string_view outputName,
                                   const std::filesystem::path &capture){
    using namespace std::chrono_literals;
    auto named=[](const auto &ports,std::string_view name){
        const auto matches=[&](const auto &port){return port.name==name;};
        const auto first=std::find_if(ports.begin(),ports.end(),matches);
        require(first!=ports.end(),"Requested WinMM endpoint is unavailable");
        require(std::count_if(ports.begin(),ports.end(),matches)==1,"Requested WinMM endpoint name is ambiguous");
        return *first;
    };
    const auto source=named(MidiInputPort::devices(),inputName);
    const auto destination=named(midiLoopbackOutputs(),outputName);
    MidiInputPort input(source,true);
    MidiSysExInbox inbox;
    auto collectOne=[&]{
        const auto deadline=std::chrono::steady_clock::now()+1500ms;
        while(std::chrono::steady_clock::now()<deadline){
            require(!input.takeFailure() && !input.takeSysExErrors(),"WinMM input failed while receiving a reply");
            if(auto reply=input.popSysEx())return *reply;
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("No device identity reply within 1500 ms");
    };
    sendMidiIdentityRequest(destination);
    const auto first=collectOne();
    const std::span identity(first.bytes.data(),first.size);
    const auto hex=encodeSysEx(identity);
    std::cout<<"First device reply: "<<hex<<'\n';
    require(identity.size()>=8 && identity[1]==0x7e && identity[3]==6 && identity[4]==2 &&
            (identity[5]!=0 || identity.size()>=10),
            "Expected a framed device reply with the identity response sub-ID and a manufacturer ID");
    // Some devices omit part of the identity body. The DAW records their actual bytes.
    const bool standardLength=identity.size()==(identity[5]==0?17u:15u);
    std::uint64_t lastOrder=0,lastCompletion=0;
    auto keep=[&](const MidiSysExMessage &message){
        require(message.size==identity.size() && std::equal(identity.begin(),identity.end(),message.bytes.begin()),
                "Device identity payload changed across replies");
        require(message.timestampNs && message.completedAtNs>=message.timestampNs &&
                message.completedAtNs>=lastCompletion && message.inputOrder>lastOrder,
                "Received device message lost its timestamp or receipt order");
        require(inbox.accept(message),"Could not keep a complete device reply");
        lastOrder=message.inputOrder;
        lastCompletion=message.completedAtNs;
    };
    keep(first);
    // Let genuine replies fill the production callback queue while its consumer is paused.
    constexpr unsigned capacity=16;
    for(unsigned i=0;i<=capacity;++i){
        sendMidiIdentityRequest(destination);
        std::this_thread::sleep_for(30ms);
    }
    unsigned errors=0;
    const auto deadline=std::chrono::steady_clock::now()+1500ms;
    while(!errors && std::chrono::steady_clock::now()<deadline){
        errors|=input.takeSysExErrors();
        if(!errors)std::this_thread::sleep_for(1ms);
    }
    require(errors==SysExOverflow && !input.takeFailure(),"Physical input did not report just the receive-queue overflow");
    unsigned queued=0;
    while(auto message=input.popSysEx()){
        keep(*message);
        ++queued;
    }
    require(queued==capacity,"Overflow did not preserve the first 16 complete replies");
    sendMidiIdentityRequest(destination);
    keep(collectOne());
    input.stopReceiving();
    require(!input.takeFailure() && !input.takeSysExErrors() && !input.popSysEx(),
            "Recovery or port shutdown left an input error or unexpected reply");
    inbox.save(capture);
    std::cout<<"PASS physical WinMM identity input="<<source.name<<" output="<<destination.name
             <<" retained="<<queued<<" overflowFlags="<<errors<<" recovered=1 rawMessages="
             <<inbox.messages().size()<<" bytesPerReply="<<identity.size()
             <<" standardIdentityLength="<<standardLength<<'\n';
}
#endif
}
int main(int argc,char **argv){try{
#ifdef _WIN32
    if(argc==5 && std::string_view(argv[1])=="--winmm-identity-recovery"){
        checkPhysicalIdentityRecovery(argv[2],argv[3],argv[4]);
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--winmm-check-input"){
        const auto ports=MidiInputPort::devices();
        const auto selected=std::find_if(ports.begin(),ports.end(),[&](const auto &p){return p.name==argv[2];});
        require(selected!=ports.end(),"Requested WinMM input is unavailable");
        MidiInputPort input(*selected,true);
        input.stopReceiving();
        require(!input.takeFailure(),"WinMM input could not be stopped cleanly");
        std::cout<<"PASS WinMM input identity and handle check: "<<selected->name<<'\n';
        return 0;
    }
#endif
    require(argc==2,"Expected output folder");
#ifdef _WIN32
    checkMpeInputEvidence();
    {
        const WinMidiPortError open("midiInOpen",0,MMSYSERR_NOMEM,"Driver allocation failed");
        const WinMidiPortError buffer("midiInAddBuffer",1,MMSYSERR_NOMEM,"");
        require(open.operation=="midiInOpen" && open.portId==0 && open.result==MMSYSERR_NOMEM &&
                std::string_view(open.what()).find("midiInOpen / WinMM 7 - Driver allocation failed")!=std::string_view::npos,
                "WinMM open diagnostics lost driver text or the call and result");
        require(buffer.operation=="midiInAddBuffer" && buffer.portId==1 && buffer.result==MMSYSERR_NOMEM &&
                std::string_view(buffer.what()).ends_with("midiInAddBuffer / WinMM 7"),
                "WinMM diagnostics could not distinguish a buffer failure from an open failure");
    }
    {
        const MidiDevice first{0,"MIDI Port","interface-a"};
        const MidiDevice second{1,"MIDI Port","interface-b"};
        const MidiDevice shared{2,"MIDI Port B","interface-a"};
        const MidiDevice legacy{5,"Legacy MIDI"};
        const std::array ports{MidiDevice{0,second.name,second.deviceInterface},
                               MidiDevice{7,first.name,first.deviceInterface},
                               MidiDevice{6,shared.name,shared.deviceInterface},
                               MidiDevice{9,legacy.name}};
        require(findWinMidiDevice(first,ports,true)==&ports[1] &&
                findWinMidiDevice(second,ports,true)==&ports[0] &&
                findWinMidiDevice(shared,ports,true)==&ports[2],
                "WinMM device refresh followed an old numeric ID or confused shared interfaces");
        require(findWinMidiDevice(legacy,ports,true)==&ports[3] &&
                !findWinMidiDevice(MidiDevice{0,"MIDI Port","removed-interface"},ports,false),
                "WinMM refresh rejected an identifiable legacy port or connected a removed endpoint");
        const std::array aliases{legacy,MidiDevice{8,legacy.name}};
        require(!findWinMidiDevice(legacy,aliases,true) && findWinMidiDevice(legacy,aliases,false)==&aliases[0] &&
                !findWinMidiDevice(MidiDevice{7,legacy.name},aliases,false),
                "Ambiguous WinMM ports reused a calibration selection or lost explicit normal input selection");
    }
    {
        constexpr std::uint64_t armedAt=1000000000,listenNs=5000000;
        constexpr auto deadline=armedAt+listenNs;
        const auto matches=[&](std::uint64_t driver,std::uint64_t received){
            return winMidiAuditionInputWithinWindow({.timestampNs=driver,.receivedAtNs=received},armedAt,listenNs);
        };
        require(matches(armedAt-1000000,armedAt) && matches(deadline,deadline-1) &&
                !matches(armedAt,armedAt-1) && !matches(armedAt-1000001,armedAt) &&
                !matches(deadline-1,deadline) && !matches(deadline-1,deadline+1000000) &&
                !matches(0,armedAt),
                "WinMM audition lost a timely input or admitted input outside its listening window");
        require(winMidiAuditionInputWithinWindow({.timestampNs=UINT64_MAX-2,.receivedAtNs=UINT64_MAX-1},
                                                 UINT64_MAX-3,listenNs),
                "WinMM audition listening window overflowed");
    }
    {
        constexpr std::uint32_t probe=0x003977bf;
        constexpr std::uint64_t sent=1000000000;
        constexpr auto deadline=sent+midiLoopbackReplyWindowNs;
        auto match=[&](std::uint32_t packed,std::uint64_t timestamp,std::uint64_t received){
            return midiLoopbackReplyMs({.packed=packed,.timestampNs=timestamp,.receivedAtNs=received},probe,sent);
        };
        require(!match(probe,0,sent) && !match(probe,sent-1000001,sent) &&
                !match(probe+0x10000,sent+1000000,sent+1000000) &&
                !match(probe,sent,0) && !match(probe,sent-1,sent-1) &&
                !match(probe,deadline-1,deadline) && !match(probe,deadline+1000000,deadline-1),
                "Loopback accepted missing, stale, unrelated, impossible or past-deadline data");
        require(match(probe,sent-1000000,sent)==0. && match(probe,sent,sent)==0. &&
                match(probe|0xff000000,sent+4250000,sent+4500000)==4.25 &&
                match(probe,deadline-1,deadline-1).has_value(),
                "Loopback lost a valid reply or its fractional delay");
        const auto roundedAtDeadline=midiDriverTimestampNs(sent-10000000,260,deadline-1);
        const auto maximumDriverDelay=match(probe,deadline+999999,deadline-1);
        require(roundedAtDeadline==deadline && match(probe,roundedAtDeadline,deadline-1)==250. &&
                maximumDriverDelay && std::abs(*maximumDriverDelay-250.999999)<1e-9,
                "Loopback rejected a timely reply rounded across the cutoff or clipped its raw delay");

        MidiMessageQueue pending;
        pending.pushStamped({.packed=probe,.timestampNs=sent-1,.receivedAtNs=sent-1});
        pending.pushStamped({.packed=probe,.timestampNs=sent+3000000,.receivedAtNs=sent+4000000});
        pending.pushStamped({.packed=probe,.timestampNs=deadline-1,.receivedAtNs=deadline});
        unsigned waits=0;
        const auto pollAfterDeadline=[&]{
            return waitForMidiLoopbackReply(probe,sent,[&]{return pending.popStamped();},
                                           [&]{return deadline+1000000;},[&]{++waits;});
        };
        require(pollAfterDeadline()==3. && !pollAfterDeadline() && !waits,
                "Delayed loopback polling lost a timely reply or accepted an expired reply");
        unsigned reads=0;
        const auto busy=waitForMidiLoopbackReply(probe,sent,[&]{
            ++reads;
            return std::optional(MidiStampedMessage{.packed=probe,.timestampNs=deadline,.receivedAtNs=deadline});
        },[&]{return deadline;},[&]{++waits;});
        require(!busy && reads==MidiMessageQueue::maxPending && !waits,
                "Continuous late MIDI input prevented the loopback timeout");
    }
    {
        std::mt19937 earlierEntropy(1),currentEntropy(2);
        const auto earlier=makeMidiLoopbackChallenge(earlierEntropy);
        const auto current=makeMidiLoopbackChallenge(currentEntropy);
        for(const auto *challenge:{&earlier,&current}){
            std::array<bool,128> seen{};
            for(const auto packed:*challenge){
                const auto value=packed>>16;
                require((packed&0xffffu)==0x77bfu && value<seen.size() && !seen[value],
                        "Loopback challenge changed channel/CC or repeated a value within the scan");
                seen[value]=true;
            }
        }
        const auto replayReply=[](std::uint32_t expected,std::uint32_t packed,std::uint64_t sent){
            bool pending=true;
            return waitForMidiLoopbackReply(expected,sent,[&]()->std::optional<MidiStampedMessage>{
                if(!pending)return {};
                pending=false;
                return MidiStampedMessage{.packed=packed,.timestampNs=sent+4000000,.receivedAtNs=sent+4250000};
            },[&]{return sent+midiLoopbackReplyWindowNs;},[]{});
        };
        unsigned acceptedReplay=0;
        for(unsigned i=0;i<current.size();++i){
            const auto sent=1000000000ull+24000000ull*i;
            require(replayReply(earlier[i],earlier[i],sent)==4. && replayReply(current[i],current[i],sent)==4.,
                    "A fresh loopback challenge lost a timely matching response");
            if(replayReply(current[i],earlier[i],sent))++acceptedReplay;
        }
        require(acceptedReplay<current.size(),"A timely replay of a previous short MIDI scan completed a new scan");
    }
    {
        auto dispatch=std::make_unique<MidiInputDispatch>();
        auto sysEx=std::make_unique<MidiSysExInput>();
        struct Captured {std::array<MidiStampedMessage,128> messages{};unsigned count=0;} captured;
        dispatch->setSink([](void *target,const MidiStampedMessage &message)noexcept{
            auto &c=*static_cast<Captured*>(target);
            if(c.count==c.messages.size())return false;
            c.messages[c.count++]=message;return true;
        },&captured,71);
        constexpr std::uint64_t epoch=1000000000;
        probe::Allocations allocations;probe::enter(&allocations);
        for(unsigned i=0;i<64;++i){
            const auto packed=std::uint32_t((i%2?0x80:0x90)|((36+i/2)<<8)|(100<<16));
            dispatchWinMidiShortInput(i%2?MIM_MOREDATA:MIM_DATA,packed,i,epoch,epoch+i*1000000ull,*dispatch,*sysEx);
        }
        probe::leave();
        require(!dispatch->takeFailure(),"Valid MIM_MOREDATA was treated as a driver failure");
        require(captured.count==64,"WinMM load notifications lost audio events");
        for(unsigned i=0;i<64;++i){
            const auto message=dispatch->pop();const auto &audio=captured.messages[i];
            require(message && message->packed==audio.packed && message->inputOrder==i+1 && audio.inputOrder==i+1 &&
                message->timestampNs==epoch+i*1000000ull && audio.timestampNs==message->timestampNs &&
                message->receivedAtNs==epoch+i*1000000ull && audio.receivedAtNs==message->receivedAtNs &&
                message->driverMillis==i && message->audioRouted && message->routeGeneration==71,
                "WinMM data/load notification ordering, timestamp or recording copy changed");
        }
        require(!dispatch->pop() && !allocations.allocations && !allocations.deallocations,
                "WinMM callback delivery allocated, freed or duplicated a message");
        require(!dispatchWinMidiShortInput(MIM_OPEN,0,0,epoch,epoch,*dispatch,*sysEx) && captured.count==64,
                "Unrelated WinMM notification became a MIDI message");
        dispatchWinMidiShortInput(MIM_ERROR,0x00643c90,64,epoch,epoch+64000000,*dispatch,*sysEx);
        require(dispatch->takeFailure() && sysEx->takeErrors()==SysExDriverError && !dispatch->pop() && captured.count==65 && !captured.messages[64].packed,
                "Real WinMM error did not cancel audition without publishing invalid bytes");
        dispatchWinMidiShortInput(MIM_MOREDATA,0x00643c90,500,epoch,epoch+65000000,*dispatch,*sysEx);
        require(dispatch->takeFailure() && sysEx->takeErrors()==SysExDriverError && !dispatch->pop() && captured.count==66,
                "Load notification bypassed timestamp validation");
        // Drain neither queue while real-time traffic arrives. A delayed
        // Note Off after the 32-bit millisecond wrap must still be delivered.
        constexpr std::uint64_t wrap=1ull<<32;
        const auto afterWrap=epoch+(wrap+4)*1000000ull;
        dispatchWinMidiShortInput(MIM_DATA,0x00643c90,UINT32_MAX,epoch,afterWrap,*dispatch,*sysEx);
        for(unsigned i=0;i<512;++i)
            dispatchWinMidiShortInput(i%2?MIM_MOREDATA:MIM_DATA,i%2?0xf8u:0xfeu,
                500,epoch,afterWrap,*dispatch,*sysEx);
        dispatchWinMidiShortInput(MIM_MOREDATA,0x00003c80,2,epoch,afterWrap,*dispatch,*sysEx);
        const auto on=dispatch->pop(),off=dispatch->pop();
        require(!dispatch->takeFailure() && captured.count==68 && on && off && !dispatch->pop(),
            "WinMM real-time traffic disturbed note delivery across rollover");
        require(on->packed==0x00643c90 && off->packed==0x00003c80 &&
            on->timestampNs==epoch+(wrap-1)*1000000ull && off->timestampNs==epoch+(wrap+2)*1000000ull &&
            off->inputOrder==on->inputOrder+1 &&
            captured.messages[66].timestampNs==on->timestampNs && captured.messages[67].timestampNs==off->timestampNs,
            "WinMM rollover changed the delayed Note Off or recording timestamp");
        auto mixed=std::make_unique<MidiInputDispatch>();
        // Driver padding for the single-data-byte messages is not MIDI data.
        for(const auto packed : {0x7fe507c0u,0x80f045d3u}){
            dispatchWinMidiShortInput(MIM_MOREDATA,packed,1,epoch,epoch+1000000,*mixed,*sysEx);
            const auto event=mixed->pop();
            require(event && event->packed==(packed&0xffffu) && !mixed->takeFailure(),
                "WinMM changed Program Change or Channel Pressure based on unused packed bytes");
        }
        for(const auto invalid : {0x00643c40u,0x0064bc90u,0x00e43c90u,0x000087c0u}){
            dispatchWinMidiShortInput(MIM_DATA,invalid,1,epoch,epoch+1000000,*mixed,*sysEx);
            require(mixed->takeFailure() && !mixed->pop() && sysEx->takeErrors()==SysExDriverError,
                "WinMM delivered a malformed channel message");
        }
        for(unsigned i=0;i<512;++i)
            dispatchWinMidiShortInput(i%2?MIM_DATA:MIM_MOREDATA,0x000901f2u,
                500,epoch,epoch+1000000,*mixed,*sysEx);
        require(!mixed->takeFailure() && !mixed->pop() && !sysEx->takeErrors(),
            "Unused WinMM system common messages reached or disrupted the input queue");
        mixed=std::make_unique<MidiInputDispatch>();
        mixed->deliverSysEx(*sysEx,std::span(packet).first(4),0,epoch);
        dispatchWinMidiShortInput(MIM_MOREDATA,0x00643c90,1,epoch,epoch+1000000,*mixed,*sysEx);
        mixed->deliverSysEx(*sysEx,std::span(packet).subspan(4),2,epoch+2000000);
        const auto shortMessage=mixed->pop();const auto longMessage=sysEx->pop();
        require(shortMessage && shortMessage->inputOrder==1 && longMessage && longMessage->inputOrder==2 &&
                longMessage->timestampNs==epoch && !mixed->takeFailure() && !sysEx->takeErrors(),
                "Load notification interrupted SysEx capture or changed shared receipt order");
        same(*longMessage);
        const auto wrapNs=epoch+wrap*1000000ull;
        const auto justBeforeWrap=wrapNs-1;
        const auto start=midiDriverTimestampNs(epoch,0,justBeforeWrap);
        require(start==wrapNs,"WinMM rollover tolerance assigned the start to the previous cycle");
        mixed->deliverSysEx(*sysEx,std::span(packet).first(4),0,start,false,justBeforeWrap);
        dispatchWinMidiShortInput(MIM_DATA,0x00643c90,0,epoch,justBeforeWrap,*mixed,*sysEx);
        const auto completion=wrapNs+2000000;
        mixed->deliverSysEx(*sysEx,std::span(packet).subspan(4),2,
            midiDriverTimestampNs(epoch,2,completion),false,completion);
        const auto wrappedShort=mixed->pop();
        const auto wrappedLong=sysEx->pop();
        require(wrappedShort && wrappedLong && wrappedShort->timestampNs==wrapNs &&
            wrappedLong->timestampNs==wrapNs && wrappedLong->completedAtNs==completion &&
            wrappedShort->inputOrder+1==wrappedLong->inputOrder &&
            !mixed->takeFailure() && !sysEx->takeErrors(),"SysEx crossing the WinMM rollover changed timestamps or receipt order");
        same(*wrappedLong);
        require(midiDriverTimestampNs(UINT64_MAX-500000,1,UINT64_MAX)==0,
            "Driver timestamp overflow returned a wrapped time");
        auto recycleFailure=std::make_unique<MidiInputDispatch>();
        unsigned cancellations=0;
        recycleFailure->setSink([](void *target,const MidiStampedMessage &message) noexcept {
            if(!message.packed)++*static_cast<unsigned *>(target);
            return true;
        },&cancellations);
        for(const auto fault : {MIM_ERROR, MIM_MOREDATA, MIM_LONGERROR}){
            const auto now=epoch+10000000;
            recycleFailure->deliverSysEx(*sysEx,packet,3,now-2000000);
            recycleFailure->deliverSysEx(*sysEx,std::span(packet).first(4),4,now-1000000);
            if(fault==MIM_LONGERROR){
                dispatchWinMidiLongInput(*recycleFailure,*sysEx,packet,5,now,now,true);
            }else{
                const auto millis=fault==MIM_ERROR?5u:500u; // Invalid timestamp for MOREDATA.
                require(dispatchWinMidiShortInput(fault,0x00643c90,millis,epoch,now,*recycleFailure,*sysEx),
                    "WinMM fault did not reach the short dispatch path");
            }
            recycleFailure->deliverSysEx(*sysEx,std::span(packet).subspan(4),5,now);
            require(recycleFailure->takeFailure() && cancellations==1 && sysEx->takeErrors()==SysExDriverError,
                "WinMM input loss was not reported to both input paths");
            const auto alreadyComplete=sysEx->pop();
            require(alreadyComplete && !sysEx->pop() && !recycleFailure->pop(),
                "Input loss discarded a complete message or published corrupt MIDI");
            same(*alreadyComplete);
            if(fault==MIM_LONGERROR)
                dispatchWinMidiLongInput(*recycleFailure,*sysEx,packet,6,now+1000000,now+2000000,false);
            else recycleFailure->deliverSysEx(*sysEx,packet,6,now+1000000);
            const auto afterFailure=sysEx->pop();
            require(afterFailure && afterFailure->inputOrder==alreadyComplete->inputOrder+1 && !sysEx->takeErrors(),
                "A fresh SysEx did not recover after input loss");
            same(*afterFailure);
            cancellations=0;
        }
        {
            auto input=std::make_unique<MidiInputDispatch>();
            auto inbox=std::make_unique<MidiSysExInput>();
            struct ReturnedBuffer {
                MIDIHDR header{};
                std::array<std::uint8_t,32> bytes{};
                std::atomic<bool> returned{false};
            };
            std::array<ReturnedBuffer,1> longBuffers;
            auto &buffer=longBuffers.front();
            std::atomic<WinMidiInputPhase> callbackPhase{WinMidiInputPhase::Receiving};
            const auto notify=[&](WinMidiInputPhase phase,std::span<const std::uint8_t> bytes,unsigned millis){
                callbackPhase.store(phase);
                std::copy(bytes.begin(),bytes.end(),buffer.bytes.begin());
                buffer.header.dwBytesRecorded=DWORD(bytes.size());
                buffer.returned.store(false,std::memory_order_relaxed);
                dispatchWinMidiInputCallback(callbackPhase,MIM_LONGDATA,reinterpret_cast<DWORD_PTR>(&buffer.header),
                    millis,epoch,epoch+millis*1000000ull,*input,*inbox,longBuffers);
                return buffer.returned.load(std::memory_order_acquire);
            };
            require(notify(WinMidiInputPhase::Receiving,std::span(packet).first(4),1),
                "WinMM did not return the first SysEx fragment");
            require(notify(WinMidiInputPhase::Draining,std::span(packet).subspan(4),2) &&
                    notify(WinMidiInputPhase::Draining,{},3) &&
                    notify(WinMidiInputPhase::Draining,packet,4),
                "WinMM stop/reset lost returned buffer ownership");
            dispatchWinMidiInputCallback(callbackPhase,MIM_DATA,0x00643c90,5,
                epoch,epoch+5000000,*input,*inbox,longBuffers);
            const auto split=inbox->pop(),complete=inbox->pop();
            require(split && split->timestampNs==epoch+1000000 && split->completedAtNs==epoch+2000000 &&
                    complete && complete->timestampNs==epoch+4000000 && complete->inputOrder==split->inputOrder+1 &&
                    !input->pop() && !inbox->pop() && !inbox->takeErrors() && !input->takeFailure(),
                "WinMM stop/reset changed the received SysEx order or dispatched a short message");
            same(*split);same(*complete);
            std::copy(packet.begin(),packet.end(),buffer.bytes.begin());
            buffer.header.dwBytesRecorded=DWORD(packet.size());
            callbackPhase.store(WinMidiInputPhase::Receiving);
            dispatchWinMidiInputCallback(callbackPhase,MIM_LONGDATA,
                reinterpret_cast<DWORD_PTR>(&buffer.header),500,epoch,epoch+5000000,*input,*inbox,longBuffers);
            const auto raw=inbox->pop();
            require(raw && !raw->timestampNs && raw->completedAtNs==epoch+5000000 &&
                    raw->inputOrder==complete->inputOrder+1 && inbox->takeErrors()==SysExInvalidTimestamp &&
                    !input->takeFailure(),"WinMM discarded or timestamped a complete packet with a bad clock");
            same(*raw);
            require(notify(WinMidiInputPhase::Receiving,packet,6) &&
                    notify(WinMidiInputPhase::Receiving,std::span(packet).first(4),7),
                "WinMM close fixture could not stage a complete packet and a fragment");
            unsigned cancelled=0;
            input->setSink([](void *context,const MidiStampedMessage &message) noexcept {
                if(!message.packed)++*static_cast<unsigned *>(context);
                return true;
            },&cancelled);
            dispatchWinMidiInputCallback(callbackPhase,MIM_CLOSE,0,0,
                epoch,epoch+8000000,*input,*inbox,longBuffers);
            require(callbackPhase.load()==WinMidiInputPhase::DriverClosed && input->takeFailure() &&
                    cancelled==1 && inbox->takeErrors()==SysExDriverError,
                "WinMM did not report a handle closed while receiving MIDI");
            const auto retained=inbox->pop();
            require(retained && retained->timestampNs==epoch+6000000 && !inbox->pop(),
                "WinMM close lost a complete packet before the handle closed");
            same(*retained);
            require(!notify(WinMidiInputPhase::DriverClosed,packet,8) && !inbox->pop(),
                "WinMM accepted a callback after the driver closed the handle");
            callbackPhase.store(WinMidiInputPhase::Draining);
            dispatchWinMidiInputCallback(callbackPhase,MIM_CLOSE,0,0,
                epoch,epoch+8000000,*input,*inbox,longBuffers);
            require(callbackPhase.load()==WinMidiInputPhase::DriverClosed && cancelled==1 &&
                    !input->takeFailure() && !inbox->takeErrors(),
                "WinMM did not confirm handle closure during an orderly drain");
            callbackPhase.store(WinMidiInputPhase::Receiving);
            dispatchWinMidiInputCallback(callbackPhase,MIM_CLOSE,0,0,0,0,*input,*inbox,longBuffers);
            require(callbackPhase.load()==WinMidiInputPhase::DriverClosed && cancelled==1 &&
                    !input->takeFailure() && !inbox->takeErrors(),
                "WinMM left a closed startup handle alive or reported lost MIDI before input started");
            input->setSink(nullptr,nullptr);
            require(notify(WinMidiInputPhase::Draining,std::span(packet).first(4),9),
                "WinMM stop did not return its unfinished final buffer");
            inbox->endStream();
            require(!notify(WinMidiInputPhase::Closed,packet,10) && !inbox->pop() &&
                    inbox->takeErrors()==SysExDriverError,"WinMM accepted a late callback or hid a truncated message");
            std::cout<<"PASS WinMM stop/reset preserves two complete SysEx messages, ignores empty and short returns, rejects a truncated tail\n";
        }
        // Simulate a driver whose reset leaves a prepared buffer queued,
        // followed by a separate failure to close the handle.
        struct Buffer {MIDIHDR header{};bool prepared=true;};
        std::array<Buffer,2> buffers{};
        auto handle=reinterpret_cast<HMIDIIN>(std::uintptr_t(1));
        struct CloseDriver {
            std::array<Buffer,2> &buffers;
            unsigned &attempt, &stops, &resets, &closes;
            std::array<unsigned,2> &releases;
            std::atomic<WinMidiInputPhase> &phase;
            MMRESULT stop(HMIDIIN) const noexcept {++stops;return MMSYSERR_NOERROR;}
            MMRESULT reset(HMIDIIN) const noexcept {
                ++resets;
                if(attempt==3){
                    phase.store(WinMidiInputPhase::DriverClosed);
                    return MMSYSERR_INVALHANDLE;
                }
                return attempt?MMSYSERR_NOERROR:MMSYSERR_ERROR;
            }
            MMRESULT unprepare(HMIDIIN,MIDIHDR *header,UINT size) const noexcept {
                if(size!=sizeof(MIDIHDR))return MMSYSERR_INVALPARAM;
                const auto index=header==&buffers[0].header?0u:1u;
                ++releases[index];
                return !attempt && index?MIDIERR_STILLPLAYING:MMSYSERR_NOERROR;
            }
            MMRESULT close(HMIDIIN) const noexcept {++closes;return attempt==1?MIDIERR_STILLPLAYING:MMSYSERR_NOERROR;}
        };
        unsigned attempt=0,stops=0,resets=0,closes=0;
        std::array<unsigned,2> releases{};
        std::atomic<WinMidiInputPhase> closePhase{WinMidiInputPhase::Draining};
        const CloseDriver driver{buffers,attempt,stops,resets,closes,releases,closePhase};
        require(!closeWinMidiInput(handle,buffers,closePhase,driver) && handle &&
                !buffers[0].prepared && buffers[1].prepared && !closes,
                "WinMM close discarded a still-queued SysEx buffer");
        ++attempt;
        require(!closeWinMidiInput(handle,buffers,closePhase,driver) && handle &&
                !buffers[1].prepared && closes==1,"Failed WinMM close lost the live handle");
        ++attempt;
        require(closeWinMidiInput(handle,buffers,closePhase,driver) && !handle &&
                releases==std::array<unsigned,2>{1,2} && stops==3 && resets==3 && closes==2,
                "WinMM close retry did not release safely");
        require(closeWinMidiInput(handle,buffers,closePhase,driver) && closes==2,"WinMM close was not idempotent");
        ++attempt;
        buffers[0].prepared=true;
        handle=reinterpret_cast<HMIDIIN>(std::uintptr_t(1));
        require(closeWinMidiInput(handle,buffers,closePhase,driver) && !handle &&
                releases==std::array<unsigned,2>{1,2} && stops==4 && resets==4 && closes==2,
                "WinMM tried to unprepare or close a handle invalidated during reset");
        handle=reinterpret_cast<HMIDIIN>(std::uintptr_t(1));
        require(closeWinMidiInput(handle,buffers,closePhase,driver) && !handle && stops==4 && resets==4 && closes==2,
                "WinMM called the driver again after an already confirmed close");

        WinMidiLongBufferRetry retry;
        std::atomic<WinMidiInputPhase> retryPhase{WinMidiInputPhase::Receiving};
        auto now=std::chrono::steady_clock::now();
        using namespace std::chrono_literals;
        recycleFailure->deliverSysEx(*sysEx,packet,3,epoch+3000000);
        recycleFailure->deliverSysEx(*sysEx,std::span(packet).first(4),4,epoch+4000000);
        require(retry.ready(now) && retry.handleResult(MIDIERR_NOTREADY,now,retryPhase,*recycleFailure,*sysEx) &&
                !retry.ready(now) && retry.ready(now+1ms),"Busy WinMM buffer did not enter a bounded retry");
        require(!recycleFailure->takeFailure() && cancellations==0 && sysEx->takeErrors()==SysExDriverError,
                "Recoverable WinMM busy interrupted short MIDI or failed to report SysEx loss");
        recycleFailure->deliverSysEx(*sysEx,std::span(packet).subspan(4),5,epoch+5000000);
        require(recycleFailure->deliver({0x00643c90,5,epoch+5000000}) &&
                recycleFailure->pop()->packed==0x00643c90,"Short MIDI did not continue during SysEx retry");
        const auto preserved=sysEx->pop();
        require(preserved && !sysEx->pop(),"Busy WinMM buffer lost complete input or kept its partial tail");
        same(*preserved);
        require(retry.handleResult(MIDIERR_NOTREADY,now+1ms,retryPhase,*recycleFailure,*sysEx) &&
                !retry.ready(now+2ms) && retry.ready(now+3ms) && !sysEx->takeErrors(),
                "Second busy result did not back off or repeated the loss report");
        require(!retry.handleResult(MMSYSERR_NOERROR,now+3ms,retryPhase,*recycleFailure,*sysEx) && retry.ready(now+3ms),
                "Successful WinMM retry did not clear the backoff");
        recycleFailure->deliverSysEx(*sysEx,packet,6,epoch+6000000);
        const auto next=sysEx->pop();
        require(next && !sysEx->takeErrors(),"SysEx did not recover after a successful buffer retry");
        same(*next);
        recycleFailure->deliverSysEx(*sysEx,std::span(packet).first(4),7,epoch+7000000);
        require(!retry.handleResult(MIDIERR_STILLPLAYING,now,retryPhase,*recycleFailure,*sysEx) && retry.ready(now),
                "An already queued WinMM buffer was scheduled for another submission");
        recycleFailure->deliverSysEx(*sysEx,std::span(packet).subspan(4),8,epoch+8000000);
        const auto continued=sysEx->pop();
        require(continued && continued->timestampNs==epoch+7000000 && !sysEx->pop() &&
                !sysEx->takeErrors() && !recycleFailure->takeFailure() && !cancellations,
                "An already queued WinMM buffer lost a split message or interrupted MIDI input");
        same(*continued);
        for(unsigned attempt=0;attempt<4;++attempt){
            require(retry.handleResult(MIDIERR_NOTREADY,now,retryPhase,*recycleFailure,*sysEx),"Busy retry ended too early");
            now+=std::chrono::milliseconds(1u<<attempt);
        }
        require(!retry.handleResult(MIDIERR_NOTREADY,now,retryPhase,*recycleFailure,*sysEx) &&
                retryPhase.load()==WinMidiInputPhase::Draining && recycleFailure->takeFailure() && cancellations==1,"Exhausted WinMM retries did not disconnect safely");
        require(sysEx->takeErrors()==SysExDriverError,"Exhausted WinMM retries lost their SysEx diagnostic");
        retryPhase.store(WinMidiInputPhase::Receiving);
        require(!retry.handleResult(MIDIERR_UNPREPARED,now,retryPhase,*recycleFailure,*sysEx) &&
                recycleFailure->takeFailure() && cancellations==2,"Permanent WinMM failure was retried");
        sysEx->takeErrors();
        {
            struct RecycleBuffer {
                MIDIHDR header{};
                std::array<std::uint8_t,32> bytes{};
                std::atomic<bool> returned{false};
                WinMidiLongBufferRetry retry;
            };
            std::array<RecycleBuffer,3> pool{};
            auto midi=std::make_unique<MidiInputDispatch>();
            auto inbox=std::make_unique<MidiSysExInput>();
            std::atomic<WinMidiInputPhase> phase{WinMidiInputPhase::Receiving};
            unsigned cancelCount=0, submissions=0;
            midi->setSink([](void *target,const MidiStampedMessage &message)noexcept{
                if(!message.packed)++*static_cast<unsigned *>(target);
                return true;
            },&cancelCount);
            const auto notify=[&](unsigned index,std::span<const std::uint8_t> bytes,unsigned ms){
                auto &buffer=pool[index];
                std::copy(bytes.begin(),bytes.end(),buffer.bytes.begin());
                buffer.header.dwBytesRecorded=DWORD(bytes.size());
                dispatchWinMidiInputCallback(phase,MIM_LONGDATA,reinterpret_cast<DWORD_PTR>(&buffer.header),
                    ms,epoch,epoch+ms*1000000ull,*midi,*inbox,pool);
            };
            notify(0,packet,1);
            notify(1,std::span(packet).first(4),2);
            const auto submit=[&](MIDIHDR *)noexcept{
                ++submissions;
                return MMRESULT(MIDIERR_UNPREPARED);
            };
            const auto receiving=recycleWinMidiLongBuffers(pool,phase,now,*midi,*inbox,submit);
            require(!receiving && submissions==1 && cancelCount==1 && phase.load()==WinMidiInputPhase::Draining &&
                    pool[1].returned.load() && midi->takeFailure() && inbox->takeErrors()==SysExDriverError,
                    "Fatal WinMM requeue continued submitting buffers or failed to switch to drain");
            dispatchWinMidiInputCallback(phase,MIM_DATA,0x00643c90,3,epoch,epoch+3000000,*midi,*inbox,pool);
            notify(2,std::span(packet).subspan(4),4);
            notify(2,packet,5);
            const auto before=inbox->pop(),drained=inbox->pop();
            require(before && drained && before->timestampNs==epoch+1000000 && drained->timestampNs==epoch+5000000 &&
                    drained->inputOrder==before->inputOrder+1 && !inbox->pop() && !midi->pop() &&
                    !recycleWinMidiLongBuffers(pool,phase,now,*midi,*inbox,submit) && submissions==1 &&
                    cancelCount==1 && !midi->takeFailure() && !inbox->takeErrors(),
                    "Fatal WinMM requeue lost complete SysEx or accepted new short input during drain");
            same(*before);same(*drained);

            for(auto &buffer:pool)buffer.returned.store(false);
            phase.store(WinMidiInputPhase::Receiving);
            notify(0,packet,6);
            const auto closeDuringSubmit=[&](MIDIHDR *)noexcept{
                ++submissions;
                dispatchWinMidiInputCallback(phase,MIM_CLOSE,0,0,epoch,epoch+7000000,*midi,*inbox,pool);
                return MMRESULT(MMSYSERR_INVALHANDLE);
            };
            require(!recycleWinMidiLongBuffers(pool,phase,now,*midi,*inbox,closeDuringSubmit) &&
                    submissions==2 && cancelCount==2 && phase.load()==WinMidiInputPhase::DriverClosed &&
                    midi->takeFailure() && inbox->takeErrors()==SysExDriverError,
                    "WinMM handle closure racing a buffer submission reported duplicate input loss");
            const auto last=inbox->pop();
            require(last && last->timestampNs==epoch+6000000 && !inbox->pop(),
                    "WinMM handle closure racing a submission lost a complete message");
            same(*last);
        }
        auto full=std::make_unique<MidiInputDispatch>();
        for(auto event:{MIM_DATA,MIM_MOREDATA,MIM_ERROR})
            require(dispatchWinMidiShortInput(event,0x00643c90,0,0,0,*full,*sysEx),
                    "Pre-start WinMM short notification was not handled");
        require(!full->pop() && !full->takeFailure() && !sysEx->takeErrors(),
                "Pre-start WinMM notification escaped to recording or cancelled input");
        for(unsigned i=0;i<256;++i)
            dispatchWinMidiShortInput(MIM_MOREDATA,0x00643c90,i,epoch,epoch+i*1000000ull,*full,*sysEx);
        require(full->takeFailure(),"Real queue overflow was hidden by load-notification handling");
        for(unsigned i=0;i<255;++i){auto message=full->pop();
            require(message && message->inputOrder==i+1,"Load overflow overwrote accepted input");}
        require(!full->pop(),"Full load-notification queue published excess data");
        std::cout<<"PASS WinMM DATA/MOREDATA: 64 ordered audio/recording copies, timestamps, real-error rejection; new="
                 <<allocations.allocations<<" delete="<<allocations.deallocations<<'\n';
    }
#endif
    const std::filesystem::path root=argv[1];std::filesystem::create_directories(root);
    auto q=std::make_unique<MidiSysExInput>();
    for(unsigned split=0;split<=packet.size();++split){
        q->receive(std::span(packet).first(split),11,100);
        auto first=q->pop();
        require(!first || split==packet.size(),"Partial message was published");
        if(first){same(*first);require(first->timestampNs==100,"Unsplit timestamp changed");}
        q->receive(std::span(packet).subspan(split),22,200);
        if(split==packet.size())continue;
        auto m=q->pop();require(bool(m),"Split message lost");same(*m);
        require(m->timestampNs==(split?100:200) && m->driverMillis==(split?11:22),"Message start timestamp changed");
    }
    require(!q->takeErrors(),"Valid split message raised an error");
    const std::array<std::uint8_t,8> interleaved{0xf0,0x7d,0xf8,1,0xfa,2,0xf7,0xfe};
    q->receive(interleaved,1,1);auto realtime=q->pop();
    require(realtime && realtime->size==5 && realtime->bytes[2]==1 && realtime->bytes[3]==2,"Realtime byte corrupted SysEx");
    const std::array<std::uint8_t,5> malformed{0xf0,0x7d,1,0x90,0xf7};
    q->receive(malformed,1,1);require(!q->pop() && q->takeErrors()==SysExMalformed,"Malformed message not rejected");
    q->receive(std::span(packet).subspan(4,2),30,1000);
    require(!q->pop() && q->takeErrors()==SysExMalformed,"Missing SysEx start was silently ignored");
    q->receive(std::span(packet).subspan(6),31,2000);
    require(!q->pop() && !q->takeErrors(),"Known orphan tail reported another loss");
    constexpr std::array<std::uint8_t,1> endOnly{0xf7};
    q->receive(endOnly,32,3000);
    require(!q->pop() && q->takeErrors()==SysExMalformed,"Standalone SysEx end was not reported");
    std::array<std::uint8_t,packet.size()+2> orphanThenValid{};
    orphanThenValid[0]=1;orphanThenValid[1]=2;
    std::copy(packet.begin(),packet.end(),orphanThenValid.begin()+2);
    q->receive(orphanThenValid,33,4000);
    const auto resynced=q->pop();
    require(resynced && resynced->timestampNs==4000 && !q->pop() && q->takeErrors()==SysExMalformed,
            "New SysEx start did not recover in the orphan fragment buffer");
    same(*resynced);
    const std::array<std::uint8_t,4> shortId{0xf0,0,1,0xf7};
    q->receive(shortId,1,1);require(!q->pop() && q->takeErrors()==SysExMalformed,"Incomplete manufacturer ID accepted");
    q->receive(std::span(packet).first(4),1,1);q->receive(packet,2,2);
    auto restarted=q->pop();require(bool(restarted),"New start did not resynchronize");same(*restarted);
    require(q->takeErrors()==SysExMalformed,"Missing nested-start warning");
    q->receive(packet,1,0);require(!q->pop() && q->takeErrors()==SysExInvalidTimestamp,"Invalid timestamp accepted");
    constexpr std::array<std::uint8_t,2> realtimeOnly{0xf8,0xfe};
    q->receive(std::span(packet).first(4),11,100);
    q->receive(realtimeOnly,12,0);
    q->receive(std::span(packet).subspan(4),13,300,false,nullptr,400);
    const auto intact=q->pop();
    require(intact && intact->timestampNs==100 && intact->completedAtNs==400 &&
        !q->takeErrors(),"Untimed real-time-only chunk interrupted valid SysEx");
    same(*intact);
    q->receive(std::span(packet).first(4),21,500);
    q->receive(std::span(packet).subspan(4,2),22,0);
    q->receive(std::span(packet).subspan(6),23,600);
    require(!q->pop() && q->takeErrors()==SysExInvalidTimestamp,"Untimed payload published a truncated SysEx");
    q->receive(packet,24,700);
    const auto recovered=q->pop();
    require(recovered && recovered->timestampNs==700 && !q->takeErrors(),"Next valid SysEx did not recover");
    same(*recovered);
    std::array<std::uint8_t,4096> untimedBuffer;
    untimedBuffer.fill(42);untimedBuffer.front()=0xf0;untimedBuffer[1]=0x7d;untimedBuffer.back()=0xf7;
    q->receive(std::span(packet).first(4),24,740);
    q->receive(untimedBuffer,25,0,false,nullptr,750);
    const auto rawOnly=q->pop();
    require(rawOnly && !rawOnly->timestampNs && rawOnly->completedAtNs==750 &&
            rawOnly->size==untimedBuffer.size() &&
            std::equal(untimedBuffer.begin(),untimedBuffer.end(),rawOnly->bytes.begin()) &&
            q->takeErrors()==SysExInvalidTimestamp,
            "A complete untimed long buffer was lost or gained an invented timestamp");
    q->receive(std::span(packet).first(4),25,0,false,nullptr,760);
    q->receive(std::span(packet).subspan(4),25,770);
    require(!q->pop() && q->takeErrors()==SysExInvalidTimestamp,
            "An untimed partial buffer was joined to the next valid fragment");
    q->receive(untimedBuffer,25,0,true,nullptr,780);
    require(!q->pop() && q->takeErrors()==SysExDriverError,"Erroneous driver data was published as raw SysEx");
    q->receive(packet,25,750);
    q->receive(std::span(packet).first(4),26,800);
    q->receive(std::span(packet).subspan(4,2),27,1000);
    q->receive(std::span(packet).subspan(6),28,900);
    const auto beforeRegression=q->pop();
    require(beforeRegression && !q->pop() && q->takeErrors()==SysExInvalidTimestamp,
            "Regressing SysEx continuation published a packet or discarded prior complete input");
    same(*beforeRegression);
    q->receive(std::span(packet).first(4),29,1100);
    q->receive(std::span(packet).subspan(4),30,1200,false,nullptr,1199);
    const auto afterRegression=q->pop();
    require(afterRegression && afterRegression->timestampNs==1100 &&
            afterRegression->completedAtNs==1200 && !q->takeErrors(),
            "SysEx recovery did not preserve its start and final driver timestamp");
    same(*afterRegression);
    q->receive(std::span(packet).first(4),1,1);q->receive({},0,0,true);
    q->receive(std::span(packet).subspan(4),1,1);
    require(!q->pop() && q->takeErrors()==SysExDriverError,"Driver error published a truncated dump");
    std::vector<std::uint8_t> maximum(MidiSysExMessage::maximumBytes,42);
    maximum.front()=0xf0;maximum[1]=0x7d;maximum.back()=0xf7;
    q->receive(maximum,1,1);auto largest=q->pop();require(largest && largest->size==maximum.size(),"Maximum message rejected");
    maximum.insert(maximum.end()-1,1);q->receive(maximum,1,1);
    require(!q->pop() && q->takeErrors()==SysExTooLarge,"Oversized message was truncated instead of rejected");
    q->receive(packet,1,1);same(*q->pop());require(!q->takeErrors(),"Parser did not recover after oversized dump");
    for(unsigned i=0;i<17;++i)q->receive(packet,i+1,i+1);
    require(q->takeErrors()==SysExOverflow,"Queue overflow not reported");
    for(unsigned i=0;i<16;++i){auto m=q->pop();require(m && m->driverMillis==i+1,"Queue overflow overwrote accepted messages");same(*m);}
    require(!q->pop(),"Queue had excess data");
    auto port=MidiInputPort::createLoopback();unsigned audioCalls=0;
    port->setAudioSink([](void *p,const MidiStampedMessage &)noexcept{++*static_cast<unsigned*>(p);return true;},&audioCalls,99);
    probe::Allocations heap;
#ifdef _WIN32
    probe::enter(&heap);
#endif
    for(unsigned i=0;i<1000;++i){
        port->injectSysEx(std::span(packet).first(4),5,500);
        port->injectSysEx(std::span(packet).subspan(4),6,600);
        auto m=port->popSysEx();require(bool(m),"Loopback receive failed");same(*m);
        require(m->timestampNs==500,"Loopback start timestamp lost");
    }
#ifdef _WIN32
    probe::leave();
#endif
    require(!heap.allocations && !heap.deallocations,"SysEx receive/pop allocated or freed");
    require(!audioCalls && !port->popStamped() && !port->takeFailure() && !port->takeSysExErrors(),"SysEx leaked to short-message/audio route");
    port->inject({0x00643c90,1,1000});require(audioCalls==1 && port->popStamped(),"Short MIDI route broken by SysEx");
    MidiSysExInbox inbox;
    q->receive(packet,1,1);auto m=q->pop();
    for(unsigned i=0;i<64;++i)require(inbox.accept(*m),"Inbox filled too early");
    require(!inbox.accept(*m) && inbox.messages().size()==64,"Inbox capacity overwrote old captures");
    const auto path=root/"received.syx";inbox.save(path);
    std::ifstream file(path,std::ios::binary);std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),{});
    require(bytes.size()==packet.size()*64,"SYX file size mismatch");
    for(unsigned i=0;i<64;++i)require(std::equal(packet.begin(),packet.end(),bytes.begin()+i*packet.size()),"SYX raw export differs");
#ifdef _WIN32
    bool locked=false;try{inbox.save(path);}catch(const std::exception &){locked=true;}
    require(locked && std::filesystem::file_size(path)==packet.size()*64,"Locked target did not preserve original capture");
#endif
    file.close(); // Windows readers can deny delete-sharing; explicit overwrite below needs it closed.
    inbox.clear();require(inbox.messages().empty(),"Inbox clear failed");
    bool rejected=false;try{inbox.save(path);}catch(const std::exception &){rejected=true;}
    require(rejected && std::filesystem::file_size(path)==packet.size()*64,"Empty save destroyed previous export");
    require(inbox.accept(*m),"Could not refill inbox");inbox.save(path);
    require(std::filesystem::file_size(path)==packet.size(),"Explicit replacement left old trailing bytes");
    const auto blocked=root/"blocked.syx";std::filesystem::create_directories(blocked);
    rejected=false;try{inbox.save(blocked);}catch(const std::exception &){rejected=true;}
    require(rejected && std::filesystem::is_directory(blocked) && inbox.messages().size()==1,"Failed publication destroyed destination or inbox");
    for(const auto &entry:std::filesystem::directory_iterator(root))
        require(entry.path().extension()!=".tmp","Failed save left a temporary file");
    auto closingPort=MidiInputPort::createLoopback();
    require(closingPort->injectSysEx(packet,1,100) &&
            closingPort->inject({0x00643c90,2,200}) &&
            closingPort->injectSysEx(std::span(packet).first(4),3,300),"Terminal input fixture could not queue its data");
    closingPort->stopReceiving();
    require(!closingPort->injectSysEx(std::span(packet).subspan(4),4,400) &&
            !closingPort->inject({0x00003c80,5,500}),"Stopped MIDI input accepted another event");
    const auto closedMessage=closingPort->popSysEx();
    const auto closedNote=closingPort->popStamped();
    require(closedMessage && closedNote && closedMessage->inputOrder<closedNote->inputOrder &&
            closedNote->packed==0x00643c90 && !closingPort->popSysEx() && !closingPort->popStamped(),
            "Stopping reception lost accepted events or published an incomplete message");
    same(*closedMessage);
    require(closingPort->takeSysExErrors()==SysExDriverError,"Closing with a partial SysEx did not report it");
    closingPort->stopReceiving();
    require(!closingPort->takeSysExErrors(),"Repeated shutdown duplicated the SysEx error");
    std::cout<<"PASS SysEx split/timestamp/realtime/malformed/driver/16384-byte/overflow recovery; 1000 loopback messages; 64-message raw export; host new="<<heap.allocations<<" delete="<<heap.deallocations<<'\n';
    return 0;
}catch(const std::exception &e){
#ifdef _WIN32
    probe::leave();
#endif
    std::cerr<<e.what()<<'\n';return 1;}}
