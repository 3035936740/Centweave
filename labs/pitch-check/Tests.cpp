// SPDX-License-Identifier: MIT
#include "Pitch.h"
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>

void require(bool ok,const char *message) {
    if(!ok)throw std::runtime_error(message);
}

void wav(const std::filesystem::path &path,int rate,double hz,bool stereo=false,bool noise=false) {
    std::ofstream out(path,std::ios::binary);
    auto word=[&](unsigned v){out.put(char(v));out.put(char(v>>8));};
    auto number=[&](unsigned v){word(v);word(v>>16);};
    const int bytes=stereo?4:2;
    out<<"RIFF";number(36+rate*bytes);out<<"WAVEfmt ";number(16);
    word(1);word(bytes/2);number(rate);number(rate*bytes);word(bytes);word(16);
    out<<"data";number(rate*bytes);
    std::mt19937 rng(1234);
    for(int i=0;i<rate;++i) {
        const double angle=2*std::numbers::pi*i/rate;
        word(noise?rng()%65536:int(15000*std::sin(hz*angle)));
        if(stereo)word(int(15000*std::sin(330*angle)));
    }
    require(bool(out),"WAV write failed");
}

int main() try {
    pitch::Request r;
    r.file=std::filesystem::path(u8"音准检验-");
    r.file+=std::to_string(std::random_device{}())+".wav";
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup(){std::error_code ec;std::filesystem::remove(path,ec);}
    } cleanup{r.file};
    auto rejected=[&] {
        try{pitch::analyze(r);}catch(const std::runtime_error &){return true;}
        return false;
    };
    for(auto rate:{8000,44100,48000,96000,192000,384000}){
        for(double cents:{-1.54,0.,.4,50.,1200.}) {
            wav(r.file,rate,440*std::exp2(cents/1200));
            auto result=pitch::analyze(r);
            std::cout<<rate<<" Hz  "<<cents<<" -> "<<result.median<<std::endl;
            require(result.valid==result.frames.size() && std::abs(result.median-cents)<.1,"Pitch error");
        }
    }
    wav(r.file,48000,440*std::exp2(-1.54/1200),true);
    r.offset=-1.54;
    require(pitch::analyze(r).rms<.01,"Target cents ignored");
    r.channel=pitch::Channel::Right;
    r.offset=0;
    r.hz=330;
    r.start=.5;r.duration=.16;
    auto right=pitch::analyze(r);
    require(right.rms<.01 && right.valid==1 && std::abs(right.frames.front().time-.58)<1e-6,"Right channel / selection");
    r.start=.95;
    require(rejected(),"Short segment");
    r.start=0;
    wav(r.file,44100,330);
    require(rejected(),"Missing channel");
    r.channel=pitch::Channel::Left;
    wav(r.file,44100,0);
    require(rejected(),"Silence");
    wav(r.file,48000,0,false,true);
    require(rejected(),"Noise");
    std::ofstream(r.file)<<"bad";
    require(rejected(),"Broken file");
    return 0;
} catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
