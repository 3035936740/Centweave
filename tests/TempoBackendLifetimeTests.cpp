// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#include "engine/ScopedDspDenormals.h"
#include <atomic>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
static std::atomic<long long> live{0};
static std::atomic<unsigned long long> allocations{0},deallocations{0};
extern "C" void *cw_pffft_probe_malloc(std::size_t n){allocations.fetch_add(1);auto *p=std::malloc(n);if(p)live.fetch_add(1);return p;}
extern "C" void cw_pffft_probe_free(void *p){deallocations.fetch_add(1);if(p)live.fetch_sub(1);std::free(p);}
static void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
int main(){try{
#if defined(_M_X64) || defined(__SSE2__)
 struct Restore {unsigned value=_mm_getcsr();~Restore(){_mm_setcsr(value);}} restore;
 const auto original=_mm_getcsr(),clear=original&~0x8040u;_mm_setcsr(clear);
 {cw::ScopedDspDenormals outer;check((_mm_getcsr()&0x8040u)==0x8040u,"DSP denormal mode not enabled");{cw::ScopedDspDenormals inner;}check((_mm_getcsr()&0x8040u)==0x8040u,"Nested scope undid the outer mode");}
 check((_mm_getcsr()&0x8040u)==0,"Caller denormal mode not restored");
#endif
 auto sample=std::make_shared<cw::SampleAsset>();sample->sampleRate=48000;sample->stereo.resize(8192);
 for(unsigned i=0;i<4096;++i)sample->stereo[i*2]=sample->stereo[i*2+1]=float(.1*std::sin(2*std::numbers::pi*431.25*i/48000));
 cw::Document document;document.bpm=150;cw::TempoWarpMap map(document,48000,120);
 for(unsigned iteration=0;iteration<12;++iteration){
  {
   cw::TempoStretchVoice a(sample,map,256,true),b(sample,map,256,true);const auto beforeAllocations=allocations.load(),beforeDeallocations=deallocations.load();check(!a.setPitchFactor(NAN) && !a.setPitchFactor(INFINITY),"Kernel optimization removed API nonfinite checks");check(a.seek(0) && b.seek(0),"Lifecycle seek failed");
   std::array<float,512> first{},second{};check(a.process(first),"Standalone processing failed");
#if defined(_M_X64) || defined(__SSE2__)
   check((_mm_getcsr()&0x8040u)==0,"DSP did not restore standalone caller mode");_mm_setcsr(clear|0x8040u);
#endif
   check(b.process(second),"Callback-mode processing failed");check(first==second,"Standalone and callback denormal policies differ");
#if defined(_M_X64) || defined(__SSE2__)
   check((_mm_getcsr()&0x8040u)==0x8040u,"DSP changed the callback's flush policy");_mm_setcsr(clear);
#endif
   check(!a.seek(-1) && !a.process(std::span<float>(first.data(),511)),"Invalid kernel boundary request accepted");
   check(allocations.load()==beforeAllocations && deallocations.load()==beforeDeallocations,"Aligned allocator called during prepared seek/process");
#if defined(_M_X64) || defined(__SSE2__)
   check((_mm_getcsr()&0x8040u)==0,"Early return failed to restore floating-point policy");
#endif
  }
  if(live.load()!=0)std::cerr<<"TEMPO_BACKEND_LIFETIME iteration="<<iteration<<" leakedAlignedAllocations="<<live.load()<<std::endl;
  check(live.load()==0,"Synthesis backend leaked aligned allocations on destruction");
 }
 auto bad=std::make_shared<cw::SampleAsset>(*sample);bad->stereo[0]=std::numeric_limits<float>::infinity();bool rejected=false;try{cw::TempoStretchVoice voice(bad,map);}catch(const std::invalid_argument &){rejected=true;}check(rejected,"Nonfinite source accepted with optimized math");
 std::cout<<"PASS tempo backend lifetime: 24 DSP instances destroyed, live aligned allocations=0; nested/callback/standalone/early-return FP policy and nonfinite API/source boundaries\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}
