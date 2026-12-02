// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
static nlohmann::json probeSoundOffProject(const std::filesystem::path &host,const std::filesystem::path &plugin,
        const std::filesystem::path &reportPath,bool isolated,unsigned key){
 using namespace cw;const auto worker=isolated?host:std::filesystem::path{};nlohmann::json result;
 const auto directory=reportPath.parent_path()/(reportPath.stem().string()+"-project");std::filesystem::create_directories(directory);
 const double hz=440*std::exp2((double(key)-69)/12);
 auto document=[&](bool both){Document d;d.bpm=120;d.masterGain=1;d.loopRange=false;auto &c=d.channels[0];c.kind=plugin.extension()==".clap"?"clap":"vst3";c.asset=pathToUtf8(plugin);d.clips[0].length=Beat(8);auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.pluginInputStates.clear();
  Note other{newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,hz*(key>=12?.5:2)},.8,c.id};other.midiChannel=11;p.notes.push_back(other);p.midiControls.push_back({newId(),Beat{},c.id,11,7,127,false});
  if(both){auto n=other;n.id=newId();n.midiChannel=2;n.pitch.value=hz;p.notes.push_back(n);n.id=newId();n.start=Beat(4);n.duration=Beat(4);p.notes.push_back(n);p.midiControls.push_back({newId(),Beat{},c.id,2,7,127,false});for(auto at:{Beat(2),Beat(6)})p.midiControls.push_back({newId(),at,c.id,2,120,0,false});}return d;};
 auto render=[](AudioEngine &engine,unsigned frames){std::vector<float> audio(frames*2);constexpr unsigned sizes[]{1,73,256,97};unsigned at=0,index=0;while(at<frames){const auto n=std::min(sizes[index++%4],frames-at);engine.process(audio.data()+at*2,n);engine.mainThreadTick();if(engine.takePluginProcessingError() || engine.takePluginRestartRequest())throw std::runtime_error("Sound-off project processing failed");at+=n;}return audio;};
 auto rms=[](const std::vector<float> &audio,unsigned begin,unsigned end){double sum=0;for(unsigned i=begin*2;i<end*2;++i)sum+=double(audio.at(i))*audio.at(i);return std::sqrt(sum/((end-begin)*2));};
 AudioEngine reference;auto onlyOther=document(false);reference.prepare(onlyOther,plugin.parent_path(),48000,true,worker);const auto other=render(reference,192000);reference.stopProcessing();const double baseline=rms(other,60000,76000);if(baseline<1e-8)throw std::runtime_error("Independent sound-off reference silent");result["independentReferenceRms"]=baseline;
 auto verify=[&](const std::vector<float> &audio,const char *name){const double first=rms(audio,60000,76000),mixed=rms(audio,108000,124000),second=rms(audio,156000,172000);result[name]={{"firstKillRms",first},{"retriggerRms",mixed},{"secondKillRms",second}};if(std::abs(first-baseline)>baseline*.05 || std::abs(second-baseline)>baseline*.05 || mixed<baseline*1.15)throw std::runtime_error(std::string(name)+" lost channel isolation or retrigger: "+result[name].dump());};
 auto d=document(true);AudioEngine engine;engine.prepare(d,plugin.parent_path(),48000,true,worker);verify(render(engine,192000),"playback");
 engine.seek(60000);const double sought=rms(render(engine,16000),4000,12000);result["seekRms"]=sought;if(std::abs(sought-baseline)>baseline*.05)throw std::runtime_error("Sound-off seek lost independent voice");engine.captureStates(d);const auto file=directory/"sound-off.cwv";saveProject(d,file);const auto saved=loadProject(file);if(saved!=d)throw std::runtime_error("Sound-off document roundtrip changed data");engine.stopProcessing();
 AudioEngine reopened;reopened.prepare(saved,plugin.parent_path(),48000,true,worker);verify(render(reopened,192000),"reopened");reopened.stopProcessing();
 auto loop=saved;loop.loopRange=true;loop.loopStart=Beat(2);loop.loopEnd=Beat(6);AudioEngine looping;looping.prepare(loop,plugin.parent_path(),48000,true,worker);looping.setLoop(true);looping.seek(48000);const auto repeated=render(looping,288000);result["loop"]=nlohmann::json::array();for(unsigned base:{0u,96000u,192000u}){const double killed=rms(repeated,base+12000,base+28000),mixed=rms(repeated,base+60000,base+76000);result["loop"].push_back({{"killedRms",killed},{"retriggerRms",mixed}});if(std::abs(killed-baseline)>baseline*.05 || mixed<baseline*1.15)throw std::runtime_error("Sound-off loop lost channel isolation or retrigger");}looping.stopProcessing();
 const auto wav=directory/"sound-off.wav";std::error_code error;std::filesystem::remove(wav,error);exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto sample=SampleAsset::load(wav);if(sample.frames()!=192000)throw std::runtime_error("Sound-off WAV duration changed");verify(sample.stereo,"export");
 result["soundOffResponseObserved"]=true;result["scope"]="Actual two-source project: CC120 on source 2 preserves source 11, new notes retrigger without resetting volume; seek, three loop cycles, capture/save/reopen and WAV. RMS comparison, not waveform identity.";return result;
}
static nlohmann::json probeVolumeTimeline(const std::filesystem::path &host,
        const std::filesystem::path &plugin,const std::filesystem::path &reportPath,
        bool isolated,unsigned key,unsigned channel,
        const std::vector<std::array<unsigned,2>> &initial,bool compareReceiver=false){
 using namespace cw;const auto worker=isolated?host:std::filesystem::path{};nlohmann::json result;
 const auto directory=reportPath.parent_path()/(reportPath.stem().string()+"-project");std::filesystem::create_directories(directory);
 auto render=[](AudioEngine &engine,unsigned frames){std::vector<float> out(frames*2);unsigned at=0,index=0;constexpr unsigned sizes[]{1,73,256,97};
  while(at<frames){const auto n=std::min(sizes[index++%4],frames-at);engine.process(out.data()+at*2,n);engine.mainThreadTick();at+=n;
   if(engine.takePluginProcessingError() || engine.takePluginRestartRequest())throw std::runtime_error("Volume project processing or metadata failed");}return out;};
 auto rms=[](const std::vector<float> &audio,unsigned begin,unsigned end){double sum=0;for(unsigned i=begin*2;i<end*2;++i)sum+=double(audio.at(i))*audio.at(i);return std::sqrt(sum/((end-begin)*2));};
 auto document=[&](bool gated){Document d;d.bpm=120;d.masterGain=1;d.loopRange=false;auto &c=d.channels[0];c.kind=plugin.extension()==".clap"?"clap":"vst3";c.asset=pathToUtf8(plugin);d.clips[0].length=Beat(6);
  auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.pluginInputStates.clear();
  auto add=[&](unsigned beat,unsigned cc,unsigned value){p.midiControls.push_back({newId(),Beat(beat),c.id,channel,cc,value,false});};
  for(auto [cc,value]:initial)add(0,cc,value);add(0,7,127);if(gated){add(1,7,0);add(2,7,127);add(3,7,0);add(4,7,127);}
  for(unsigned at:{0u,2u,4u}){Note n{newId(),Beat(at),Beat(2),Pitch{PitchBinding::AbsoluteHz,440*std::exp2((double(key)-69)/12)},.8,c.id};n.midiChannel=channel;p.notes.push_back(n);}return d;};
 auto reference=document(false);AudioEngine baseline;baseline.prepare(reference,plugin.parent_path(),48000,true,worker);const auto referenceAudio=render(baseline,144000);baseline.stopProcessing();
 const double refMute1=rms(referenceAudio,42000,46000),refMute2=rms(referenceAudio,90000,94000),refOn=rms(referenceAudio,60000,66000);
 if(refMute1<1e-8 || refMute2<1e-8 || refOn<1e-8)throw std::runtime_error("Volume reference is silent; response cannot be inferred");
 result["referenceRms"]={refMute1,refMute2,refOn};auto d=document(true);AudioEngine engine;engine.prepare(d,plugin.parent_path(),48000,true,worker);const auto audio=render(engine,144000);
 if(compareReceiver){
  // Independently authored SDK events: no Document compiler, Mixer, context
  // snapshot restoration or AudioEngine is involved in this receiver path.
  auto raw=[&](bool gated){auto receiver=isolated?makeRemotePlugin(host,plugin,48000,0,{}):makePlugin(plugin,48000,0,{});receiver->setOfflineRender(true);
   std::vector<float> out(288000);constexpr unsigned sizes[]{1,73,256,97};unsigned at=0,index=0;
   while(at<144000){
    if(at==0){for(auto [cc,value]:initial)if(!receiver->sendMidiCC({channel,cc,value}))throw std::runtime_error("Raw comparison setup CC rejected");if(!receiver->sendMidiCC({channel,7,127}))throw std::runtime_error("Raw comparison initial volume rejected");}
    if(gated && at && at<=96000 && at%24000==0)if(!receiver->sendMidiCC({channel,7,(at/24000)%2?0u:127u}))throw std::runtime_error("Raw comparison volume rejected");
    if(at%48000==0){if(at)receiver->noteOff(at/48000);if(!receiver->noteOnMidiChannel(at/48000+1,440*std::exp2((double(key)-69)/12),.8,channel))throw std::runtime_error("Raw comparison note rejected");}
    const auto next=(at/24000+1)*24000;const auto n=std::min({sizes[index++%4],144000-at,next-at});
    receiver->setTransport(120,double(at)/24000,4,4,true,false,0,6);receiver->setEventProjectFrame(at);receiver->render(out.data()+at*2,n);receiver->mainThreadTick();
    if(receiver->takeProcessingError() || receiver->takeRestartRequest())throw std::runtime_error("Raw comparison processing or metadata failed");at+=n;
   }receiver->stopProcessing();return out;};
  const auto rawReference=raw(false),rawGated=raw(true);
  auto measures=[&](const std::vector<float> &values){return std::array<double,3>{rms(values,42000,46000),rms(values,90000,94000),rms(values,60000,66000)};};
  const auto directRef=measures(rawReference),direct=measures(rawGated),project=measures(audio);
  auto responds=[](auto ref,auto values){return ref[0]>1e-8 && ref[1]>1e-8 && ref[2]>1e-8 && values[0]<ref[0]*.1 && values[1]<ref[1]*.1 && values[2]>ref[2]*.5;};
  result["directReceiver"]={{"referenceRms",directRef},{"gatedRms",direct},{"strictResponseObserved",responds(directRef,direct)}};
  result["projectEngine"]={{"referenceRms",std::array<double,3>{refMute1,refMute2,refOn}},{"gatedRms",project},{"strictResponseObserved",responds(std::array<double,3>{refMute1,refMute2,refOn},project)}};
  result["diagnosticOnly"]=true;result["scope"]="Same independently authored CC7/note sequence through raw SDK receiver and actual project engine; completion is not a compatibility pass; original 10% mute criterion retained";engine.stopProcessing();return result;
 }
 auto compare=[&](const std::vector<float> &values,const char *name){const double first=rms(values,42000,46000),second=rms(values,90000,94000),on=rms(values,60000,66000),again=rms(values,108000,114000);
  result[name]={{"firstMuteRms",first},{"secondMuteRms",second},{"unmuteRms",on},{"laterUnmuteRms",again},{"earlyFirstMuteRms",rms(values,30000,34000)},{"settlingWindowFrames",{18000,22000}}};
  if(first>=refMute1*.1 || second>=refMute2*.1 || on<refOn*.5 || again<1e-8)throw std::runtime_error(std::string(name)+" did not preserve volume mute/unmute response: "+result[name].dump()+" reference="+result["referenceRms"].dump());};
 compare(audio,"playback");engine.seek(42000);const double mutedSeek=rms(render(engine,6000),2000,4000);engine.seek(54000);const double openSeek=rms(render(engine,12000),6000,10000);result["seek"]={{"mutedRms",mutedSeek},{"openRms",openSeek}};
 if(mutedSeek>=refMute1*.1 || openSeek<refOn*.5)throw std::runtime_error("Volume project seek lost CC history");
 engine.captureStates(d);const auto path=directory/"volume.cwv";saveProject(d,path);const auto restored=loadProject(path);if(restored!=d)throw std::runtime_error("Volume project roundtrip changed document");engine.stopProcessing();
 AudioEngine reopened;reopened.prepare(restored,plugin.parent_path(),48000,true,worker);compare(render(reopened,144000),"reopened");reopened.stopProcessing();
 auto loop=restored;loop.loopRange=true;loop.loopStart=Beat(7,4);loop.loopEnd=Beat(4);AudioEngine looping;looping.prepare(loop,plugin.parent_path(),48000,true,worker);looping.setLoop(true);looping.seek(42000);const auto repeated=render(looping,144000);
 result["loop"]=nlohmann::json::array();for(unsigned base:{0u,54000u,108000u}){const double muted=rms(repeated,base+2000,base+4000),open=rms(repeated,base+24000,base+30000);result["loop"].push_back({{"mutedRms",muted},{"openRms",open}});if(muted>=refMute1*.1 || open<refOn*.5)throw std::runtime_error("Volume project loop lost controller history");}looping.stopProcessing();
 const auto wav=directory/"volume.wav";std::error_code error;std::filesystem::remove(wav,error);exportWav(restored,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto sample=SampleAsset::load(wav);if(sample.frames()!=144000)throw std::runtime_error("Volume project WAV duration changed");compare(sample.stereo,"export");
 result["volumeResponseObserved"]=true;result["scope"]="Actual engine CC7 gated notes against audible ungated reference: variable blocks, seek both ways, three loop passes, state capture, save/reopen and WAV; RMS acceptance";return result;
}
// External black-box acceptance through the actual document/scheduler, rather
// than calling a plugin receiver directly. No audio-device output is opened.
static nlohmann::json probeControllerTimeline(const std::filesystem::path &host,
        const std::filesystem::path &plugin,const std::filesystem::path &reportPath,
        bool isolated,unsigned key,unsigned channel,
        const std::vector<std::array<unsigned,2>> &initial){
 using namespace cw;
 nlohmann::json result;const auto worker=isolated?host:std::filesystem::path{};
 const auto directory=reportPath.parent_path()/(reportPath.stem().string()+"-project");std::filesystem::create_directories(directory);
 auto render=[](AudioEngine &engine,unsigned frames){std::vector<float> out(frames*2);unsigned at=0,index=0;constexpr unsigned sizes[]{1,73,256,97};
  while(at<frames){const auto n=std::min(sizes[index++%4],frames-at);engine.process(out.data()+at*2,n);at+=n;}
  if(engine.takePluginProcessingError())throw std::runtime_error("Project CC processing failed");return out;};
 auto rms=[](const std::vector<float> &audio,unsigned begin,unsigned end){double sum=0;for(unsigned i=begin*2;i<end*2;++i)sum+=double(audio.at(i))*audio.at(i);return std::sqrt(sum/((end-begin)*2));};
 auto document=[&](unsigned pedal){Document d;d.bpm=120;d.masterGain=1;d.loopRange=false;auto &c=d.channels[0];c.kind=plugin.extension()==".clap"?"clap":"vst3";c.asset=pathToUtf8(plugin);
  auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.pluginInputStates.clear();d.clips[0].length=Beat(12);
  auto add=[&](Beat at,unsigned cc,unsigned value){p.midiControls.push_back({newId(),at,c.id,channel,cc,value,false});};
  for(auto [cc,value]:initial)add(Beat{},cc,value);add(Beat{},64,pedal);add(Beat(6),64,0);
  Note n{newId(),Beat{},Beat(1),Pitch{PitchBinding::AbsoluteHz,440*std::exp2((double(key)-69)/12)},.8,c.id};n.midiChannel=channel;p.notes.push_back(n);return d;};
 std::array<double,2> attack{},held{},released{};
 for(unsigned scene=0;scene<2;++scene){auto d=document(scene?127:0);AudioEngine engine;engine.prepare(d,plugin.parent_path(),48000,true,worker);const auto audio=render(engine,288000);
  attack[scene]=rms(audio,8000,16000);held[scene]=rms(audio,96000,120000);released[scene]=rms(audio,240000,264000);
  result["scenes"].push_back({{"pedal",scene?127:0},{"attackRms",attack[scene]},{"heldRms",held[scene]},{"releasedRms",released[scene]},{"latencyFrames",engine.latencyFrames()}});
  if(scene){
   engine.seek(96000);const auto sought=render(engine,24000);const double chased=rms(sought,8000,20000);result["seekHeldRms"]=chased;
   if(chased<held[scene]*.5)throw std::runtime_error("Project seek lost pedal-held note");
   engine.captureStates(d);const auto path=directory/"sustain.cwv";saveProject(d,path);const auto restored=loadProject(path);if(restored!=d)throw std::runtime_error("CC project roundtrip changed document");engine.stopProcessing();
   AudioEngine reopened;reopened.prepare(restored,plugin.parent_path(),48000,true,worker);const auto reopenedAudio=render(reopened,288000);const double reopenedHeld=rms(reopenedAudio,96000,120000);result["reopenedHeldRms"]=reopenedHeld;
   if(reopenedHeld<held[scene]*.5 || rms(reopenedAudio,240000,264000)>held[scene]*.1)throw std::runtime_error("Saved CC project lost hold/release");reopened.stopProcessing();
   auto loop=restored;loop.loopRange=true;loop.loopStart=Beat(2);loop.loopEnd=Beat(5);AudioEngine looping;looping.prepare(loop,plugin.parent_path(),48000,true,worker);looping.setLoop(true);looping.seek(48000);const auto repeated=render(looping,168000);
   result["loopHeldRms"]=nlohmann::json::array();for(unsigned base:{0u,72000u,144000u}){const double value=rms(repeated,base+8000,base+16000);result["loopHeldRms"].push_back(value);if(value<held[scene]*.5)throw std::runtime_error("Project loop lost historical pedal-held note");}looping.stopProcessing();
   const auto wav=directory/"sustain.wav";std::error_code error;std::filesystem::remove(wav,error);exportWav(restored,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);
   const auto sample=SampleAsset::load(wav);if(sample.frames()!=288000)throw std::runtime_error("CC project WAV duration changed");const double exported=rms(sample.stereo,96000,120000);result["exportHeldRms"]=exported;
   if(exported<held[scene]*.5 || rms(sample.stereo,240000,264000)>held[scene]*.1)throw std::runtime_error("CC project WAV lost hold/release");
  }else engine.stopProcessing();
 }
 const bool response=attack[0]>1e-8 && attack[1]>1e-8 && held[1]>1e-8 && held[0]<held[1]*.1 && released[1]<held[1]*.1;
 result["sustainResponseObserved"]=response;result["scope"]="Actual project engine: CC-only timeline, note-off sustain, seek, save/reopen, three loop passes and WAV musical hold/release; RMS acceptance, not bit-identical random plugin output";
 if(!response)throw std::runtime_error("Project pedal response not observed");return result;
}
