// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/sf2/Sf2Instrument.h"
#include <fluidsynth.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>
extern "C" FLUIDSYNTH_API int cw_fluid_preview_channel_quantum(fluid_synth_t *,int,float *,int);
namespace {
void check(bool ok,const char *text){if(!ok)throw std::runtime_error(text);}
struct Synth {
    fluid_settings_t *settings=new_fluid_settings();fluid_synth_t *s=nullptr;
    Synth(const char *file,unsigned rate){
        fluid_settings_setnum(settings,"synth.sample-rate",rate);
        fluid_settings_setint(settings,"synth.midi-channels",16);
        fluid_settings_setint(settings,"synth.polyphony",512);
        fluid_settings_setint(settings,"synth.cpu-cores",1);
        fluid_settings_setint(settings,"synth.threadsafe-api",0);
        fluid_settings_setint(settings,"synth.reverb.active",0);
        fluid_settings_setint(settings,"synth.chorus.active",0);
        fluid_settings_setint(settings,"synth.min-note-length",0);
        s=new_fluid_synth(settings);check(s,"Stem synth creation failed");
        const int id=fluid_synth_sfload(s,file,0);check(id>=0,"Stem SF2 load failed");
        for(int c:{0,1})check(fluid_synth_program_select(s,c,id,0,0)==FLUID_OK,"Stem preset failed");
    }
    ~Synth(){if(s)delete_fluid_synth(s);delete_fluid_settings(settings);}
    std::vector<float> render(unsigned n){std::vector<float> a(n*2);check(fluid_synth_write_float(s,n,a.data(),0,2,a.data(),1,2)==FLUID_OK,"Stem render failed");return a;}
    void start(bool other){
        fluid_synth_set_gen(s,0,GEN_VOLENVRELEASE,-1200);
        fluid_synth_noteon(s,0,69,100);if(other)fluid_synth_noteon(s,1,76,95);
    }
    void mode(unsigned m){
        fluid_synth_set_gen(s,0,GEN_FINETUNE,32.1f);
        if(m==1){fluid_synth_set_gen(s,0,GEN_FILTERFC,-2400);fluid_synth_set_gen(s,0,GEN_FILTERQ,120);}
        if(m==2){fluid_synth_set_gen(s,0,GEN_VIBLFOTOPITCH,55);fluid_synth_set_gen(s,0,GEN_VIBLFODELAY,-12000);fluid_synth_set_gen(s,0,GEN_MODLFOTOVOL,25);}
        if(m==3){fluid_synth_set_gen(s,0,GEN_VOLENVATTACK,-2400);fluid_synth_cc(s,0,10,30);fluid_synth_cc(s,0,11,83);}
    }
};
void equal(const float *a,const float *b,std::size_t n,const char *text){
    double peak=0;for(std::size_t i=0;i<n;++i)peak=std::max(peak,std::abs(double(a[i])-b[i]));
    if(peak>1e-6){std::cerr<<text<<" peak="<<peak<<'\n';throw std::runtime_error(text);}
}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and piano SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})
    for(bool release:{false,true})for(unsigned mode=0;mode<4;++mode){
        Synth source(argv[font],rate),unchanged(argv[font],rate),solo(argv[font],rate);
        for(auto *x:{&source,&unchanged,&solo}){x->mode(mode);x->start(x!=&solo);x->render(4096);}
        if(release)for(auto *x:{&source,&unchanged,&solo}){fluid_synth_noteoff(x->s,0,69);x->render(128);}
        std::array<float,128> preview{},repeat{};
        check(cw_fluid_preview_channel_quantum(source.s,0,preview.data(),64)==FLUID_OK,"Stem preview rejected");
        check(cw_fluid_preview_channel_quantum(source.s,0,repeat.data(),64)==FLUID_OK,"Repeated stem rejected");
        equal(preview.data(),repeat.data(),128,"Preview advanced copied state");
        auto expected=solo.render(64);equal(preview.data(),expected.data(),128,"Stem includes unrelated voice or changes DSP");
        double energy=0;for(float x:preview)energy+=double(x)*x;check(energy>1e-10,"Stem reference silent");
        auto actual=source.render(2048),reference=unchanged.render(2048);
        equal(actual.data(),reference.data(),actual.size(),"Preview mutated source output");
        // A cursor anywhere inside the quantum receives exactly the correct
        // remaining stem; the preview is not an aggregate of both channels.
        for(unsigned cursor:{1u,7u,31u,63u})
            equal(preview.data()+2*cursor,expected.data()+2*cursor,128-2*cursor,"Partial stem suffix changed");
        std::array<float,128> sentinel;sentinel.fill(42);
        check(cw_fluid_preview_channel_quantum(source.s,16,sentinel.data(),64)==FLUID_FAILED,"Invalid channel accepted");
        check(cw_fluid_preview_channel_quantum(source.s,0,sentinel.data(),63)==FLUID_FAILED,"Invalid length accepted");
        source.render(1);unchanged.render(1);
        check(cw_fluid_preview_channel_quantum(source.s,0,sentinel.data(),64)==FLUID_FAILED,"Partially consumed cache accepted");
        check(std::all_of(sentinel.begin(),sentinel.end(),[](float x){return x==42;}),"Rejected preview changed output");
        actual=source.render(127);reference=unchanged.render(127);
        equal(actual.data(),reference.data(),actual.size(),"Rejected preview mutated source");++cases;
    }
    Synth s(argv[1],48000);s.start(false);s.render(64);fluid_synth_cc(s.s,0,7,25);
    std::array<float,128> output;output.fill(42);
    check(cw_fluid_preview_channel_quantum(nullptr,0,output.data(),64)==FLUID_FAILED,"Null synth accepted");
    check(cw_fluid_preview_channel_quantum(s.s,0,nullptr,64)==FLUID_FAILED,"Null output accepted");
    check(cw_fluid_preview_channel_quantum(s.s,0,output.data(),64)==FLUID_FAILED,"Queued controls accepted");
    s.render(64);fluid_synth_noteon(s.s,0,72,100);s.render(64);
    check(cw_fluid_preview_channel_quantum(s.s,0,output.data(),64)==FLUID_FAILED,"Multiple logical notes accepted");
    check(std::all_of(output.begin(),output.end(),[](float x){return x==42;}),"Rejection changed output");
    Synth empty(argv[1],48000);empty.render(64);
    check(cw_fluid_preview_channel_quantum(empty.s,0,output.data(),64)==FLUID_OK,"Empty stem rejected");
    check(std::all_of(output.begin(),output.end(),[](float x){return x==0;}),"Empty stem not silent");
    check(fluid_synth_reverb_on(empty.s,-1,1)==FLUID_OK,"Reverb setup failed");empty.render(64);output.fill(42);
    check(cw_fluid_preview_channel_quantum(empty.s,0,output.data(),64)==FLUID_FAILED,"Shared reverb accepted");
    check(fluid_synth_reverb_on(empty.s,-1,0)==FLUID_OK && fluid_synth_chorus_on(empty.s,-1,1)==FLUID_OK,"Chorus setup failed");empty.render(64);
    check(cw_fluid_preview_channel_quantum(empty.s,0,output.data(),64)==FLUID_FAILED,"Shared chorus accepted");
    check(std::all_of(output.begin(),output.end(),[](float x){return x==42;}),"FX rejection changed output");
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u}){
        cw::Sf2Instrument worker(cw::pathFromUtf8(argv[font]),rate),
            unchanged(cw::pathFromUtf8(argv[font]),rate),solo(cw::pathFromUtf8(argv[font]),rate);
        const cw::MidiControlAddress address{1,0};
        std::array<float,128> block{},expected{},actual{},reference{};
        for(auto *x:{&worker,&unchanged,&solo}){
            check(x->beginMidiControls(address),"Worker controls failed");
            check(x->noteOnWithMidi(100,431,.8,address),"Worker note failed");
            if(x!=&solo)check(x->noteOnWithMidi(101,457,.7,address),"Worker unrelated note failed");
            for(int i=0;i<64;++i)x->render(block.data(),64);
            check(x->controlChange(address,10,103),"Worker pan failed");
            x->setPlaybackExpression(100,1,.7,4096);
        }
        // Queued boundary changes must be applied without discarding a block.
        check(worker.previewNoteQuantum(100,block),"Worker note preview failed");
        solo.render(expected.data(),64);
        equal(block.data(),expected.data(),128,"Worker preview lost boundary controls or included another note");
        worker.render(actual.data(),64);unchanged.render(reference.data(),64);
        equal(actual.data(),reference.data(),128,"Worker preview advanced live output");
        output.fill(42);
        check(!worker.previewNoteQuantum(0,output) && !worker.previewNoteQuantum(999,output),"Missing worker note accepted");
        check(std::all_of(output.begin(),output.end(),[](float x){return x==42;}),"Missing worker note changed output");
        ++cases;
    }
    std::cout<<"PASS SF2 channel stem preview: "<<cases<<" independent PCM cases, two fonts, three rates, filter/LFO/envelope/release, unrelated voice excluded, repeat/source immutable, partial-quantum suffix and atomic invalid/cache/queue/multi-note rejection\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
