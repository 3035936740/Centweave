// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/PluginInputState.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "engine/PluginProgramPosition.h"
#include "engine/PluginProgramPreparation.h"
#include "engine/PluginProgramDispatch.h"
#include "project/ProjectIO.h"
#include <array>
#include <cmath>
#include <iostream>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <thread>
#include <string_view>
#include <limits>
#include <numbers>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void mappedModePosition(const std::filesystem::path &path,const std::filesystem::path &worker){
 auto document=demoDocument();
 document.channels.resize(1);document.patterns.resize(1);document.clips.resize(1);
 auto &channel=document.channels.front();channel.kind="vst3";channel.asset=pathToUtf8(path);
 auto &pattern=document.patterns.front();pattern.notes.clear();pattern.midiControls.clear();pattern.midiCaptureId="mapped-mode-position";
 auto &clip=document.clips.front();clip.start=Beat{};clip.sourceOffset=Beat{};clip.length=Beat(2);clip.repeat=false;clip.channelId.clear();
 Note note;note.id="mode-position-note";note.channelId=channel.id;note.midiChannel=2;note.start=Beat{};note.duration=Beat(1);
 note.pitch.value=431;note.velocity=1;note.midiCaptureId=pattern.midiCaptureId;note.midiOrder=1;note.midiOrderAt=note.start;
 pattern.notes.push_back(note);
 MidiControlEvent mode;mode.id="mode-position-command";mode.channelId=channel.id;mode.midiChannel=2;mode.controller=124;mode.order=2;
 pattern.midiControls.push_back(mode);
 auto seek=[&]{auto plan=std::make_shared<const RenderPlan>(compilePlayback(document,48000));
  return preparePluginProgramPosition(plan,0,channel,{},48000,1,worker,512,{},nullptr,true);};
 bool explained=false;
 try{seek();}catch(const std::runtime_error &error){explained=std::string_view(error.what())==mappedMidiControlOrderError;}
 check(explained,"Mapped mode after a same-frame note lost its ordering diagnostic during seek");
 pattern.notes.front().midiOrder=3;
 check(seek()->frame()==1,"Mapped mode before a same-frame note must remain playable");
}
class ProbePacer {
 bool coarse_;
#ifdef _WIN32
 HANDLE timer_=nullptr;
#endif
public:
 explicit ProbePacer(bool coarse):coarse_(coarse){
#ifdef _WIN32
  if(!coarse_){timer_=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_MODIFY_STATE|SYNCHRONIZE);check(timer_,"High-resolution probe timer unavailable; no silent coarse fallback");}
#endif
 }
 ~ProbePacer(){
#ifdef _WIN32
  if(timer_)CloseHandle(timer_);
#endif
 }
 const char *name()const{
#ifdef _WIN32
  if(!coarse_)return "win32-high-resolution-waitable-timer";
#endif
  return "steady-clock-sleep-until";
 }
 void wait(std::chrono::steady_clock::time_point deadline){
#ifdef _WIN32
  if(timer_){const auto remaining=std::chrono::duration_cast<std::chrono::nanoseconds>(deadline-std::chrono::steady_clock::now()).count();if(remaining<=0)return;
   LARGE_INTEGER due{};due.QuadPart=-((remaining+99)/100);check(SetWaitableTimer(timer_,&due,0,nullptr,nullptr,FALSE),"Cannot arm high-resolution probe timer");check(WaitForSingleObject(timer_,5000)==WAIT_OBJECT_0,"High-resolution probe timer failed or timed out");return;
  }
#endif
  std::this_thread::sleep_until(deadline);
 }
};
static int realChannelModeRelease(const std::filesystem::path &host,const std::filesystem::path &path,
        bool isolated,bool preparing,bool coarse,bool sustain,bool twoChannels,unsigned controller,unsigned pluginIndex,unsigned devicePeriod){
 const auto bridgeFrames=devicePeriod?PluginRenderPipeline::latencyForDevice(256,devicePeriod,48000,48000)
                                     :PluginRenderPipeline::bridgeLatencyFrames;
 auto source=isolated?makeRemotePlugin(host,path,48000,int(pluginIndex),{},bridgeFrames):makePlugin(path,48000,int(pluginIndex),{});
 source->setPlaybackPreparation(preparing);
 ProbePacer pacer(coarse);std::int64_t minimumGapNs=std::numeric_limits<std::int64_t>::max(),maximumLatenessNs=0,maximumRenderNs=0;
 const auto mode="CC"+std::to_string(controller);
 const auto noteChannel=[&]{
  const auto caps=source->midiCCCapabilities();
  for(unsigned c=0;c<16;++c)if(caps.supports(c,controller) && (source->midiNoteChannelMask()&(1u<<c)))return c;
  return 16u;
 };
 source->mainThreadTick();
 auto channel=noteChannel();
 const bool restart=source->takeRestartRequest();
 std::cout<<"CHANNEL_MODE_STARTUP restart="<<restart<<" noteMask="<<source->midiNoteChannelMask()<<std::endl;
 bool refreshed=false;
 if(restart){
  // Some modules publish their final MIDI metadata after initialization.
  refreshed=source->refreshStoppedMetadata();
  if(refreshed)channel=noteChannel();
  std::cout<<"CHANNEL_MODE_INITIAL_REFRESH completed="<<refreshed<<" noteMask="
           <<source->midiNoteChannelMask()<<std::endl;
 }
 if(channel==16)throw std::runtime_error("Real plugin has no declared note channel for "+mode);
 std::cout<<"CHANNEL_MODE_DECLARED controller="<<controller<<" channel="<<channel
          <<" pluginIndex="<<pluginIndex<<" isolated="<<isolated<<" bridgeFrames="<<(isolated?bridgeFrames:0)
          <<" stoppedRefresh="<<refreshed<<std::endl;
 constexpr std::array<double,2> pitches{440.,523.2511306011972};
 std::array<double,2> pitchLevels{};
 auto measure=[&](const char *stage,unsigned blocks,unsigned measured){
  std::array<double,2> real{},imaginary{};
  unsigned measuredFrames=0;
  std::array<float,512> audio{};double sum=0;const auto begin=std::chrono::steady_clock::now();
  struct Timing{unsigned block;std::int64_t startNs,durationNs;};std::array<Timing,16> timings{};
  auto previous=begin;
  for(unsigned block=0;block<blocks;++block){const auto started=std::chrono::steady_clock::now();const auto startNs=std::chrono::duration_cast<std::chrono::nanoseconds>(started-begin).count();const auto expectedNs=std::int64_t(block)*256*1000000000ll/48000;
   maximumLatenessNs=std::max(maximumLatenessNs,startNs-expectedNs);if(block)minimumGapNs=std::min(minimumGapNs,std::chrono::duration_cast<std::chrono::nanoseconds>(started-previous).count());previous=started;
   if(!preparing && !coarse && startNs-expectedNs>=256000000000ll/48000)throw std::runtime_error(std::string("Probe pacing overran a full period before ")+stage+" block="+std::to_string(block)+" latenessNs="+std::to_string(startNs-expectedNs)+"; callback not submitted");
   source->render(audio.data(),256);source->mainThreadTick();
   timings[block%timings.size()]={block,std::chrono::duration_cast<std::chrono::nanoseconds>(started-begin).count(),std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-started).count()};
   maximumRenderNs=std::max(maximumRenderNs,timings[block%timings.size()].durationNs);
   if(source->takeProcessingError()){
    if(const auto d=isolatedDiagnostics(*source))std::cerr<<"IPC_DIAGNOSTIC submitted="<<d->submitted<<" completed="<<d->completed<<" pending="<<d->pending<<" bridgeFrames="<<d->bridgeFrames<<" maxQueueNs="<<d->maxQueueNs<<" maxRoundTripNs="<<d->maxRoundTripNs<<" failureClock="<<d->failureClock<<" failureDue="<<d->failureDue<<" failureQueued="<<d->failureQueued<<" failureRoundTripNs="<<d->failureRoundTripNs<<'\n';
    for(unsigned i=block>=timings.size()?block+1-unsigned(timings.size()):0;i<=block;++i){const auto &t=timings[i%timings.size()];std::cerr<<"CALLBACK_TIMING stage="<<stage<<" block="<<t.block<<" startNs="<<t.startNs<<" durationNs="<<t.durationNs<<'\n';}
    throw std::runtime_error("Real "+mode+" "+stage+" block="+std::to_string(block)+": "+source->processingErrorReason());
   }
   if(source->takeRestartRequest())throw std::runtime_error("Real "+mode+" restart requested at "+stage+" block="+std::to_string(block));
   for(std::size_t i=0;i<audio.size();++i){
    const float sample=audio[i];
    check(std::isfinite(sample),"Real channel mode produced nonfinite audio");
    if(twoChannels && std::abs(sample)>32.f){
     std::array<float,512> bus{};
     const bool hasBus=source->copyOutputBus(0,bus.data(),256);
     std::cerr<<"CHANNEL_MODE_AUDIO_OUTLIER stage="<<stage<<" block="<<block
              <<" sample="<<i<<" mixed="<<sample<<" busAvailable="<<hasBus
              <<" busSample="<<(hasBus?bus[i]:0.f)<<'\n';
     throw std::runtime_error("Real channel mode produced an out-of-range probe sample");
    }
    if(block>=blocks-measured)sum+=double(sample)*sample;
   }
   if(twoChannels && block>=blocks-measured){
    for(unsigned frame=0;frame<256;++frame,++measuredFrames){
     const double sample=(double(audio[2*frame])+audio[2*frame+1])*.5;
     const double window=.5-.5*std::cos(2*std::numbers::pi*measuredFrames/(measured*256.-1));
     for(std::size_t tone=0;tone<pitches.size();++tone){
      const double phase=2*std::numbers::pi*pitches[tone]*measuredFrames/48000.;
      real[tone]+=sample*window*std::cos(phase);
      imaginary[tone]+=sample*window*std::sin(phase);
     }
    }
   }
   const auto period=std::chrono::nanoseconds(256000000000ll/48000);
   const auto deadline=coarse?started+period:begin+std::chrono::nanoseconds(std::int64_t(block+1)*256000000000ll/48000);
   // The coarse timer can wake several periods late. Don't simulate a burst of device callbacks to catch up.
   pacer.wait(deadline);
  }
  if(twoChannels)for(std::size_t tone=0;tone<pitches.size();++tone)
   pitchLevels[tone]=4*std::hypot(real[tone],imaginary[tone])/(measuredFrames-1);
  return std::sqrt(sum/(measured*512.));
 };
 if(twoChannels){
  unsigned other=0;
  const auto mask=source->midiNoteChannelMask() & ~(1u<<channel);
  while(other<16 && !(mask&(1u<<other)))++other;
  check(other<16,"Real channel isolation test requires two declared note channels");
  // Compare identically timed runs. Dexed's default patch decays naturally
  // while a key is held, so comparing the survivor against its earlier level
  // would mistake the envelope for a cross-channel release.
  auto renderPair=[&](bool sendMode){
   check(source->noteOnMidiChannel(2,pitches[1],1,other),"Other channel note rejected");
   check(source->noteOnMidiChannel(1,pitches[0],1,channel),"Target channel note rejected");
   measure("both-held",32,24);
   const auto before=pitchLevels;
   check(before[0]>1e-5 && before[1]>1e-5,"Both pitched voices must sound before the command");
   if(sendMode){
    check(source->sendMidiCC({channel,controller,controller==126?1u:0u}),"Target channel mode rejected");
   }else source->noteOff(1);
   check(!source->isNoteHeld(1) && source->isNoteHeld(2) && source->logicalVoices()==1,"Release changed the wrong host note ownership");
   measure("target-release",48,24);
   const auto after=pitchLevels;
   source->noteOff(2);
   const auto tail=measure("other-note-off",512,64);
   check(tail<1e-7,"Other channel no longer responded to ordinary Note Off");
   source->stopProcessing();
   return after;
  };
  const auto actual=renderPair(true);
  source.reset();
  source=isolated?makeRemotePlugin(host,path,48000,int(pluginIndex),{},bridgeFrames):makePlugin(path,48000,int(pluginIndex),{});
  source->setPlaybackPreparation(preparing);
  const auto reference=renderPair(false);
  std::cout<<"CHANNEL_MODE_ISOLATION controller="<<controller<<" channel="<<channel<<" otherChannel="<<other
           <<" targetMode="<<actual[0]<<" targetOrdinaryOff="<<reference[0]
           <<" otherMode="<<actual[1]<<" otherOrdinaryOff="<<reference[1]<<std::endl;
  check(reference[1]>1e-5,"Other channel reference decayed below measurement floor");
  check(std::abs(actual[0]-reference[0])<=std::max(1e-6,reference[0]*.15),"Target differed from ordinary Note Off");
  check(std::abs(actual[1]-reference[1])<=reference[1]*.15,"Other channel differed from the independent release reference");
  std::cout<<"PASS real "<<mode<<" dual-channel audio isolated="<<isolated
           <<" preparationWaits="<<preparing<<" clock="<<pacer.name()
           <<" maximumLatenessNs="<<maximumLatenessNs<<"; distinct keys, device-free SDK audio\n";
  return 0;
 }
 check(source->noteOnMidiChannel(1,440,1,channel),"Real channel mode initial note rejected");
 const auto held=measure("held",96,32);
 check(held>1e-7,"Real channel mode initial note silent");
 if(controller==122){
  // Local Control changes the local keyboard connection. A note delivered
  // over the host's MIDI path must remain controllable.
  check(source->sendMidiCC({channel,122,0}) && source->isNoteHeld(1),
        "Real Local Control Off rejected or cleared held-note ownership");
  const auto localOffHeld=measure("local-off-held",96,32);
  check(localOffHeld>held*.1,"Real Local Control Off muted the held MIDI note");
  source->noteOff(1);
  const auto released=measure("local-off-release",512,64);
  check(released<=localOffHeld*.01,"Real MIDI Note Off failed with Local Control Off");
  check(source->noteOnMidiChannel(2,440,1,channel),"Real Local Control Off blocked MIDI retrigger");
  const auto localOffRetrigger=measure("local-off-retrigger",96,32);
  check(localOffRetrigger>held*.1,"Real Local Control Off retrigger was silent");
  check(source->sendMidiCC({channel,122,127}) && source->isNoteHeld(2),
        "Real Local Control On rejected or cleared held-note ownership");
  const auto localOnHeld=measure("local-on-held",96,32);
  check(localOnHeld>localOffRetrigger*.1,"Real Local Control On muted the held MIDI note");
  source->noteOff(2);
  const auto localOnRelease=measure("local-on-release",512,64);
  check(localOnRelease<=localOnHeld*.01,"Real MIDI Note Off failed with Local Control On");
  source->stopProcessing();
  std::cout<<"PASS real CC122 plugin="<<pathToUtf8(path)<<" isolated="<<isolated
           <<" preparationWaits="<<preparing<<" clock="<<pacer.name()<<" channel="<<channel
           <<" minimumGapNs="<<minimumGapNs<<" maximumLatenessNs="<<maximumLatenessNs<<" maximumRenderNs="<<maximumRenderNs
           <<" heldRms="<<held<<" localOffHeldRms="<<localOffHeld<<" localOffReleaseRms="<<released
           <<" localOffRetriggerRms="<<localOffRetrigger<<" localOnHeldRms="<<localOnHeld
           <<" localOnReleaseRms="<<localOnRelease<<"; host MIDI only, no physical keyboard routing claim\n";
  return 0;
 }
 const unsigned value=controller==126?1:0;
 if(sustain){
  check(source->sendMidiCC({channel,64,127}),"Real channel mode sustain down rejected");
  measure("pedal-down",16,8);
 }
 check(source->sendMidiCC({channel,controller,value}) && !source->isNoteHeld(1) && source->logicalVoices()==0,"Real channel-mode command rejected or retained host key ownership");source->noteOff(1);
 if(sustain){
  const auto sustained=measure("mode-pedal-held",96,32);
  std::cout<<"CHANNEL_MODE_PEDAL controller="<<controller<<" heldRms="<<held
           <<" sustainedRms="<<sustained<<std::endl;
  check(sustained>held*.1,"Real channel mode muted a sustained note before pedal up");
  check(source->sendMidiCC({channel,64,0}),"Real channel mode sustain up rejected");
 }
 const auto released=measure("mode-release",512,64);
 std::cout<<"CHANNEL_MODE_RESPONSE controller="<<controller<<" value="<<value<<" channel="<<channel
          <<" pluginIndex="<<pluginIndex<<" outputBuses="<<source->outputBusInfo().size()
          <<" hostAccepted=1 heldRms="<<held<<" releasedRms="<<released<<'\n';
 check(released<=held*.01,"Real channel-mode command did not release plugin audio by 2.7 seconds");
 check(source->noteOnMidiChannel(2,440,1,channel),"Real All Notes Off retrigger rejected");const auto retrigger=measure("retrigger",96,32);check(retrigger>held*.1,"Real All Notes Off swallowed retrigger");
 source->noteOff(2);const auto ordinaryRelease=measure("note-off",512,64);check(ordinaryRelease<=retrigger*.01,"Real retrigger ordinary Note Off failed release");source->stopProcessing();
 std::cout<<"PASS real "<<mode<<" plugin="<<pathToUtf8(path)<<" isolated="<<isolated<<" preparationWaits="<<preparing<<" clock="<<pacer.name()<<" minimumGapNs="<<minimumGapNs<<" maximumLatenessNs="<<maximumLatenessNs<<" maximumRenderNs="<<maximumRenderNs<<" channel="<<channel<<" heldRms="<<held<<" releasedRms="<<released<<" retriggerRms="<<retrigger<<" ordinaryReleaseRms="<<ordinaryRelease<<"; paced device-free SDK audio, no hardware/GUI/performance certification\n";return 0;
}
#ifdef _WIN32
template<typename Render>
static std::array<double,2> persistentModeLevels(Render render,double *mean=nullptr) {
 constexpr unsigned frames=4096;
 std::array<double,2> real{},imaginary{};
 double sum=0;
 std::array<float,512> pcm{};
 for(unsigned at=0;at<frames;at+=256){
  render(pcm.data(),256);
  for(unsigned i=0;i<256;++i){
   if(mean)sum+=pcm[2*i];
   const double phase=(at+i)*2*std::numbers::pi*375/48000;
   for(unsigned tone=0;tone<2;++tone){
    real[tone]+=pcm[2*i]*std::cos(phase*(tone+1));
    imaginary[tone]+=pcm[2*i]*std::sin(phase*(tone+1));
   }
  }
 }
 if(mean)*mean=sum/frames;
 return {std::hypot(real[0],imaginary[0])*2/frames,std::hypot(real[1],imaginary[1])*2/frames};
}

static void persistentClapModes(const std::filesystem::path &module,const std::filesystem::path &worker,
                                bool verifyCrossSourceProject) {
 check(_putenv_s("CENTWEAVE_TEST_CLAP_PERSISTENT_MODES","1")==0,"Could not configure persistent mode fixture");
 struct RestoreEnvironment {
  ~RestoreEnvironment(){_putenv_s("CENTWEAVE_TEST_CLAP_PERSISTENT_MODES","");}
 } env;
 auto make=[&]{
  auto source=worker.empty()?makePlugin(module,48000,0,{}):makeRemotePlugin(worker,module,48000,0,{});
  source->setOfflineRender(true);return source;
 };
 // The direct SDK reference proves that the mode controls change the receiver's
 // later routing, rather than only releasing the notes active at the command.
 {
  auto source=make();
  std::array<float,512> pcm{};
  const auto render=[&](float *output,unsigned frames){
   source->render(output,frames);source->mainThreadTick();
   check(!source->takeProcessingError() && !source->takeRestartRequest(),"Persistent mode fixture processing failed");
  };
  auto settle=[&]{for(unsigned i=0;i<4;++i)render(pcm.data(),256);};
  check(source->sendMidiCC({2,125,0}) && source->noteOnMidiChannel(80,375,1,11),
        "Persistent Omni On dispatch failed");
  settle();
  check(persistentModeLevels(render)[0]>.01,"Omni On did not admit another channel");
  source->noteOff(80);
  check(source->sendMidiCC({2,124,0}) && source->noteOnMidiChannel(81,375,1,11),
        "Persistent Omni Off dispatch failed");
  settle();
  check(persistentModeLevels(render)[0]<1e-6,"Omni Off did not reject another channel");
  source->noteOff(81);source->stopProcessing();
 }
 Document d=demoDocument();
 d.bpm=120;d.masterGain=1;d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
 auto &channel=d.channels.front();channel.kind="clap";channel.asset=pathToUtf8(module);
 auto &clip=d.clips.front();clip.start=Beat{};clip.length=Beat(4);clip.channelId.clear();clip.sourceOffset=Beat{};clip.repeat=false;
 auto &pattern=d.patterns.front();pattern.notes.clear();pattern.midiControls.clear();
 auto addControl=[&](Beat at,unsigned cc,unsigned value){
  pattern.midiControls.push_back({newId(),at,channel.id,2,cc,value,false});
 };
 auto addNote=[&](Beat at,double hz,unsigned source,Beat duration=Beat(1)){
  Note note;note.id=newId();note.channelId=channel.id;note.start=at;note.duration=duration;
  note.midiChannel=source;note.pitch={PitchBinding::AbsoluteHz,hz};note.velocity=1;
  pattern.notes.push_back(std::move(note));
 };
 const auto levels=[&](const Document &project,unsigned start,unsigned measureAt,double *mean=nullptr){
  auto engine=std::make_unique<AudioEngine>();engine->setLoop(false);
  engine->prepare(project,module.parent_path(),48000,true,worker);
  if(start)engine->seek(start);
  std::array<float,512> pcm{};
  unsigned at=start;
  while(at<measureAt){
   const auto count=std::min(256u,measureAt-at);
   engine->process(pcm.data(),count);at+=count;
   check(!engine->takePluginProcessingError(),"Mode history failed before analysis window");
  }
  return persistentModeLevels([&](float *output,unsigned frames){
   engine->process(output,frames);
   check(!engine->takePluginProcessingError(),"Mode history failed during analysis window");
  },mean);
 };
 const auto roundTrip=[](const Document &project){
  const auto path=std::filesystem::temp_directory_path()/pathFromUtf8("centweave-mode-"+newId()+".cwv");
  struct RemoveProject {
   std::filesystem::path path;
   ~RemoveProject(){std::error_code ec;std::filesystem::remove(path,ec);}
  } remove{path};
  saveProject(project,path);
  auto reopened=loadProject(path);
  check(reopened==project,"Reopened project changed the original mode events");
  return reopened;
 };
 if(!verifyCrossSourceProject){
  addControl(Beat{},126,1);
  addControl(Beat(5,4),127,0);
  addNote(Beat(1,4),375,2);addNote(Beat(1,2),750,2);
  addNote(Beat(3,2),375,2);addNote(Beat(7,4),750,2);
  const auto mono=[](const auto &tone){return tone[0]<1e-6 && tone[1]>.01;};
  const auto poly=[](const auto &tone){return tone[0]>.01 && tone[1]>.01;};
  check(mono(levels(d,0,18000)) && poly(levels(d,0,48000)),"Sequential Mono/Poly notes differed from the receiver's mode");
  check(mono(levels(d,16800,18000)) && poly(levels(d,46800,48000)),"Seeking did not restore persistent Mono/Poly mode");
  clip.sourceOffset=Beat(1,2);
  check(mono(levels(d,0,6000)) && poly(levels(d,0,36000)),"Trimmed clip lost the preceding Mono/Poly mode");
  const auto reopened=roundTrip(d);
  check(mono(levels(reopened,4800,6000)) && poly(levels(reopened,34800,36000)),
        "Reopened clip did not restore Mono/Poly and subsequent voice allocation");
  std::cout<<"PASS CLAP persistent Mono/Poly linear, seek, crop and reopen isolated="<<!worker.empty()<<std::endl;

  pattern.notes.clear();pattern.midiControls.clear();clip.sourceOffset=Beat{};
 }
 addControl(Beat{},124,0);
 addControl(Beat(1,2),125,0);
 addControl(Beat(5,4),124,0);
 addNote(Beat(1,8),375,11,Beat(1,4));
 addNote(Beat(3,4),375,11,Beat(1,4));
 addNote(Beat(3,2),375,11,Beat(1,4));
 const auto other=levels(d,0,19000);
 std::cout<<"PERSISTENT_CLAP_CROSS_SOURCE isolated="<<!worker.empty()<<" level="<<other[0]<<std::endl;
 check(other[0]>.01,"Arrangement did not route the other channel through the Omni receiver");
 check(levels(d,0,4200)[0]<1e-6 && levels(d,0,37000)[0]<1e-6,
       "Arrangement admitted the other channel outside the Omni On interval");
 check(levels(d,17400,19000)[0]>.01,"Seeking did not restore the other channel's Omni receiver");
 clip.sourceOffset=Beat(5,8);
 check(levels(d,0,4000)[0]>.01,"Trimmed clip lost the preceding Omni On mode");
 const auto reopened=roundTrip(d);
 check(levels(reopened,2400,4000)[0]>.01 && levels(reopened,0,22000)[0]<1e-6,
       "Reopened clip did not restore both Omni modes");
 std::cout<<"PASS CLAP persistent Omni routing linear, seek, crop and reopen isolated="<<!worker.empty()<<std::endl;
 for(unsigned controller:{124u,127u}){
  auto settingOnly=d;
  settingOnly.clips.front().sourceOffset=Beat{};
  auto &controls=settingOnly.patterns.front().midiControls;
  controls.resize(1);controls.front().controller=controller;
  const auto settingsPlan=compilePlayback(settingOnly,48000);
  constexpr auto channels=(1u<<2)|(1u<<11);
  check(std::any_of(settingsPlan.pluginProgramReceivers.begin(),settingsPlan.pluginProgramReceivers.end(),
          [](const auto &receiver){return receiver.modeChannels==channels;}),
        "CLAP setting-only mode was separated from the other MIDI source channel");
 }
 // The two onsets and the mode change share a sample but were captured
 // in sequence. The first onset is rejected while Omni is still off.
 auto captured=d;
 captured.clips.front().sourceOffset=Beat{};
 auto &take=captured.patterns.front();
 take.notes.clear();
 take.midiControls.resize(2);
 take.midiCaptureId=newId();
 auto &enable=take.midiControls.back();
 enable.order=2;
 enable.orderAt=enable.at;
 for(unsigned index=0;index<2;++index){
  auto &note=take.notes.emplace_back();
  note.id=newId();note.channelId=channel.id;note.start=enable.at;note.duration=Beat(1);
  note.midiChannel=11;note.pitch={PitchBinding::AbsoluteHz,index?750.:375.};note.velocity=1;
  note.midiOrder=index?3:1;note.midiOrderAt=note.start;note.midiCaptureId=take.midiCaptureId;
 }
 const auto capturedLevels=levels(roundTrip(captured),0,15000);
 check(capturedLevels[0]<1e-6 && capturedLevels[1]>.01,
       "Captured Omni did not keep the cross-channel Note On order");
 const auto seekLevels=levels(captured,14400,15000);
 check(seekLevels[0]<1e-6 && seekLevels[1]>.01,
       "Captured Omni lost cross-channel order when seeking");
 captured.clips.front().sourceOffset=Beat(3,4);
 const auto cropLevels=levels(captured,0,9000);
 check(cropLevels[0]<1e-6 && cropLevels[1]>.01,
       "Captured Omni lost cross-channel order when trimming");
 std::cout<<"PASS CLAP captured cross-channel mode and Note On order isolated="<<!worker.empty()<<std::endl;

 Document unrelated=d;
 unrelated.clips.front().sourceOffset=Beat{};
 auto companion=unrelated.channels.front();
 companion.id=newId();unrelated.channels.push_back(std::move(companion));
 auto &sysex=unrelated.patterns.front().midiSysEx.emplace_back();
 sysex.id=newId();sysex.at=Beat(1,16);sysex.channelId=unrelated.channels[1].id;
 sysex.bytes={0xf0,0x7d,9,4,0xf7};
 const auto crossProject=levels(unrelated,0,19000);
 std::cout<<"PERSISTENT_CLAP_UNRELATED_SYSEX isolated="<<!worker.empty()<<" level="<<crossProject[0]<<std::endl;

 auto routing=compilePlayback(d,48000);
 const auto otherChannelScopes=[&]{
  return std::count_if(routing.pluginDispatch.begin(),routing.pluginDispatch.end(),[&](const auto &step){
   if(!step.midi || step.sysEx)return false;
   const auto &event=routing.midiEvents[step.index];
   return (event.kind==1 || event.kind==2) && event.address.channel==11;
  });
 };
 const auto before=otherChannelScopes();
 compilePluginProgramDispatch(routing);
 const auto after=otherChannelScopes();
 std::cout<<"PERSISTENT_CLAP_REBUILT_DISPATCH isolated="<<!worker.empty()
          <<" before="<<before<<" after="<<after<<std::endl;
 check(crossProject[0]>.01,"SysEx on another instrument disabled Omni routing");
 check(before==2 && after==before,"Rebuilding dispatch dropped shared receiver MIDI channel boundaries");

 captured.clips.front().sourceOffset=Beat{};
 auto &sharedSysEx=take.midiSysEx.emplace_back();
 sharedSysEx.id=newId();sharedSysEx.channelId=channel.id;sharedSysEx.bytes=sysex.bytes;
 sharedSysEx.at=enable.at;sharedSysEx.orderAt=sharedSysEx.at;sharedSysEx.order=2;
 enable.order=3;take.notes[1].midiOrder=4;
 const auto mixed=roundTrip(captured);
 const auto opaque=compilePlayback(mixed,48000);
 constexpr auto sharedChannels=(1u<<2)|(1u<<11);
 check(opaque.pluginProgramReceivers.size()==1 && opaque.pluginProgramReceivers.front().modeChannels==sharedChannels,
       "SysEx and Omni must share one receiver in the same clip");
 const auto verifyMixed=[&](const Document &project,unsigned start,unsigned at,double first=0.,double second=.02){
  double mean=0;
  const auto tones=levels(project,start,at,&mean);
  constexpr double oneMessage=((125*33*33+9*33+4)&16383)*.05/16384;
  check(std::abs(tones[0]-first*Note::velocityPlaybackGain)<1e-6 && std::abs(tones[1]-second*Note::velocityPlaybackGain)<1e-6,
        "Mixed SysEx changed the anchored Omni, input controls, or Note On sequence");
  check(std::abs(mean-oneMessage*Note::velocityPlaybackGain)<1e-6,"SysEx was lost or delivered to more than one receiver");
 };
 verifyMixed(mixed,0,15000);
 verifyMixed(mixed,14400,15000);
 captured.clips.front().sourceOffset=Beat(3,4);
 verifyMixed(captured,0,9000);
 std::cout<<"PASS CLAP shared same-clip SysEx, capture order, and Omni isolated="<<!worker.empty()<<std::endl;

 auto initial=mixed;
 auto &initialTake=initial.patterns.front();
 PluginInputContinuation prefix{channel.pluginState,{MidiCCMessage{11,7,96}}};
 initialTake.pluginInputStates={savePluginInputState(channel,prefix)};
 const auto initialized=roundTrip(initial);
 constexpr double volume=.02*96/127.;
 verifyMixed(initialized,0,15000,0,volume);
 verifyMixed(initialized,14400,15000,0,volume);
 initial.clips.front().sourceOffset=Beat(3,4);
 verifyMixed(initial,0,9000,0,volume);
 // A mode from before the take can act even when its source channel has
 // no events of its own in the take.
 initial.clips.front().sourceOffset=Beat{};
 initialTake.midiControls.clear();
 initialTake.notes.front().midiChannel=12;
 prefix.controls.emplace_back(MidiCCMessage{2,125,0});
 initialTake.pluginInputStates.front()=savePluginInputState(channel,prefix);
 const auto prefixOnly=roundTrip(initial);
 const auto prefixPlan=compilePlayback(prefixOnly,48000);
 constexpr auto prefixChannels=(1u<<11)|(1u<<12);
 check(prefixPlan.pluginProgramReceivers.size()==1 &&
       prefixPlan.pluginProgramReceivers.front().modeChannels==prefixChannels,
       "A mode set on a prefix-only channel did not share the recorded receiver");
 verifyMixed(prefixOnly,0,15000,.02,volume);
 verifyMixed(prefixOnly,14400,15000,.02,volume);
 auto withTimedProgram=prefixOnly;
 auto &program=withTimedProgram.patterns.front().midiControls.emplace_back();
 program.id=newId();program.channelId=channel.id;program.midiChannel=11;
 program.kind=MidiControlKind::ProgramChange;program.controller=127;program.at=Beat(7,8);
 const auto timedProgram=roundTrip(withTimedProgram);
 const auto programPlan=compilePlayback(timedProgram,48000);
 check(programPlan.pluginProgramReceivers.size()==1 && programPlan.pluginProgramReceivers.front().modePrograms,
       "Timed Program split the shared receiver or went to a different instance");
 verifyMixed(timedProgram,0,15000,.02,volume);
 verifyMixed(timedProgram,0,23500,.02,volume*3);
 verifyMixed(timedProgram,22700,23500,.02,volume*3);
 withTimedProgram.clips.front().sourceOffset=Beat(1);
 verifyMixed(withTimedProgram,0,1500,.02,volume*3);
 initial.clips.front().sourceOffset=Beat(3,4);
 verifyMixed(initial,0,9000,.02,volume);
 prefix.controls.back()=MidiCCMessage{2,124,0};
 initialTake.pluginInputStates.front()=savePluginInputState(channel,prefix);
 verifyMixed(initial,0,9000,0,0);
 initial.clips.front().sourceOffset=Beat{};
 prefix.controls.back()=MidiCCMessage{2,125,0};
 prefix.controls.emplace_back(MidiProgramMessage{12,64});
 prefix.controls.emplace_back(MidiProgramMessage{11,127});
 initialTake.pluginInputStates.front()=savePluginInputState(channel,prefix);
 const auto recordedPrograms=roundTrip(initial);
 const auto withProgram=compilePlayback(recordedPrograms,48000);
 check(withProgram.pluginProgramReceivers.size()==1 &&
       withProgram.pluginProgramReceivers.front().modeChannels==prefixChannels,
       "Recorded Programs divided the shared channel mode");
 const auto actualPreparation=compilePluginProgramPreparation(withProgram,0,channel,module.parent_path(),48000);
 auto expectedPreparation=actualPreparation;
 expectedPreparation.controls=prefix.controls;
 check(actualPreparation.samePresetInput(expectedPreparation),
       "Shared receiver did not restore the ordered initial Program and CC log");
 constexpr double firstProgram=.02*(1+2*64./127);
 verifyMixed(recordedPrograms,0,15000,firstProgram,volume*3);
 verifyMixed(recordedPrograms,14400,15000,firstProgram,volume*3);
 auto changedProgram=recordedPrograms;
 auto &laterProgram=changedProgram.patterns.front().midiControls.emplace_back();
 laterProgram=program;laterProgram.id=newId();laterProgram.controller=0;
 const auto recordedAndTimed=roundTrip(changedProgram);
 verifyMixed(recordedAndTimed,0,15000,firstProgram,volume*3);
 verifyMixed(recordedAndTimed,22700,23500,firstProgram,volume);
 initial.clips.front().sourceOffset=Beat(3,4);
 verifyMixed(initial,0,9000,firstProgram,volume*3);

 // Without a shared mode, preserve each channel's private Program root.
 initial.clips.front().sourceOffset=Beat{};
 prefix.controls.erase(prefix.controls.begin()+1);
 initialTake.pluginInputStates.front()=savePluginInputState(channel,prefix);
 const auto separate=compilePlayback(initial,48000);
 check(separate.pluginProgramReceivers.size()==2 &&
       std::none_of(separate.pluginProgramReceivers.begin(),separate.pluginProgramReceivers.end(),
                    [](const auto &receiver){return receiver.modeChannels!=0;}),
       "Ordinary playback merged independent recorded Program receivers");
 std::cout<<"PASS CLAP recorded control and multi-channel Program prefix isolated="
          <<!worker.empty()<<std::endl;

}

enum class FluidClapProbe {Modes,TimedProgram,RecordedProgram};
static void fluidSynthClapModes(const std::filesystem::path &module,const std::filesystem::path &host,
                                const std::filesystem::path &output,FluidClapProbe probe){
 const bool programOnly=probe!=FluidClapProbe::Modes;
 const bool recordedProgram=probe==FluidClapProbe::RecordedProgram;
 // The upstream release creates its synth at the default 44.1 kHz
 // before applying the requested CLAP rate to the settings object.
 constexpr unsigned rate=44100,measurement=rate*7/8,block=256;
 constexpr unsigned modeStep=rate/32,firstNote=rate/4,secondNote=rate/2,crop=rate*3/16;
 constexpr double a4=440,e5=659.2551138257398;
 std::filesystem::create_directories(output);
 const auto make=[&](const std::filesystem::path &worker,const std::string &state={}){
  auto plugin=worker.empty()?makePlugin(module,rate,0,state):makeRemotePlugin(worker,module,rate,0,state);
  plugin->setOfflineRender(true);
  check(plugin->midiCCCapabilities().supports(0,124) && plugin->midiCCCapabilities().supports(0,127),
        "FluidSynth did not expose MIDI channel modes");
  return plugin;
 };
 auto seed=make({});
 seed->setParameter(1,0); // Reverb off.
 seed->setParameter(6,0); // Chorus off.
 std::array<float,block*2> settle{};
 seed->render(settle.data(),block);
 const auto state=capturePluginState(*seed);
 seed.reset();
 const auto levels=[](auto &&render){
  constexpr unsigned frames=4096;
  std::array<double,2> re{},im{};
  std::array<float,block*2> audio{};
  for(unsigned at=0;at<frames;at+=block){
   render(audio.data(),block);
   for(unsigned i=0;i<block;++i){
    const auto n=at+i;
    const double value=(audio[2*i]+audio[2*i+1])*.5*(.5-.5*std::cos(2*std::numbers::pi*n/(frames-1)));
    const std::array frequencies{a4,e5};
    for(unsigned pitch=0;pitch<frequencies.size();++pitch){
     const auto angle=2*std::numbers::pi*frequencies[pitch]*n/rate;
     re[pitch]+=value*std::cos(angle);
     im[pitch]+=value*std::sin(angle);
    }
   }
  }
  return std::array{4*std::hypot(re[0],im[0])/frames,4*std::hypot(re[1],im[1])/frames};
 };
 for(bool isolated:{false,true}){
  const auto worker=isolated?host:std::filesystem::path{};
  std::array<std::array<double,2>,4> actual{};
  std::array<std::array<double,2>,2> programs{};
  const unsigned firstMode=programOnly?6:0,lastMode=programOnly?8:6;
  for(unsigned mode=firstMode;mode<lastMode;++mode){
   const bool captured=mode==4,initialMode=mode==5;
   const bool omniTest=mode<2 || mode>=4;
   const unsigned controller=mode<4?124+mode:125;
   const unsigned aChannel=omniTest?11:0;
   const unsigned eChannel=initialMode || programOnly?12:captured?aChannel:0;
   const unsigned prime=controller==127?126:125;
   auto instrument=make(worker,state);
   const auto render=[&](float *data,unsigned frames){
    instrument->render(data,frames);
    instrument->mainThreadTick();
    check(!instrument->takeProcessingError() && !instrument->takeRestartRequest(),
          "Real FluidSynth direct MIDI processing failed");
   };
   const auto run=[&](unsigned count){
    while(count){const auto n=std::min(block,count);render(settle.data(),n);count-=n;}
   };
   check(instrument->sendMidiCC({0,124,0}),"FluidSynth reset to Omni Off failed");
   run(modeStep);
   if(!omniTest){
    check(instrument->sendMidiCC({0,prime,0}),"FluidSynth initial Mono/Poly mode failed");
    run(modeStep);
   }
   if(captured){
    run(secondNote-modeStep);
    check(instrument->noteOnMidiChannel(1,a4,1,aChannel) && instrument->sendMidiCC({0,controller,0}),
          "FluidSynth capture reference did not queue the first note and mode in order");
   }else{
    check(instrument->sendMidiCC({0,controller,0}),"FluidSynth mode command failed");
    if(recordedProgram){
     const std::array selections{MidiProgramMessage{aChannel,0},MidiProgramMessage{eChannel,mode-firstMode}};
     check(instrument->sendMidiProgramBatch(selections),"FluidSynth refused the recorded Programs");
    }
    run(firstNote-(omniTest?modeStep:2*modeStep));
    check(instrument->noteOnMidiChannel(1,a4,1,aChannel),"FluidSynth first MIDI note was rejected");
    run(secondNote-firstNote);
   }
   if(programOnly && !recordedProgram){
    const MidiProgramMessage program{eChannel,mode-firstMode};
    check(instrument->sendMidiProgramBatch({&program,1}),"FluidSynth rejected the timed Program");
   }
   check(instrument->noteOnMidiChannel(2,e5,1,eChannel),"FluidSynth second MIDI note was rejected");
   const auto latency=instrument->latencyFrames();
   run(measurement-secondNote+latency);
   const auto direct=levels(render);
   instrument.reset();

   Document d;
   d.bpm=120;
   d.masterGain=1;
   auto &channel=d.channels.front();
   channel.kind="clap";
   channel.asset=pathToUtf8(module);
   channel.pluginState=state;
   auto &clip=d.clips.front();
   clip.length=Beat(4);
   auto &pattern=d.patterns.front();
   const auto addControl=[&](Beat at,unsigned cc){
    pattern.midiControls.push_back({newId(),at,channel.id,0,cc,0,false});
   };
   const auto addNote=[&](Beat at,double hz,unsigned source){
    Note note;
    note.id=newId();note.channelId=channel.id;note.start=at;note.duration=Beat(2);
    note.midiChannel=source;note.pitch={PitchBinding::AbsoluteHz,hz};note.velocity=1;
    pattern.notes.push_back(std::move(note));
   };
   if(initialMode || recordedProgram){
    PluginInputContinuation prefix{state,{MidiCCMessage{0,124,0},MidiCCMessage{0,125,0}}};
    if(recordedProgram){
     prefix.controls.emplace_back(MidiProgramMessage{aChannel,0});
     prefix.controls.emplace_back(MidiProgramMessage{eChannel,mode-firstMode});
    }
    pattern.pluginInputStates={savePluginInputState(channel,prefix)};
   }else{
    addControl(Beat{},124);
    if(!omniTest)addControl(Beat(1,16),prime);
    addControl(captured?Beat(1):omniTest?Beat(1,16):Beat(1,8),controller);
   }
   addNote(captured?Beat(1):Beat(1,2),a4,aChannel);
   addNote(Beat(1),e5,eChannel);
   if(captured){
    pattern.midiCaptureId=newId();
    auto &control=pattern.midiControls.back();
    control.order=2;control.orderAt=control.at;
    for(unsigned index=0;index<pattern.notes.size();++index){
     auto &note=pattern.notes[index];
     note.midiOrder=index?3:1;note.midiOrderAt=note.start;note.midiCaptureId=pattern.midiCaptureId;
    }
   }
   if(programOnly && !recordedProgram){
    auto &program=pattern.midiControls.emplace_back();
    program.id=newId();program.channelId=channel.id;program.midiChannel=eChannel;
    program.kind=MidiControlKind::ProgramChange;program.controller=mode-firstMode;
    program.at=Beat(1);program.orderAt=program.at;program.order=1;
    pattern.midiCaptureId=newId();
    auto &second=pattern.notes.back();
    second.midiCaptureId=pattern.midiCaptureId;second.midiOrderAt=second.start;second.midiOrder=2;
   }
   const auto scenario=programOnly?(recordedProgram?"recorded-program-":"program-")+std::to_string(mode-firstMode):
       std::to_string(controller)+(initialMode?"-prefix":captured?"-capture":"");
   const auto project=output/pathFromUtf8("fluidsynth-mode-"+std::to_string(isolated)+"-"+scenario+".cwv");
   saveProject(d,project);
   const auto reopened=loadProject(project);
   check(reopened==d,"FluidSynth project round trip changed MIDI modes");
   auto measure=[&](const Document &document,unsigned start,unsigned at){
    auto engine=std::make_unique<AudioEngine>();
    engine->setLoop(false);
    engine->prepare(document,output,rate,true,worker);
    if(start)engine->seek(start);
    const auto renderProject=[&](float *data,unsigned frames){
     engine->process(data,frames);
     check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequests(),
           "FluidSynth project MIDI processing failed");
    };
    auto to=at+engine->latencyFrames();
    while(start<to){const auto n=std::min(block,to-start);renderProject(settle.data(),n);start+=n;}
    return levels(renderProject);
   };
   const auto arranged=measure(reopened,0,measurement);
   std::cout<<"FLUID_CLAP_MODE isolated="<<isolated<<" cc="<<controller<<" captured="<<captured
            <<" prefix="<<initialMode<<" scenario="<<scenario<<" rawA="<<direct[0]<<" rawE="<<direct[1]
            <<" projectA="<<arranged[0]<<" projectE="<<arranged[1]<<std::endl;
   const auto consistent=[&](const auto &expected,const auto &measured){
    for(unsigned pitch=0;pitch<2;++pitch)
     check(std::abs(measured[pitch]-expected[pitch])<std::max(1e-6,expected[pitch]*.06),
           "FluidSynth project mode disagreed with the raw MIDI reference");
   };
   consistent(direct,arranged);
   const auto trimAt=captured || programOnly?rate*3/4:crop;
   consistent(arranged,measure(reopened,trimAt,measurement));
   d.clips.front().sourceOffset=captured || programOnly?Beat(3,2):Beat(3,8);
   consistent(arranged,measure(d,0,measurement-trimAt));
   if(programOnly)programs[mode-firstMode]=arranged;
   else if(captured)check(arranged[1]>1e-4 && arranged[0]<arranged[1]*.01,
                     "Captured Omni did not suppress the note that preceded the mode change");
   else if(initialMode)check(arranged[0]>1e-4 && arranged[1]>1e-4,
                             "Recorded Omni prefix did not admit both other channels");
   else actual[mode]=arranged;
  }
  if(programOnly){
   check(programs[0][0]>1e-4 && std::abs(programs[1][0]-programs[0][0])<programs[0][0]*.01 &&
         programs[0][1]>1e-4 && programs[1][1]>programs[0][1]*.2 && programs[1][1]<programs[0][1]*.8,
         "A timed Program must change the next note without changing the other channel's held note");
   std::cout<<"PASS real FluidSynth CLAP shared Program isolated="<<isolated<<" recorded="<<recordedProgram
            <<" (raw dispatch, audible preset contrast, reopen, seek, crop)"<<std::endl;
   continue;
  }
  check(actual[1][0]>1e-4 && actual[0][0]<actual[1][0]*.01,
        "FluidSynth Omni did not change whether the other channel can sound");
  check(actual[3][0]>1e-4 && actual[3][1]>1e-4 &&
        actual[2][0]<actual[3][0]*.1 && actual[2][1]>actual[3][1]*.1,
        "FluidSynth Mono/Poly did not change the subsequent voice count");
  std::cout<<"PASS real FluidSynth CLAP persistent channel modes isolated="<<isolated
           <<" (raw dispatch, reopen, seek, crop)"<<std::endl;
 }
}
#endif
int main(int argc,char **argv){try{
#ifdef _WIN32
 if(argc==5){
  const std::string_view mode=argv[3];
  if(mode=="--fluidsynth-persistent" || mode=="--fluidsynth-program-mode" || mode=="--fluidsynth-program-prefix"){
   const auto probe=mode=="--fluidsynth-program-prefix"?FluidClapProbe::RecordedProgram:
      mode=="--fluidsynth-program-mode"?FluidClapProbe::TimedProgram:FluidClapProbe::Modes;
   fluidSynthClapModes(std::filesystem::absolute(pathFromUtf8(argv[2])),
                       std::filesystem::absolute(pathFromUtf8(argv[1])),pathFromUtf8(argv[4]),probe);
   return 0;
  }
 }
#endif
 if(argc>=4 && std::string_view(argv[3])=="--real"){
  bool isolated=false,preparing=false,coarse=false,sustain=false,twoChannels=false;
  unsigned controller=123,pluginIndex=0,devicePeriod=0;
  for(int i=4;i<argc;++i){
   const std::string_view flag=argv[i];
   if(flag=="isolated")isolated=true;
   else if(flag=="--preparing")preparing=true;
   else if(flag=="--coarse-clock")coarse=true;
   else if(flag=="--sustain")sustain=true;
   else if(flag=="--two-channels")twoChannels=true;
   else if(flag=="--controller" && i+1<argc){
    const std::string_view number=argv[++i];
    const auto parsed=std::from_chars(number.data(),number.data()+number.size(),controller);
    check(parsed.ec==std::errc{} && parsed.ptr==number.data()+number.size() && controller>=122 && controller<=127,
        "Expected channel-mode controller 122 through 127");
   }else if(flag=="--plugin-index" && i+1<argc){
    const std::string_view number=argv[++i];
    const auto parsed=std::from_chars(number.data(),number.data()+number.size(),pluginIndex);
    check(parsed.ec==std::errc{} && parsed.ptr==number.data()+number.size() &&
        pluginIndex<=unsigned(std::numeric_limits<int>::max()),"Invalid plugin index");
   }else if(flag=="--device-period" && i+1<argc){
    const std::string_view number=argv[++i];
    const auto parsed=std::from_chars(number.data(),number.data()+number.size(),devicePeriod);
    check(parsed.ec==std::errc{} && parsed.ptr==number.data()+number.size() && devicePeriod>0,
          "Expected a positive 48 kHz device period in frames");
   }else throw std::runtime_error("Expected isolated, --preparing, --coarse-clock, --sustain, --two-channels, --controller, --plugin-index or --device-period");
  }
  check(!devicePeriod || isolated,"--device-period requires isolated mode");
  check(!sustain || controller>=123,"--sustain requires a mode command that releases notes");
  check(!twoChannels || (!sustain && controller>=123),"--two-channels requires a release mode without --sustain");
  return realChannelModeRelease(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),isolated,preparing,coarse,sustain,twoChannels,controller,pluginIndex,devicePeriod);
 }
#ifdef _WIN32
 if(argc>=4 && std::string_view(argv[3])=="--persistent-cross-source"){
  persistentClapModes(std::filesystem::absolute(pathFromUtf8(argv[2])),
      argc==5?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{},true);
  return 0;
 }
#endif
 check(argc==3 || argc==4,"host plugin [isolated] required");const auto path=std::filesystem::absolute(pathFromUtf8(argv[2]));
 auto create=[&]{auto result=argc==4?makeRemotePlugin(std::filesystem::absolute(pathFromUtf8(argv[1])),path,48000,0,{}):makePlugin(path,48000,0,{});result->setOfflineRender(true);return result;};
 auto source=create();const bool mapped=bool(source->midiParameterMap());
 // 4800 measured samples contain exactly 22 cycles of the independent 220 Hz
 // voice; a nonintegral window would compare oscillator phases, not release.
 auto rms=[&]{std::array<float,480> out{};double sum=0;for(unsigned block=0;block<24;++block){source->render(out.data(),240);source->mainThreadTick();check(!source->takeProcessingError() && !source->takeRestartRequest(),"Channel-mode processor failed");if(block>=4)for(float f:out)sum+=double(f)*f;}return std::sqrt(sum/9600);};
 check(source->sendMidiCC({11,7,127}) && source->sendMidiCC({2,7,127}) && source->noteOnMidiChannel(11,220,1,11),"Mode reference setup failed");const auto other=rms();check(other>1e-8,"Reference silent");
 for(unsigned cc:{123u,124u,125u,126u,127u}){
  const auto id=std::uint64_t(100+cc);check(source->noteOnMidiChannel(id,431,1,2),"Mode Note On failed");rms();
  if(mapped){
   source->setMidiControlPreparation(true);check(source->controlChange({UINT64_MAX,2},cc,cc==126?1:0) && source->isNoteHeld(id),"Mode dry preparation released voices");
   if(cc>=124 && cc!=126){const auto before=source->midiControlState({UINT64_MAX,2});
    check(!source->controlChange({UINT64_MAX,2},cc,1) && source->takeProcessingError() && source->isNoteHeld(id) && source->midiControlState({UINT64_MAX,2})==before,
          "Malformed dry mode changed voice ownership or controller state");}
   source->setMidiControlPreparation(false);rms();
  }
  const std::array<MidiCCMessage,2> invalid{{{2,cc,cc==126?1u:0u},{2,128,0}}};check(!source->sendMidiCCBatch(invalid) && source->isNoteHeld(id),"Rejected mode batch changed ownership");
  if(cc>=124 && cc!=126){
   const std::array<MidiCCMessage,2> malformed{{{2,7,0},{2,cc,1}}};
   check(malformed[1].valid() && !malformed[1].validForPlayback() && !source->sendMidiCCBatch(malformed) && source->isNoteHeld(id) && source->isNoteHeld(11),
         "Malformed mode data released a key or was accepted");
   // SDK fixtures have different note/CC gains. Compare equal DSP histories
   // directly instead of inferring a contribution from another source's RMS.
   auto actual=create(),reference=create();std::array<float,512> a{},b{};
   for(auto *receiver:{actual.get(),reference.get()}){
    check(receiver->sendMidiCC({2,7,127}) && receiver->sendMidiCC({11,7,127}) && receiver->noteOnMidiChannel(1,431,1,2) && receiver->noteOnMidiChannel(2,220,1,11),"Malformed batch reference setup failed");}
   for(unsigned block=0;block<16;++block){actual->render(a.data(),256);reference->render(b.data(),256);actual->mainThreadTick();reference->mainThreadTick();}
   check(!actual->sendMidiCCBatch(malformed) && actual->logicalVoices()==reference->logicalVoices(),"Malformed batch mutated its independent reference state");
   double difference=0,energy=0;
   for(unsigned block=0;block<8;++block){actual->render(a.data(),256);reference->render(b.data(),256);actual->mainThreadTick();reference->mainThreadTick();
    for(unsigned i=0;i<a.size();++i){difference=std::max(difference,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}}
   check(difference<1e-7 && energy>1e-8 && !actual->takeProcessingError() && !reference->takeProcessingError(),"Malformed mode batch partially changed audio");
   actual->stopProcessing();reference->stopProcessing();
  }
  check(source->sendMidiCC({2,cc,cc==126?1u:0u}),"Supported channel mode rejected");check(source->logicalVoices()==1 && !source->isNoteHeld(id) && source->isNoteHeld(11),"Mode left held or cleared unrelated note");source->noteOff(id);
  const auto released=rms();check(std::abs(released-other)<1e-7,"Mode failed to release or changed independent source");
  check(source->noteOnMidiChannel(id+1000,564.707394928,1,2),"Mode retrigger rejected");rms();source->noteOff(id+1000);rms();
 }
 for(unsigned cc:{123u,124u}){
  const auto id=std::uint64_t(999+cc);check(source->noteOnMidiChannel(id,431,1,2),"Queued mode setup failed");
  if(mapped){check(!source->sendMidiCC({2,cc,0}) && source->isNoteHeld(id),"Unordered VST3 mode did not reject atomically");rms();check(source->sendMidiCC({2,cc,0}),"Separated mapped mode failed");}
  else check(source->sendMidiCC({2,cc,0}),"Ordered CLAP mode after Note On failed");
  check(!source->isNoteHeld(id) && source->isNoteHeld(11),"Queued mode ownership incorrect");check(std::abs(rms()-other)<1e-7,"Queued mode resurrected note");
 }
 if(!mapped)for(unsigned cc:{123u,124u,125u,126u,127u}){
  // Native CLAP keeps the queued attack before the mode release, and the
  // processor must sustain that released voice until the pedal comes up.
  check(source->sendMidiCC({2,64,127}) && source->noteOnMidiChannel(2000+cc,431,1,2) && source->sendMidiCC({2,cc,cc==126?1u:0u}),"Pedal/mode ordered setup failed");
  check(!source->isNoteHeld(2000+cc) && source->isNoteHeld(11) && rms()>other*1.1,"Mode hard-muted a pedal-held queued attack");
  check(source->sendMidiCC({2,64,0}) && std::abs(rms()-other)<1e-7,"Pedal release after mode failed");
 }
 if(!mapped){
  check(source->noteOnMidiChannel(2500,431,1,2) && source->sendMidiCC({2,66,127}) && source->sendMidiCC({2,123,0}),"Sostenuto All Notes Off setup rejected");
  check(!source->isNoteHeld(2500) && source->isNoteHeld(11) && rms()>other*1.1,"All Notes Off hard-muted a sostenuto-held attack");
  check(source->sendMidiCC({2,66,0}) && std::abs(rms()-other)<1e-7,"Sostenuto release after All Notes Off failed");
 }
 if(mapped){
  mappedModePosition(path,argc==4?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{});
  const MidiCCMessage hardStop{2,120,0},omniOff{2,124,0};
  check(source->noteOnMidiChannel(5000,431,1,2),"Batch boundary note rejected");
  const std::array oneBatch{hardStop,omniOff};
  const std::array reversed{omniOff,hardStop};
  check(!source->sendMidiCCBatch(reversed) && source->takeMidiControlOrderRejection() && source->isNoteHeld(5000),
        "Mode before hard stop did not reject atomically");
  check(source->sendMidiCCBatch(oneBatch) && !source->takeMidiControlOrderRejection() && !source->isNoteHeld(5000),
        "Leading hard stop did not remove the ordering conflict for the complete batch");
  check(source->noteOnMidiChannel(5001,431,1,2) && rms()>other,"Mode swallowed the note queued after the complete batch");
  source->noteOff(5001);check(std::abs(rms()-other)<1e-7,"Separate batches changed independent audio");
  check(source->noteOnMidiChannel(5002,431,1,2) && source->noteOnMidiChannel(5003,440,1,11),
        "Mixed-channel hard-stop setup failed");
  check(!source->sendMidiCCBatch(oneBatch) && source->takeMidiControlOrderRejection() &&
        source->isNoteHeld(5002) && source->isNoteHeld(5003),
        "Batch hard stop committed before rejecting uncovered pending events");
  check(source->sendMidiCC(hardStop),"Separate hard stop rejected");
  check(!source->sendMidiCC(omniOff) && source->takeMidiControlOrderRejection() && source->isNoteHeld(5003),
        "Hard stop incorrectly discarded pending events on another channel");
  rms();source->noteOff(5003);
  // The action fixture also mutes its channel 2 baseline on CC120. Restore
  // that baseline with an ordinary retrigger before comparing channel 11.
  check(source->noteOnMidiChannel(5004,431,1,2),"Mixed-channel reference retrigger failed");
  rms();source->noteOff(5004);
  check(source->isNoteHeld(11) && std::abs(rms()-other)<1e-7,"Mixed-channel mode rejection changed independent audio");
  check(!source->supportsLivePitch(),"Mapped mode fixture unexpectedly exposes note tuning");
  for(unsigned cc:{124u,125u,126u,127u}){
   const auto id=std::uint64_t(4000+cc);
   check(source->noteOnMidiChannel(id,431,1,2),"Ignored pitch/mode note rejected");
   check(rms()>other,"Ignored pitch/mode note was silent");
   source->setPitch(id,450);
   check(source->sendMidiCC({2,cc,cc==126?1u:0u}) && !source->takeMidiControlOrderRejection() &&
         !source->isNoteHeld(id) && source->isNoteHeld(11),"Unsupported pitch blocked a same-frame mode command");
   check(std::abs(rms()-other)<1e-7,"Mode after unsupported pitch changed unrelated audio or left the target sounding");
  }
  check(source->noteOnMidiChannel(2900,431,1,2),"Repeated mode release setup failed");rms();
  check(source->sendMidiCC({2,124,0}) && source->sendMidiCC({2,127,0}) &&
        !source->isNoteHeld(2900) && source->isNoteHeld(11),"A queued mode release blocked a second mode command");
  check(std::abs(rms()-other)<1e-7,"A second mode command lost the queued release or changed an unrelated channel");
  check(source->noteOnMidiChannel(3000,431,1,2),"Live All Notes Off setup failed");rms();
  check(source->controlChange({UINT64_MAX,2},123,0) && !source->isNoteHeld(3000) && source->isNoteHeld(11),"Mapped live All Notes Off left stale ownership");
  check(std::abs(rms()-other)<1e-7,"Mapped live All Notes Off failed audio release");
  const auto state=source->midiControlState({UINT64_MAX,2});check(state.size()==1053 && (state[1037+123/8]&(1u<<(123%8))),"Live All Notes Off lost control snapshot registration");
 }
 if(argc==3){
  check(source->noteOnMidiChannel(4000,440,1,2),"Full Note Off queue target failed");const auto held=rms();
  if(mapped)for(unsigned i=0;i<512;++i){const auto id=std::uint64_t(10000+i);check(source->noteOnMidiChannel(id,431,.2,2),"Could not fill native VST3 note queue");source->noteOff(id);check(!source->isNoteHeld(id),"Queued temporary VST3 Note Off failed");}
  else{
   for(unsigned i=0;i<1023;++i)check(source->sendMidiCC({2,7,127}),"Could not fill native CLAP note queue");
   check(!source->sendMidiCC({2,124,0}) && source->isNoteHeld(4000) && source->isNoteHeld(11) &&
         !source->takeProcessingError(),"CLAP mode accepted only part of the release and controller pair");
   check(source->sendMidiCC({2,7,127}),"Rejected CLAP mode consumed the final event slot");
  }
  source->noteOff(4000);check(source->isNoteHeld(4000) && source->isNoteHeld(11),"Full queue forgot an undelivered Note Off");check(source->takeProcessingError(),"Undelivered Note Off was not reported");
  check(std::abs(rms()-held)<1e-7,"Full queue changed the still-held target");source->noteOff(4000);check(!source->isNoteHeld(4000) && std::abs(rms()-other)<1e-7,"Drained Note Off retry did not release the target");
  std::cout<<"PASS native "<<(mapped?"VST3":"CLAP")<<" full-event-queue release: ownership retained, error reported, audible held target and retry release\n";
 }
 source->silence();source->stopProcessing();
 if(!mapped)for(bool privateSource:{false,true}){
  source=create();
  check(source->configureProjectMidiSource(2,privateSource),"CLAP source binding rejected");
  if(privateSource)check(!source->noteOnMidiChannel(1,440,1,11) && !source->logicalVoices(),"Private CLAP source queued a foreign Note On");
  check(source->sendMidiCC({2,7,127}) && source->sendMidiCC({0,7,127}) &&
        source->noteOn(1,440,1) && source->noteOnMidiChannel(2,220,1,2),"CLAP source-binding notes rejected");
  const auto held=rms();check(held>1e-6,"CLAP source-binding notes were silent");
  if(privateSource)check(source->sendMidiCC({0,124,0}) && source->logicalVoices()==2 && std::abs(rms()-held)<1e-7,
                         "Foreign mode command changed the private source");
  check(source->sendMidiCC({2,124,0}) && !source->isNoteHeld(2) && source->isNoteHeld(1)!=privateSource,
        "CLAP source mode command cleared the wrong automatic note");
  const auto remaining=rms();
  check(privateSource?remaining<1e-8:remaining>1e-6 && remaining<held,
        "CLAP source mode command released the wrong audible voice");
  check(source->sendMidiCC({0,124,0}) && !source->logicalVoices() && rms()<1e-8,"CLAP automatic channel did not release");
  check(source->noteOn(1,440,1) && rms()>1e-6,"CLAP mode command prevented ID reuse");
  source->silence();source->stopProcessing();
 }
#ifdef _WIN32
 if(!mapped)for(bool nativeOnly:{false,true}){
  check(_putenv_s("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY",nativeOnly?"no-midi":"mixed")==0,
        "Could not configure the CLAP release fixture");
  struct RestoreEnv {
   ~RestoreEnv(){_putenv_s("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY","");}
  } restore;
  source=create();
  check(source->midiCCCapabilities().supports(2,123) &&
        source->midiCCCapabilities().supports(2,7)==!nativeOnly,
        "CLAP capability did not include native All Notes Off");
  if(!nativeOnly)
   check(source->sendMidiCC({2,7,127}) && source->sendMidiCC({11,7,127}),"Native CC123 volume setup failed");
  check(source->noteOnMidiChannel(8100,220,1,11),"Native CC123 reference note rejected");
  const auto reference=rms();
  check(reference>1e-6,"Native CC123 reference was silent");
  check(source->noteOnMidiChannel(8190,431,1,2) && rms()>reference*1.1,
        "Native CC123 target was silent");
  check(source->sendMidiCC({2,123,0}) && !source->isNoteHeld(8190) && source->isNoteHeld(8100),
        "Native CC123 changed the wrong ownership");
  check(std::abs(rms()-reference)<1e-7,
        "Native CLAP voice kept sounding after All Notes Off");
  if(!nativeOnly){
   check(source->sendMidiCC({2,64,127}) && source->noteOnMidiChannel(8190,431,1,2) &&
         source->sendMidiCC({2,123,0}) && !source->isNoteHeld(8190) && rms()>reference*1.1,
         "Native CC123 could not release a queued note under the damper");
   check(source->sendMidiCC({2,64,0}) && std::abs(rms()-reference)<1e-7,
         "Native CC123 did not preserve the pedal release");
  }
  source->silence();source->stopProcessing();
  std::cout<<"PASS native CLAP All Notes Off nativeOnly="<<nativeOnly<<"\n";
 }
#endif
#ifdef _WIN32
 if(!mapped)persistentClapModes(path,argc==4?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{},false);
#endif
 std::cout<<"PASS CC123-127 SDK forwarding, release ownership, source isolation, dry preparation, atomic rejection, pedal preservation and retrigger\n";
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
