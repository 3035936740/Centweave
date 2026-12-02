// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
extern "C" FLUIDSYNTH_API int cw_fluid_flush_owner_events(fluid_synth_t *);
namespace cw {struct Sf2ExpressionTestAccess {
    static fluid_synth_t *native(Sf2Instrument &s){return s.synth_;}
    static std::pair<std::int64_t,std::int64_t> times(const Sf2Instrument &s,std::uint64_t id){for(const auto &slot:s.slots_)if(slot.id==id)return {slot.pressureFrame,slot.brightnessFrame};return {};}
};}
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
std::vector<float> render(cw::Sf2Instrument &s,unsigned n){std::vector<float> a(2*n);s.render(a.data(),int(n));return a;}
void equal(const std::vector<float> &a,const std::vector<float> &b,const char *text){
    double peak=0,energy=0;check(a.size()==b.size(),"Restore length mismatch");
    for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}
    if(peak>1e-6){std::cerr<<text<<" peak="<<peak<<'\n';throw std::runtime_error(text);}check(energy>1e-9,"Restore oracle silent");
}
}
int main(int argc,char **argv){try{
    check(argc==4,"Expected calibrated, piano and program SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})
    for(unsigned gate=0;gate<4;++gate)for(bool biased:{false,true}){
        std::cout<<"restore "<<font<<' '<<rate<<' '<<gate<<' '<<biased<<std::endl;
        cw::Sf2Instrument receiver(cw::pathFromUtf8(argv[font]),rate),reference(cw::pathFromUtf8(argv[font]),rate);
        auto source=std::make_unique<cw::Sf2Instrument>(cw::pathFromUtf8(argv[font]),rate);
        const cw::MidiControlAddress address{31,2},other{51,1};
        const cw::PlaybackVoiceIdentity identity{73,4,-64,.5,true};const std::int64_t bias=biased?64:0;
        for(auto *s:{&receiver,&reference,source.get()}){
            check(s->beginMidiControls(address),"Restore context failed");
            check(s->controlChange(address,10,33) && s->controlChange(address,11,95),"Restore controls failed");
            if(s!=source.get()){
                check(s->noteOnWithMidi(200,523,.7,other) && s->noteOnWithMidi(201,659,.4,other),"Restore unrelated notes failed");
                // Different native note counters exercise owner-local sostenuto
                // ordering while both unrelated voices must remain unchanged.
            }
            if(s!=&receiver){check(s->noteOnWithMidi(100,431,.81,address),"Restore target failed");s->bindPlaybackVoice(100,identity);}
            render(*s,4096);
            check(s->controlChangeAt(address,121,0,4000+(s==source.get()?bias:0)),"Restore reset failed");
            if(s!=&receiver){s->setPitch(100,600);s->setPlaybackExpression(100,1,.7,4001+(s==source.get()?bias:0));s->setPlaybackExpression(100,2,.6,4002+(s==source.get()?bias:0));}
            if(gate==1)check(s->controlChange(address,64,127),"Restore pedal failed");
            if(gate==3)check(s->controlChange(address,66,127),"Restore sostenuto failed");
            if(gate && s!=&receiver)s->noteOff(100);
            render(*s,64);
        }
        cw::Sf2NoteRecipe original;check(source->captureNoteRecipe(100,0,original),"Source recipe missing");
        check(!receiver.restoreNoteAtBoundary(*source,100,UINT64_MAX,bias),"Wrong instance accepted");
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);
        const auto accepted=receiver.restoreNoteAtBoundary(*source,100,original.instance,bias);cw::probe::leave();
        if(!accepted){
            cw::Sf2Instrument fresh(cw::pathFromUtf8(argv[font]),rate);fresh.noteOnWithMidi(100,431,.81,address);
            cw_fluid_flush_owner_events(cw::Sf2ExpressionTestAccess::native(fresh));
            for(auto *instrument:{source.get(),&fresh}){
                std::array<fluid_voice_t *,512> voices{};fluid_synth_get_voicelist(cw::Sf2ExpressionTestAccess::native(*instrument),voices.data(),512,-1);
                for(auto *v:voices)if(v && fluid_voice_is_playing(v))std::cerr<<(instrument==source.get()?"source":"fresh")<<" channel="<<fluid_voice_get_channel(v)<<" key="<<fluid_voice_get_key(v)<<" vel="<<fluid_voice_get_velocity(v)<<'\n';
            }
        }
        check(accepted,"Matching boundary restore rejected");check(!allocations.allocations && !allocations.deallocations,"Restore allocated host C++ objects");
        cw::Sf2NoteRecipe restored;check(receiver.captureNoteRecipe(100,0,restored),"Adopted recipe missing");
        check(restored.key==69 && restored.hz==600 && restored.velocity==103 && restored.playback==identity && restored.midi==address,"Adoption lost mapping, identity or current pitch");
        check(restored.releasing==bool(gate) && restored.noteOffSent==(gate==2),"Adoption lost held/release state");
        check(cw::Sf2ExpressionTestAccess::times(receiver,100)==std::pair<std::int64_t,std::int64_t>{4001,4002},"Adoption retained worker-biased expression clocks");
        check(!receiver.restoreNoteAtBoundary(*source,100,original.instance,bias),"Existing ID overwritten");
        source.reset();equal(render(receiver,512),render(reference,512),"Restored DSP or unrelated voice changed");
        if(gate==1 || gate==3){const unsigned cc=gate==1?64:66;
            check(receiver.controlChange(address,cc,0) && reference.controlChange(address,cc,0),"Adopted pedal release failed");
            equal(render(receiver,256),render(reference,256),"Adopted sustain/sostenuto did not release independently");
            check(receiver.captureNoteRecipe(100,0,restored) && restored.noteOffSent,"Adopted pedal did not send native note-off");
        }
        check(receiver.controlChangeAt(address,121,0,5000) && reference.controlChangeAt(address,121,0,5000),"Post-restore reset failed");
        equal(render(receiver,512),render(reference,512),"Post-restore reset lost controller binding");
        check(receiver.controlChange(address,10,111) && reference.controlChange(address,10,111),"Post-restore pan failed");
        equal(render(receiver,512),render(reference,512),"Post-restore pan changed continuous pitch");
        if(gate==1){check(receiver.controlChange(address,64,0) && reference.controlChange(address,64,0),"Restored pedal release failed");equal(render(receiver,512),render(reference,512),"Restored pedal gate diverged");}
        ++cases;
    }
    for(unsigned rate:{44100u,48000u,96000u})for(bool selected:{false,true}){
        cw::Sf2Instrument receiver(cw::pathFromUtf8(argv[3]),rate),reference(cw::pathFromUtf8(argv[3]),rate);
        auto source=std::make_unique<cw::Sf2Instrument>(cw::pathFromUtf8(argv[3]),rate);
        const cw::MidiControlAddress a{82,0},other{91,0};
        for(auto *s:{&receiver,&reference,source.get()}){
            check(s->beginMidiControls(a),"Preset restore context failed");
            if(s!=source.get())check(s->noteOnWithMidi(200,523,.7,other),"Preset restore other note failed");
            if(s!=&receiver){
                if(selected)check(s->startMidiNoteWithProgram(100,431,.81,{},a,{2,3}),"Selected onset failed");
                else {check(s->controlChange(a,0,1) && s->controlChange(a,32,0) && s->programChange(a,1),"Banked onset failed");check(s->noteOnWithMidi(100,431,.81,a),"Banked note failed");}
            }
            render(*s,4096);
            check(s->controlChange(a,0,0) && s->controlChange(a,32,0) && s->programChange(a,0),"Future preset setup failed");
            if(s!=&receiver)s->setPitch(100,600);render(*s,64);
        }
        check(receiver.restoreNoteAtBoundary(*source,100,0),"Original preset restore rejected");source.reset();
        equal(render(receiver,1024),render(reference,1024),"Restored note used current preset instead of onset preset");++cases;
    }
    // Rejections must not create partial voices or change existing audio.
    for(unsigned failure=0;failure<3;++failure){
        cw::Sf2Instrument receiver(cw::pathFromUtf8(argv[1]),48000),reference(cw::pathFromUtf8(argv[1]),48000),source(cw::pathFromUtf8(argv[failure==0?2:1]),48000);
        const cw::MidiControlAddress address{61,0};
        for(auto *s:{&receiver,&reference,&source}){check(s->beginMidiControls(address),"Rejection context failed");if(s==&source)check(s->noteOnWithMidi(100,431,.8,address),"Rejection source failed");else check(s->noteOn(200,523,.7),"Rejection existing note failed");render(*s,4096);}
        if(failure==1){check(source.controlChange(address,10,10),"Mismatch setup failed");render(source,64);render(receiver,64);render(reference,64);}
        if(failure==2){render(receiver,1);render(reference,1);}
        check(!receiver.restoreNoteAtBoundary(source,100,0),"Asset/context/cache mismatch accepted");
        equal(render(receiver,1024),render(reference,1024),"Rejected restore changed unrelated audio");
        cw::Sf2NoteRecipe absent;check(!receiver.captureNoteRecipe(100,0,absent),"Rejected restore left a slot");
    }
    {
        cw::Sf2Instrument receiver(cw::pathFromUtf8(argv[1]),48000),reference(cw::pathFromUtf8(argv[1]),48000),source(cw::pathFromUtf8(argv[1]),48000);
        const cw::MidiControlAddress address{61,0};
        for(auto *s:{&receiver,&reference,&source}){
            check(s->beginMidiControls(address),"Capacity context failed");
            if(s!=&source)check(fluid_synth_set_polyphony(cw::Sf2ExpressionTestAccess::native(*s),1)==FLUID_OK,"Capacity setting failed");
            check(s->noteOnWithMidi(s==&source?100:200,s==&source?431:523,.7,address),"Capacity note failed");render(*s,4096);
        }
        check(!receiver.restoreNoteAtBoundary(source,100,0),"Full physical capacity allowed stealing");
        equal(render(receiver,1024),render(reference,1024),"Capacity rejection stole an unrelated voice");
    }
    std::cout<<"PASS SF2 boundary restore: "<<cases<<" independent PCM cases, two fonts/three rates, original key with changed Hz, release and sustain, biased expression clocks, future CC and pedal binding, worker destruction, stable unrelated voice, atomic asset/context/cache/ID rejection and zero host C++ adoption allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
