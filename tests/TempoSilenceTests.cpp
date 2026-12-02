// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoSilenceMap.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
using namespace cw;
static void check(bool v,const char *m){if(!v)throw std::runtime_error(m);}
int main(){try{
    using Mode=TempoSilenceMap::GainMode;
    for(double scale:{1.,1e-15}){
        std::vector<float> pcm(600);pcm[0]=float(scale);
        for(unsigned i=160;i<200;++i)pcm[i*2]=float(scale*5.5e-10);
        for(unsigned i=220;i<300;++i)pcm[i*2+1]=float(-scale*.1);
        TempoSilenceMap map(pcm);
        check(map.gainAt(100,false)==0 && std::abs(map.gainAt(180,false)-.5f)<1e-6f && map.gainAt(240,false)==1,"Relative silence floor changed with source amplitude");
        check(map.gainAt(-2,false)==0 && map.gainAt(301,false)==0,"PCM padding did not remain silent");
        check(map.gainAt(-60,true)==map.gainAt(240,true) && map.gainAt(480,true)==map.gainAt(180,true),"Envelope did not wrap with source loop");
        check(map.gainMode(90,110,false)==Mode::Muted && map.gainMode(265,270,false)==Mode::Unity,
              "Block index missed a quiet region or rejected a loud region");
        check(map.gainMode(-1,-.1,false)==Mode::Varying &&
              map.gainMode(299,300,true)==Mode::Varying &&
              map.gainMode(303,320,false)==Mode::Muted,"Padding or loop seam was classified incorrectly");
    }
    std::vector<float> zeros(200);TempoSilenceMap silent(zeros);
    check(silent.gainAt(0,true)==0 && silent.gainMode(0,20,true)==Mode::Muted,"Silent source produced a gain");
    std::mt19937 random(713);std::vector<float> pcm(8194);
    for(auto &value:pcm){const auto n=random()%8;value=n==0?0:n==1?1e-12f:float(int(random()%2001)-1000)/1000;}
    std::fill(pcm.begin()+2048,pcm.begin()+3072,.25f);
    std::fill(pcm.begin()+4096,pcm.begin()+5120,0.f);
    TempoSilenceMap map(pcm);unsigned unity=0,muted=0;
    double peak=0;for(float value:pcm)peak=std::max(peak,std::abs(double(value)));
    const double floor=peak*1e-10;
    const auto scalar=[&](double frame,bool loop){
        const auto length=static_cast<long long>(pcm.size()/2);
        const auto at=[&](long long index){
            if(loop){index%=length;if(index<0)index+=length;}
            if(index<0 || index>=length)return 0.;
            return std::max(std::abs(double(pcm[2*index])),std::abs(double(pcm[2*index+1])));
        };
        const auto index=static_cast<long long>(std::floor(frame));
        const auto x=std::clamp((std::max(at(index),at(index+1))-floor)/(floor*9),0.,1.);
        return float(x*x*(3-2*x));
    };
    for(bool loop:{false,true})for(unsigned trial=0;trial<4000;++trial){
        const double a=int(random()%16000)-8000+(random()%4)*.25,b=a+(random()%257)*.25;
        const auto mode=map.gainMode(a,b,loop);
        unity+=mode==Mode::Unity;muted+=mode==Mode::Muted;
        for(unsigned i=0;i<=64;++i){
            const double frame=a+(b-a)*i/64;
            const auto gain=scalar(frame,loop);
            check(map.gainAt(frame,loop)==gain,"Indexed gain differs from the scalar envelope");
            if(mode!=Mode::Varying)check(gain==(mode==Mode::Muted?0:1),"Constant envelope changed attenuation");
        }
    }
    check(unity>0 && muted>0,"Both constant envelope paths must be exercised");
    for(float bad:{std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
        bool rejected=false;try{const std::vector<float> invalid{bad,0};TempoSilenceMap invalidMap(invalid);}catch(const std::invalid_argument&){rejected=true;}check(rejected,"Nonfinite envelope source accepted");
    }
    check(map.gainAt(std::numeric_limits<double>::infinity(),true)==0,"Invalid envelope position emitted gain");
    std::cout<<"PASS source envelope: relative floor, stereo, silence, padding, loops and 8000 indexed/scalar range checks\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
