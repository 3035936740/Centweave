// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2RestoreTransaction.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
namespace cw {struct Sf2ExpressionTestAccess {
    static std::uint64_t generation(const Sf2Instrument &s){return s.controllerGeneration_;}
    static fluid_synth_t *native(Sf2Instrument &s){return s.synth_;}
};}
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
constexpr MidiControlAddress a{31,0},other{51,1};
auto make(const std::filesystem::path &path,unsigned rate){return std::make_unique<Sf2Instrument>(path,rate);}
std::vector<float> render(Sf2Instrument &s,unsigned n){std::vector<float> pcm(n*2);s.render(pcm.data(),int(n));return pcm;}
void equal(const std::vector<float> &actual,std::vector<float> expected,const std::vector<float> &extra={}){
    check(actual.size()==expected.size() && (extra.empty() || extra.size()==expected.size()),"Control PCM size mismatch");
    double peak=0,energy=0;for(std::size_t i=0;i<actual.size();++i){if(!extra.empty())expected[i]+=extra[i];peak=std::max(peak,std::abs(double(actual[i])-expected[i]));energy+=double(expected[i])*expected[i];}
    check(energy>1e-12,"Control reference silent");if(peak>1e-6){std::cerr<<"Control PCM peak="<<peak<<'\n';throw std::runtime_error("Prospective controls changed old/new voice DSP");}
}
template<class F> auto rt(F &&f){probe::Allocations trace;probe::enter(&trace);auto result=f();probe::leave();check(!trace.allocations && !trace.deallocations,"Restore controls allocated/deleted host C++ objects");return result;}
bool has(Sf2Instrument &s,MidiControlAddress address){try{s.midiControlState(address);return true;}catch(const std::exception &){return false;}}
void future(Sf2Instrument &s,bool pedal,bool program){
    check(s.beginMidiControls(a) && s.controlChangeAt(a,121,0,1000) && s.controlChange(a,7,45) && s.controlChange(a,10,85) && s.controlChangeAt(a,74,68,1001),"Future controls failed");
    if(program)check(s.programChange(a,1) && s.controlChange(a,0,0) && s.controlChange(a,32,2),"Future bank/program failed");
    if(pedal)check(s.controlChange(a,64,127),"Future pedal failed");
}
}
int main(int argc,char **argv){try{
    check(argc==5,"Expected calibrated, piano, partial and program SF2");unsigned cases=0;
    for(unsigned font=1;font<5;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned mode=0;mode<3;++mode)for(bool pedal:{false,true}){
        const auto path=pathFromUtf8(argv[font]);const bool existing=mode!=0,import=mode!=2,program=font==4;
        auto receiver=make(path,rate),oldRef=make(path,rate),newRef=make(path,rate),donor=make(path,rate);
        for(auto *s:{receiver.get(),oldRef.get()}){
            check(s->noteOnWithMidi(200,777,.2,other),"Old ambient failed");
            if(existing)check(s->noteOnWithMidi(201,523,.25,a),"Old same-context note failed");render(*s,4160);
        }
        for(auto *s:{donor.get(),newRef.get()}){future(*s,pedal,program);if(import)check(s->noteOnWithMidi(100,431,.6,a),"New target failed");render(*s,4096);if(pedal && import)s->noteOff(100);render(*s,64);}
        auto bytes=donor->midiControlState(a);const MidiControlEdit edit{a,bytes,1000,1001};
        const Sf2Instrument::RestoreRequest request{donor.get(),100,0,0};const auto notes=import?std::span<const Sf2Instrument::RestoreRequest>(&request,1):std::span<const Sf2Instrument::RestoreRequest>{};
        const auto oldGeneration=Sf2ExpressionTestAccess::generation(*receiver);const auto previous=existing?receiver->midiControlState(a):std::vector<std::uint8_t>{};
        check(rt([&]{return receiver->stageRestoreNotesAtBoundary(notes,{&edit,1});}),"Prospective controller stage rejected");
        check(Sf2ExpressionTestAccess::generation(*receiver)==oldGeneration,"Staging advanced real controller generation");
        if(existing)check(receiver->midiControlState(a)==previous,"Staging mutated active controller state");else check(!has(*receiver,a),"New context visible before commit");
        donor.reset();bytes.clear();bytes.shrink_to_fit(); // no borrowed control blob or donor may survive staging
        rt([&]{receiver->commitRestoreNotesAtBoundary();return true;});
        if(existing)future(*oldRef,pedal,program);
        check(has(*receiver,a) && !receiver->takeProcessingError(),"Controller commit failed");
        equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));
        if(pedal){check(receiver->controlChange(a,64,0) && newRef->controlChange(a,64,0),"Restored pedal release failed");if(existing)check(oldRef->controlChange(a,64,0),"Old pedal release failed");}
        equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));
        if(program){
            check(receiver->programChange(a,3) && newRef->programChange(a,3),"Pending bank was not retained");if(existing)check(oldRef->programChange(a,3),"Old pending bank reference failed");
            check(receiver->noteOnWithMidi(300,600,.3,a) && newRef->noteOnWithMidi(300,600,.3,a),"New preset note failed");
            equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));
        }
        ++cases;
    }
    // A later receiver rejects its blob. Earlier staged new contexts must not
    // become visible, change generations, or affect subsequent normal notes.
    for(bool existing:{false,true}){
        const auto path=pathFromUtf8(argv[1]);auto receiver=make(path,48000),reference=make(path,48000),later=make(path,48000),donor=make(path,48000);
        for(auto *s:{receiver.get(),reference.get()}){check(s->noteOnWithMidi(200,777,.2,other),"Rollback ambient failed");if(existing)check(s->noteOnWithMidi(201,523,.25,a),"Rollback context note failed");render(*s,4160);}
        future(*donor,false,false);check(donor->noteOnWithMidi(100,431,.6,a),"Rollback donor failed");render(*donor,4160);
        auto good=donor->midiControlState(a),bad=good;bad[0]='X';const MidiControlEdit first{a,good,1000,1001},invalid{a,bad,1000,1001};const Sf2Instrument::RestoreRequest note{donor.get(),100,0,0};
        const std::array<Sf2RestoreTarget,2> targets{{{receiver.get(),{&note,1},{&first,1}},{later.get(),{&note,1},{&invalid,1}}}};
        const auto generation=Sf2ExpressionTestAccess::generation(*receiver);const auto old=existing?receiver->midiControlState(a):std::vector<std::uint8_t>{};
        check(!rt([&]{return restoreSf2Transaction(targets);}),"Invalid later control blob accepted");
        check(!receiver->restoreNotesStaged() && Sf2ExpressionTestAccess::generation(*receiver)==generation && !receiver->takeProcessingError(),"Rollback changed controller generation");
        if(existing)check(receiver->midiControlState(a)==old,"Rollback changed old controls");else check(!has(*receiver,a),"Rollback leaked new context");
        equal(render(*receiver,512),render(*reference,512));check(receiver->noteOnWithMidi(300,600,.3,other) && reference->noteOnWithMidi(300,600,.3,other),"Rollback future note failed");equal(render(*receiver,512),render(*reference,512));++cases;
    }
    // Valid future controls pass validation, then native staging fails after
    // importing the first note. Neither new nor updated contexts may escape.
    for(bool existing:{false,true}){
        const auto path=pathFromUtf8(argv[3]);auto receiver=make(path,48000),reference=make(path,48000),donor=make(path,48000);
        for(auto *s:{receiver.get(),reference.get()}){
            check(fluid_synth_set_polyphony(Sf2ExpressionTestAccess::native(*s),6)==FLUID_OK,"Control capacity setup failed");
            check(s->noteOnWithMidi(200,777,.2,other),"Control capacity ambient failed");if(existing)check(s->beginMidiControls(a),"Control capacity old context failed");render(*s,4160);
        }
        future(*donor,false,false);check(donor->noteOnWithMidi(100,431,.6,a) && donor->noteOnWithMidi(101,433,.55,a),"Control capacity donors failed");render(*donor,4160);
        const auto bytes=donor->midiControlState(a);const MidiControlEdit edit{a,bytes,1000,1001};
        const std::array<Sf2Instrument::RestoreRequest,2> notes{{{donor.get(),100,0,0},{donor.get(),101,0,0}}};
        const auto generation=Sf2ExpressionTestAccess::generation(*receiver);const auto old=existing?receiver->midiControlState(a):std::vector<std::uint8_t>{};
        const auto fine=fluid_synth_get_gen(Sf2ExpressionTestAccess::native(*receiver),1,GEN_FINETUNE);
        check(!rt([&]{return receiver->restoreNotesAtBoundary(notes,{&edit,1});}),"Control transaction exceeded native capacity");
        check(fluid_synth_get_gen(Sf2ExpressionTestAccess::native(*receiver),1,GEN_FINETUNE)!=fine,"Control capacity case did not stage the first native note");
        check(Sf2ExpressionTestAccess::generation(*receiver)==generation && !receiver->takeProcessingError(),"Capacity rollback changed controller ownership");
        if(existing)check(receiver->midiControlState(a)==old,"Capacity rollback changed existing controls");else check(!has(*receiver,a),"Capacity rollback published a new context");
        equal(render(*receiver,512),render(*reference,512));check(receiver->noteOnWithMidi(300,600,.3,a) && reference->noteOnWithMidi(300,600,.3,a),"Control rollback slot reuse failed");equal(render(*receiver,512),render(*reference,512));++cases;
    }
    // Reuse a retired context at full capacity. Retire/add order is irrelevant;
    // contexts used by unrelated voices must remain untouched.
    for(bool reverse:{false,true}){
        const auto path=pathFromUtf8(argv[1]);auto receiver=make(path,48000),donor=make(path,48000),reference=make(path,48000);
        for(unsigned i=0;i<128;++i)check(receiver->beginMidiControls({1000+i,0}),"Full context setup failed");
        future(*donor,false,false);future(*reference,false,false);check(donor->noteOnWithMidi(100,431,.6,a) && reference->noteOnWithMidi(100,431,.6,a),"Capacity target failed");render(*donor,4160);render(*reference,4160);
        const auto bytes=donor->midiControlState(a);std::array<MidiControlEdit,2> edits{{{{1001,0},{},INT64_MIN,INT64_MIN},{a,bytes,1000,1001}}};
        const Sf2Instrument::RestoreRequest note{donor.get(),100,0,0};
        check(!rt([&]{return receiver->restoreNotesAtBoundary({&note,1},{&edits[1],1});}) && !has(*receiver,a),"Full controller capacity was ignored");
        if(reverse)std::reverse(edits.begin(),edits.end());check(rt([&]{return receiver->restoreNotesAtBoundary({&note,1},edits);}),"Retired context capacity not reused");
        check(!has(*receiver,{1001,0}) && has(*receiver,a) && has(*receiver,{1000,0}),"Wrong context retired/reused");
        equal(render(*receiver,512),render(*reference,512));++cases;
    }
    std::cout<<"PASS SF2 restore controls: "<<cases<<" independent PCM/atomic cases; four fonts, three rates, new/updated/control-only contexts, old voice phase, copied blob/donor lifetime, pedal release, active/pending bank, future preset notes, cross-receiver rollback, full context retirement/reuse and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
