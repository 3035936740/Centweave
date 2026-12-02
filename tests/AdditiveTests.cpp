// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AdditiveSettings.h"
#include "engine/AudioEngine.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/additive/AdditiveInstrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include "project/ResourceRelink.h"
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#else
namespace cw::probe {struct Allocations {unsigned allocations=0,deallocations=0;};inline void enter(Allocations *){}inline void leave(){}}
#endif
#include <nlohmann/json.hpp>
#include <cmath>
#include <complex>
#include <chrono>
#include <algorithm>
#include <fstream>
#include <miniz.h>
#include <iostream>
#include <numbers>
using namespace cw;
static void check(bool value,const char *why){if(!value)throw std::runtime_error(why);}
template<class F>static void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid additive settings accepted");}
static double error(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Audio length differs");double e=0;for(std::size_t i=0;i<a.size();++i)e=std::max(e,std::abs(double(a[i])-b[i]));return e;}
static double amplitude(const std::vector<float> &a,double hz,unsigned rate,unsigned first,unsigned end){std::complex<double> sum{};for(auto i=first;i<end;++i)sum+=double(a[i*2])*std::polar(1.,-2*std::numbers::pi*hz*i/rate);return 2*std::abs(sum)/(end-first);}
int main(int argc,char **argv){try{
    check(argc==2,"Output path required");const auto out=std::filesystem::path(argv[1])/newId();std::filesystem::create_directories(out);
    AdditiveSettings settings;settings.gain=.2;settings.partials={{1,0,1,0,0,0,1,.05},{2,0,.5,0,0,0,1,.1},{3,0,.25,0,0,0,1,.2}};
    check(readAdditiveSettings(writeAdditiveSettings(settings))==settings,"Partial state roundtrip changed doubles");
    for(int bad=0;bad<8;++bad){auto s=settings;if(bad==0)s.partials.clear();if(bad==1)s.partials.resize(33);if(bad==2)s.partials[0].ratio=0;if(bad==3)s.partials[0].cents=INFINITY;if(bad==4)s.partials[0].amplitude=-.1;if(bad==5)s.partials[0].release=61;if(bad==6)s.partials[0].phase=1.1;if(bad==7)s.gain=NAN;rejects([&]{writeAdditiveSettings(s);});}
    for(int bad=0;bad<4;++bad){auto j=nlohmann::json::parse(writeAdditiveSettings(settings));if(bad==0)j["version"]=1.;if(bad==1)j["version"]=18446744073709551615ull;if(bad==2)j["partials"][0]["ratio"]="1/0";if(bad==3)j["type"]="other";rejects([&]{readAdditiveSettings(j.dump());});}
    for(unsigned rate:{44100u,48000u,96000u}){
        auto instrument=std::make_unique<AdditiveInstrument>(rate,settings);std::vector<float> audio(rate*2);check(instrument->noteOn(1,431,.8),"Continuous Hz onset rejected");instrument->render(audio.data(),rate);
        for(unsigned n=1;n<=3;++n){const auto expected=.2*.8*settings.partials[n-1].amplitude;check(std::abs(amplitude(audio,431*n,rate,0,rate)-expected)<1e-6,"Partial amplitude or frequency wrong");}
        check(amplitude(audio,431*4,rate,0,rate)<1e-6,"Unexpected partial emitted");
        auto blocked=std::make_unique<AdditiveInstrument>(rate,settings);check(blocked->noteOn(1,431,.8),"Block onset failed");std::vector<float> chunks(audio.size());for(unsigned at=0;at<rate;){const auto count=std::min(137u,rate-at);blocked->render(chunks.data()+at*2,count);at+=count;}check(error(audio,chunks)==0,"Block partition changed oscillator output");
        auto seek=std::make_unique<AdditiveInstrument>(rate,settings);const auto first=rate/3;check(seek->seekNoteWithHistory(1,431,.8,{double(first)/rate,431.*first/rate}),"Phase history restore failed");std::vector<float> restored((rate-first)*2);seek->render(restored.data(),rate-first);check(error(restored,{audio.begin()+first*2,audio.end()})<2e-6,"Seek changed phase or envelope");
        instrument->noteOff(1);std::vector<float> release(rate/4*2);instrument->render(release.data(),rate/4);check(instrument->logicalVoices()==0,"Independent partial tails did not end");
        double releaseError=0;for(unsigned frame=0;frame<rate/4;++frame){double expected=0;for(unsigned n=1;n<=3;++n)expected+=.2*.8*settings.partials[n-1].amplitude*std::max(0.,1-double(frame)/rate/settings.partials[n-1].release)*std::sin(2*std::numbers::pi*431*n*(1.+double(frame)/rate));releaseError=std::max(releaseError,std::abs(double(release[frame*2])-expected));}check(releaseError<1e-7,"Independent partial release differs from analytic envelopes");
        std::cout<<"ADDITIVE_AUDIO rate="<<rate<<" partialLevels=3 seekPhase=1 blockIdentity=1 independentRelease=1\n";
    }
    auto partials=settings;partials.partials={{1,0,1,0,0,0,1,0},{3,0,1,0,0,0,1,0}};auto alias=std::make_unique<AdditiveInstrument>(48000,partials);check(alias->noteOn(1,10000,1),"High valid fundamental refused");std::vector<float> band(48000*2);alias->render(band.data(),48000);check(amplitude(band,18000,48000,0,48000)<1e-6 && amplitude(band,10000,48000,0,48000)>.19,"Above-Nyquist partial aliased");
    AdditiveSettings shaped;shaped.gain=.2;shaped.partials={{1.5,32,.8,.25,.02,.03,.4,.07},{2.7,-17,.3,.1,.01,.04,.6,.11}};
    auto envelopes=std::make_unique<AdditiveInstrument>(48000,shaped);check(envelopes->noteOn(1,431.25,.7),"Inharmonic note rejected");std::vector<float> curve(9600*2);envelopes->render(curve.data(),4800);envelopes->noteOff(1);envelopes->render(curve.data()+9600,4800);double curveError=0,curveWanted=0;unsigned curveAt=0;
    for(unsigned frame=0;frame<9600;++frame){const auto t=double(frame)/48000;double expected=0;for(const auto &p:shaped.partials){const auto held=[&](double at){return at<p.attack?at/p.attack:at<p.attack+p.decay?1-(1-p.sustain)*(at-p.attack)/p.decay:p.sustain;};const auto gain=t<.1?held(t):held(.1)*std::max(0.,1-(t-.1)/p.release);expected+=.2*.7*p.amplitude*gain*std::sin(2*std::numbers::pi*(p.phase+431.25*p.ratio*std::exp2(p.cents/1200)*t));}if(std::abs(double(curve[frame*2])-expected)>curveError){curveError=std::abs(double(curve[frame*2])-expected);curveAt=frame;curveWanted=expected;}}if(curveError>=1e-7)std::cerr<<"ADDITIVE_CURVE_ERROR "<<curveError<<" at="<<curveAt<<" wanted="<<curveWanted<<" actual="<<curve[curveAt*2]<<std::endl;check(curveError<1e-7,"Independent attack/decay/sustain/cents/phase differ from analytic signal");
    auto poly=std::make_unique<AdditiveInstrument>(48000,settings);auto a=std::make_unique<AdditiveInstrument>(48000,settings),b=std::make_unique<AdditiveInstrument>(48000,settings);
    check(poly->noteOn(1,431,.7) && poly->noteOn(2,435,.6) && a->noteOn(1,431,.7) && b->noteOn(2,435,.6),"Same-key microtonal polyphony refused");poly->setPitch(1,437);a->setPitch(1,437);poly->noteOff(2);b->noteOff(2);
    std::vector<float> sum(4800*2),left(sum.size()),right(sum.size());poly->render(sum.data(),4800);a->render(left.data(),4800);b->render(right.data(),4800);for(std::size_t i=0;i<left.size();++i)left[i]+=right[i];check(error(sum,left)<1e-7,"Pitch/release of one voice changed the other");
    probe::Allocations trace;std::array<float,512> block{};probe::enter(&trace);for(unsigned i=1;i<=128;++i)poly->noteOn(i,200+i*.7,.1);poly->render(block.data(),256);poly->setPitch(1,431.25);poly->releaseAllNotes();poly->render(block.data(),256);poly->silence();probe::leave();check(trace.allocations==0 && trace.deallocations==0,"Audio-owned path allocated or freed");
    Document doc;doc.channels[0].kind="additive";doc.channels[0].asset.clear();doc.channels[0].pluginState=writeAdditiveSettings(settings);doc.clips[0].length=Beat(2);doc.patterns[0].notes={{"n1",Beat(0),Beat(1),Pitch{PitchBinding::AbsoluteHz,431.25},.8}};validate(doc);
    check(isBuiltinInstrument(doc.channels[0]) && projectResourceReferences(doc,out).empty(),"Internal synthesizer treated as external resource");
    saveProject(doc,out/"additive.cwv");check(loadProject(out/"additive.cwv")==doc && nlohmann::json::parse(documentJson(doc))["formatVersion"]==40,"Additive project roundtrip failed");
    auto old=nlohmann::json::parse(documentJson(doc));old["formatVersion"]=39;const auto text=old.dump();mz_zip_archive zip{};check(mz_zip_writer_init_heap(&zip,0,0) && mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),MZ_BEST_SPEED),"Cannot prepare downgrade fixture");void *bytes=nullptr;size_t size=0;check(mz_zip_writer_finalize_heap_archive(&zip,&bytes,&size),"Cannot finalize downgrade fixture");mz_zip_writer_end(&zip);{std::ofstream file(out/"downgraded.cwv",std::ios::binary);file.write(static_cast<const char *>(bytes),size);}mz_free(bytes);rejects([&]{loadProject(out/"downgraded.cwv");});
    auto engine=std::make_unique<AudioEngine>();engine->prepare(doc,out,48000);std::vector<float> heard(48000*2);engine->process(heard.data(),48000);check(amplitude(heard,431.25,48000,1000,20000)>.02,"Engine did not route additive audio");
    exportWav(doc,out,out/"additive.wav",48000,nullptr,.25);const auto wav=SampleAsset::load(out/"additive.wav");check(wav.stereo.size()>=heard.size(),"Export truncated project");std::vector<float> prefix(wav.stereo.begin(),wav.stereo.begin()+heard.size());check(error(heard,prefix)<1e-6,"Realtime and WAV export differ");
    auto dense=settings;dense.gain=.01;dense.partials.clear();for(unsigned n=1;n<=32;++n){AdditivePartial p;p.ratio=n;p.amplitude=1./n;dense.partials.push_back(p);}auto capacity=std::make_unique<AdditiveInstrument>(48000,dense);probe::enter(&trace);for(unsigned id=1;id<=128;++id)check(capacity->noteOn(id,110+id*.1,.3),"128 voice capacity refused");check(capacity->logicalVoices()==128,"Voice count lost polyphony");std::array<double,30> ms{};for(auto &value:ms){const auto start=std::chrono::steady_clock::now();capacity->render(block.data(),256);value=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();}probe::leave();check(trace.allocations==0 && trace.deallocations==0,"Full-capacity callback allocated or freed");std::sort(ms.begin(),ms.end());std::cout<<"ADDITIVE_BUDGET voices=128 partials=32 rate=48000 frames=256 p95ms="<<ms[28]<<" analyticError="<<curveError<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
    std::cout<<"PASS additive: partial ratios/levels, phase seek, independent envelopes, same-key polyphony, Nyquist, no audio new/delete, format40, engine and WAV identity\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
