// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2ClipHistory.h"
#include "engine/Sf2HistoryReplay.h"
#include "engine/MidiPlayback.h"
#include "core/Paths.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace cw;
namespace {
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
std::vector<float> audio(Sf2Instrument &s){std::vector<float> out(4096);s.render(out.data(),2048);check(!s.takeProcessingError(),"Gate receiver error");return out;}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and default piano SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned scene=0;scene<13;++scene){
        std::cout<<"gate "<<font<<' '<<rate<<' '<<scene<<std::endl;
        const auto file=pathFromUtf8(argv[font]);Document d;d.bpm=120;d.channels[0].asset=pathToUtf8(file);d.channels[0].kind="sf2";d.clips[0].sourceOffset=Beat(1,2*rate);d.clips[0].length=Beat(2);
        d.patterns[0].notes={{"old",Beat(0),Beat(4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};
        auto cc=[&](Beat at,unsigned number,unsigned value){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,0,number,value,false});};
        if(scene==0 || scene==7)cc(Beat(1,4*rate),120,0);
        if(scene==1)cc(Beat(1,4*rate),123,0);
        if(scene==2){cc(Beat(0),64,127);cc(Beat(1,4*rate),123,0);}
        if(scene==3){cc(Beat(1,8*rate),66,127);d.patterns[0].notes[0].duration=Beat(1,4*rate);}
        if(scene==4){d.patterns[0].notes[0].duration=Beat(1,8*rate);cc(Beat(1,4*rate),66,127);}
        if(scene==5){cc(Beat(0),66,127);d.patterns[0].notes[0].start=Beat(1,8*rate);d.patterns[0].notes[0].duration=Beat(1,8*rate);}
        if(scene==6){cc(Beat(0),64,127);d.patterns[0].notes[0].duration=Beat(1,8*rate);}
        if(scene==7)d.patterns[0].notes.push_back({"fresh",Beat(3,8*rate),Beat(4),{PitchBinding::AbsoluteHz,439},.8,d.channels[0].id});
        if(scene==8)cc(Beat(0),120,0);
        if(scene==9)cc(Beat(0),123,0);
        if(scene==10){cc(Beat(0),66,127);d.patterns[0].notes[0].duration=Beat(1,8*rate);}
        if(scene==11){cc(Beat(1,8*rate),64,127);d.patterns[0].notes[0].duration=Beat(1,8*rate);}
        if(scene==12){cc(Beat(1,8*rate),120,0);d.patterns[0].notes[0].duration=Beat(1,8*rate);d.patterns[0].notes.push_back({"fresh",Beat(1,8*rate),Beat(4),{PitchBinding::AbsoluteHz,439},.8,d.channels[0].id});}
        const auto history=compileSf2ClipHistory(d,d.clips[0].id,0,0,rate);Sf2HistoryReplay worker(history,0,std::make_unique<Sf2Instrument>(file,rate),rate);worker.advanceTo(history.toReplay(0),{},true);
        const MidiControlAddress address{midiClipContext(d.clips[0].id,0),0};auto id=[&](unsigned n){return midiRuntimeId(d.clips[0],{&d.patterns[0].notes[n],0,0,0,0});};
        Sf2Instrument ref(file,rate);check(ref.beginMidiControls(address),"Reference context failed");
        auto on=[&](unsigned n){check(ref.noteOnWithMidi(id(n),n?439:431,.8,address),"Reference note failed");};
        auto ctrl=[&](unsigned n){check(ref.controlChangeAt(address,n,n==64 || n==66?127:0,0),"Reference control failed");};
        // Literal original musical order, all actions happen before sample zero.
        if(scene==0){on(0);ctrl(120);}if(scene==1){on(0);ctrl(123);}if(scene==2){ctrl(64);on(0);ctrl(123);}
        if(scene==3){on(0);ctrl(66);ref.noteOff(id(0));}if(scene==4){on(0);ref.noteOff(id(0));ctrl(66);}
        if(scene==5){ctrl(66);on(0);ref.noteOff(id(0));}if(scene==6){ctrl(64);on(0);ref.noteOff(id(0));}
        if(scene==7){on(0);ctrl(120);on(1);}
        if(scene==8){ctrl(120);on(0);}if(scene==9){ctrl(123);on(0);}
        if(scene==10){ctrl(66);on(0);ref.noteOff(id(0));}if(scene==11){on(0);ctrl(64);ref.noteOff(id(0));}
        if(scene==12){on(0);ctrl(120);ref.noteOff(id(0));on(1);}
        const auto actual=audio(worker.instrument()),expected=audio(ref);double peak=0,energy=0;for(std::size_t i=0;i<actual.size();++i){peak=std::max(peak,std::abs(double(actual[i])-expected[i]));energy+=double(expected[i])*expected[i];}
        check(worker.instrument().isNoteHeld(id(0))==(scene==8 || scene==9),"Pre-trim key state differs after collapsed gate actions");
        check(worker.instrument().logicalVoices()==ref.logicalVoices(),"Pre-trim physical voice count differs");
        if(scene==7 || scene==12)check(worker.instrument().isNoteHeld(id(1)),"Fresh same-frame key was killed");
        if(scene==2 || scene==3 || scene==6 || scene==7 || scene==8 || scene==9 || scene==11 || scene==12)check(energy>1e-10,"Expected held/fresh reference is silent");
        if(peak>1e-6){std::cerr<<"Gate PCM peak="<<peak<<'\n';throw std::runtime_error("Pre-trim gates differ from native chronological actions");}++cases;
    }
    const auto file=pathFromUtf8(argv[1]);Document d;d.channels[0].asset=pathToUtf8(file);d.clips[0].sourceOffset=Beat(1);d.patterns[0].notes={{"check",Beat(0),Beat(4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};d.patterns[0].midiControls={{newId(),Beat(0),d.channels[0].id,0,64,127,false}};const auto valid=compileSf2ClipHistory(d,d.clips[0].id,0,0,48000);
    auto rejected=[&](Sf2ClipHistory history){bool failed=false;try{Sf2HistoryReplay worker(history,0,std::make_unique<Sf2Instrument>(file,48000),48000);}catch(const std::exception &){failed=true;}check(failed,"Corrupt Clip boundary metadata accepted");};
    auto bad=valid;bad.boundaryOrder.clear();rejected(bad);bad=valid;bad.boundaryOrder[0].index=SIZE_MAX;rejected(bad);bad=valid;bad.boundaryOrder.push_back(bad.boundaryOrder.back());rejected(bad);bad=valid;bad.boundaryOrder[0].frame++;rejected(bad);
    std::cout<<"PASS SF2 Clip gate order: "<<cases<<" independent native PCM/key-state cases, CC120/123, sustain/sostenuto, zero-frame duration, chronological prefix and true beat ties, fresh same-frame note and rejected stale/incomplete order\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
