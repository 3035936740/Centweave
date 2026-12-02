// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <fluidsynth.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>
extern "C" {
FLUIDSYNTH_API size_t cw_fluid_midi_state_size(void);
FLUIDSYNTH_API int cw_fluid_read_midi_state(fluid_synth_t *,int,void *,size_t);
FLUIDSYNTH_API int cw_fluid_retarget_midi_state(fluid_synth_t *,int,const void *,size_t,float,float,int,int);
}
namespace {
void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
struct Synth {
    fluid_settings_t *settings=new_fluid_settings();fluid_synth_t *synth=nullptr;
    Synth(const std::filesystem::path &file,unsigned rate){
        fluid_settings_setnum(settings,"synth.sample-rate",rate);fluid_settings_setint(settings,"synth.midi-channels",256);fluid_settings_setint(settings,"synth.polyphony",512);fluid_settings_setint(settings,"synth.cpu-cores",1);fluid_settings_setint(settings,"synth.threadsafe-api",0);fluid_settings_setint(settings,"synth.reverb.active",0);fluid_settings_setint(settings,"synth.chorus.active",0);fluid_settings_setint(settings,"synth.min-note-length",0);
        synth=new_fluid_synth(settings);check(synth,"Retarget synth failed");const int sf=fluid_synth_sfload(synth,cw::pathToUtf8(file).c_str(),0);check(sf>=0,"Retarget fixture missing");for(int ch:{0,1,128})check(fluid_synth_program_select(synth,ch,sf,0,0)==FLUID_OK,"Retarget preset missing");
    }
    ~Synth(){if(synth)delete_fluid_synth(synth);delete_fluid_settings(settings);}
    std::vector<float> render(unsigned frames){std::vector<float> pcm(frames*2);unsigned at=0,i=0;constexpr unsigned blocks[]{1,73,256,97};while(at<frames){const auto n=std::min(blocks[i++%4],frames-at);check(fluid_synth_write_float(synth,int(n),pcm.data()+at*2,0,2,pcm.data()+at*2,1,2)==FLUID_OK,"Retarget render failed");at+=n;}return pcm;}
    void cc(int channel,int number,int value){check(fluid_synth_cc(synth,channel,number,value)==FLUID_OK,"Retarget reference CC failed");}
    std::vector<unsigned char> state(){std::vector<unsigned char> bytes(cw_fluid_midi_state_size());check(cw_fluid_read_midi_state(synth,128,bytes.data(),bytes.size())==FLUID_OK,"Retarget snapshot failed");return bytes;}
};
void equal(const std::vector<float> &a,const std::vector<float> &b){double peak=0;for(std::size_t i=0;i<a.size();++i)peak=std::max(peak,std::abs(double(a[i])-b[i]));if(peak>1e-6){std::cerr<<"Retarget peak="<<peak<<'\n';throw std::runtime_error("Retarget altered voice history or unrelated channel");}}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected calibrated SF2 fixture");const auto fixture=cw::pathFromUtf8(argv[1]);unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(bool release:{false,true})for(unsigned operation=0;operation<8;++operation){
        Synth actual(fixture,rate),reference(fixture,rate),worker(fixture,rate);const float fine=float(1200*std::log2(431./440));
        for(auto *s:{actual.synth,reference.synth}){check(fluid_synth_set_gen(s,0,GEN_FINETUNE,fine)==FLUID_OK,"Retarget pitch setup failed");check(fluid_synth_noteon(s,0,69,100)==FLUID_OK && fluid_synth_noteon(s,1,72,50)==FLUID_OK,"Retarget notes failed");}
        equal(actual.render(rate/3+17),reference.render(rate/3+17));if(release){fluid_synth_noteoff(actual.synth,0,69);fluid_synth_noteoff(reference.synth,0,69);equal(actual.render(73),reference.render(73));}
        auto cc=[&](int n,int v){worker.cc(128,n,v);reference.cc(0,n,v);};
        if(operation==0)cc(7,50);if(operation==1)cc(10,0);if(operation==2)cc(11,40);if(operation==3){cc(11,20);cc(10,15);cc(121,0);}if(operation==4){cc(101,0);cc(100,2);cc(6,65);}if(operation==5){cc(101,0);cc(100,1);cc(6,65);cc(38,3);}if(operation==6)cc(74,90);
        int pressure=-1,brightness=-1;if(operation==7){pressure=50;brightness=85;fluid_synth_channel_pressure(reference.synth,0,pressure);reference.cc(0,74,brightness);}
        // Match Sf2Instrument's normal MIDI path: reapply the note's continuous
        // offset after RPN changes, rather than replacing it with MIDI tuning.
        fluid_synth_set_gen(reference.synth,0,GEN_COARSETUNE,fluid_synth_get_gen(worker.synth,128,GEN_COARSETUNE));fluid_synth_set_gen(reference.synth,0,GEN_FINETUNE,fine+fluid_synth_get_gen(worker.synth,128,GEN_FINETUNE));
        auto bytes=worker.state();std::array<fluid_voice_t *,512> before{},after{};fluid_synth_get_voicelist(actual.synth,before.data(),int(before.size()),-1);
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);const auto result=cw_fluid_retarget_midi_state(actual.synth,0,bytes.data(),bytes.size(),0,fine,pressure,brightness);cw::probe::leave();check(result==FLUID_OK,"Active retarget rejected valid state");check(!allocations.allocations && !allocations.deallocations,"Active retarget allocated host C++ objects");equal(actual.render(8192),reference.render(8192));
        fluid_synth_get_voicelist(actual.synth,after.data(),int(after.size()),-1);if(!release)check(before==after,"Active retarget recreated voices");else for(auto *voice:after)if(voice)check(std::find(before.begin(),before.end(),voice)!=before.end(),"Release retarget created a new voice");
        // Invalid inputs are rejected before touching controller state or voices.
        auto bad=bytes;bad[0]=255;check(cw_fluid_retarget_midi_state(actual.synth,0,bad.data(),bad.size(),0,fine,-1,-1)==FLUID_FAILED,"Invalid CC state accepted");check(cw_fluid_retarget_midi_state(actual.synth,0,bytes.data(),bytes.size(),INFINITY,0,-1,-1)==FLUID_FAILED,"Infinite tuning accepted");check(cw_fluid_retarget_midi_state(actual.synth,256,bytes.data(),bytes.size(),0,fine,-1,-1)==FLUID_FAILED,"Invalid retarget channel accepted");check(cw_fluid_retarget_midi_state(actual.synth,0,bytes.data(),bytes.size()-1,0,fine,-1,-1)==FLUID_FAILED,"Short retarget snapshot accepted");equal(actual.render(1024),reference.render(1024));++cases;
    }
    std::cout<<"PASS SF2 active controller retarget: "<<cases<<" independent PCM comparisons, held/release voices, continuous tuning, RPN, expression, channel isolation, stable voice identity and atomic invalid-input rejection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
