// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PreparedProgramInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <iostream>
#include <algorithm>
using namespace cw;
namespace {
void check(bool v,const char *why){if(!v)throw std::runtime_error(why);}
struct Probe final:IInstrument {
    bool supported=true,reject=false,pedalCapabilities=true,tailChanged=false;unsigned calls=0,held=0;float signal=0;
    bool midiSysExTransportSupported()const override{return supported;}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> batch)override{++calls;if(reject)return false;for(const auto &m:batch)signal+=m.bytes[2]*.01f;return true;}
    MidiCCCapabilities midiCCCapabilities()const override{MidiCCCapabilities c;for(unsigned ch=0;ch<16;++ch)for(unsigned cc:{64u,66u,121u})if(pedalCapabilities || cc==121)c.channels[ch][cc/64]|=1ull<<(cc%64);return c;}
    bool sendMidiCCBatch(std::span<const MidiCCMessage>)override{return true;}
    bool noteOn(std::uint64_t,double,double)override{++held;return true;}
    bool noteOnWithMidi(std::uint64_t id,double hz,double v,MidiControlAddress)override{return noteOn(id,hz,v);}
    void noteOff(std::uint64_t)override{if(held)--held;}
    void releaseAllNotes(std::uint64_t)override{held=0;}
    void silence()override{held=0;signal=0;}
    void render(float *out,int frames)override{std::fill_n(out,frames*2,signal);}
    std::size_t logicalVoices()const override{return held;}
    std::optional<std::uint32_t> tailFrames()const override{return 64;}
    bool takeTailChange()override{const bool changed=tailChanged;tailChanged=false;return changed;}
};
}
int main(){try{
    std::vector<PreparedProgramInstrument::Receiver> receivers;std::array<Probe *,5> raw{};
    for(unsigned i=0;i<5;++i){auto p=std::make_unique<Probe>();raw[i]=p.get();if(i==4)p->supported=false;
        receivers.push_back({i+1,{i==2?200u:100u,i==1?11u:2u},i>=3?std::optional<unsigned>(i==3?7:9):std::nullopt,i==0?8:UINT64_MAX,std::move(p)});}
    PreparedProgramInstrument source(std::move(receivers));
    check(source.restoreMidiProgramReceiverState({100,2},{},1) && source.restoreMidiProgramReceiverState({100,11},{},2) && source.restoreMidiProgramReceiverState({200,2},{},3),"Context activation failed");
    check(source.startMidiNoteInProgramReceiver(1,1,440,.8,{}, {100,2}),"Old receiver note failed");
    const std::array<std::uint8_t,4> a{0xf0,0x7d,1,0xf7},b{0xf0,0x7d,2,0xf7},bad{0xf0,0x7d,0x90,0xf7};
    const MidiSysExView first{a},second{b},invalid{bad};std::array<MidiSysExView,2> malformed{first,invalid};
    std::array<float,128> audio{};probe::Allocations trace;probe::enter(&trace);
    check(!source.sendContextSysExBatch(100,malformed) && !raw[0]->calls && !raw[1]->calls,"Malformed batch changed a receiver prefix");
    check(!source.sendContextSysExBatch(999,{&first,1}),"Unknown context accepted opaque command");
    check(source.sendContextSysExBatch(100,{&first,1}),"Global context dispatch failed");
    check(raw[0]->calls==1 && raw[1]->calls==1 && !raw[2]->calls && !raw[3]->calls && !raw[4]->calls,"SysEx missed a MIDI lane or reached another Clip/future preset");
    source.setEventProjectFrame(0);source.render(audio.data(),8);for(unsigned i=0;i<16;++i)check(std::abs(audio[i]-.02f)<1e-6,"Initial context audio differs");
    check(source.selectMidiProgramReceiver({100,2},4,7),"Future preset activation failed");
    check(source.sendContextSysExBatch(100,{&second,1}),"Active/tail context dispatch failed");
    check(raw[0]->calls==2 && raw[1]->calls==2 && raw[3]->calls==1 && !raw[2]->calls && !raw[4]->calls,"Old held receiver or new preset routing differs");
    source.noteOff(1);source.setEventProjectFrame(8);source.render(audio.data(),64);
    // Opaque commands invalidated pedal knowledge: do not finish an old epoch
    // merely from its advertised short tail. Explicit CC121 establishes release.
    check(source.sendContextSysExBatch(100,{&first,1}) && raw[0]->calls==3,"Unknown post-SysEx gate state dropped an old receiver early");
    check(source.controlChange({100,2},121,0),"Explicit reset failed");
    source.setEventProjectFrame(72);source.render(audio.data(),64);
    check(source.sendContextSysExBatch(100,{&first,1}) && raw[0]->calls==4 && raw[1]->calls==4 && raw[3]->calls==3,"Opaque command reused stale pre-command tail cutoff after gate reset");
    source.endMidiControls({100,2});check(source.sendContextSysExBatch(100,{&first,1}) && raw[1]->calls==5 && raw[3]->calls==3,"Closed MIDI lane still received global command");
    source.endMidiControls({100,11});check(!source.sendContextSysExBatch(100,{&first,1}) && source.sendContextSysExBatch(200,{&first,1}) && raw[2]->calls==1,"Clip end leaked across contexts");
    probe::leave();check(!trace.allocations && !trace.deallocations && !source.takeProcessingError(),"Context dispatch allocated/freed or failed");
    check(!source.takeTailChange(),"An already unknown aggregate tail published a false metadata change");
    {
        auto old=std::make_unique<Probe>(),future=std::make_unique<Probe>();auto *past=old.get(),*current=future.get();old->pedalCapabilities=false;future->pedalCapabilities=false;
        std::vector<PreparedProgramInstrument::Receiver> r;r.push_back({1,{17,2},{},0,std::move(old)});r.push_back({2,{17,2},7,UINT64_MAX,std::move(future)});
        PreparedProgramInstrument group(std::move(r));check(group.restoreMidiProgramReceiverState({17,2},{},1),"Finite-tail fixture activation failed");
        group.setEventProjectFrame(0);group.render(audio.data(),64);
        check(group.selectMidiProgramReceiver({17,2},2,7) && group.sendContextSysExBatch(17,{&first,1}),"New receiver after completed finite tail failed");
        check(!past->calls && current->calls==1,"Receiver already finished before SysEx was resurrected");
    }
    {
        auto p=std::make_unique<Probe>();p->pedalCapabilities=false;
        std::vector<PreparedProgramInstrument::Receiver> r;r.push_back({1,{7,2},{},UINT64_MAX,std::move(p)});PreparedProgramInstrument group(std::move(r));
        check(group.tailFrames()==64 && !group.takeTailChange(),"Initial known-tail fixture incorrect");
        check(group.restoreMidiProgramReceiverState({7,2},{},1) && group.sendContextSysExBatch(7,{&first,1}),"Unknown-tail command rejected");
        check(!group.tailFrames() && group.takeTailChange() && !group.takeTailChange() && !group.takeProcessingError(),"Opaque command retained false finite tail or failed to publish host policy change");
        check(group.sendContextSysExBatch(7,{&first,1}) && !group.takeTailChange(),"Unknown-tail policy repeatedly notified unchanged metadata");
    }
    for(bool retired:{false,true}){
        auto p=std::make_unique<Probe>();auto *receiver=p.get();
        p->pedalCapabilities=false;p->signal=.25f;
        std::vector<PreparedProgramInstrument::Receiver> r;r.push_back({1,{8,2},{},32,std::move(p)});
        PreparedProgramInstrument group(std::move(r));
        if(retired){
            check(group.restoreMidiProgramReceiverState({8,2},{},1),"Tail fixture activation failed");
            group.setEventProjectFrame(0);group.render(audio.data(),64);
        }
        receiver->tailChanged=true;
        check(group.takeTailChange() && !group.takeTailChange() && !group.tailFrames(),"Receiver tail change did not publish once");
        if(!retired)check(group.restoreMidiProgramReceiverState({8,2},{},1),"Pending tail fixture activation failed");
        probe::Allocations tailTrace;probe::enter(&tailTrace);
        for(unsigned frame=retired?64:0;frame<256;frame+=64){
            group.setEventProjectFrame(frame);group.render(audio.data(),64);
            check(std::all_of(audio.begin(),audio.end(),[](float value){return value==.25f;}),"Tail notification cut audio at the old retirement limit");
        }
        probe::leave();
        check(!group.takeProcessingError() && !tailTrace.allocations && !tailTrace.deallocations,"Tail update failed or allocated on audio");
    }
    for(bool unsupported:{false,true}){
        auto a=std::make_unique<Probe>(),b=std::make_unique<Probe>();auto *left=a.get(),*right=b.get();b->supported=!unsupported;b->reject=!unsupported;
        std::vector<PreparedProgramInstrument::Receiver> r;r.push_back({1,{9,2},{},UINT64_MAX,std::move(a)});r.push_back({2,{9,11},{},UINT64_MAX,std::move(b)});
        PreparedProgramInstrument group(std::move(r));check(group.restoreMidiProgramReceiverState({9,2},{},1) && group.restoreMidiProgramReceiverState({9,11},{},2),"Failure fixture activation failed");
        probe::Allocations failTrace;probe::enter(&failTrace);check(!group.sendContextSysExBatch(9,{&first,1}),"Unsupported/rejected group accepted SysEx");
        if(unsupported)check(!left->calls && !right->calls,"Capability preflight partially delivered group");
        else{
            check(left->calls==1 && right->calls==1,"Rejection fixture did not exercise partial SDK acceptance");
            std::fill(audio.begin(),audio.end(),1);group.setEventProjectFrame(0);group.render(audio.data(),64);
            check(std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),"Partly delivered SysEx group produced audio");
            check(group.takeProcessingError() && !group.sendContextSysExBatch(9,{&first,1}),"Failed group allowed blind retry");
        }
        probe::leave();check(!failTrace.allocations && !failTrace.deallocations,"SysEx failure path allocated/freed");
    }
    std::cout<<"PASS context-wide SysEx across MIDI channels, current/old-tail/future/finished/closed scope, conservative gate retention/reset, atomic preflight, partial-failure silence; host new=0 delete=0\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
