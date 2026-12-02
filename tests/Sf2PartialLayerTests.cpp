// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
extern "C" {
FLUIDSYNTH_API int cw_fluid_flush_owner_events(fluid_synth_t *);
FLUIDSYNTH_API int cw_fluid_transfer_channel_voices(fluid_synth_t *,int,fluid_synth_t *,int);
FLUIDSYNTH_API int cw_fluid_transfer_fresh_channel_voices(fluid_synth_t *,int,fluid_synth_t *,int);
}
namespace cw {struct Sf2ExpressionTestAccess {
    static fluid_synth_t *native(Sf2Instrument &s){return s.synth_;}
    static unsigned layers(Sf2Instrument &s,std::uint64_t id){
        int channel=-1;for(std::size_t i=0;i<s.slots_.size();++i)if(s.slots_[i].id==id)channel=int(i);
        std::array<fluid_voice_t *,512> voices{};fluid_synth_get_voicelist(s.synth_,voices.data(),512,-1);unsigned n=0;
        for(auto *v:voices)if(v && fluid_voice_is_playing(v) && fluid_voice_get_channel(v)==channel)++n;return n;
    }
};}
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
std::vector<float> render(cw::Sf2Instrument &s,unsigned n){std::vector<float> a(2*n);s.render(a.data(),int(n));return a;}
void equal(const std::vector<float> &a,const std::vector<float> &b,bool requireEnergy=true){double peak=0,energy=0;check(a.size()==b.size(),"Partial layer length mismatch");for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}if(requireEnergy)check(energy>1e-12,"Partial layer oracle silent");if(peak>1e-6){std::cerr<<"partial layer PCM peak="<<peak<<'\n';throw std::runtime_error("Layer resurrection or changed continuing DSP");}}
int main(int argc,char **argv){try{
    check(argc==2,"Expected partial-layer SF2");unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(bool release:{false,true}){
        cw::Sf2Instrument receiver(cw::pathFromUtf8(argv[1]),rate),reference(cw::pathFromUtf8(argv[1]),rate);
        auto worker=std::make_unique<cw::Sf2Instrument>(cw::pathFromUtf8(argv[1]),rate);
        const cw::MidiControlAddress target{31,0},other{51,0};
        for(auto *s:{&receiver,&reference,worker.get()}){
            check(s->beginMidiControls(target),"Layer context failed");
            if(s!=worker.get())check(s->noteOnWithMidi(200,523,.7,other),"Layer unrelated note failed");
            if(s!=&receiver){check(s->noteOnWithMidi(100,431,.81,target),"Layer target failed");check(cw::Sf2ExpressionTestAccess::layers(*s,100)==3,"Expected three onset layers");}
            render(*s,4096);
            if(s!=&receiver){check(cw::Sf2ExpressionTestAccess::layers(*s,100)==2,"Short layer did not naturally end");s->setPitch(100,449);if(release)s->noteOff(100);}
            render(*s,64);
        }
        {
            cw::Sf2Instrument fresh(cw::pathFromUtf8(argv[1]),rate);
            check(fresh.noteOnWithMidi(100,431,.81,target),"Strict baseline note failed");
            check(cw_fluid_flush_owner_events(cw::Sf2ExpressionTestAccess::native(fresh))==FLUID_OK,"Strict baseline sync failed");
            check(cw_fluid_transfer_channel_voices(cw::Sf2ExpressionTestAccess::native(fresh),0,cw::Sf2ExpressionTestAccess::native(*worker),0)==FLUID_FAILED,"Strict baseline unexpectedly accepts unequal layer counts");
            check(cw::Sf2ExpressionTestAccess::layers(fresh,100)==3,"Strict rejection changed provisional layers");
            cw::Sf2Instrument untouched(cw::pathFromUtf8(argv[1]),rate);check(untouched.noteOnWithMidi(100,431,.81,target),"Aged reference failed");
            // The initial native quantum can be silent during SF2 envelope
            // delay. Subsequent rejection/restoration windows require energy.
            equal(render(fresh,64),render(untouched,64),false);
            check(cw_fluid_transfer_fresh_channel_voices(cw::Sf2ExpressionTestAccess::native(fresh),0,cw::Sf2ExpressionTestAccess::native(*worker),0)==FLUID_FAILED,"Already rendered provisional layers accepted");
            equal(render(fresh,128),render(untouched,128));
        }
        {
            cw::Sf2Instrument initial(cw::pathFromUtf8(argv[1]),rate),solo(cw::pathFromUtf8(argv[1]),rate);
            check(initial.beginMidiControls(target) && solo.noteOnWithMidi(100,431,.81,target),"Initial-cache setup failed");
            render(solo,4096);solo.setPitch(100,449);if(release)solo.noteOff(100);render(solo,64);
            check(initial.restoreNoteAtBoundary(*worker,100,0),"Initial empty-cache sentinel rejected");
            equal(render(initial,512),render(solo,512));
        }
        {
            cw::Sf2Instrument limited(cw::pathFromUtf8(argv[1]),rate),untouched(cw::pathFromUtf8(argv[1]),rate);
            for(auto *s:{&limited,&untouched}){
                check(fluid_synth_set_polyphony(cw::Sf2ExpressionTestAccess::native(*s),4)==FLUID_OK,"Layer capacity setup failed");
                check(s->beginMidiControls(target) && s->noteOnWithMidi(200,523,.7,other),"Layer capacity note failed");render(*s,4096);
            }
            check(!limited.restoreNoteAtBoundary(*worker,100,0),"Provisional full layer capacity not reserved");
            equal(render(limited,512),render(untouched,512));
        }
        check(receiver.restoreNoteAtBoundary(*worker,100,0),"Partly ended source layers rejected");worker.reset();
        equal(render(receiver,64),render(reference,64));
        check(cw::Sf2ExpressionTestAccess::layers(receiver,100)==2,"Ended transient layer was resurrected");
        equal(render(receiver,2048),render(reference,2048));
        check(receiver.controlChange(target,10,96) && reference.controlChange(target,10,96),"Layer future pan failed");
        equal(render(receiver,512),render(reference,512));++cases;
    }
    std::cout<<"PASS SF2 partial layers: "<<cases<<" independent stereo PCM cases, three onset layers/two survivors, naturally ended transient absent, phase/release/pan retained and unrelated voice unchanged after worker destruction\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
