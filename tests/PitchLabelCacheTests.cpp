// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/PitchLabelCache.h"
#include <iostream>
#include <limits>
#include <chrono>
using namespace cw;
void check(bool v){if(!v)throw std::runtime_error("Pitch label cache mismatch");}
int main(){try{PitchLabelCache cache,tiny(1);unsigned checks=0;
 for(double reference:{432.,440.,442.})for(bool flat:{false,true})for(unsigned i=0;i<6000;++i){double hz=20*std::exp2(i/600.);const auto expected=describePitch(hz,reference,flat);for(auto *c:{&cache,&tiny}){const auto &actual=c->get(hz,reference,flat);check(actual.name==expected.name && actual.frequency==expected.frequency && actual.cents==expected.cents);++checks;}}
 PitchLabelCache warm;for(unsigned pass=0;pass<5;++pass)for(unsigned i=0;i<5000;++i){const auto hz=standardHz(48+i%96);const auto &x=warm.get(hz,440,true);check(x.name==describePitch(hz,440,true).name);}check(warm.misses()==96);
 const auto old=cache.get(440,440,true).name;for(double bad:{0.,-1.,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}){bool rejected=false;try{cache.get(bad,440,true);}catch(const std::invalid_argument &){rejected=true;}check(rejected);}check(cache.get(440,440,true).name==old);
 std::uint64_t sums[2]{};double ms[2]{};for(unsigned mode=0;mode<2;++mode){auto start=std::chrono::steady_clock::now();for(unsigned i=0;i<25000;++i){const auto hz=standardHz(48+i%96);if(mode){const auto &x=warm.get(hz,440,true);sums[mode]+=x.name.size()+x.frequency.size();}else{const auto x=describePitch(hz,440,true);sums[mode]+=x.name.size()+x.frequency.size();}}ms[mode]=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();}check(sums[0]==sums[1]);
 std::cout<<"LABEL_FORMAT_PROBE direct_ms="<<ms[0]<<" cached_ms="<<ms[1]<<" checksum="<<sums[0]<<" (not full-frame timing)\n";
 std::cout<<"PASS "<<checks<<" full/collision oracle comparisons; 25000 hot label requests, 96 formats; reference and spelling keys exact\n";
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
