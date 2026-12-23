// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RasterSettings.h"
#include "core/RasterPresets.h"
#include "core/RasterToneImport.h"
#include "RasterToneFixtures.h"
#include "plugins/PluginHost.h"
#include <fstream>
#include "instruments/BuiltinFactory.h"
#include "instruments/rastertone/RasterInstrument.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include "instruments/sampler/SampleAsset.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <cmath>
#include <iostream>
using namespace cw;
void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
template<class F>void rejects(F f){bool bad=false;try{f();}catch(const std::exception &){bad=true;}check(bad,"Invalid RasterTone state accepted");}
std::vector<float> audio(IInstrument &s,int frames=4096){std::vector<float> out(frames*2);s.render(out.data(),frames);check(!s.takeProcessingError(),"RasterTone processing failed");return out;}
double energy(const std::vector<float> &s){double value=0;for(auto v:s){check(std::isfinite(v),"RasterTone nonfinite audio");value+=double(v)*v;}return value;}
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);
    SamplerSettings envelope;envelope.attack=envelope.decay=envelope.release=0;envelope.sustain=1;RasterSettings defaults;
    int newTone=0;
    const auto initial=initialRasterSettings(newTone);
    check(initial.extension==1 && newTone==rasterFirstCustomTone && initial.customTones &&
          readRasterSettings(writeRasterSettings(initial))==initial,"New channel must start with Extension line");
    check(defaults.extension==-1,"A legacy empty state must keep its gate");
    check(readRasterSettings("")==defaults && readRasterSettings(writeRasterSettings(defaults))==defaults,"Raster defaults/roundtrip failed");
    for(int tone=0;tone<15;++tone){RasterInstrument legacy(48000,tone,envelope),explicitDefaults(48000,tone,envelope,writeRasterSettings(defaults));
        check(legacy.noteOn(1,431,.8) && explicitDefaults.noteOn(1,431,.8),"Raster legacy note rejected");check(audio(legacy)==audio(explicitDefaults),"New Raster defaults changed old sound");}
    for(int bits:{8,16,32,64})for(double rate:{8000.,22050.,48000.,192000.}){
        auto settings=defaults;settings.bits=bits;settings.internalRate=rate;settings.extension=1;
        RasterInstrument s(48000,0,envelope,writeRasterSettings(settings));check(s.noteOn(1,431,.8),"Raster configured note rejected");const auto out=audio(s);
        check(energy(out)>0,"Raster configured output silent");if(bits==8 || bits==16){const double scale=bits==8?128:32768;for(auto value:out)check(std::abs(value*scale-std::round(value*scale))<1e-6,"Raster PCM bit depth not applied");}
        if(rate==8000 && bits==64){unsigned repeated=0;for(unsigned i=1;i<out.size()/2;++i)repeated+=out[2*i]==out[2*i-2];check(repeated>3000,"Raster internal sample hold rate not applied");}
        s.noteOff(1);const auto released=audio(s);for(std::size_t i=std::size_t(std::ceil(48000/rate))*2;i<released.size();++i)check(released[i]==0,"Extension-line Note Off exceeded one native clock tick");
    }
    for(int field=0;field<4;++field){auto settings=defaults;if(field==0)settings.volume=0;if(field==1)settings.expression=0;if(field==2)settings.gain=0;if(field==3)settings.pan=1;
        RasterInstrument s(48000,0,envelope,writeRasterSettings(settings));s.noteOn(1,431,.8);const auto out=audio(s);if(field<3)check(energy(out)==0,"Raster zero level parameter was ignored");else{double left=0,right=0;for(unsigned i=0;i<out.size()/2;++i){left+=out[2*i]*out[2*i];right+=out[2*i+1]*out[2*i+1];}check(left>0 && right==0,"Raster pan not applied");}}
    {auto native=defaults;native.extension=0;RasterInstrument s(48000,0,envelope,writeRasterSettings(native));s.noteOn(1,431,.8);s.noteOff(1);check(energy(audio(s))>0,"Native cell mode was cut by Note Off");audio(s,48000);check(energy(audio(s))==0,"Native cell exceeded its clock length");}
    for(bool group:{false,true}){auto settings=defaults;settings.extension=0;
        RasterInstrument reused(48000,0,envelope,writeRasterSettings(settings)),unique(48000,0,envelope,writeRasterSettings(settings));
        for(auto *s:{&reused,&unique}){s->noteOn(1,431,.8);audio(*s,256);if(group)s->releaseAllNotes();else s->noteOff(1);check(!s->isNoteHeld(1) && s->logicalVoices()==0,"Native tail retained host note ownership");}
        reused.noteOn(1,880,.8);unique.noteOn(2,880,.8);check(audio(reused,256)==audio(unique,256),"Native identity baseline differs");
        reused.setPitch(1,920);unique.setPitch(2,920);check(audio(reused)==audio(unique),"Reused note ID retuned a released native cell tail");
        reused.noteOff(1);unique.noteOff(2);check(reused.logicalVoices()==0 && !reused.isNoteHeld(1),"Reused native key stayed held");check(audio(reused)==audio(unique),"Reused native Note Off changed the old tail");
    }
    {auto fade=defaults;fade.extension=2;RasterInstrument s(48000,0,envelope,writeRasterSettings(fade));s.noteOn(1,431,.8);audio(s,256);s.noteOff(1);check(energy(audio(s))>0,"Native fade-out extension was ignored");audio(s,48000);check(energy(audio(s))==0,"Native fade-out extension never ended");}
    {auto a=defaults,b=defaults;a.effect=b.effect=1;a.smoothing=false;b.smoothing=true;RasterInstrument dry(48000,0,envelope,writeRasterSettings(a)),smooth(48000,0,envelope,writeRasterSettings(b));dry.noteOn(1,431,.8);smooth.noteOn(1,431,.8);const auto x=audio(dry,128),y=audio(smooth,128);check(energy(y)<energy(x),"Raster connection smoothing not applied");}
    {auto settings=defaults;settings.followTempo=true;settings.extension=0;RasterInstrument slow(48000,0,envelope,writeRasterSettings(settings)),fast(48000,0,envelope,writeRasterSettings(settings));slow.setTransport(120,0,4,4,true,false,0,0);fast.setTransport(240,0,4,4,true,false,0,0);slow.noteOn(1,431,.8);fast.noteOn(1,431,.8);audio(slow,30000);audio(fast,30000);check(energy(audio(slow))>0 && energy(audio(fast))==0,"Raster tempo clock not applied");}
    {auto settings=defaults;settings.effect=1;settings.extension=1;
        auto from=[&](double previous){RasterInstrument s(48000,1,envelope,writeRasterSettings(settings));s.noteOn(1,previous,.8);audio(s,128);s.noteOff(1);audio(s,32);s.noteOn(2,880,.8);return audio(s);};
        const auto low=from(220),high=from(440);double difference=0;for(unsigned i=512;i<low.size();++i)difference+=std::abs(double(low[i])-high[i]);check(difference>.01,"Native slide lost the previous continuous pitch");
        const auto microA=from(431.125),microB=from(431.875);difference=0;for(unsigned i=512;i<microA.size();++i)difference+=std::abs(double(microA[i])-microB[i]);check(difference>.001,"Native slide quantized its source to integer MIDI pitch");
    }
    {auto settings=defaults;settings.effect=2;RasterInstrument wet(48000,1,envelope,writeRasterSettings(settings)),dry(48000,1,envelope);wet.noteOn(1,431,.8);dry.noteOn(1,431,.8);const auto a=audio(wet),b=audio(dry);double difference=0;for(unsigned i=0;i<a.size();++i)difference+=std::abs(double(a[i])-b[i]);check(difference>.01,"Native tone effect was not routed");}
    {auto settings=defaults;settings.extension=0;settings.bars=8;RasterInstrument s(48000,1,envelope,writeRasterSettings(settings));s.noteOn(1,431,.8);audio(s,30000);check(energy(audio(s))==0,"Native BARS clock not applied");}
    {auto settings=defaults;settings.extension=0;settings.followTempo=true;RasterInstrument ramp(48000,1,envelope,writeRasterSettings(settings)),plain(48000,1,envelope,writeRasterSettings(settings));ramp.setTransport(120,0,4,4,true,false,0,0);ramp.setTempoIncrement(.0025);plain.setTransport(120,0,4,4,true,false,0,0);ramp.noteOn(1,431,.8);plain.noteOn(1,431,.8);audio(ramp,40000);audio(plain,40000);check(energy(audio(ramp))==0 && energy(audio(plain))>0,"Raster per-sample tempo increment ignored");}
    {auto settings=defaults;settings.internalRate=192000;RasterInstrument s(48000,0,envelope,writeRasterSettings(settings));check(!s.noteOn(1,30000,.8) && s.logicalVoices()==0,"Raster accepted a target above the output Nyquist limit");}
    for(int mode:{0,2}){auto settings=defaults;settings.extension=mode;RasterInstrument s(48000,0,envelope,writeRasterSettings(settings));s.noteOn(1,431,.8);audio(s,256);s.releaseAllNotes();check(energy(audio(s))>0,"Group Note Off bypassed native cell/fade tail");audio(s,48000);check(energy(audio(s))==0,"Native group-release tail never ended");}
    {auto d=demoDocument();d.channels[0].kind="raster";d.channels[0].asset.clear();d.channels[0].sampler=envelope;auto settings=defaults;settings.extension=0;d.channels[0].pluginState=writeRasterSettings(settings);d.patterns[0].notes={{newId(),Beat(0),Beat(1,4),Pitch{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};d.clips[0].length=Beat(1,4);
        const auto wav=root/"native-cell.wav";std::error_code ignored;std::filesystem::remove(wav,ignored);exportWav(d,root,wav,48000,nullptr,1.2,WavEncoding::Float32);const auto out=SampleAsset::load(wav);check(out.frames()>=60000,"Native cell WAV tail truncated");double middle=0,last=0;for(unsigned i=24000;i<30000;++i)middle+=out.stereo[2*i]*out.stereo[2*i];for(unsigned i=55000;i<60000;++i)last+=out.stereo[2*i]*out.stereo[2*i];check(middle>0 && last==0,"WAV post-roll cut or extended the native cell");}
    {
        auto settings=defaults;settings.customTones=defaultRasterToneBank();settings.bits=64;
        check(readRasterSettings(writeRasterSettings(settings))==settings,"Custom tone state roundtrip failed");
        for(unsigned slot=0;slot<4;++slot){auto &t=(*settings.customTones)[slot];for(unsigned i=0;i<64;++i)t.waveform[i]=float(std::sin(i*.098174770424681*double(slot+1)));for(unsigned i=0;i<32;++i){t.pitch[i]=(int(i%5)-2)*.125f;t.volume[i]=(i%9)/8.f;}t.amplitude=2+slot;t.effect=slot==3?2:0;t.pitchSpeed=3+slot;t.pitchDepth=1+slot;t.volumeSpeed=7+slot;t.volumeDepth=8+slot;t.pitchOneShot=slot&1;t.volumeOneShot=slot&2;t.volumeCurveType=slot&1;t.waveformType=slot&1;}
        const auto state=writeRasterSettings(settings);check(readRasterSettings(state)==settings,"Custom tone nondefault state lost");
        for(unsigned slot=0;slot<4;++slot){RasterInstrument instrument(48000,15+slot,envelope,state);cw::rastertone::SynthEngine reference;reference.prepare(48000);reference.configureRendering(settings.internalRate,settings.bits,settings.extension,settings.smoothing);reference.setTiming(120,settings.bars);cw::rastertone::Preset preset;preset.tone=15+slot;
            for(unsigned i=0;i<4;++i){const auto &a=(*settings.customTones)[i];auto &b=preset.customTones[i];b.waveform=a.waveform;b.pitch=a.pitch;b.volume=a.volume;b.amplitude=a.amplitude;b.effect=a.effect;b.pitchSpeed=a.pitchSpeed;b.pitchDepth=a.pitchDepth;b.pitchOneShot=a.pitchOneShot;b.volumeSpeed=a.volumeSpeed;b.volumeDepth=a.volumeDepth;b.volumeOneShot=a.volumeOneShot;b.volumeCurveType=a.volumeCurveType;b.waveformType=a.waveformType;}
            instrument.noteOn(1,431,.8);reference.noteOn(1,431,.8f,preset);auto out=audio(instrument,36000);std::vector<float> expected(out.size());reference.render(expected.data(),36000,preset,float(settings.gain),0,0,0,1);check(energy(out)>0 && out==expected,"Custom tone adapter differs from native table DSP");
        }
        auto d=demoDocument();d.channels[0].kind="raster";d.channels[0].asset.clear();d.channels[0].preset=18;d.channels[0].pluginState=state;check(nlohmann::json::parse(documentJson(d))["formatVersion"]==30,"Custom tone format gate missing");saveProject(d,root/"custom-tone.cwv");check(loadProject(root/"custom-tone.cwv")==d,"Custom tone project lost tables");
        auto malformed=nlohmann::json::parse(state);malformed["customTones"][0]["pitch"][0]=2;rejects([&]{readRasterSettings(malformed.dump());});malformed=nlohmann::json::parse(state);malformed["customTones"][0]["volume"].erase(0);rejects([&]{readRasterSettings(malformed.dump());});malformed=nlohmann::json::parse(state);malformed["customTones"][0]["pitchSpeed"]=100;rejects([&]{readRasterSettings(malformed.dump());});
        malformed=nlohmann::json::parse(state);malformed["version"]=1;rejects([&]{readRasterSettings(malformed.dump());});
        auto downgraded=nlohmann::json::parse(documentJson(d));downgraded["formatVersion"]=29;const auto text=downgraded.dump();const auto oldFile=root/"invalid-custom-old.cwv";mz_zip_archive oldZip{};check(mz_zip_writer_init_file(&oldZip,oldFile.string().c_str(),0),"Custom ZIP init failed");check(mz_zip_writer_add_mem(&oldZip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&oldZip),"Custom ZIP write failed");mz_zip_writer_end(&oldZip);rejects([&]{loadProject(oldFile);});
        auto badDocument=d;badDocument.channels[0].pluginState.clear();rejects([&]{validate(badDocument);});
    }
    {
        auto bank=defaultRasterToneBank();for(unsigned i=0;i<4;++i){bank[i].waveform[3]=-.75f+i*.125f;bank[i].pitch[7]=.125f*i;bank[i].volume[9]=.25f;bank[i].pitchSpeed=5+i;bank[i].volumeSpeed=20+i;bank[i].pitchOneShot=i&1;bank[i].volumeOneShot=i&2;bank[i].volumeCurveType=i&1;}
        for(int version:{1,2}){auto expected=bank;if(version==1)for(auto &t:expected)t.volumeCurveType=0;
            const auto xml=raster_fixture::xml(bank,version);const auto raw=raster_fixture::native(xml);const auto preset=raster_fixture::preset(raw);
            for(const auto &input:{xml,raw,preset})check(parseRasterToneBank(input)==expected,"Original tone-bank format decode failed");
            const auto file=root/(version==1?"source-v1.vstpreset":"source-v2.vstpreset");{std::ofstream out(file,std::ios::binary);out.write(preset.data(),preset.size());}check(importRasterToneBank(file)==expected,"Original tone-bank file import failed");
        }
        RasterSettings settings;settings.customTones=bank;check(parseRasterToneBank(writeRasterSettings(settings))==bank,"Native JSON tone-bank import failed");
        for(const std::string &bad:{std::string{},std::string("<STATE customToneData='999999999.bad'/>") ,std::string("<!DOCTYPE STATE><STATE/>"),std::string("<OTHER customToneData='x'/>"),raster_fixture::native("<STATE/>"),raster_fixture::preset("invalid")})rejects([&]{parseRasterToneBank(bad);});
        auto nanBank=bank;nanBank[0].waveform[0]=std::numeric_limits<float>::quiet_NaN();rejects([&]{parseRasterToneBank(raster_fixture::xml(nanBank));});auto invalidBool=raster_fixture::xml(bank);const auto token=invalidBool.find("customToneData=\"")+16;invalidBool[token+12]='@';rejects([&]{parseRasterToneBank(invalidBool);});
        const auto valid=raster_fixture::xml(bank);for(auto size:{1u,8u,40u,500u})rejects([&]{parseRasterToneBank(valid.substr(0,size));});
        auto broken=raster_fixture::preset(raster_fixture::native(valid));broken[40]=0;rejects([&]{parseRasterToneBank(broken);});broken=raster_fixture::native(valid);broken[4]=char(255);broken[5]=char(255);rejects([&]{parseRasterToneBank(broken);});
#ifdef _WIN32
        const auto pluginPath=cw::raster_fixture::externalInstrument();
        if(std::filesystem::is_regular_file(pluginPath)){
            auto plugin=makeVst3(pluginPath,48000,0);const auto state=plugin->saveState();check(state.size()>12,"Real source plugin state missing");std::uint32_t count=0;for(int i=0;i<4;++i)count|=std::uint32_t(state[i])<<(8*i);check(count<=state.size()-4,"Real source plugin state bounds invalid");
            const auto component=std::string(reinterpret_cast<const char *>(state.data()+4),count);const auto actual=parseRasterToneBank(component);check(actual==defaultRasterToneBank(),"Source plugin default tone bank differs from audited source");
            const auto xml=std::string(component.data()+8,std::uint32_t(static_cast<unsigned char>(component[4]))|(std::uint32_t(static_cast<unsigned char>(component[5]))<<8)|(std::uint32_t(static_cast<unsigned char>(component[6]))<<16)|(std::uint32_t(static_cast<unsigned char>(component[7]))<<24));
            const auto attr=xml.find("customToneData=\"");check(attr!=xml.npos,"Real source bank attribute absent");const auto begin=attr+16,end=xml.find('"',begin);check(end!=xml.npos,"Real source bank terminator absent");auto replacement=xml;replacement.replace(begin,end-begin,raster_fixture::encoded(bank));const auto raw=raster_fixture::native(replacement);std::string packed;raster_fixture::append(packed,raw.size(),4);packed+=raw;plugin->loadState(std::vector<std::uint8_t>(packed.begin(),packed.end()));
            const auto restored=plugin->saveState();check(restored.size()>12,"Source restored state missing");count=0;for(int i=0;i<4;++i)count|=std::uint32_t(restored[i])<<(8*i);check(count<=restored.size()-4 && parseRasterToneBank(std::string_view(reinterpret_cast<const char *>(restored.data()+4),count))==bank,"Real source plugin rejected compatible tone-bank encoding");
            std::cout<<"PASS real source RasterTone native bank import and changed-bank state roundtrip\n";
        }
#endif
    }
    auto document=demoDocument();document.channels[0].kind="raster";document.channels[0].asset.clear();document.channels[0].sampler=envelope;
    check(nlohmann::json::parse(documentJson(document))["formatVersion"]==27,"Legacy Raster unnecessarily upgraded");auto changed=defaults;changed.bits=8;changed.internalRate=16000;changed.effect=4;changed.expression=15;changed.pan=15;changed.envelope=2;changed.smoothing=changed.followTempo=true;changed.bars=2;changed.extension=2;
    document.channels[0].pluginState=writeRasterSettings(changed);check(nlohmann::json::parse(documentJson(document))["formatVersion"]==29,"Raster parameter format gate missing");
    const auto path=root/"raster.cwv";saveProject(document,path);check(loadProject(path)==document,"Raster project roundtrip failed");
    auto instrument=makeBuiltinInstrument(document.channels[0],root,48000,true);check(instrument->noteOn(1,431,.8),"Raster factory configured note rejected");const auto out=audio(*instrument,48000);check(energy(out)>0,"Raster factory lost state");for(unsigned i=0;i<out.size()/2;++i)check(out[2*i]==0,"Raster factory lost right pan");
    auto old=nlohmann::json::parse(documentJson(document));old["formatVersion"]=28;const auto payload=old.dump();mz_zip_archive zip{};const auto invalidProject=root/"invalid-old.cwv";
    check(mz_zip_writer_init_file(&zip,invalidProject.string().c_str(),0),"Test ZIP failed");check(mz_zip_writer_add_mem(&zip,"document.json",payload.data(),payload.size(),0) && mz_zip_writer_finalize_archive(&zip),"Test ZIP write failed");mz_zip_writer_end(&zip);rejects([&]{loadProject(invalidProject);});
    for(const auto &key:{"internalRate","bits","gain","bars","volume","effect","expression","pan","envelope","extension"}){auto bad=nlohmann::json::parse(writeRasterSettings(defaults));bad[key]=1000000;rejects([&]{readRasterSettings(bad.dump());});}
    auto bad=nlohmann::json::parse(writeRasterSettings(defaults));bad["bits"]=16.5;rejects([&]{readRasterSettings(bad.dump());});bad["bits"]=16;bad["extension"]=18446744073709551615ull;rejects([&]{readRasterSettings(bad.dump());});bad["extension"]=-1;bad["version"]=2;rejects([&]{readRasterSettings(bad.dump());});
    std::cout<<"PASS Raster parameters: 15 legacy tones unchanged, PCM/rate, gain/pan, extension/fade, smoothing/tempo, factory, version29, roundtrip and invalid states\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
