// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <fluidsynth.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
extern "C" FLUIDSYNTH_API int cw_fluid_transfer_channel_voices(fluid_synth_t *,int,fluid_synth_t *,int);
namespace {
void check(bool value,const char *text){if(!value)throw std::runtime_error(text);}
struct Synth {
    fluid_settings_t *settings=new_fluid_settings();fluid_synth_t *s=nullptr;
    Synth(const std::filesystem::path &file,unsigned rate){
        fluid_settings_setnum(settings,"synth.sample-rate",rate);fluid_settings_setint(settings,"synth.midi-channels",16);
        fluid_settings_setint(settings,"synth.polyphony",512);fluid_settings_setint(settings,"synth.cpu-cores",1);
        fluid_settings_setint(settings,"synth.threadsafe-api",0);fluid_settings_setint(settings,"synth.reverb.active",0);
        fluid_settings_setint(settings,"synth.chorus.active",0);fluid_settings_setint(settings,"synth.min-note-length",0);
        s=new_fluid_synth(settings);check(s,"Voice transfer synth failed");const auto id=fluid_synth_sfload(s,cw::pathToUtf8(file).c_str(),0);check(id>=0,"Voice transfer SF2 missing");
        for(int ch:{0,1,2})check(fluid_synth_program_select(s,ch,id,0,0)==FLUID_OK,"Voice transfer preset missing");
    }
    ~Synth(){if(s)delete_fluid_synth(s);delete_fluid_settings(settings);}
    std::vector<float> render(unsigned frames){std::vector<float> out(frames*2);check(fluid_synth_write_float(s,frames,out.data(),0,2,out.data(),1,2)==FLUID_OK,"Voice transfer render failed");return out;}
    void start(int channel,int key){check(fluid_synth_noteon(s,channel,key,100)==FLUID_OK,"Voice transfer note failed");}
    void parameters(unsigned mode){
        fluid_synth_set_gen(s,0,GEN_FINETUNE,-35.78f);
        fluid_synth_set_gen(s,0,GEN_VOLENVRELEASE,-1200); // Keep a measurable release tail at every test rate.
        if(mode==1){fluid_synth_set_gen(s,0,GEN_FILTERFC,-2400);fluid_synth_set_gen(s,0,GEN_FILTERQ,120);}
        if(mode==2){fluid_synth_set_gen(s,0,GEN_VIBLFOTOPITCH,55);fluid_synth_set_gen(s,0,GEN_VIBLFODELAY,-12000);fluid_synth_set_gen(s,0,GEN_MODLFOTOVOL,25);fluid_synth_set_gen(s,0,GEN_MODLFODELAY,-12000);}
        if(mode==3){fluid_synth_set_gen(s,0,GEN_VOLENVATTACK,-2400);fluid_synth_set_gen(s,0,GEN_VOLENVDECAY,-1800);fluid_synth_cc(s,0,10,30);fluid_synth_cc(s,0,11,83);}
    }
};
void equal(const std::vector<float> &a,const std::vector<float> &b){double peak=0,energy=0;check(a.size()==b.size(),"Voice transfer length mismatch");for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}check(energy>1e-9,"Voice transfer reference silent");if(peak>1e-6){std::cerr<<"PCM peak "<<peak<<'\n';throw std::runtime_error("Voice transfer changed phase/envelope/filter or other channel");}}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and default piano SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(bool release:{false,true})for(unsigned mode=0;mode<4;++mode){
        std::cout<<"transfer "<<font<<' '<<rate<<' '<<release<<' '<<mode<<std::endl;
        Synth actual(cw::pathFromUtf8(argv[font]),rate),reference(cw::pathFromUtf8(argv[font]),rate);
        auto worker=std::make_unique<Synth>(cw::pathFromUtf8(argv[font]),rate);
        for(auto *s:{&actual,&reference,worker.get()})s->parameters(mode);
        actual.start(1,72);actual.start(0,69);reference.start(1,72);reference.start(0,69);worker->start(0,69);
        actual.render(4096);reference.render(4096);worker->render(4096);
        // Simulate a deleted/finished voice: remove it, complete its native off
        // event, then create the destination layer before importing history.
        fluid_synth_all_sounds_off(actual.s,0);actual.render(64);reference.render(64);worker->render(64);
        std::array<fluid_voice_t *,512> ended{};fluid_synth_get_voicelist(actual.s,ended.data(),ended.size(),-1);
        for(auto *v:ended)if(v)check(fluid_voice_get_channel(v)!=0,"Old destination voice did not end");
        actual.start(0,69);actual.render(64);reference.render(64);worker->render(64);
        // The fresh destination must stay armed until it receives the worker's
        // release state. Releasing it during its initial zero-level delay can
        // legitimately finish it before transfer (notably at 96 kHz).
        if(release){for(auto *s:{&reference,worker.get()})fluid_synth_noteoff(s->s,0,69);actual.render(128);reference.render(128);worker->render(128);}
        std::array<fluid_voice_t *,512> before{},after{};fluid_synth_get_voicelist(actual.s,before.data(),before.size(),-1);
        check(cw_fluid_transfer_channel_voices(actual.s,0,worker->s,1)==FLUID_FAILED,"Empty source accepted");
        check(cw_fluid_transfer_channel_voices(actual.s,16,worker->s,0)==FLUID_FAILED,"Invalid channel accepted");
        check(cw_fluid_transfer_channel_voices(actual.s,0,actual.s,0)==FLUID_FAILED,"Same owner accepted");
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);
        const auto result=cw_fluid_transfer_channel_voices(actual.s,0,worker->s,0);cw::probe::leave();
        check(result==FLUID_OK,"Voice transfer rejected matching private voices");check(!allocations.allocations && !allocations.deallocations,"Voice transfer allocated host C++ objects");
        fluid_synth_get_voicelist(actual.s,after.data(),after.size(),-1);check(before==after,"Voice transfer replaced destination voices");
        worker.reset(); // Neither samples nor filter tables may retain worker ownership.
        equal(actual.render(8192),reference.render(8192));
        if(!release){fluid_synth_cc(actual.s,0,10,117);fluid_synth_cc(reference.s,0,10,117);fluid_synth_noteoff(actual.s,0,69);fluid_synth_noteoff(reference.s,0,69);equal(actual.render(4096),reference.render(4096));}
        ++cases;
    }
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u}){
        Synth actual(cw::pathFromUtf8(argv[font]),rate),reference(cw::pathFromUtf8(argv[font]),rate),worker(cw::pathFromUtf8(argv[font]),rate);
        for(auto *s:{&actual,&reference,&worker}){s->start(0,69);s->render(64);}
        // Queued parameter events and partially consumed output cannot be copied.
        fluid_synth_cc(worker.s,0,7,30);
        check(cw_fluid_transfer_channel_voices(actual.s,0,worker.s,0)==FLUID_FAILED,"Pending DSP events accepted");
        equal(actual.render(64),reference.render(64));worker.render(64);
        worker.render(1);
        check(cw_fluid_transfer_channel_voices(actual.s,0,worker.s,0)==FLUID_FAILED,"Partial quantum accepted");
        equal(actual.render(64),reference.render(64));worker.render(63);
        fluid_synth_all_sounds_off(worker.s,0);worker.render(64);worker.start(0,70);worker.render(64);
        actual.render(128);reference.render(128);
        check(cw_fluid_transfer_channel_voices(actual.s,0,worker.s,0)==FLUID_FAILED,"Different sample/key accepted");
        equal(actual.render(1024),reference.render(1024));++cases;
    }
    std::cout<<"PASS SF2 voice transfer: "<<cases<<" independent PCM cases, two fonts, three rates, envelope/filter/LFO/phase, release and unrelated channel, worker destruction, stable destination voices, atomic queue/boundary/key rejection and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
