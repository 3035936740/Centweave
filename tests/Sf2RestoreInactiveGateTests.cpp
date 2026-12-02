// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
constexpr MidiControlAddress voice{31,0},ambient{51,1};
std::vector<float> render(Sf2Instrument &s,unsigned n){std::vector<float> out(n*2);s.render(out.data(),int(n));return out;}
void equal(const std::vector<float> &a,const std::vector<float> &b,const std::vector<float> &c){double error=0,energy=0;for(std::size_t i=0;i<a.size();++i){const auto expected=b[i]+c[i];error=std::max(error,std::abs(double(a[i])-expected));energy+=double(expected)*expected;}check(energy>1e-12,"Inactive gate reference silent");if(error>1e-6){std::cerr<<"Inactive gate PCM error="<<error<<'\n';throw std::runtime_error("Reconstructed release tail was retuned/released twice");}}
}
int main(int argc,char **argv){try{
    check(argc==4,"Expected calibrated, piano and partial-layer SF2");unsigned cases=0;
    for(unsigned font=1;font<4;++font)for(unsigned rate:{44100u,48000u,96000u}){
        const auto file=pathFromUtf8(argv[font]);Sf2Instrument receiver(file,rate),oldRef(file,rate),newRef(file,rate);auto donor=std::make_unique<Sf2Instrument>(file,rate);
        for(auto *s:{&receiver,&oldRef}){check(s->noteOnWithMidi(200,777,.2,ambient),"Inactive gate ambient failed");render(*s,4160);}
        for(auto *s:{donor.get(),&newRef}){check(s->beginMidiControls(voice) && s->controlChange(voice,7,50) && s->controlChange(voice,10,30) && s->noteOnWithMidi(101,654,.6,voice),"Inactive gate source failed");render(*s,4096);s->noteOff(101);render(*s,64);}
        check(donor->physicalNoteLayers(101).value_or(0)>0,"Inactive gate source has no release audio");
        auto bytes=donor->midiControlState(voice);const MidiControlEdit control{voice,bytes};const Sf2Instrument::RestoreRequest request{donor.get(),101,0,0};
        // AudioEngine's MIDI batch builder sets pitch=true for a score note,
        // but fills hz/history only when after.active. Here after is inactive;
        // its unused hz remains the structure's default 440, not the tail's 654.
        MidiVoiceEdit gate;gate.id=101;gate.address=voice;gate.pitch=true;gate.playback={voice.context,7,0,0,true};
        check(!gate.after.active && gate.hz==440,"Inactive gate fixture changed");
        probe::Allocations trace;probe::enter(&trace);const bool restored=receiver.restoreNotesAtBoundary({&request,1},{&control,1},{&gate,1});probe::leave();
        check(restored,"Inactive default pitch rejected a valid prepared release tail");check(!trace.allocations && !trace.deallocations,"Inactive gate restore allocated/deleted host C++ objects");
        donor.reset();bytes.clear();Sf2NoteRecipe recipe;
        check(receiver.captureNoteRecipe(101,0,recipe) && recipe.hz==654 && recipe.releasing && recipe.noteOffSent && recipe.playback==gate.playback,"Inactive gate overwrote prepared tail metadata");
        equal(render(receiver,512),render(oldRef,512),render(newRef,512));
        check(receiver.controlChange(voice,7,90) && newRef.controlChange(voice,7,90),"Inactive tail future controller failed");
        equal(render(receiver,512),render(oldRef,512),render(newRef,512));check(!receiver.takeProcessingError(),"Inactive gate processing error");++cases;
    }
    std::cout<<"PASS SF2 inactive restore gate: "<<cases<<" independent release-tail PCM cases, three fonts/rates, real builder default unused pitch, preserved source Hz/identity/release phase, future CC and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
