// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <kiss_fftr.h>
#include <memory>
#include <cstdlib>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
static double estimate(const std::vector<float> &data,unsigned rate,unsigned begin,unsigned end){
 double first=-1,last=0;unsigned count=0;
 for(unsigned i=begin+1;i<end;++i)if(data[(i-1)*2]<=0 && data[i*2]>0){const auto at=i-1+double(-data[(i-1)*2])/(data[i*2]-data[(i-1)*2]);if(first<0)first=at;last=at;++count;}
 check(count>20 && last>first,"Missing stable matrix tone");return (count-1)*rate/(last-first);
}
static double spectral(const std::vector<float> &data,unsigned rate,unsigned begin,unsigned end,double expected){
 unsigned size=1;while(size<(end-begin)*8)size*=2;
 std::vector<kiss_fft_scalar> input(size);std::vector<kiss_fft_cpx> output(size/2+1);
 for(unsigned i=begin;i<end;++i)input[i-begin]=data[i*2]*(.5-.5*std::cos(2*std::numbers::pi*(i-begin)/(end-begin)));
 auto *raw=kiss_fftr_alloc(int(size),0,nullptr,nullptr);check(raw,"FFT allocation failed");std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>,decltype(&std::free)> plan(raw,&std::free);kiss_fftr(raw,input.data(),output.data());
 auto power=[&](unsigned bin){return double(output[bin].r)*output[bin].r+double(output[bin].i)*output[bin].i;};
 const auto lo=unsigned(std::floor(expected*std::exp2(-100./1200)*size/rate)),hi=unsigned(std::ceil(expected*std::exp2(100./1200)*size/rate));unsigned peak=std::max(1u,lo);
 for(unsigned bin=peak+1;bin<=hi;++bin)if(power(bin)>power(peak))peak=bin;
 const auto l=std::log(std::max(power(peak-1),1e-30)),m=std::log(std::max(power(peak),1e-30)),r=std::log(std::max(power(peak+1),1e-30));
 return (peak+.5*(l-r)/(l-2*m+r))*rate/size;
}
int main(){try{
 unsigned cases=0,failures=0;double maximum=0;
 for(unsigned rate:{44100u,48000u,96000u})for(double hz:{197.5,431.25,997.25}){
  auto source=std::make_shared<SampleAsset>();source->sampleRate=rate;source->stereo.resize(rate*8);
  for(unsigned i=0;i<rate*4;++i)source->stereo[i*2]=source->stereo[i*2+1]=float(.2*std::sin(2*std::numbers::pi*hz*i/rate));
  double calibration=0;
  for(unsigned window=0;window<4;++window){const auto first=rate/2+window*rate/2;calibration=std::max(calibration,std::abs(1200*std::log2(spectral(source->stereo,rate,first,first+rate/2,hz)/hz)));}
  for(double ratio:{.25,.5,.75,.999,1.,1.001,1.25,1.5,2.,4.})for(unsigned mode=0;mode<3;++mode){
   Document doc;doc.bpm=120*ratio;
   if(mode)doc.tempo={{"start",Beat(0),120*ratio,mode==1},{"end",Beat(2),120,false}};
   TempoWarpMap map(doc,rate,120);TempoStretchVoice voice(source,map,256,true);check(voice.seek(0),"Matrix seek rejected valid ratio");
   std::vector<float> audio(rate*6);for(unsigned at=0;at<rate*3;){const auto n=std::min(137u,rate*3-at);check(voice.process(std::span<float>(audio.data()+at*2,n*2)),"Matrix processing failed");at+=n;}
   double cents=0,fftCents=0;
   for(unsigned window=0;window<4;++window){
    const auto begin=rate/2+window*rate/2,end=begin+rate/2;
    cents=std::max(cents,std::abs(1200*std::log2(estimate(audio,rate,begin,end)/hz)));
    fftCents=std::max(fftCents,std::abs(1200*std::log2(spectral(audio,rate,begin,end,hz)/hz)));
   }
   const auto drift=std::abs(voice.sourceFrame()-map.sourceFrameAt(rate*3));check(voice.position()==rate*3 && drift<1e-7,"Matrix musical clock drift");
   maximum=std::max(maximum,cents);++cases;if(cents>.1 || std::abs(fftCents)>.1 || std::abs(calibration)>.001)++failures;
   std::cout<<"TEMPO_PITCH rate="<<rate<<" hz="<<hz<<" ratio="<<ratio<<" mode="<<mode<<" maxCents="<<cents<<" drift="<<drift<<" fftCents="<<fftCents<<" calibrationCents="<<calibration<<std::endl;
  }
 }
 std::cout<<"TEMPO_PITCH_SUMMARY cases="<<cases<<" failures="<<failures<<" maximumCents="<<maximum<<std::endl;return failures?1:0;
}catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}
