// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RasterSettings.h"
#include "instruments/rastertone/RasterInstrument.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <cmath>
#include <iostream>
using namespace cw;
void check(bool value,const char *reason){if(!value)throw std::runtime_error(reason);}
template<class F>void rejects(F f){bool ok=false;try{f();}catch(const std::exception &){ok=true;}check(ok,"Invalid native tuning accepted");}
std::vector<float> audio(IInstrument &s,int frames=24000){std::vector<float> result(frames*2);s.render(result.data(),frames);for(float v:result)check(std::isfinite(v),"Nonfinite native tuning output");return result;}
double frequency(const std::vector<float> &v,unsigned start=2000,double rate=48000){std::vector<double> crossings;for(unsigned i=std::max(start,1u);i<v.size()/2;++i){const double a=v[2*i-2],b=v[2*i];if(a<=0 && b>0)crossings.push_back(i-1-a/(b-a));}check(crossings.size()>10,"Too few native pitch crossings");const double mean=(crossings.size()-1)/2.;double position=0;for(double p:crossings)position+=p;position/=crossings.size();double xy=0,xx=0;for(unsigned i=0;i<crossings.size();++i){xy+=(i-mean)*(crossings[i]-position);xx+=(i-mean)*(i-mean);}return rate*xx/xy;}
void pitch(const std::vector<float> &out,double hz,int n,double rate=48000){const double measured=frequency(out,2000,rate),error=1200*std::log2(measured/hz);if(std::abs(error)>.1)std::cout<<"Native pitch error N="<<n<<" target="<<hz<<" measured="<<measured<<" cents="<<error<<'\n';check(std::abs(error)<=.1,"Native interval tuning detuned authoritative Hz");}
int main(int argc,char **argv){try{check(argc==2,"Output directory required");const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);SamplerSettings env;env.attack=env.decay=env.release=0;env.sustain=1;
    for(int n=0;n<=93;++n)for(double hz:{110.,431.125,564.707394928}){RasterSettings state;state.bits=64;state.extension=1;state.intervalDivisions=n;check(readRasterSettings(writeRasterSettings(state))==state,"Native interval state roundtrip failed");RasterInstrument instrument(48000,5,env,writeRasterSettings(state));check(instrument.noteOn(1,hz,1),"Native interval note rejected");pitch(audio(instrument),hz,n);instrument.setPitch(1,442.125);pitch(audio(instrument),442.125,n);}
    for(int n:{0,1,12,19,24,31,53,93})for(double hz:{431.125,523.251130601}){
        RasterSettings s;s.bits=64;s.extension=1;s.intervalDivisions=n;s.sequence=RasterSequence{"Interval",0,60,100,.01,{{0,0,60,5,4,0,12,0,0},{5,0,64,5,4,0,12,0,0}}};RasterInstrument instrument(48000,0,env,writeRasterSettings(s));instrument.noteOn(1,hz,1);audio(instrument,6000);const auto out=audio(instrument,24000);double ratio=n?std::exp2(4./n):(hz<500?1.28:1.25);pitch(out,hz*ratio,n);
    }
    for(int n:{0,19,31}){RasterSettings s;s.bits=64;s.extension=1;s.intervalDivisions=n;s.effect=2;RasterSettings plain=s;plain.intervalDivisions=12;RasterInstrument native(48000,5,env,writeRasterSettings(s)),equal(48000,5,env,writeRasterSettings(plain));native.noteOn(1,564.707394928,1);equal.noteOn(1,564.707394928,1);check(audio(native)!=audio(equal),"Vibrato ignored native interval tuning");}
    for(int n:{0,19,31}){RasterSettings s;s.bits=64;s.extension=1;s.intervalDivisions=n;s.effect=1;RasterInstrument instrument(48000,5,env,writeRasterSettings(s));instrument.noteOn(1,431.125,1);audio(instrument,128);instrument.noteOff(1);audio(instrument,32);instrument.noteOn(2,564.707394928,1);audio(instrument,24000);pitch(audio(instrument),564.707394928,n);}
    for(int n:{0,12,19,31,53,93})for(double hz:{28160.,43700.}){RasterSettings s;s.bits=64;s.extension=1;s.internalRate=192000;s.intervalDivisions=n;RasterInstrument instrument(192000,5,env,writeRasterSettings(s));check(instrument.noteOn(1,hz,1),"Native Hz was restricted to MIDI 0..127");pitch(audio(instrument,96000),hz,n,192000);}
    auto doc=demoDocument();doc.channels[0].kind="raster";doc.channels[0].asset.clear();RasterSettings settings;settings.intervalDivisions=0;doc.channels[0].pluginState=writeRasterSettings(settings);check(nlohmann::json::parse(documentJson(doc))["formatVersion"]==32,"Native tuning project gate absent");saveProject(doc,root/"tuning.cwv");check(loadProject(root/"tuning.cwv")==doc,"Native tuning project lost state");
    auto old=nlohmann::json::parse(documentJson(doc));old["formatVersion"]=31;const auto text=old.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,(root/"old.cwv").string().c_str(),0),"Tuning ZIP init failed");check(mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&zip),"Tuning ZIP write failed");mz_zip_writer_end(&zip);rejects([&]{loadProject(root/"old.cwv");});for(int n:{-1,94})rejects([&]{auto bad=settings;bad.intervalDivisions=n;writeRasterSettings(bad);});
    std::cout<<"PASS Native intervals: just and 1..93 EDO preserve target Hz within 0.1 cent, live pitch, key-dependent just SFX, vibrato/slide, state and format32\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
