// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include <array>
#include <chrono>
#include <cstdint>

static std::uint64_t spectrumSteps=0;
static std::uint64_t deadlineReuses=0,deadlineBuilds=0;
#define SIGNALSMITH_STRETCH_PROFILE_DEADLINE_CACHE(reused) (++((reused) ? ::deadlineReuses : ::deadlineBuilds))
struct SpectrumProfile {
 using Clock=std::chrono::steady_clock;
 static constexpr std::size_t maxSteps=64;
 struct Timing { std::uint64_t count=0,ns=0,maxNs=0; };
 std::array<std::array<Timing,maxSteps>,maxSteps+1> timings{};
 Timing *current=nullptr;
 Clock::time_point began{};
 bool outOfRange=false;

 void end(Clock::time_point now) noexcept {
  if(!current)return;
  const auto elapsed=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now-began).count());
  ++current->count;
  current->ns+=elapsed;
  if(elapsed>current->maxNs)current->maxNs=elapsed;
  current=nullptr;
 }
 void start(std::size_t step,std::size_t total) noexcept {
  const auto now=Clock::now();
  end(now);
  if(step>=total || total>maxSteps){outOfRange=true;return;}
  current=&timings[total][step];
  began=now;
 }
};
static SpectrumProfile *spectrumProfile=nullptr;
#define SIGNALSMITH_STRETCH_PROFILE_PROCESS_STEP(step,total) do { \
 ++::spectrumSteps; if(::spectrumProfile)::spectrumProfile->start(step,total); \
} while(false)
#define SIGNALSMITH_STRETCH_PROFILE_PROCESS_ENDSTEP() do { \
 if(::spectrumProfile && ::spectrumProfile->current)::spectrumProfile->end(SpectrumProfile::Clock::now()); \
} while(false)
#include "engine/StretchBackend.h"
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(precise, off, push)
#pragma fp_contract(on)
#endif
#include "reference-stretch.h"
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(pop)
#endif
#include "engine/ScopedDspDenormals.h"
#include <cstring>
#include <iostream>
#include <numbers>
#include <stdexcept>
static void check(bool v,const char *why){if(!v)throw std::runtime_error(why);}
template<class Voice> static std::vector<float> render(unsigned rate,double ratio,float pitch,unsigned kind,std::uint64_t &steps,bool reuseAnalysis=false,bool changeLane=false,bool priming=false,bool referencePriming=false){
 Voice s(0);
 if constexpr(requires{ s.configure(2,int(rate*.12),int(rate*.01),true,reuseAnalysis); }){
  s.configure(2,int(rate*.12),int(rate*.01),true,reuseAnalysis);
 }else{
  s.configure(2,int(rate*.12),int(rate*.01),true);
 }
 s.setTransposeFactor(pitch);s.reset();s.resetRandomSeed(0);
 std::array<std::vector<float>,2> input,output;std::array<float*,2> in{},out{};
 for(unsigned c=0;c<2;++c){input[c].resize(rate);output[c].resize(256);in[c]=input[c].data();out[c]=output[c].data();}
 auto fill=[&](int first,int count){for(int i=0;i<count;++i){const double t=double(first+i)/rate;
  float v=0;if(t>=0){if(kind==1 || kind==5 || (kind==4 && t>=.09))v=float(.2*std::sin(2*std::numbers::pi*431.25*t));else if(kind==2 && std::abs(t-.1)<.006)v=float(.5*std::exp(-.5*std::pow((t-.1)/.001,2)));else if(kind==3)v=1e-10f;else if(kind==6){
   const auto attack=std::min(t*400.,1.);
   v=float(attack*(.12*std::sin(2*std::numbers::pi*220.73*t)*std::exp(-4*t)+
       .08*std::sin(2*std::numbers::pi*339.29*t)*std::exp(-9*t)+
       .04*std::sin(2*std::numbers::pi*777.06*t)*std::exp(-13*t)));
  }}
  in[0][i]=v;in[1][i]=-.6f*v;}};
 int read=s.inputLatency();fill(read-s.seekLength(),s.seekLength());s.seek(in,s.seekLength(),ratio);
 const unsigned skip=s.outputLatency(),total=unsigned(rate*.7/ratio);std::vector<float> result(total*2);spectrumSteps=0;
 int seekOffset=0;
 for(unsigned at=0;at<total+skip;){
  if constexpr(requires{ s.setSynthesisLane(7); })
   if(changeLane && at==8192)s.setSynthesisLane(7);
  if(kind==5 && at==8192){
   seekOffset=int(rate/8);
   read+=seekOffset;
   fill(read-s.seekLength(),s.seekLength());
   s.seek(in,s.seekLength(),ratio);
  }
  // Match the sampler's boundary between discarded preroll and live output.
  const auto n=std::min(64u,(priming && at<skip?skip:total+skip)-at);
  if constexpr(requires{ s.setPrimingVerticalReuse(true); })
   if(priming && !referencePriming)s.setPrimingVerticalReuse(at<skip);
  const int end=int(std::floor((at+n)*ratio))+s.inputLatency()+seekOffset;
  fill(read,end-read);s.process(in,end-read,out,n);read=end;
  for(unsigned i=0;i<n;++i)if(at+i>=skip){result[(at+i-skip)*2]=out[0][i];result[(at+i-skip)*2+1]=out[1][i];}at+=n;}
 steps=spectrumSteps;return result;
}
static int profileSpectrum(){
 using Stretch=signalsmith::stretch::SignalsmithStretch<float>;
 for(double ratio:{.5,2.})for(float pitch:{1.f,1.122462048f}){
  SpectrumProfile profile;
  std::uint64_t steps=0,measured=0;
  spectrumProfile=&profile;
  deadlineReuses=deadlineBuilds=0;
  render<Stretch>(48000,ratio,pitch,1,steps,true);
  spectrumProfile=nullptr;
  const bool expectCached=ratio<1
#if defined(_M_X64) || defined(__SSE2__)
      || pitch!=1
#endif
      ;
  check(expectCached ? deadlineReuses>deadlineBuilds && deadlineBuilds>0
                      : deadlineReuses==0 && deadlineBuilds==0,
        "Weighted deadline cache did not match the selected scheduling path");
  std::cout<<"SPECTRUM_DEADLINES ratio="<<ratio<<" pitch="<<pitch
           <<" reuses="<<deadlineReuses<<" builds="<<deadlineBuilds<<'\n';
  check(!profile.outOfRange && !profile.current,"Spectrum profile missed a step");
  for(std::size_t total=1;total<=SpectrumProfile::maxSteps;++total)
   for(std::size_t step=0;step<total;++step){
    const auto &timing=profile.timings[total][step];
    if(!timing.count)continue;
    measured+=timing.count;
    std::cout<<"SPECTRUM_STEP ratio="<<ratio<<" pitch="<<pitch<<" total="<<total
             <<" step="<<step<<" count="<<timing.count<<" totalNs="<<timing.ns
             <<" meanNs="<<timing.ns/timing.count<<" maxNs="<<timing.maxNs<<'\n';
   }
  check(measured && measured==steps,"Spectrum timing count differs from the processing step count");
 }
 // A voice can move to another computation lane without being reset.
 std::uint64_t steps=0;
 deadlineReuses=deadlineBuilds=0;
 const auto steady=render<Stretch>(48000,.5,1.122462048f,1,steps,true);
 const auto steadyBuilds=deadlineBuilds;
 deadlineReuses=deadlineBuilds=0;
 const auto moved=render<Stretch>(48000,.5,1.122462048f,1,steps,true,true);
 check(steadyBuilds>0 && deadlineBuilds==steadyBuilds+1 && deadlineReuses>0,
       "Changing the synthesis lane did not invalidate exactly one deadline schedule");
 check(steady.size()==moved.size() && std::memcmp(steady.data(),moved.data(),steady.size()*sizeof(float))==0,
       "Rebuilding deadlines after a lane change altered PCM");
 std::cout<<"PASS weighted deadline cache updates the lane without changing PCM\n";
 return 0;
}
using BatchStretch=signalsmith::stretch::SignalsmithStretch<float>;
using ScalarStretch=signalsmith::stretch::SignalsmithStretch<float,void,false>;

static void compareInitialPrediction(){
 unsigned cases=0;
 for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.5,1.,2.})for(float pitch:{1.f,1.122462048f}){
  std::uint64_t before=0,after=0;
  const auto reference=render<ScalarStretch>(rate,ratio,pitch,6,before,true,false,true,true);
  const auto initial=render<ScalarStretch>(rate,ratio,pitch,6,after,true,false,true);
  check(before>after,"First-hop prediction still computed the previous FFT");
  check(reference.size()==initial.size() &&
        std::memcmp(reference.data(),initial.data(),reference.size()*sizeof(float))==0,
        "First-hop prediction altered the stereo attack");
  ++cases;
 }
 std::cout<<"PASS reset first spectrum skips prior analysis cases="<<cases<<" PCM exact\n";
}

static void compareMappedPhase(){
 unsigned cases=0;
 double maximum=0,maximumRms=0;
 for(unsigned rate:{44100u,48000u,96000u})
  for(double ratio:{.5,1.,2.})
   for(float pitch:{.5f,.890898718f,1.059463094f,1.122462048f,2.f})
    for(unsigned kind:{1u,2u,3u,4u,5u,6u}){
     std::uint64_t steps=0;
     const auto scalar=render<ScalarStretch>(rate,ratio,pitch,kind,steps,true,false,true);
     const auto batch=render<BatchStretch>(rate,ratio,pitch,kind,steps,true,false,true);
     check(batch.size()==scalar.size(),"Mapped phase changed the output length");
     double sum=0,peak=0;
     for(std::size_t i=0;i<batch.size();++i){
      check(std::isfinite(batch[i]),"Mapped phase produced nonfinite sound");
      const auto difference=double(batch[i])-scalar[i];
      peak=std::max(peak,std::abs(difference));
      sum+=difference*difference;
     }
     const auto rms=std::sqrt(sum/batch.size());
     maximum=std::max(maximum,peak);
     maximumRms=std::max(maximumRms,rms);
     if(peak>6e-6 || rms>1e-6){
      std::cerr<<"MAPPED_PHASE_PCM rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitch
               <<" material="<<kind<<" max="<<peak<<" rms="<<rms<<'\n';
      check(false,"Batched phase drift exceeds scalar-reference tolerance");
     }
     ++cases;
    }
 std::cout<<"PASS batched mapped phase PCM cases="<<cases<<" maximum="<<maximum
          <<" maximumRms="<<maximumRms<<'\n';
}
int main(int argc,char **argv){try{cw::ScopedDspDenormals denormals;unsigned cases=0,accuracyFailures=0;double maximum=0,regression=0;
 if(argc==2 && std::string_view(argv[1])=="--profile-spectrum")return profileSpectrum();

 const bool accuracy=argc==2 && std::string_view(argv[1])=="--transpose";check(argc==1 || accuracy,"Unknown reset-test argument");
 for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.5,1.,2.})for(float pitch:{1.f,1.122462048f})for(unsigned kind:{0u,1u,2u,3u,4u}){
  if(accuracy && kind!=4)continue;
  std::uint64_t before=0,after=0;auto old=render<cw_stretch_reference::stretch::SignalsmithStretch<float>>(rate,ratio,pitch,kind,before);auto now=render<ScalarStretch>(rate,ratio,pitch,kind,after);
  if(accuracy)now=render<BatchStretch>(rate,ratio,pitch,kind,after);
  check(old.size()==now.size(),"Reset optimization changed output length");double error=0,energy=0;unsigned peak=0;
  for(unsigned i=0;i<now.size();++i){check(std::isfinite(now[i]),"Reset output nonfinite");error=std::max(error,std::abs(double(old[i])-now[i]));energy+=double(now[i])*now[i];if(std::abs(now[i])>std::abs(now[peak]))peak=i;}
  if(kind==0)check(energy==0 && after==0 && before>0,"Silent reset did not skip spectral work or emitted sound");
  if((kind==1 || kind==3) && error!=0){
   std::cerr<<"RESET_PCM_DIFFERENCE rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitch
            <<" sourceKind="<<kind<<" maxSampleError="<<error<<'\n';
   check(false,"Nonzero/quiet source PCM changed after reset");
  }
  if(kind==2)check(energy>1e-8 && std::abs(double(peak/2)/rate-.1/ratio)<.02,"Silence-to-attack lost energy or musical timing");
  if(kind==4){
   double first=0,last=0;unsigned crossings=0;
   for(unsigned i=unsigned(rate*.35/ratio)+1;i<unsigned(rate*.6/ratio);++i){const auto a=now[(i-1)*2],b=now[i*2];if(a<=0 && b>0){const double at=i-1-double(a)/(b-a);if(!crossings)first=at;last=at;++crossings;}}
   check(crossings>10,"Silence-to-tone lost its carrier");const auto hz=(crossings-1)*rate/(last-first);
   const auto cents=1200*std::log2(hz/(431.25*pitch));
   double a0=0,b0=0;unsigned c0=0;for(unsigned i=unsigned(rate*.35/ratio)+1;i<unsigned(rate*.6/ratio);++i){const auto a=old[(i-1)*2],b=old[i*2];if(a<=0 && b>0){const double at=i-1-double(a)/(b-a);if(!c0)a0=at;b0=at;++c0;}}
   check(c0>10,"Reference lost its carrier");const auto reference=(c0-1)*rate/(b0-a0),referenceCents=1200*std::log2(reference/(431.25*pitch));
   regression=std::max(regression,std::abs(cents-referenceCents));maximum=std::max(maximum,std::abs(cents));accuracyFailures+=std::abs(cents)>=.1;
   std::cout<<"RESET_TONE rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitch<<" hz="<<hz<<" cents="<<cents<<" referenceCents="<<referenceCents<<'\n';
   check(std::abs(cents-referenceCents)<.01,"Silent-reset optimization introduced a pitch regression");
  }
  ++cases;
 }
 if(!accuracy){
  compareInitialPrediction();
  compareMappedPhase();
  using Stretch=signalsmith::stretch::SignalsmithStretch<float>;
  for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.5,2.})
   for(float pitch:{1.f,1.122462048f})for(unsigned kind:{1u,4u,5u}){
    std::uint64_t before=0,after=0;
    const auto baseline=render<Stretch>(rate,ratio,pitch,kind,before);
    const auto cached=render<Stretch>(rate,ratio,pitch,kind,after,true);
    check(baseline.size()==cached.size() &&
          std::memcmp(baseline.data(),cached.data(),baseline.size()*sizeof(float))==0,
          "Half-rate analysis reuse changed the rendered PCM");
    if(ratio==.5)check(before>after+100,"Half-rate reuse did not remove past FFT steps");
    else check(before==after,"Analysis reuse affected the double-speed path");
    std::cout<<"ANALYSIS_HISTORY rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitch
             <<" source="<<kind<<" stepsBefore="<<before<<" stepsAfter="<<after<<'\n';
   }
 }

 if(accuracy){std::cout<<"TRANSPOSE_SUMMARY cases="<<cases<<" failures="<<accuracyFailures<<" maximumCents="<<maximum<<" maximumReferenceDifference="<<regression<<'\n';return accuracyFailures?1:0;}
 {
  constexpr unsigned hop=480,total=8192;
  std::vector<float> input(7200+total),right(input.size());
  for(std::size_t i=0;i<input.size();++i){input[i]=float(.2*std::sin(2*std::numbers::pi*431.25*i/48000));right[i]=-.6f*input[i];}
  auto changePitch=[&](bool early){
   signalsmith::stretch::SignalsmithStretch<float> voice(0);
   voice.configure(2,5760,hop,true);voice.setTransposeFactor(1.125f);voice.reset();
   std::array<float*,2> in{input.data(),right.data()};
   const unsigned history=unsigned(voice.seekLength());check(history+total<=input.size(),"Pitch edit fixture history is too short");
   voice.seek(in,int(history),1);
   std::array<std::vector<float>,2> result{std::vector<float>(total),std::vector<float>(total)};
   for(unsigned at=0;at<total;){
    if(at==(early?100u:hop-1))voice.setTransposeFactor(1.25f);
    auto end=std::min(total,at+64);
    for(unsigned boundary:{100u,hop-1})if(at<boundary && end>boundary)end=boundary;
    in={input.data()+history+at,right.data()+history+at};
    std::array<float*,2> out{result[0].data()+at,result[1].data()+at};
    voice.process(in,int(end-at),out,int(end-at));at=end;
   }
   return result;
  };
  const auto early=changePitch(true),late=changePitch(false);
  check(early==late,"A mid-hop pitch edit changed bins in the in-flight hop");
  std::cout<<"PASS split prediction holds numeric pitch settings through a live hop\n";
 }
 // Neither a partial history nor a seek after processing proves a fresh silent state.
 for(bool partial:{false,true}){
  signalsmith::stretch::SignalsmithStretch<float> s(0);s.configure(2,5760,480,true);s.reset();
  std::vector<float> input(s.seekLength(),partial?0.f:.1f),left(64),right(64);std::array<float*,2> in{input.data(),input.data()},out{left.data(),right.data()};
  if(!partial){s.seek(in,s.seekLength(),1);s.process(in,64,out,64);std::fill(input.begin(),input.end(),0);}
  s.seek(in,s.seekLength()-(partial?1:0),1);spectrumSteps=0;
  for(unsigned n=0;n<60;++n)s.process(in,64,out,64);
  check(spectrumSteps>0,"Partial/continuing seek incorrectly took the fresh-silence shortcut");
 }
 std::cout<<"PASS reset silence: "<<cases<<" source/rate/ratio cases, zero spectral work, exact nonzero/tiny PCM, attack timing and partial/continuing guards\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
