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
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
constexpr MidiControlAddress a{31,0},b{41,1},tail{51,2},ambient{61,3},past{71,2};
auto make(const std::filesystem::path &p,unsigned r){return std::make_unique<Sf2Instrument>(p,r);}
std::vector<float> render(Sf2Instrument &s,unsigned n){std::vector<float> v(n*2);s.render(v.data(),int(n));return v;}
void equal(const std::vector<float> &actual,std::vector<float> expected,const std::vector<float> &extra={}){
    double error=0,energy=0;check(actual.size()==expected.size(),"Gate PCM size mismatch");
    for(std::size_t i=0;i<actual.size();++i){if(!extra.empty())expected[i]+=extra[i];error=std::max(error,std::abs(double(actual[i])-expected[i]));energy+=double(expected[i])*expected[i];}
    check(energy>1e-12,"Gate oracle silent");if(error>1e-6){std::cerr<<"Gate PCM error="<<error<<'\n';throw std::runtime_error("Combined gate/tail transaction differs from independent live commands");}
}
template<class F> auto rt(F &&f){probe::Allocations t;probe::enter(&t);auto v=f();probe::leave();check(!t.allocations && !t.deallocations,"Gate transaction allocated/deleted host C++ objects");return v;}
void tone(Sf2Instrument &s,MidiControlAddress address){check(s.controlChange(address,7,50) && s.controlChange(address,10,30) && s.controlChangeAt(address,74,68,1001),"Gate tone commands failed");}
void old(Sf2Instrument &s,unsigned pedal){check(s.noteOnWithMidi(100,431,.6,a) && s.noteOnWithMidi(300,523,.3,tail) && s.noteOnWithMidi(200,777,.2,ambient),"Gate old notes failed");render(s,4096);check(s.controlChange(a,pedal,127),"Old pedal failed");s.noteOff(100);s.noteOff(300);render(s,64);}
void desired(Sf2Instrument &s,unsigned pedal){check(s.beginMidiControls(b) && s.controlChangeAt(b,121,0,1000),"Gate new context failed");tone(s,b);check(s.noteOnWithMidi(101,654,.6,b),"Gate donor note failed");render(s,4096);check(s.controlChange(b,pedal,127),"Gate donor pedal failed");s.noteOff(101);render(s,64);}
MidiVoiceEdit oldGate(unsigned mode,unsigned pedal){MidiVoiceEdit e;e.id=100;e.before={true,true,pedal==66,false};if(mode==0)e.after={true,true,pedal==66,false};if(mode==2)e.after.killed=true;e.address=b;e.preserve=true;e.pitch=mode==0;e.hz=449;e.playback={b.context,5,0,1,true};return e;}
MidiVoiceEdit importedGate(unsigned pedal){MidiVoiceEdit e;e.id=101;e.after={true,true,pedal==66,false};e.address=b;e.pitch=true;e.hz=654;e.velocity=.6;e.velocityChanged=true;e.playback={b.context,5,0,1,true};return e;}
}
int main(int argc,char **argv){try{
    check(argc==4,"Expected calibrated, piano and partial-layer SF2");unsigned cases=0;
    for(unsigned font=1;font<4;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned pedal:{64u,66u})for(unsigned mode=0;mode<3;++mode)for(bool killTail:{false,true}){
        auto receiver=make(pathFromUtf8(argv[font]),rate),oldRef=make(pathFromUtf8(argv[font]),rate),newRef=make(pathFromUtf8(argv[font]),rate),donor=make(pathFromUtf8(argv[font]),rate);
        old(*receiver,pedal);old(*oldRef,pedal);desired(*donor,pedal);desired(*newRef,pedal);
        Sf2NoteRecipe held,released;check(receiver->captureNoteRecipe(100,0,held) && receiver->captureNoteRecipe(300,0,released),"Old gate recipes missing");
        check(receiver->physicalNoteLayers(100,held.instance).value_or(0)>0 && receiver->physicalNoteLayers(300,released.instance).value_or(0)>0,"Gate/tail fixture has no physical audio to preserve");
        auto bytes=donor->midiControlState(b);const std::array<MidiControlEdit,2> controls{{{a,{},INT64_MIN,INT64_MIN},{b,bytes,1000,1001}}};
        const std::array<MidiVoiceEdit,2> gates{{oldGate(mode,pedal),importedGate(pedal)}};
        const std::array<PlaybackTailEdit,2> tails{{{100,held.instance,b,bytes,true,false,1000,1001},{300,released.instance,past,bytes,false,killTail,1000,1001}}};
        const Sf2Instrument::RestoreRequest request{donor.get(),101,0,0};
        check(rt([&]{return receiver->stageRestoreNotesAtBoundary({&request,1},controls,gates,tails);}),"Combined gates did not stage");
        Sf2NoteRecipe staged;check(receiver->captureNoteRecipe(100,0,staged) && staged.midi==a && !staged.noteOffSent,"Gate became visible before commit");
        donor.reset();bytes.clear();bytes.shrink_to_fit();rt([&]{receiver->commitRestoreNotesAtBoundary();return true;});
        if(mode==0){oldRef->setPitch(100,449);tone(*oldRef,a);}else if(mode==1){check(oldRef->controlChange(a,pedal,0),"Reference forced release failed");tone(*oldRef,a);}else check(oldRef->controlChange(a,120,0),"Reference kill failed");
        if(killTail)check(oldRef->controlChange(tail,120,0),"Reference tail kill failed");else tone(*oldRef,tail);
        if(mode==2)check(!receiver->captureNoteRecipe(100,0,staged),"Killed gate still registered");else check(receiver->captureNoteRecipe(100,0,staged) && staged.midi==b && staged.noteOffSent==(mode==1) && staged.playback==(mode==0?gates[0].playback:held.playback),"Gate binding/hold/identity mismatch");
        if(killTail)check(!receiver->captureNoteRecipe(300,0,staged),"Killed release tail still registered");else check(receiver->captureNoteRecipe(300,0,staged) && staged.midi==past,"Tail scope was not updated");
        check(receiver->captureNoteRecipe(101,0,staged) && staged.playback==gates[1].playback,"Imported gate identity missing");
        check(!receiver->takeProcessingError(),"Combined gate commit processing failed");
        equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));
        check(receiver->controlChange(b,pedal,0) && newRef->controlChange(b,pedal,0),"Combined future pedal failed");if(mode!=2)check(oldRef->controlChange(a,pedal,0),"Reference future pedal failed");
        equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));
        check(receiver->controlChange(b,7,90) && newRef->controlChange(b,7,90),"Future bound volume failed");if(mode!=2)check(oldRef->controlChange(a,7,90),"Reference bound volume failed");
        equal(render(*receiver,512),render(*oldRef,512),render(*newRef,512));++cases;
    }
    // Later validation must not release/rebind an earlier receiver's old gate,
    // modify its release tail, or expose its new context/imported voice.
    for(unsigned invalid=0;invalid<5;++invalid){
        const auto path=pathFromUtf8(argv[1]);auto receiver=make(path,48000),reference=make(path,48000),later=make(path,48000),donor=make(path,48000);
        old(*receiver,64);old(*reference,64);desired(*donor,64);Sf2NoteRecipe held,released;receiver->captureNoteRecipe(100,0,held);receiver->captureNoteRecipe(300,0,released);
        const auto bytes=donor->midiControlState(b);const std::array<MidiControlEdit,2> controls{{{a,{},INT64_MIN,INT64_MIN},{b,bytes,1000,1001}}};
        std::array<MidiVoiceEdit,2> gates{{oldGate(1,64),importedGate(64)}};
        std::array<PlaybackTailEdit,2> tails{{{100,held.instance,b,bytes,true,false,1000,1001},{300,released.instance,past,bytes,false,false,1000,1001}}};
        const Sf2Instrument::RestoreRequest request{donor.get(),101,0,0};bool accepted=false;
        if(invalid==0){auto bad=oldGate(0,64);bad.address={999,0};const std::array<Sf2RestoreTarget,2> targets{{{receiver.get(),{&request,1},controls,gates,tails},{later.get(),{},{},{&bad,1},{}}}};accepted=rt([&]{return restoreSf2Transaction(targets);});}
        else {if(invalid==1)gates[1]=gates[0];if(invalid==2)gates[1].after.released=false;if(invalid==3)tails[1]=tails[0];if(invalid==4){gates[0].after.active=true;gates[0].after.released=true;gates[0].address=b;gates[0].velocityChanged=true;}
            accepted=rt([&]{return receiver->restoreNotesAtBoundary({&request,1},controls,gates,tails);});}
        check(!accepted && !receiver->restoreNotesStaged(),"Invalid combined gate batch accepted/retained");Sf2NoteRecipe unchanged;check(receiver->captureNoteRecipe(100,0,unchanged) && unchanged.midi==a && !unchanged.noteOffSent,"Rejected gate released/rebound an old voice");
        check(!receiver->captureNoteRecipe(101,0,unchanged) && !receiver->takeProcessingError(),"Rejected gate partially imported or failed rollback");equal(render(*receiver,512),render(*reference,512));++cases;
    }
    std::cout<<"PASS SF2 restore gates: "<<cases<<" independent PCM/atomic cases; three fonts/rates, sustain/sostenuto, rebind/release/kill, newly released and existing tail ownership, future CC isolation, imported gates, copied state/donor lifetime, invalid later receiver, duplicate/inconsistent gates/tails and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
