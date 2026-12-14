// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/StretchBackend.h"
// The comparison must use the same FP model as the production definitions.
// Without fp_contract(on), an unchanged renamed header itself differs.
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(precise, off, push)
#pragma fp_contract(on)
#endif
#include "reference-stretch.h"
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(pop)
#endif
#include "engine/ScopedDspDenormals.h"
#include <chrono>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <stdexcept>
namespace {
void check(bool ok,const char *reason){if(!ok)throw std::runtime_error(reason);}
template<class Voice> std::vector<float> render(unsigned rate,double ratio,double pitch,bool split,unsigned quantum,bool ramp,double &elapsed){
 Voice voice(0);voice.configure(2,int(rate*.12),int(rate*.01),split);voice.setTransposeFactor(float(pitch));
 const unsigned sourceFrames=rate*2;std::vector<float> source(sourceFrames*2);
 unsigned rng=1;
 for(unsigned i=0;i<sourceFrames;++i){
  rng=rng*1664525u+1013904223u;const double time=double(i)/rate;
  const float value=float(.23*std::sin(2*std::numbers::pi*431.25*time)+.09*std::sin(2*std::numbers::pi*(111*time+78*time*time))+.001*(double(rng)/UINT32_MAX-.5));
  source[i*2]=(i>rate/3 && i<rate/3+99)?value+.3f:value;
  source[i*2+1]=float(.6*value+.1*std::sin(2*std::numbers::pi*997.25*time));
 }
 std::array<std::vector<float>,2> input,output;std::array<float*,2> in{},out{};
 for(unsigned c=0;c<2;++c){input[c].resize(rate);output[c].resize(4096);in[c]=input[c].data();out[c]=output[c].data();}
 auto fill=[&](int first,int count){for(int n=0;n<count;++n)for(unsigned c=0;c<2;++c)in[c][n]=(first+n>=0 && first+n<int(sourceFrames))?source[(first+n)*2+c]:0;};
 int read=voice.inputLatency();fill(read-voice.seekLength(),voice.seekLength());voice.seek(in,voice.seekLength(),ratio);
 const unsigned total=unsigned(rate*.18),skip=voice.outputLatency();unsigned position=0;
 std::vector<float> result(total*2);const auto start=std::chrono::steady_clock::now();
 for(unsigned at=0;at<total+skip;){
  const auto count=std::min(quantum,total+skip-at);const double endAt=at+count;
  const double mapped=endAt*ratio+(ramp ? .1*ratio*rate/(2*std::numbers::pi)*(1-std::cos(2*std::numbers::pi*endAt/rate)):0);
  const int end=int(std::floor(mapped))+voice.inputLatency();check(end>=read && end-read<=int(input[0].size()),"Invalid test input range");
  fill(read,end-read);voice.process(in,end-read,out,count);read=end;
  for(unsigned n=0;n<count;++n)if(at+n>=skip){result[position*2]=out[0][n];result[position*2+1]=out[1][n];++position;}
  at+=count;
 }
 elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();return result;
}
}
int main(){try{
 cw::ScopedDspDenormals denormals;std::uint64_t indexCases=0;
 auto testIndex=[&](auto value){const auto actual=signalsmith::stretch::_impl::floorIndex(value),expected=int(std::floor(value));if(actual!=expected)std::cerr<<"INDEX_MISMATCH value="<<value<<" expected="<<expected<<" actual="<<actual<<std::endl;check(actual==expected,"Floor-to-index differs from standard floor");++indexCases;};
 for(unsigned mode:{0u,1u}){
#if defined(_M_X64) || defined(__SSE2__)
  _mm_setcsr((_mm_getcsr() & ~0x8040u) | (mode ? 0x8040u : 0));
#endif
 for(int i=-131072;i<=131072;++i){
  for(float offset:{-.875f,-.125f,0.f,.125f,.875f})testIndex(float(i)+offset);
  testIndex(std::nextafter(float(i),-std::numeric_limits<float>::infinity()));
  testIndex(std::nextafter(float(i),std::numeric_limits<float>::infinity()));
 }
 for(float value:{-2147483648.f,std::nextafter(-2147483648.f,0.f),-0.f,0.f,std::nextafter(2147483648.f,0.f)})testIndex(value);
 for(double value:{-2147483648.,-2147483647.875,-100000.125,-.125,-0.,0.,.125,2147483646.875,2147483647.})testIndex(value);
 testIndex(std::nextafter(0.,-std::numeric_limits<double>::infinity()));testIndex(std::nextafter(0.,std::numeric_limits<double>::infinity()));
 std::uint32_t random=1;for(unsigned i=0;i<1000000;++i){random=random*1664525u+1013904223u;testIndex(float(double(random)/UINT32_MAX*2000000-1000000));}
 }
 unsigned cases=0;double beforeTotal=0,afterTotal=0,maxError=0;
 constexpr std::array<unsigned,6> quanta{1,7,64,127,256,1024};
 for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.25,.5,.75,.999,1.,1.001,1.25,1.5,2.,4.})for(double pitch:{.25,.573,1.,1.122462048309373,4.})for(bool split:{false,true}){
  const unsigned quantum=quanta[(cases/2)%quanta.size()];const bool ramp=(cases/2)%2 && ratio>=.5 && ratio<=2;
  double before,after;
  auto old=render<cw_stretch_reference::stretch::SignalsmithStretch<float>>(rate,ratio,pitch,split,quantum,ramp,before);
  // As in TempoResetTests, isolate floor indexing from the SIMD phase approximation.
  auto now=render<signalsmith::stretch::SignalsmithStretch<float,void,false>>(rate,ratio,pitch,split,quantum,ramp,after);
  double error=0,energy=0;
  for(unsigned i=0;i<old.size();++i){check(std::isfinite(old[i]) && std::isfinite(now[i]),"Nonfinite reference or optimized output");error=std::max(error,std::abs(double(old[i])-now[i]));energy+=double(now[i])*now[i];}
  check(energy>1e-6,"Silent differential fixture");
  check(error==0,"Index optimization changed PCM");
  maxError=std::max(maxError,error);beforeTotal+=before;afterTotal+=after;++cases;
  std::cout<<"TEMPO_INDEX rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitch<<" split="<<split<<" quantum="<<quantum<<" ramp="<<ramp<<" pcmError="<<error<<std::endl;
 }
 check(cases==300,"Incomplete differential matrix");
 std::cout<<"TEMPO_INDEX_SUMMARY indexCases="<<indexCases<<" dspCases="<<cases<<" pcmError="<<maxError<<" referenceMs="<<beforeTotal<<" optimizedMs="<<afterTotal<<std::endl;
 return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}
