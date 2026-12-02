// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PreparedProgramInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
struct LocalProbe final:IInstrument {
    bool supported=true,local=true,damper=false,sustained=false;unsigned held=0,count=0;int rendered=0;float sample=0;
    std::array<MidiCCMessage,32> received{};
    MidiCCCapabilities midiCCCapabilities()const override{MidiCCCapabilities c;for(unsigned ch=0;ch<16;++ch){for(unsigned cc:{64u,124u,125u,126u,127u})c.enable(ch,cc);if(supported)c.enable(ch,122);}return c;}
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages)override{
        for(auto m:messages)if(!midiCCCapabilities().supports(m.channel,m.controller) || count+messages.size()>received.size())return false;
        for(auto m:messages){received[count++]=m;if(m.controller==122)local=m.value==127;if(m.controller==64)damper=m.value>=64;
            if(m.controller>=124){sustained=held && damper;held=0;}}return true;
    }
    bool noteOn(std::uint64_t,double,double)override{++held;return true;}
    void noteOff(std::uint64_t)override{if(held)--held;}
    void releaseAllNotes(std::uint64_t)override{held=0;}
    void silence()override{held=0;}
    void render(float *out,int frames)override{rendered=frames;sample=held || (sustained && damper)?.25f:0.f;std::fill_n(out,frames*2,sample);}
    bool copyOutputBus(std::size_t bus,float *out,int frames)const override{if(bus || frames!=rendered)return false;std::fill_n(out,frames*2,sample);return true;}
    std::size_t logicalVoices()const override{return held;}
};
int main(){try{
    std::array<LocalProbe *,4> raw{};std::vector<PreparedProgramInstrument::Receiver> receivers;
    const std::array<MidiControlAddress,4> addresses{{{9,2},{9,2},{9,11},{10,2}}};
    for(unsigned i=0;i<4;++i){auto probe=std::make_unique<LocalProbe>();raw[i]=probe.get();receivers.push_back({i+1,addresses[i],std::nullopt,UINT64_MAX,std::move(probe)});}
    PreparedProgramInstrument source(std::move(receivers));
    for(unsigned i=0;i<4;++i)check(source.restoreMidiProgramReceiverState(addresses[i],{},i+1),"Local context activation failed");
    check(source.supportsMidiController(122),"Local control falsely unsupported");
    cw::probe::Allocations allocations;
    {cw::probe::enter(&allocations);struct Leave{~Leave(){cw::probe::leave();}} leave;
        check(source.controlChange({9,2},64,127),"Pedal setup failed");
        for(unsigned value:{1u,63u,64u,126u,128u})check(!source.controlChange({9,2},122,value),"Malformed Local Control accepted");
        check(raw[0]->count==1 && raw[1]->count==1 && !raw[2]->count && !raw[3]->count,"Rejected Local Control partially delivered");
        for(unsigned value:{0u,127u,0u,127u})check(source.controlChange({9,2},122,value),"Local Control endpoint rejected");
        for(unsigned i=0;i<2;++i){check(raw[i]->count==5 && raw[i]->local && raw[i]->damper,"Local Control changed pedal or lost epochs");for(unsigned j=0;j<4;++j)check(raw[i]->received[j+1].controller==122 && raw[i]->received[j+1].value==(j%2?127u:0u),"Local command order changed");}
        check(!raw[2]->count && !raw[3]->count && raw[2]->local && raw[3]->local,"Local command crossed source or Clip");
        check(source.controlChange({9,2},122,0) && source.startMidiNoteInProgramReceiver(2,42,431,1,{}, {9,2}),"MIDI note rejected with Local Off");
        std::array<float,32> out{};source.setEventProjectFrame(0);source.render(out.data(),16);
        check(source.logicalVoices()==1 && source.isNoteHeld(42),"Local Off killed a MIDI note");for(float x:out)check(x==.25f,"Local Off muted incoming MIDI");
        check(source.controlChange({9,2},122,127) && source.logicalVoices()==1,"Local On changed held MIDI voice");source.noteOff(42);
        check(!source.takeProcessingError(),"Local control reported processing failure");source.silence();source.stopProcessing();
    }
    check(!allocations.allocations && !allocations.deallocations,"Local control allocated in audio path");
    for(unsigned cc:{124u,125u,126u,127u}){
        auto a=std::make_unique<LocalProbe>(),b=std::make_unique<LocalProbe>();auto *target=a.get(),*other=b.get();
        std::vector<PreparedProgramInstrument::Receiver> modes;modes.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(a)});modes.push_back({2,{9,11},std::nullopt,UINT64_MAX,std::move(b)});
        PreparedProgramInstrument mode(std::move(modes));check(mode.restoreMidiProgramReceiverState({9,2},{},1) && mode.restoreMidiProgramReceiverState({9,11},{},2),"Mode activation failed");
        cw::probe::Allocations tracked;
        {cw::probe::enter(&tracked);struct Leave{~Leave(){cw::probe::leave();}} leave;
            check(mode.supportsMidiController(cc) && mode.controlChange({9,2},64,127) && mode.startMidiNoteInProgramReceiver(1,1,431,1,{}, {9,2}) && mode.startMidiNoteInProgramReceiver(2,2,440,1,{}, {9,11}),"Mode setup failed");
            const auto sent=target->count;
            if(cc!=126)check(!mode.controlChange({9,2},cc,1) && target->count==sent && mode.logicalVoices()==2,"Malformed mode partly delivered");
            check(mode.controlChange({9,2},cc,cc==126?4:0) && mode.logicalVoices()==1 && !mode.isNoteHeld(1) && mode.isNoteHeld(2),"Native mode did not forget only released source");
            check(target->held==0 && other->held==1 && target->damper && !other->count,"Mode reset pedal or crossed source");
            mode.noteOff(1);std::array<float,32> out{};mode.setEventProjectFrame(0);mode.render(out.data(),16);for(float x:out)check(x==.5f,"Mode hard-muted pedal-held release");
            check(mode.controlChange({9,2},64,0),"Mode pedal release failed");mode.setEventProjectFrame(16);mode.render(out.data(),16);for(float x:out)check(x==.25f,"Mode pedal-held source failed to release");
            check(mode.startMidiNoteInProgramReceiver(1,3,564.707394928,1,{}, {9,2}) && mode.logicalVoices()==2 && !mode.takeProcessingError(),"Mode retrigger failed");mode.silence();mode.stopProcessing();
        }
        check(!tracked.allocations && !tracked.deallocations,"Mode control allocated on audio path");
    }
    auto a=std::make_unique<LocalProbe>(),b=std::make_unique<LocalProbe>();auto *first=a.get();b->supported=false;
    std::vector<PreparedProgramInstrument::Receiver> unsupported;unsupported.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(a)});unsupported.push_back({2,{9,2},std::nullopt,UINT64_MAX,std::move(b)});
    PreparedProgramInstrument reject(std::move(unsupported));check(reject.restoreMidiProgramReceiverState({9,2},{},1) && reject.restoreMidiProgramReceiverState({9,2},{},2),"Unsupported setup failed");
    check(!reject.controlChange({9,2},122,0) && first->count==0 && !reject.takeProcessingError(),"Capability preflight partly delivered Local Control");reject.silence();reject.stopProcessing();
    std::cout<<"PASS CC122 endpoints, ordered fanout, source/Clip isolation, pedal preservation, incoming MIDI under Local Off, preflight and new/delete=0\n";
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
