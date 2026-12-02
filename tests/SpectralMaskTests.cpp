// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/SpectralResynthesis.h"
#include "analysis/Spectrum.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "project/ResourceRelink.h"
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <iostream>
#include <numbers>
#include <source_location>
using namespace cw;
static void check(bool yes,const char *message){if(!yes)throw std::runtime_error(message);}
template<class F> static void rejects(F f,std::source_location where=std::source_location::current()){bool rejected=false;try{f();}catch(const std::exception &){rejected=true;}if(!rejected)throw std::runtime_error("Invalid mask operation was not rejected at line "+std::to_string(where.line()));}
static double level(const SampleAsset &s,double hz,double first,double end){std::complex<double> sum{};for(auto frame=std::size_t(first*s.sampleRate);frame<std::size_t(end*s.sampleRate);++frame)sum+=double(s.stereo[frame*2])*std::polar(1.,-2*std::numbers::pi*hz*frame/s.sampleRate);return std::abs(sum);}
static void archive(const std::filesystem::path &p,const nlohmann::json &j){auto text=j.dump();mz_zip_archive zip{};check(mz_zip_writer_init_heap(&zip,0,0) && mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),MZ_BEST_SPEED),"Cannot construct mask test project");void *data=nullptr;size_t size=0;check(mz_zip_writer_finalize_heap_archive(&zip,&data,&size),"Cannot finalize mask test project");mz_zip_writer_end(&zip);std::ofstream output(p,std::ios::binary);output.write(static_cast<const char *>(data),size);mz_free(data);check(bool(output),"Cannot write mask test project");}
int main(int argc,char **argv){try{
    check(argc==3,"Output and resource folders required");const auto out=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(out);
    SpectralMaskGrid grid;grid.durationSeconds=1;
    paintSpectralMask(grid,.1,.2,.9,.8,3,4,-2400);
    for(unsigned at=0;at<=100;++at){const double t=at/100.;const auto x=unsigned(std::llround((.1+.8*t)*(grid.width-1))),y=unsigned(std::llround((.2+.6*t)*(grid.height-1)));check(grid.gain[std::size_t(y)*grid.width+x]==-2400,"Freehand line left holes between mouse positions");}
    const auto painted=grid;paintSpectralMask(grid,.5,.5,.5,.5,4,4,0);check(grid.gain[64*grid.width+128]==0 && grid.gain[std::size_t(std::llround(.2*(grid.height-1)))*grid.width+unsigned(std::llround(.1*(grid.width-1)))]==-2400,"Local erase damaged another part of the stroke");
    grid=painted;fillSpectralMask(grid,20,20,40,30,600);const auto beforeMove=grid;moveSpectralMask(grid,20,20,40,30,5,3);for(unsigned y=20;y<30;++y)for(unsigned x=20;x<40;++x)check(grid.gain[(y+3)*grid.width+x+5]==beforeMove.gain[y*grid.width+x],"Overlapping selection move corrupted pixels");
    const auto unchanged=grid;rejects([&]{moveSpectralMask(grid,20,20,40,30,-100,0);});check(grid==unchanged,"Rejected selection move changed the mask");rejects([&]{paintSpectralMask(grid,NAN,0,1,1,1,1,-100);});rejects([&]{fillSpectralMask(grid,0,0,1,1,65535);});auto bad=grid;bad.gain.pop_back();rejects([&]{validateSpectralMask(bad);});
    SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(96000);for(unsigned i=0;i<48000;++i){const auto t=i/48000.;const auto value=float(.12*std::sin(2*std::numbers::pi*431.25*t)+.08*std::sin(2*std::numbers::pi*1300*t)+.03*std::sin(2*std::numbers::pi*3000*t));sample.stereo[i*2]=value;sample.stereo[i*2+1]=-.6f*value;}
    const auto source=out/("mask-source-"+newId()+".wav");saveSpectralWav(sample,source);
    SpectralMaskEdit edit;edit.id=newId();edit.asset=pathToUtf8(source);edit.fingerprint=spectralSourceFingerprint(sample.sampleRate,sample.stereo);edit.sourceFrames=sample.frames();edit.sourceRate=48000;edit.fftSize=4096;edit.grid.durationSeconds=1;
    SpectralResynthesisSettings settings;settings.fftSize=4096;settings.durationSeconds=1;settings.mask=edit;
    auto neutral=resynthesizeSpectrum(sample,settings);double error=0;for(std::size_t i=0;i<sample.stereo.size();++i)error=std::max(error,std::abs(double(sample.stereo[i])-neutral.stereo[i]));check(error<1e-6,"Neutral mask failed phase-preserving identity");
    auto row=[&](double hz){return unsigned(std::log(hz/edit.grid.minimumHz)/std::log(edit.grid.maximumHz/edit.grid.minimumHz)*edit.grid.height);};
    fillSpectralMask(edit.grid,0,row(300),edit.grid.width,row(700),-2400);settings.mask=edit;const auto band=resynthesizeSpectrum(sample,settings);
    const auto gain=level(band,431.25,.2,.8)/level(sample,431.25,.2,.8);check(std::abs(20*std::log10(gain)+24)<.1,"Mask band attenuation differs from dB setting");
    for(double hz:{1300.,3000.})check(std::abs(level(band,hz,.2,.8)/level(sample,hz,.2,.8)-1)<.003,"Mask changed an unpainted frequency");
    double stereoError=0;for(std::size_t i=0;i<band.frames();++i)stereoError=std::max(stereoError,std::abs(double(band.stereo[i*2+1])+.6*band.stereo[i*2]));check(stereoError<1e-6,"Mask changed stereo phase relation");
    std::fill(edit.grid.gain.begin(),edit.grid.gain.end(),0);fillSpectralMask(edit.grid,unsigned(edit.grid.width*.3),row(300),unsigned(edit.grid.width*.7),row(700),-1800);settings.mask=edit;const auto timed=resynthesizeSpectrum(sample,settings);
    const auto timeGain=level(timed,431.25,.42,.58)/level(sample,431.25,.42,.58);check(std::abs(20*std::log10(timeGain)+18)<.1,"Time-frequency rectangle did not attenuate its selected interval");
    for(auto range:{std::pair{.05,.18},std::pair{.82,.95}})check(std::abs(level(timed,431.25,range.first,range.second)/level(sample,431.25,range.first,range.second)-1)<.01,"Time selection damaged distant audio");
    auto changed=sample;changed.stereo[1234]+=.001f;rejects([&]{resynthesizeSpectrum(changed,settings);});
    const auto wav=out/("masked-"+newId()+".wav");saveSpectralWav(timed,wav);check(SampleAsset::load(wav).stereo==timed.stereo,"Mask WAV export changed samples");
    SpectrumSettings range;range.startSeconds=1234./48000;range.durationSeconds=23456./48000;range.fftSize=4096;range.hop=1024;const auto analyzed=analyzeSpectrum(sample,range);range.startSeconds=analyzed.times.front();range.durationSeconds=analyzed.analyzedSeconds;const auto repeated=analyzeSpectrum(sample,range);check(repeated.times==analyzed.times && repeated.analyzedSeconds==analyzed.analyzedSeconds && std::llround(repeated.times.front()*48000)==1234 && std::llround(repeated.analyzedSeconds*48000)==23456,"Reopened mask range drifted by a sample");
    auto roi=edit;roi.id=newId();roi.startSeconds=analyzed.times.front();roi.grid.durationSeconds=analyzed.analyzedSeconds;std::fill(roi.grid.gain.begin(),roi.grid.gain.end(),0);auto roiSettings=settings;roiSettings.startSeconds=roi.startSeconds;roiSettings.durationSeconds=roi.grid.durationSeconds;roiSettings.mask=roi;const auto cropped=resynthesizeSpectrum(sample,roiSettings);check(cropped.frames()==23456,"Mask range render frame count differs");for(std::size_t i=0;i<cropped.stereo.size();++i)check(std::abs(double(cropped.stereo[i])-sample.stereo[2468+i])<1e-6,"Mask range render shifted original samples");
    Document doc;doc.channels[0].kind="sampler";doc.channels[0].asset=pathToUtf8(source);doc.spectralMasks={edit};validate(doc);const auto project=out/"mask-roundtrip.cwv";saveProject(doc,project);check(loadProject(project)==doc,"Spectral mask project roundtrip failed");auto json=nlohmann::json::parse(documentJson(doc));check(json["formatVersion"]==39,"Mask did not require project format 39");
    for(unsigned invalid=0;invalid<9;++invalid){auto broken=json;if(invalid==0)broken["formatVersion"]=38;if(invalid==1)broken["spectralMasks"][0]["width"]=4294967295ull;if(invalid==2)broken["spectralMasks"][0]["gainRuns"][0][0]=0u;if(invalid==3)broken["spectralMasks"][0]["gainRuns"][0][1]=18446744073709551615ull;if(invalid==4)broken["spectralMasks"][0]["gainRuns"].erase(0);if(invalid==5)broken["formatVersion"]=4294967335ull;if(invalid==6)broken["spectralMasks"][0]["gainRuns"][0][1]=.5;if(invalid==7)broken["spectralMasks"][0]["gainRuns"][0][0]=-1;if(invalid==8)broken["spectralMasks"][0]["sourceFrames"]=18446744073709551615ull;const auto badFile=out/("bad-mask-"+std::to_string(invalid)+".cwv");archive(badFile,broken);rejects([&]{loadProject(badFile);std::cerr<<"ACCEPTED_BAD_MASK mutation="<<invalid<<'\n';});}
    const auto references=projectResourceReferences(doc,argv[2]);const auto reference=std::find_if(references.begin(),references.end(),[](const auto &r){return r.target==ResourceTarget::SpectralMask;});check(reference!=references.end(),"Mask source absent from resource audit");
    const auto replacement=out/("mask-copy-"+newId()+".wav");saveSpectralWav(sample,replacement);auto plan=planResourceRelink(doc,*reference,replacement);validateResourceRelink(plan);auto relinked=doc;applyResourceRelinks(relinked,{plan});check(relinked.spectralMasks[0].asset==pathToUtf8(replacement),"Mask source relocation failed");auto stale=doc;stale.spectralMasks[0].grid.gain[0]=-100;rejects([&]{applyResourceRelinks(stale,{plan});});auto wrong=plan;wrong.replacement=wav;rejects([&]{validateResourceRelink(wrong);});
    const auto portable=collectProject(doc,out/("portable-mask-"+newId()),argv[2]);const auto collected=loadProject(portable);check(collected.spectralMasks[0].grid==edit.grid && std::filesystem::is_regular_file(pathFromUtf8(collected.spectralMasks[0].asset)),"Collected project lost mask or source");
    History history;const Document original;history.commit(original,doc);auto current=doc;check(history.undo(current) && current==original && history.redo(current) && current==doc,"Mask undo/redo changed grid or source binding");
    std::cout<<"PASS spectral mask: freehand, erase, overlapping move, gain/time separation, stereo phase, PCM identity, WAV, format39, malformed inputs, collect/relink and undo-redo; bandGain="<<gain<<" identityError="<<error<<" stereoError="<<stereoError<<'\n';return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
