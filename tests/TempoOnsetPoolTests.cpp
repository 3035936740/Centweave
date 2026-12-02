// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/TempoOnsetPool.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "engine/TempoWarp.h"
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackCompiler.h"
#include "engine/SamplerTempoPreparation.h"
#include "core/Paths.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#else
namespace cw::probe {struct Allocations {unsigned allocations=0,deallocations=0;};inline void enter(Allocations *){}inline void leave(){}}
#endif
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
template<class F>static void wait(F f){const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!f()){check(std::chrono::steady_clock::now()<end,"Background preparation timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
static std::shared_ptr<SampleAsset> tone(){auto p=std::make_shared<SampleAsset>();p->sampleRate=48000;p->stereo.resize(48000*4);for(unsigned i=0;i<48000*2;++i)p->stereo[i*2]=p->stereo[i*2+1]=float(.2*std::sin(2*std::numbers::pi*431.25*i/48000));return p;}
static void latePreparedChordPublication(const std::filesystem::path &root,const std::filesystem::path &file){
 constexpr unsigned onset=2560,following=2800,end=4256;
 const auto beat=[](unsigned frame){return Beat(frame,48000);};
 Document before;
 before.bpm=60;
 auto &channel=before.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
 auto &settings=channel.sampler;
 settings.tempoSync=true;settings.tempoVoices=4;settings.sourceBpm=120;settings.rootHz=431.25;
 settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
 auto &notes=before.patterns[0].notes;
 notes={{"held",Beat{},beat(2400),{PitchBinding::AbsoluteHz,431.25}}};
 for(unsigned i=0;i<4;++i)
  notes.push_back({"chord-"+std::to_string(i),beat(onset),beat(180),{PitchBinding::AbsoluteHz,440.+8*i}});
 notes.push_back({"next",beat(following),beat(500),{PitchBinding::AbsoluteHz,557}});
 auto after=before;
 for(unsigned i=0;i<4;++i)after.patterns[0].notes[i+1].pitch.value+=.375;
 for(unsigned delayedUntil:{1280u,1792u,2464u}){
  const bool shouldAdopt=delayedUntil==1280;
  auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
  live->setLoop(false);reference->setLoop(false);
  live->prepare(before,root,48000);reference->prepare(shouldAdopt?after:before,root,48000,true);
  auto *sampler=dynamic_cast<SamplerInstrument *>(live->instrument(0));
  check(sampler,"Delayed chord fixture lost tempo sampler");
  const auto generation=live->playbackGeneration();
  std::array<float,512> heard{},expected{};
  probe::Allocations trace;
  double maxError=0;unsigned position=0;
  const auto advanceTo=[&](unsigned frames){
   while(position<frames){
    const auto count=std::min(256u,frames-position);
    probe::enter(&trace);live->process(heard.data(),count);probe::leave();
    reference->process(expected.data(),count);
    for(unsigned i=0;i<count*2;++i)
     maxError=std::max(maxError,std::abs(double(heard[i])-expected[i]));
    position+=count;
    if(position>=1280)std::this_thread::sleep_for(std::chrono::milliseconds(4));
   }
  };
  advanceTo(256);
  const auto context=live->playbackCompileContext();
  auto update=compilePlaybackChange(before,after,context);
  const auto clock=context.renderCursor->read();
  check(update && update->hasTimedTempoOnsets() && update->safeUntil==onset && clock && clock->frame==256,
        "Delayed chord fixture missed the timed preparation path");
  // Force the cursor beyond the original handoff before returning any DSP
  // batch. The old note-start and refill budgets still determine eligibility.
  constexpr unsigned firstTarget=1024;
  update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{*clock,firstTarget};
  advanceTo(delayedUntil);
  bool prepared=true;
  try{prepareLinearTempoOnsets(*update,after,context,{});}
  catch(const PlaybackCompileStale &){prepared=false;}
  check(prepared==shouldAdopt,"Delayed chord did not respect its available submission window");
  auto receipt=std::make_shared<LoopPlaybackPublication>();
  auto adoption=update->adoptionTime->frame;
  if(shouldAdopt){
   check(adoption>delayedUntil && adoption>firstTarget && adoption<onset &&
         update->tempoLoopOnsets.front().batch && update->tempoLoopOnsets.front().batch->entries.size()==4,
         "Delayed chord lost its four-note batch or crossed the onset");
   // The GUI may service the compiler's result after another callback.
   advanceTo(1500);
   auto *published=update.get();
   update->loopPublication=receipt;
   check(live->queueCompiledPlayback(update,generation)==PlaybackQueueResult::Queued,"Delayed chord did not queue");
   check(published->adoptionTime->frame>adoption && published->adoptionTime->frame<onset,
         "Submitting a delayed batch did not fit the newer audio cursor");
   adoption=published->adoptionTime->frame;
  }
  advanceTo(end);live->mainThreadTick();
  check(maxError<1e-6 && sampler==live->instrument(0) && live->playbackGeneration()==generation &&
        !live->takePlanRejection() && !live->takePluginProcessingError() &&
        !trace.allocations && !trace.deallocations,"Delayed chord interrupted playback or altered PCM");
  if(shouldAdopt)check(receipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
       sampler->preparedTempoStarts()==6 && !sampler->tempoPreparationMisses(),
       "Delayed chord or the following refill fell back to cold priming");
  std::cout<<"TEMPO_LATE_EDIT current="<<delayedUntil<<" oldTarget="<<firstTarget
           <<" target="<<adoption<<" accepted="<<shouldAdopt<<" onset="<<onset
           <<" error="<<maxError<<" callbackNewDelete=0\n";
 }
}
static void lateLoopSwitch(const std::filesystem::path &root,const std::filesystem::path &file,bool repeatToggle=true){
 for(const auto ratio:{.5,1.,2.})for(const auto voices:{4u,8u}){
  Document song;
  auto &channel=song.channels[0];
  channel.kind="sampler";channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.sourceBpm=120/ratio;settings.tempoVoices=voices;
  settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  song.loopRange=true;song.loopStart=Beat(1,4);song.loopEnd=Beat(1,2);
  song.clips[0].length=Beat(1);
  song.patterns[0].notes.clear();
  for(unsigned i=0;i<voices;++i)
   song.patterns[0].notes.push_back({"seam-chord-"+std::to_string(i),song.loopStart,
                                    Beat(1,8),{PitchBinding::AbsoluteHz,447.5+9.25*i}});

  auto live=std::make_unique<AudioEngine>();
  live->prepare(song,root,48000);
  live->seek(11936);
  auto *sampler=dynamic_cast<SamplerInstrument *>(live->instrument(0));
  check(sampler,"Late loop switch source not sampler");
  std::array<float,512> audio{},reference{};
  probe::Allocations trace;
  probe::enter(&trace);
  live->setLoop(true);
  const auto started=std::chrono::steady_clock::now();
  live->process(audio.data(),256);
  const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
  probe::leave();

  auto offline=std::make_unique<AudioEngine>();
  offline->setLoop(true);offline->prepare(song,root,48000,true);offline->seek(11936);
  offline->process(reference.data(),256);
  check(live->position()==6192 && audio==reference &&
        std::any_of(audio.begin()+128,audio.end(),[](float sample){return sample!=0;}) &&
        !live->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
        "Late loop switch changed the loop seam or PCM");
  std::cout<<"TEMPO_LATE_LOOP rate=48000 frames=256 ratio="<<ratio<<" voices="<<voices
           <<" prepared="<<sampler->preparedTempoStarts()<<" misses="<<sampler->tempoPreparationMisses()
           <<" callbackMs="<<elapsed<<" pcmEqual=1 hotNewDelete=0"<<std::endl;
  check(sampler->preparedTempoStarts()==voices && !sampler->tempoPreparationMisses(),
        "Enabling the loop 64 frames before its boundary cold-primed the seam chord");

  if(!repeatToggle)continue;
  // The same instrument can loop again after consuming the initial
  // transferable state. Linear playback does not reserve the next cycle.
  live->setLoop(false);
  offline->setLoop(false);
  while(live->position()<11936){
   const auto frames=unsigned(std::min<std::uint64_t>(256,11936-live->position()));
   live->process(audio.data(),frames);
   offline->process(reference.data(),frames);
   check(std::equal(audio.begin(),audio.begin()+2*frames,reference.begin()),"Linear suffix after toggle changed PCM");
  }
  live->setLoop(true);
  offline->setLoop(true);
  probe::enter(&trace);
  live->process(audio.data(),256);
  probe::leave();
  offline->process(reference.data(),256);
  check(live->position()==6192 && audio==reference && sampler->preparedTempoStarts()==2*voices &&
        !sampler->tempoPreparationMisses() && !trace.allocations && !trace.deallocations &&
        !live->takePluginProcessingError(),"Second late toggle lost or corrupted its reusable onset");
  std::cout<<"TEMPO_LATE_LOOP_REPEAT ratio="<<ratio<<" voices="<<voices
           <<" prepared="<<sampler->preparedTempoStarts()<<" misses=0 pcmEqual=1 hotNewDelete=0"<<std::endl;
 }
}
static void readyScoreDonor(const std::filesystem::path &file){
 for(const bool openingBatch:{false,true})for(const bool matchingRead:{true,false}){
  Document song;song.bpm=60;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.tempoVoices=1;settings.rootHz=431.25;
  settings.attack=settings.decay=settings.release=0;settings.sustain=1;settings.loop=true;
  SamplerInstrument live(file,48000,settings,false,SampleLoadMode::Automatic,&song);
  SamplerInstrument reference(file,48000,settings,true,SampleLoadMode::Automatic,&song);
  constexpr double offsetSeconds=.000001; // Keep the matching half-speed windows away from integer rounding edges.
  const TempoOnset early{801,40,128,128,offsetSeconds,452.375,0};
  const TempoOnset donor{802,41,matchingRead?6400:6336,6400,offsetSeconds,early.hz,0};
  const auto context=[](SamplerInstrument &sampler,const TempoOnset &key){
   sampler.prepareTempoContext(key.id,{key.scope,key.cycle,key.origin,0,true},key.at,{0,0,key.offset});
  };
  if(openingBatch)live.prepareTempoOnsets(std::span(&donor,1));
  else {
   check(live.requestTempoOnset(donor),"Could not prepare the later onset");
   wait([&]{return live.readyTempoOnset(donor);});
   check(live.requestTempoOnset(early),"Could not queue the earlier blocked onset");
  }
  probe::Allocations trace;
  std::array<float,512> expected{},actual{};
  for(const auto *key:{&early,&donor}){
   context(reference,*key);
   check(reference.noteOn(key->id,key->hz,.5),"Prepared donor reference rejected its note");
   reference.render(expected.data(),256);
   context(live,*key);
   probe::enter(&trace);
   const bool started=live.noteOn(key->id,key->hz,.5);
   live.render(actual.data(),256);
   probe::leave();
   check(started && actual==expected && std::ranges::any_of(actual,[](float v){return v!=0;}),
         "Reusing the later onset changed the samples or consumed the donor");
   if(key==&early)check(live.readyTempoOnset(donor) && !live.readyTempoOnset(early),
        "The caller no longer owned its exact preparation or kept a duplicate request");
  }
  check(live.preparedTempoStarts()==(matchingRead?2u:1u) &&
        live.tempoPreparationMisses()==(matchingRead?0u:1u) &&
        (openingBatch || live.tempoOnsetPoolStats().cancelled==1) &&
        !trace.allocations && !trace.deallocations,"Score onset donor did not respect mapping, cancellation or allocation limits");
  std::cout<<"TEMPO_READY_SCORE_DONOR openingBatch="<<openingBatch<<" matchingRead="<<matchingRead
           <<" prepared="<<live.preparedTempoStarts()<<" misses="<<live.tempoPreparationMisses()
           <<" compared=1024 hotNewDelete=0\n";
 }
}
static void engineScenes(const std::filesystem::path &root,const SampleAsset &sample,std::string_view mode={}){
 std::filesystem::create_directories(root);const auto file=root/"refill-source.wav";SF_INFO info{};info.samplerate=sample.sampleRate;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
 auto *f=sf_wchar_open(file.c_str(),SFM_WRITE,&info);
#else
 auto *f=sf_open(file.c_str(),SFM_WRITE,&info);
#endif
 check(f,"Cannot write refill engine fixture");const auto written=sf_writef_float(f,sample.stereo.data(),sample.frames());const auto closed=sf_close(f);check(written==sf_count_t(sample.frames()) && !closed,"Incomplete refill engine fixture");
 if(mode.empty() || mode=="--ready-score-donor")readyScoreDonor(file);
 if(mode=="--ready-score-donor")return;
 if(mode=="--late-loop-switch"){lateLoopSwitch(root,file,false);return;}
 latePreparedChordPublication(root,file);
 if(mode=="--late-score-edit")return;
 {
  Document song;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  channel.sampler.tempoSync=true;channel.sampler.tempoVoices=1;channel.sampler.rootHz=431.25;
  SamplerInstrument sampler(file,48000,channel.sampler,false,SampleLoadMode::Automatic,&song);
  const TempoOnset score{901,0,48000,48000,0,431.25,0},live{902,77,0,0,0,440,0,true};
  check(sampler.requestTempoOnset(score),"Could not occupy the only score preparation slot");
  wait([&]{return sampler.readyTempoOnset(score);});
  check(sampler.requestTempoOnset(live),"Score lookahead rejected a live audition");
  wait([&]{return sampler.readyTempoOnset(live);});
  sampler.advanceTempoOnsets(0,0,0,0);
  probe::Allocations trace;
  probe::enter(&trace);
  const auto started=sampler.noteOnPreparedTempo(live,.5,{77,0});
  const auto retained=sampler.readyTempoOnset(score);
  probe::leave();
  check(started && retained && !sampler.tempoPreparationMisses(),
        "Audition competed with the occupied score slot or fell back to synchronous preparation");
  check(!trace.allocations && !trace.deallocations,"Audition transfer allocated or destroyed DSP");
  const TempoOnset missed{903,0,128,128,0,442,0};
  check(sampler.requestTempoOnset(missed),"Could not queue the fallback onset behind the occupied slot");
  sampler.prepareTempoContext(missed.id,{0,0,128,0,true},128,{});
  probe::enter(&trace);
  const auto fallbackStarted=sampler.noteOn(missed.id,missed.hz,.5);
  probe::leave();
  const auto stats=sampler.tempoOnsetPoolStats();
  check(fallbackStarted && sampler.tempoPreparationMisses()==1 && stats.cancelled==1 &&
        sampler.readyTempoOnset(score) && !sampler.readyTempoOnset(missed),
        "Synchronous onset did not cancel its duplicate queued request");
  check(!trace.allocations && !trace.deallocations,"Fallback cancellation allocated or destroyed DSP");
 }
 {
  constexpr unsigned block=256,chordFrame=4096,frameCount=chordFrame+2*block;
  Document song;song.bpm=60;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  channel.sampler.tempoSync=true;channel.sampler.tempoVoices=4;channel.sampler.rootHz=431.25;
  constexpr std::array pitches{440.125,451.75,466.5,491.25};
  song.patterns[0].notes.clear();
  for(std::size_t i=0;i<pitches.size();++i){
   // Fill the eager batch so the later chord must use background refill.
   song.patterns[0].notes.push_back({"opening-note-"+std::to_string(i),Beat{},
       Beat(64,48000),{PitchBinding::AbsoluteHz,pitches[i]}});
   song.patterns[0].notes.push_back({"score-chord-"+std::to_string(i),Beat(chordFrame,48000),
       Beat(2048,48000),{PitchBinding::AbsoluteHz,pitches[i]}});
  }
  auto engine=std::make_unique<AudioEngine>();engine->setLoop(false);engine->prepare(song,root,48000);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(sampler && !sampler->tempoOnsetPoolStats().prepared,"Score chord must start beyond the opening batch");
  std::vector<float> live(frameCount*2),expected(live.size());
  probe::Allocations trace;
  const auto process=[&](AudioEngine &target,std::vector<float> &pcm,unsigned frame){
   target.process(pcm.data()+frame*2,block);
  };
  probe::enter(&trace);
  process(*engine,live,0);
  probe::leave();
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==pitches.size();});
  probe::enter(&trace);
  for(unsigned frame=block;frame<frameCount;frame+=block)process(*engine,live,frame);
  probe::leave();
  const auto stats=sampler->tempoOnsetPoolStats();
  check(stats.taken==pitches.size() && sampler->preparedTempoStarts()==2*pitches.size() &&
        !sampler->tempoPreparationMisses() && !engine->takePluginProcessingError() &&
        !trace.allocations && !trace.deallocations,"Timeline chord fell back to synchronous priming");
  auto offline=std::make_unique<AudioEngine>();offline->setLoop(false);offline->prepare(song,root,48000,true);
  for(unsigned frame=0;frame<frameCount;frame+=block)process(*offline,expected,frame);
  check(live==expected && std::any_of(live.begin()+chordFrame*2,live.end(),[](float value){return value!=0;}),
        "Background chord refill changed the timeline PCM");
  std::cout<<"TEMPO_ENGINE_SCORE_CHORD frame="<<chordFrame<<" prepared="<<stats.taken
           <<" parallel="<<stats.parallelScoreStarts<<" compared="<<live.size()<<" hotNewDelete=0\n";
 }
 {
  Document song;auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  channel.sampler.tempoSync=true;channel.sampler.tempoVoices=1;channel.sampler.rootHz=431.25;
  song.patterns[0].notes={
      {"count-in-first",Beat{},Beat(64,24000),{PitchBinding::AbsoluteHz,440}},
      {"count-in-next",Beat(384,24000),Beat(64,24000),{PitchBinding::AbsoluteHz,442}}};
  auto engine=std::make_unique<AudioEngine>();engine->prepare(song,root,48000);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Count-in source not sampler");
  engine->beginCountIn(1,1,4);
  std::array<float,512> audio{};
  engine->process(audio.data(),256);
  check(engine->position()==0 && engine->countInRemaining()>0 && !sampler->logicalVoices(),
        "Count-in advanced the arrangement while preparing onsets");
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==1;});
  engine->process(audio.data(),unsigned(engine->countInRemaining()%256));
  while(engine->countInRemaining())engine->process(audio.data(),256);
  engine->process(audio.data(),256);
  engine->process(audio.data(),256);
  check(sampler->preparedTempoStarts()==2 && sampler->tempoOnsetPoolStats().taken==1 &&
        !sampler->tempoPreparationMisses() && !engine->takePluginProcessingError(),
        "Dense opening notes missed background preparation despite the count-in");
  song.patterns[0].notes[1].start=Beat(128,24000);
  engine->prepare(song,root,48000);
  auto *opening=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  engine->process(audio.data(),256);
  check(opening && opening->preparedTempoStarts()==2 && !opening->tempoPreparationMisses() &&
        !engine->takePluginProcessingError(),"First callback exceeded the startup preparation batch");
  auto dense=song;
  dense.patterns[0].notes.clear();
  for(unsigned i=0;i<8;++i){
      dense.patterns[0].notes.push_back({"startup-"+std::to_string(i),Beat(i*32,24000),
          Beat(24,24000),{PitchBinding::AbsoluteHz,440.+i}});
  }
  engine->prepare(dense,root,48000);
  auto *denseSampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  probe::Allocations denseTrace;
  probe::enter(&denseTrace);
  engine->process(audio.data(),256);
  probe::leave();
  check(denseSampler && denseSampler->preparedTempoStarts()==8 &&
        !denseSampler->tempoPreparationMisses() && !engine->takePluginProcessingError() &&
        !denseTrace.allocations && !denseTrace.deallocations,
        "Eight first-callback starts with one playback voice should all be prepared");
  auto denseOffline=std::make_unique<AudioEngine>();
  denseOffline->prepare(dense,root,48000,true);
  std::array<float,512> denseReference{};
  denseOffline->process(denseReference.data(),256);
  check(audio==denseReference,"Additional opening preparations changed the rendered PCM");
  // Start within the clip so preparation must be anchored to seek, not zero.
  constexpr unsigned seekFrame=12000;
  song.patterns[0].notes[0].start=Beat(seekFrame,24000);
  song.patterns[0].notes[1].start=Beat(seekFrame+128,24000);
  engine->prepare(song,root,48000);
  engine->seek(seekFrame);
  auto *located=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(located && located->preparedTempoStarts()==1,"Seek did not prepare and chase the boundary note");
  probe::Allocations trace;
  probe::enter(&trace);
  engine->process(audio.data(),256);
  probe::leave();
  check(engine->position()==seekFrame+256 && located->preparedTempoStarts()==2 &&
        !located->tempoPreparationMisses() && !engine->takePluginProcessingError() &&
        !trace.allocations && !trace.deallocations,
        "Dense notes after seek missed preparation or used heap on the audio owner");
  auto offline=std::make_unique<AudioEngine>();
  offline->prepare(song,root,48000,true);
  offline->seek(seekFrame);
  std::array<float,512> reference{};
  offline->process(reference.data(),256);
  check(audio==reference && std::any_of(audio.begin(),audio.end(),[](float sample){return sample!=0;}),
        "Prepared seek changed the audible PCM relative to the offline path");
  song.patterns[0].notes[1].start=Beat(seekFrame+384,24000);
  engine->prepare(song,root,48000);
  // A stopped seek can submit the first onset beyond the opening batch,
  // even when the audio device has not made its first callback.
  engine->seek(seekFrame,256);
  auto *refilling=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(refilling && refilling->preparedTempoStarts()==1 &&
        refilling->tempoOnsetPoolStats().requests>0,
        "Stopped seek did not queue onset preparation outside the opening batch");
  wait([&]{return refilling->tempoOnsetPoolStats().prepared>0;});
  std::array<float,1024> refillAudio{};
  engine->process(refillAudio.data(),512);
  check(refilling->preparedTempoStarts()==2 && refilling->tempoOnsetPoolStats().taken>0 &&
        !refilling->tempoPreparationMisses() && !engine->takePluginProcessingError(),
        "Early seek prefetch did not avoid synchronous onset priming");
  engine->prepare(song,root,48000);
  engine->seek(seekFrame,512);
  std::array<float,1024> wide{};
  engine->process(wide.data(),512);
  const auto *wideSampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(wideSampler && wideSampler->preparedTempoStarts()==2 && !wideSampler->tempoPreparationMisses() &&
        engine->position()==seekFrame+512 && !engine->takePluginProcessingError(),
        "512-frame startup window did not prepare the onset at offset 384");
  offline->prepare(song,root,48000,true);
  offline->seek(seekFrame);
  std::array<float,1024> wideReference{};
  offline->process(wideReference.data(),512);
  check(wide==wideReference,"Larger opening preparation window changed the rendered audio");
  song.loopRange=true;
  song.loopStart=Beat(seekFrame,24000);
  song.loopEnd=Beat(seekFrame+384,24000);
  engine->prepare(song,root,48000);
  engine->setLoop(true);
  engine->seek(seekFrame,512);
  auto *bounded=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(bounded,"Loop opening source not sampler");
  const auto plan=compilePlayback(song,48000);
  const auto atEnd=std::find_if(plan.events.begin(),plan.events.end(),[&](const auto &event){
      return event.on && !event.pitch && event.frame==seekFrame+384;
  });
  check(atEnd!=plan.events.end(),"Loop opening fixture lost boundary note");
  const TempoOnset excluded{atEnd->id,atEnd->playback.scope,atEnd->playback.originFrame,
                            seekFrame+384,atEnd->historyAt(atEnd->frame,48000).sampleOffsetSeconds,atEnd->hz};
  check(!bounded->readyTempoOnset(excluded) && bounded->preparedTempoStarts()==1,
        "Loop seek prepared an onset at the exclusive loop end");
  engine->process(wide.data(),512);
  check(bounded->preparedTempoStarts()==2 && !bounded->tempoPreparationMisses() &&
        engine->position()==seekFrame+128,
        "The first callback crossed the loop seam without a prepared onset");
  offline->setLoop(true);
  offline->prepare(song,root,48000,true);
  offline->seek(seekFrame);
  offline->process(wideReference.data(),512);
  check(wide==wideReference,"Preparing the opening loop seam changed PCM");
  engine->seek(seekFrame,512);
  const auto atStart=std::find_if(plan.events.begin(),plan.events.end(),[&](const auto &event){
      return event.on && !event.pitch && event.frame==seekFrame;
  });
  check(atStart!=plan.events.end(),"Loop opening fixture lost its first onset");
  const TempoOnset future{atStart->id,atStart->playback.scope,atStart->playback.originFrame,
                          seekFrame,atStart->historyAt(atStart->frame,48000).sampleOffsetSeconds,atStart->hz,384};
  check(bounded->readyTempoOnset(future),"Expected a prepared future-cycle onset before loop disable");
  engine->setLoop(false);
  probe::Allocations disableTrace;
  probe::enter(&disableTrace);
  engine->process(wide.data(),16);
  const auto retainedFuture=bounded->readyTempoOnset(future);
  probe::leave();
  check(!retainedFuture && bounded->logicalVoices()==1 &&
        !disableTrace.allocations && !disableTrace.deallocations,
        "Disabling the loop retained a future onset, stopped a current note or freed DSP");
  engine->seek(seekFrame,512);
  check(bounded->readyTempoOnset(excluded),"Linear seek did not prepare the same reachable onset");

  auto subframe=song;
  subframe.loopStart=Beat(1);
  subframe.loopEnd=Beat(240001,240000);
  subframe.patterns[0].notes.clear();
  const auto minimumLoop=compilePlayback(subframe,48000);
  check(minimumLoop.loopStart==24000 && minimumLoop.loopEnd==24001,
        "A positive musical loop rounded to zero frames");
  engine->setLoop(true);
  engine->prepare(subframe,root,48000);
  engine->seek(24000,4);
  engine->process(audio.data(),4);
  check(engine->capturePosition()==24004 && engine->position()==24001 &&
        !engine->takePluginProcessingError(),"One-frame loop did not advance the callback");

  song.loopStart=Beat{};
  song.loopEnd=Beat(96,24000);
  song.patterns[0].notes[0].start=Beat{};
  song.patterns[0].notes[0].duration=Beat(64,24000);
  song.patterns[0].notes[1].start=song.loopEnd;
  engine->setLoop(true);
  engine->prepare(song,root,48000);
  const auto *freshLoop=dynamic_cast<const SamplerInstrument *>(engine->instrument(0));
  engine->process(audio.data(),256);
  check(freshLoop && freshLoop->preparedTempoStarts()==3 && !freshLoop->tempoPreparationMisses() &&
        engine->position()==64 && !engine->takePluginProcessingError(),
        "Initial playback did not prepare all iterations within the first short-loop callback");
  offline->setLoop(true);
  offline->prepare(song,root,48000,true);
  offline->process(reference.data(),256);
  check(audio==reference,"Preparing multiple initial loop iterations changed PCM");
  {
   Document pedals;
   pedals.bpm=120;
   pedals.loopRange=true;
   pedals.loopStart=Beat(64,24000);
   pedals.loopEnd=Beat(128,24000);
   pedals.clips[0].channelId.clear();
   auto &heldTrack=pedals.channels.front();
   heldTrack.kind="sampler";
   heldTrack.asset=pathToUtf8(file);
   heldTrack.sampler=song.channels.front().sampler;
   const auto heldId=heldTrack.id;
   auto ordinaryTrack=heldTrack;
   ordinaryTrack.id=newId();
   const auto ordinaryId=ordinaryTrack.id;
   pedals.channels.push_back(std::move(ordinaryTrack));
   auto &score=pedals.patterns.front();
   score.notes={{"pedal-held",Beat{},Beat(32,24000),{PitchBinding::AbsoluteHz,440},.8,heldId},
                {"ordinary",Beat(80,24000),Beat(24,24000),{PitchBinding::AbsoluteHz,460},.7,ordinaryId}};
   score.midiControls={{"pedal-down",Beat(16,24000),heldId,0,64,127,false},
                       {"pedal-up",Beat(112,24000),heldId,0,64,0,false}};

   const auto compiled=compilePlayback(pedals,48000);
   const auto chase=chaseMidiPlayback(compiled,64,false);
   check(compiled.loopHeld.empty() && chase.notes.size()==1 && chase.notes.front().midiReleased,
         "Fixture did not produce a pedal-held onset absent from the raw score");
   const auto &held=chase.notes.front();
   auto pedalEngine=std::make_unique<AudioEngine>();
   pedalEngine->setLoop(true);
   pedalEngine->prepare(pedals,root,48000);
   const auto *pedalSampler=static_cast<const SamplerInstrument *>(pedalEngine->instrument(0));
   const auto *ordinarySampler=static_cast<const SamplerInstrument *>(pedalEngine->instrument(1));
   for(const auto cycle:{64u,128u}){
    const TempoOnset key{held.id,held.playback.scope,held.playback.originFrame,64,
                         held.historyAt(64,48000).sampleOffsetSeconds,held.hz,cycle};
    check(pedalSampler->readyTempoOnset(key) && !ordinarySampler->readyTempoOnset(key),
          "Initial loop preparation did not stage the pedal-held onset on its own track");
   }
   std::array<float,512> pedalAudio{},pedalReference{};
   probe::Allocations pedalTrace;
   probe::enter(&pedalTrace);
   pedalEngine->process(pedalAudio.data(),256);
   probe::leave();
   auto pedalOffline=std::make_unique<AudioEngine>();
   pedalOffline->setLoop(true);
   pedalOffline->prepare(pedals,root,48000,true);
   pedalOffline->process(pedalReference.data(),256);
   check(pedalSampler->preparedTempoStarts()==3 && ordinarySampler->preparedTempoStarts()==3 &&
         !pedalSampler->tempoPreparationMisses() && !ordinarySampler->tempoPreparationMisses() &&
         !pedalEngine->takePluginProcessingError() && !pedalTrace.allocations && !pedalTrace.deallocations &&
         pedalAudio==pedalReference && std::any_of(pedalAudio.begin(),pedalAudio.end(),[](float v){return std::abs(v)>1e-6f;}),
         "Pedal-held loop opening missed an onset, allocated or changed audio");
   std::cout<<"TEMPO_OPENING_PEDAL_LOOP tracks=2 prepared=6 misses=0 pcmEqual=1 hotNewDelete=0\n";
  }
  const auto shortPlan=compilePlayback(song,48000);
  const auto onset=std::find_if(shortPlan.events.begin(),shortPlan.events.end(),[](const auto &event){
   return event.frame==0 && event.on && !event.pitch && !event.expression;
  });
  check(onset!=shortPlan.events.end(),"Short-loop refill is missing the start");
  auto shortKey=TempoOnset{onset->id,onset->playback.scope,onset->playback.originFrame,0,
                           onset->historyAt(0,48000).sampleOffsetSeconds,onset->hz,288};
  for(const auto cycle:{288u,384u,480u}){
   shortKey.cycle=cycle;
   wait([&]{return freshLoop->readyTempoOnset(shortKey);});
  }
  probe::Allocations shortLoopTrace;
  probe::enter(&shortLoopTrace);
  engine->process(audio.data(),256);
  probe::leave();
  offline->process(reference.data(),256);
  check(freshLoop->preparedTempoStarts()==6 && !freshLoop->tempoPreparationMisses() &&
        engine->position()==32 && !engine->takePluginProcessingError(),
        "Short-loop refill missed a later seam in the same live callback");
  check(audio==reference && !shortLoopTrace.allocations && !shortLoopTrace.deallocations,
        "Short-loop refill changed PCM or allocated on audio owner");
  std::cout<<"TEMPO_SHORT_LOOP_LIVE ready=3 due=3 misses=0 pcmEqual=1 hotNewDelete=0\n";
  {
   auto wideLoop=std::make_unique<AudioEngine>();
   wideLoop->setLoop(true);
   wideLoop->prepare(song,root,48000);
   wideLoop->seek(0,512);
   const auto *wideSampler=static_cast<const SamplerInstrument *>(wideLoop->instrument(0));
   auto wideOffline=std::make_unique<AudioEngine>();
   wideOffline->setLoop(true);
   wideOffline->prepare(song,root,48000,true);
   std::array<float,1024> output{},expected{};
   probe::Allocations wideTrace;
   for(unsigned block=0;block<2;++block){
    if(block){
     // At the previous callback's last seam, five further passes fall
     // inside the next block. All must be ready before we render it.
     for(const auto cycle:{576u,672u,768u,864u,960u}){
      shortKey.cycle=cycle;
      try{wait([&]{return wideSampler->readyTempoOnset(shortKey);});}
      catch(const std::runtime_error &){
       std::cerr<<"Missing next-block tempo onset at unfolded frame "<<cycle<<'\n';
       throw;
      }
     }
    }
    probe::enter(&wideTrace);
    wideLoop->process(output.data(),512);
    probe::leave();
    wideOffline->process(expected.data(),512);
    check(output==expected && !wideLoop->takePluginProcessingError(),
          "Wide short-loop prefetch changed the reference or failed the graph");
   }
   check(wideSampler->preparedTempoStarts()==11 && !wideSampler->tempoPreparationMisses() &&
         !wideTrace.allocations && !wideTrace.deallocations,
         "Wide callback fell back to synchronous priming or allocated");
   std::cout<<"TEMPO_SHORT_LOOP_WIDE frames=512 first=6 second=5 misses=0 pcmEqual=1 hotNewDelete=0\n";
  }
  for(const unsigned start:{96u,128u}){
   engine->prepare(song,root,48000);
   engine->seek(start,256);
   auto *atWrap=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
   check(atWrap,"Seek-wrap fixture lost its tempo sampler");
   const auto startsBefore=atWrap->preparedTempoStarts();
   const auto missesBefore=atWrap->tempoPreparationMisses();
   probe::Allocations wrapTrace;
   probe::enter(&wrapTrace);
   engine->process(audio.data(),256);
   probe::leave();
   check(engine->position()==64 && engine->capturePosition()==start+256 &&
         atWrap->preparedTempoStarts()==startsBefore+3 &&
         atWrap->tempoPreparationMisses()==missesBefore &&
         !wrapTrace.allocations && !wrapTrace.deallocations && !engine->takePluginProcessingError(),
         "Seek at or beyond loop end missed an onset after the immediate wrap");
   offline->seek(start);
   offline->process(reference.data(),256);
   check(audio==reference,"Immediate seek-wrap preparation changed output PCM");
  }
  {
   auto late=song;
   late.patterns[0].notes[0].start=Beat(64,24000);
   late.patterns[0].notes[0].duration=Beat(24,24000);
   late.patterns[0].notes.resize(1);
   engine->prepare(late,root,48000);
   auto *afterOvershoot=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
   check(afterOvershoot,"Overshoot fixture lost its tempo sampler");
   const auto requestsBefore=afterOvershoot->tempoOnsetPoolStats().requests;
   engine->seek(128,32);
   engine->process(audio.data(),32);
   const auto latePlan=compilePlayback(late,48000);
   const auto lateOnset=std::find_if(latePlan.events.begin(),latePlan.events.end(),[](const auto &event){
    return event.frame==64 && event.on && !event.pitch && !event.expression;
   });
   check(lateOnset!=latePlan.events.end(),"Overshoot fixture lost its planned onset");
   for(const auto cycle:{128u,224u,320u,416u,512u}){
    const TempoOnset key{lateOnset->id,lateOnset->playback.scope,lateOnset->playback.originFrame,64,
                         lateOnset->historyAt(64,48000).sampleOffsetSeconds,lateOnset->hz,cycle};
    wait([&]{return afterOvershoot->readyTempoOnset(key);});
   }
   check(afterOvershoot->tempoOnsetPoolStats().requests-requestsBefore==5,
         "Overshoot prefetch queued an onset for a cycle that never plays");
   engine->process(audio.data(),64);
   check(afterOvershoot->preparedTempoStarts()==1 && !afterOvershoot->tempoPreparationMisses(),
         "Overshoot prefetch missed a valid first-cycle onset");
  }
  {
   const auto shortPlan=compilePlayback(song,48000);
   auto &settings=song.channels[0].sampler;
   auto handoffSettings=settings;
   handoffSettings.tempoVoices=3;
   SamplerInstrument handoff(file,48000,handoffSettings,true,SampleLoadMode::Automatic,&song);
   constexpr std::uint64_t iteration=192,at=64,window=305;
   prepareSamplerTempoHandoff(handoff,shortPlan,48000,iteration,at,window,true,{},0,window);
   TempoOnsetBatch batch;
   handoff.swapTempoOnsets(batch);
   check(batch.entries.size()==3 && batch.entries[0].key.at==0 &&
         batch.entries[0].key.cycle==iteration+96 &&
         batch.entries[1].key.cycle==iteration+192 &&
         batch.entries[2].key.cycle==iteration+288,
         "Timed handoff missed short-loop passes inside its preparation window");
   prepareSamplerTempoHandoff(handoff,shortPlan,48000,iteration,at,321,true,{},0,321);
   bool rejected=false;
   try{prepareSamplerTempoHandoff(handoff,shortPlan,48000,iteration,at,1152,true,{},0,1152);}
   catch(const std::runtime_error &){rejected=true;}
   check(rejected,"Timed handoff overran the extra burst capacity");
   handoff.swapTempoOnsets(batch);
   check(batch.entries.size()==4 && batch.entries.back().key.cycle==iteration+384,
         "Rejected oversized handoff did not retain the four prepared passes");
   // Replacement-source preparation has no deferred refill allowance. It
   // must cover each pass inside the requested window and exclude its end.
   prepareSamplerTempoHandoff(handoff,shortPlan,48000,iteration,at,224,true,{});
   handoff.swapTempoOnsets(batch);
   check(batch.entries.size()==2 && batch.entries[0].key.cycle==iteration+96 &&
         batch.entries[1].key.cycle==iteration+192,
         "Replacement handoff did not honor the exclusive unfolded window");
   handoffSettings.tempoVoices=1;
   SamplerInstrument nearer(file,48000,handoffSettings,true,SampleLoadMode::Automatic,&song);
   prepareSamplerTempoHandoff(nearer,shortPlan,48000,iteration,at,32,true,{});
   TempoOnsetBatch notYet;
   nearer.swapTempoOnsets(notYet);
   check(notYet.entries.empty(),"Replacement handoff primed a seam exactly at window end");
   prepareSamplerTempoHandoff(nearer,shortPlan,48000,iteration,at,33,true,{});
   nearer.swapTempoOnsets(notYet);
   check(notYet.entries.size()==1 && notYet.entries[0].key.cycle==iteration+96,
         "Replacement handoff missed the seam just inside its window");
  }
  // Adopt a new part in an already running loop. The old plan is silent
  // and three seams fall within the callback that claims the new plan.
  auto before=song;
  before.patterns[0].notes.clear();
  auto after=before;
  auto part=song.patterns[0];
  part.id=newId();
  part.notes.resize(1);
  auto clip=song.clips[0];
  clip.id=newId();
  clip.patternId=part.id;
  after.patterns.push_back(std::move(part));
  after.clips.push_back(std::move(clip));
  auto live=std::make_unique<AudioEngine>();
  live->setLoop(true);
  live->prepare(before,root,48000);
  live->setMidiLoopRecording(true);
  live->process(audio.data(),256);
  check(live->position()==64,"Loop adoption fixture did not reach the expected position");
  check(live->queuePlaybackUpdate(before,after,true),"Short-loop tempo update did not queue");
  auto *liveSampler=dynamic_cast<SamplerInstrument *>(live->instrument(0));
  probe::Allocations loopTrace;
  probe::enter(&loopTrace);
  live->process(audio.data(),256);
  probe::leave();
  check(liveSampler && liveSampler->preparedTempoStarts()==3 &&
        !liveSampler->tempoPreparationMisses() && !live->takePluginProcessingError() &&
        !live->hasUnappliedPlaybackUpdate() && !loopTrace.allocations && !loopTrace.deallocations,
        "Loop adoption missed a prepared onset or allocated in the adopting callback");
  offline->prepare(after,root,48000,true);
  reference.fill(0);
  offline->process(reference.data()+64,224);
  check(audio==reference,"Short-loop plan adoption changed PCM across its first callback");

  live->prepare(before,root,48000);
  live->setMidiLoopRecording(true);
  live->process(audio.data(),256);
  check(live->position()==64 && live->queuePlaybackUpdate(before,after,true),
        "Variable-callback tempo update did not queue");
  liveSampler=dynamic_cast<SamplerInstrument *>(live->instrument(0));
  std::array<float,1024> variableAudio{},variableReference{};
  probe::Allocations variableTrace;
  probe::enter(&variableTrace);
  live->process(variableAudio.data(),512);
  probe::leave();
  check(liveSampler && liveSampler->preparedTempoStarts()==2 &&
        !liveSampler->tempoPreparationMisses() && !live->takePluginProcessingError() &&
        !live->hasUnappliedPlaybackUpdate() && !variableTrace.allocations && !variableTrace.deallocations,
        "Wider callback did not defer adoption to a prepared seam");
  offline->prepare(after,root,48000,true);
  offline->process(variableReference.data()+640,192);
  check(variableAudio==variableReference,"Deferred tempo adoption changed the old prefix or new onset PCM");
 }
 {
  Document song;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  channel.sampler.tempoSync=true;channel.sampler.tempoVoices=1;channel.sampler.rootHz=431.25;
  song.loopRange=true;song.loopStart=Beat(0);song.loopEnd=Beat(4);
  song.clips[0].length=Beat(4);
  song.patterns[0].notes={{"late-next-pass",Beat(1),Beat(1,8),{PitchBinding::AbsoluteHz,440}}};
  auto engine=std::make_unique<AudioEngine>();engine->setLoop(true);engine->prepare(song,root,48000);
  engine->seek(48000);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Loop horizon source not sampler");
  std::array<float,512> audio{};
  engine->process(audio.data(),256);
  check(sampler->tempoOnsetPoolStats().requests==0,
        "Lookahead requested a next-cycle note outside its remaining horizon");
  for(unsigned at=48256;at<=72064;at+=256)engine->process(audio.data(),256);
  check(sampler->tempoOnsetPoolStats().requests==1,
        "Next-cycle lookahead did not resume when its horizon reached the note");
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==1;});
  engine->setLoop(false);
  engine->process(audio.data(),256);
  check(sampler->tempoOnsetPoolStats().retired==1,
        "Disabling loop kept the next-cycle preparation slot occupied");
  engine->setLoop(true);
  engine->process(audio.data(),256);
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==2;});
  check(sampler->tempoOnsetPoolStats().requests==2,
        "Re-enabling loop did not refill the retired next-cycle onset");
 }
 {
  Document song;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.tempoVoices=1;settings.rootHz=431.25;
  song.loopRange=true;song.loopEnd=Beat(1,2);
  song.patterns[0].notes={{"inside",Beat(1,4),Beat(1,8),{PitchBinding::AbsoluteHz,440}},
                          {"at-end",song.loopEnd,Beat(1,8),{PitchBinding::AbsoluteHz,450}},
                          {"outside",Beat(5,8),Beat(1,8),{PitchBinding::AbsoluteHz,460}}};
  auto engine=std::make_unique<AudioEngine>();engine->prepare(song,root,48000);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(sampler,"Loop admission source not sampler");
  std::array<float,512> audio{};
  engine->process(audio.data(),256);
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==1;});
  check(sampler->tempoOnsetPoolStats().requests==2,"Linear prefetch did not fill and queue past loop end");
  probe::Allocations trace;
  probe::enter(&trace);
  engine->setLoop(true);engine->process(audio.data(),256);
  probe::leave();
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==2;});
  const auto enabled=sampler->tempoOnsetPoolStats();
  check(enabled.retired==1 && enabled.cancelled==1 && enabled.requests==3,
        "Enabling loop did not retire ready and queued onsets at or beyond its end");
  probe::enter(&trace);
  engine->setLoop(false);engine->process(audio.data(),256);
  probe::leave();
  wait([&]{return sampler->tempoOnsetPoolStats().prepared==3;});
  check(sampler->tempoOnsetPoolStats().requests==5 &&
        !trace.allocations && !trace.deallocations,
        "Disabling loop did not resubmit linear onsets without allocations");
  auto offline=std::make_unique<AudioEngine>();offline->prepare(song,root,48000,true);
  constexpr unsigned finish=12288;
  std::vector<float> reference(finish*2), heard(finish*2);
  offline->process(reference.data(),finish);
  for(unsigned at=768;at<finish;at+=256)engine->process(heard.data()+at*2,256);
  check(sampler->preparedTempoStarts()==2 && !sampler->tempoPreparationMisses() &&
        heard==reference,"Reinstated boundary onset missed or changed linear PCM");
 }
 lateLoopSwitch(root,file);
 for(unsigned scene=0;scene<4;++scene){
  const bool looping=scene==2;Document song;if(scene==1)song.tempo={{"a",Beat(0),120,true},{"b",Beat(4),150,false}};auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);auto &settings=channel.sampler;settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=looping?1:2;settings.rootHz=431.25;settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  song.patterns[0].notes.clear();song.clips[0].length=Beat(looping?1:4);song.loopStart=Beat(0);song.loopEnd=Beat(1);
  const unsigned count=looping?2:12;for(unsigned i=0;i<count;++i){Note n;n.id="refill-"+std::to_string(i);n.start=Beat(i,looping?2:4);n.duration=Beat(1,8);n.pitch.value=431.25+i*.125;song.patterns[0].notes.push_back(n);}
  if(looping){
   // These starts are in the nominal one-second lookahead, but outside
   // the exclusive loop window. None may enter the onset preparation pool.
   song.loopRange=true;song.clips[0].length=Beat(2);
   for(unsigned i=0;i<96;++i){
    Note n;n.id="outside-loop-"+std::to_string(i);n.start=Beat(96+i,96);
    n.duration=Beat(1,96);n.pitch.value=440+i*.125;song.patterns[0].notes.push_back(n);
   }
  }
  auto engine=std::make_unique<AudioEngine>();engine->prepare(song,root,48000);engine->setLoop(looping);auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Engine refill source not sampler");
  constexpr unsigned frames=96000;std::vector<float> heard(frames*2),expected(frames*2);probe::Allocations trace;const auto clock=std::chrono::steady_clock::now();
  bool edited=false;std::uint64_t retiredBefore=0;
  for(unsigned at=0;at<frames;){
   if((looping || scene==3) && !edited && at>=4800){
    retiredBefore=sampler->tempoOnsetPoolStats().retired;
    auto after=song;
    after.patterns[0].notes[looping?1:2].pitch.value+=37;
    check(engine->queuePlaybackUpdate(song,after),"Live future-note edit was not queued");
    song=std::move(after);edited=true;
   }
   const auto n=std::min(256u,frames-at);probe::enter(&trace);engine->process(heard.data()+at*2,n);probe::leave();at+=n;std::this_thread::sleep_until(clock+std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(double(at)/48000)));
  }
  const auto stats=sampler->tempoOnsetPoolStats();check(sampler->tempoPreparationMisses()==0 && sampler->preparedTempoStarts()==(looping?8:12),"Actual paced timeline missed a prepared onset");check(stats.taken>=(looping?7:10) && stats.failed==0,"Actual timeline did not use background refill beyond initial capacity");
  if(looping)check(stats.requests<=13 && stats.full==0,
      "Starts at or beyond loop end occupied the preparation pool");
  check(trace.allocations==0 && trace.deallocations==0 && !engine->takePluginProcessingError(),"Refill path allocated, freed or failed on audio owner");
  if(looping || scene==3)check(edited && stats.retired>retiredBefore && !engine->takePlanRejection(),"Live plan edit did not retire old prepared states");
  auto offline=std::make_unique<AudioEngine>();offline->prepare(song,root,48000,true);offline->setLoop(looping);offline->process(expected.data(),frames);double error=0;for(std::size_t i=0;i<heard.size();++i)error=std::max(error,std::abs(double(heard[i])-expected[i]));check(error<1e-6,"Background refill changed offline/timeline PCM");
  std::cout<<"TEMPO_REFILL_ENGINE scene="<<scene<<" looping="<<looping<<" onsets="<<sampler->preparedTempoStarts()<<" async="<<stats.taken<<" misses="<<sampler->tempoPreparationMisses()<<" pcmError="<<error<<" retired="<<stats.retired<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 }
 for(const bool looping:{false,true}){
  Document song;
  auto &channel=song.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=8;
  settings.rootHz=431.25;settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  song.patterns[0].notes.clear();
  constexpr unsigned count=160,loopFrames=48000;
  const unsigned frames=looping?2*loopFrames:loopFrames;
  if(looping){song.loopRange=true;song.loopEnd=Beat(2);}
  for(unsigned i=0;i<count;++i){
   song.patterns[0].notes.push_back({"pressure-"+std::to_string(i),Beat(4800+i*240,24000),
                                    Beat(96,24000),{PitchBinding::AbsoluteHz,431.25}});
  }
  auto engine=std::make_unique<AudioEngine>();engine->prepare(song,root,48000);engine->setLoop(looping);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Pressure source not sampler");
  std::vector<float> heard(frames*2),expected(frames*2);probe::Allocations trace;
  const auto clock=std::chrono::steady_clock::now();
  for(unsigned at=0;at<frames;){
   const auto n=std::min(256u,frames-at);
   probe::enter(&trace);engine->process(heard.data()+at*2,n);probe::leave();at+=n;
   std::this_thread::sleep_until(clock+std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(double(at)/48000)));
  }
  auto offline=std::make_unique<AudioEngine>();offline->prepare(song,root,48000,true);offline->setLoop(looping);
  offline->process(expected.data(),frames);
  const auto stats=sampler->tempoOnsetPoolStats();
  std::cout<<"TEMPO_REFILL_PRESSURE looping="<<looping<<" full="<<stats.full<<" starts="<<sampler->preparedTempoStarts()
           <<" async="<<stats.taken<<" misses="<<sampler->tempoPreparationMisses()
           <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
  check(stats.full>0,"Tempo pressure did not saturate the preparation queue");
  const auto expectedStarts=looping?2*count:count;
  check(sampler->preparedTempoStarts()==expectedStarts && sampler->tempoPreparationMisses()==0 &&
        stats.taken==expectedStarts-settings.tempoVoices && stats.failed==0,"Tempo pressure dropped an onset preparation");
  check(!trace.allocations && !trace.deallocations && !engine->takePluginProcessingError(),
        "Tempo pressure allocated, freed or failed on audio owner");
  check(heard==expected,"Tempo pressure retry changed offline/timeline PCM");
 }

 for(unsigned voiceLimit:{1u,32u}){
  Document song;
  song.bpm=60;
  auto &channel=song.channels[0];
  channel.kind="sampler";
  channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=voiceLimit;settings.rootHz=431.25;
  settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  constexpr unsigned burstStart=9600,spacing=32;
  const unsigned burstNotes=voiceLimit==1?8:40;
  const auto end=burstStart+burstNotes*spacing+256;
  const auto beat=[](unsigned at){return Beat(at,48000);};
  auto &notes=song.patterns[0].notes;
  // Consume the opening batch before the later burst. Otherwise 31 of
  // the 40 notes would already be prepared outside the refill pool.
  for(unsigned i=0;i<voiceLimit;++i)
   notes.push_back({"opening-"+std::to_string(i),beat(i*64),beat(voiceLimit==1?64:63),
                    {PitchBinding::AbsoluteHz,431.25}});
  for(unsigned i=0;i<burstNotes;++i)
   notes.push_back({"rapid-"+std::to_string(i),beat(burstStart+i*spacing),beat(spacing-1),
                    {PitchBinding::AbsoluteHz,405.+(voiceLimit==1?i:(i/8)%3)*11}});
  notes.push_back({"later",beat(burstStart+4800),beat(64),{PitchBinding::AbsoluteHz,431.25}});
  auto engine=std::make_unique<AudioEngine>();
  engine->setLoop(false);engine->prepare(song,root,48000);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(sampler && sampler->tempoPreparationCapacity()==voiceLimit,"Burst fixture changed the playback voice budget");
  check(sampler->tempoAuditionPitchCapacity()==std::min(voiceLimit,4u),
        "A full playback voice budget removed the reserved audition pitch slots");
  std::vector<float> heard(end*2),expected(end*2);
  probe::Allocations trace;
  probe::enter(&trace);
  engine->process(heard.data(),256);
  probe::leave();

  const auto plan=compilePlayback(song,48000);
  const PlaybackEvent *last=nullptr;
  for(const auto &event:plan.events)
   if(event.on && !event.pitch && !event.expression && event.frame==burstStart+4800)last=&event;
  check(last,"Burst fixture missing the distant onset");
  const TempoOnset distant{last->id,last->playback.scope,last->playback.originFrame,
                          std::int64_t(last->frame),last->historyAt(last->frame,48000).sampleOffsetSeconds,last->hz,0};
  const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(2);
  while(sampler->tempoOnsetPoolStats().prepared<burstNotes && std::chrono::steady_clock::now()<limit)
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const auto ahead=sampler->tempoOnsetPoolStats().prepared;
  check(!sampler->readyTempoOnset(distant),"A sparse distant note occupied a burst slot");
  for(unsigned at=256;at<end;){
   const auto n=std::min(256u,end-at);
   probe::enter(&trace);
   engine->process(heard.data()+at*2,n);
   probe::leave();
   at+=n;
  }
  auto offline=std::make_unique<AudioEngine>();
  offline->setLoop(false);offline->prepare(song,root,48000,true);offline->process(expected.data(),end);
  const auto stats=sampler->tempoOnsetPoolStats();
  std::cout<<"TEMPO_REFILL_BURST voices="<<voiceLimit
           <<" ahead="<<ahead<<" started="<<sampler->preparedTempoStarts()
           <<" taken="<<stats.taken<<" misses="<<sampler->tempoPreparationMisses()
           <<" pcmEqual="<<(heard==expected)<<" audioNew="<<trace.allocations
           <<" audioDelete="<<trace.deallocations<<std::endl;
  check(ahead==burstNotes && sampler->preparedTempoStarts()==burstNotes+voiceLimit &&
        stats.taken==burstNotes && !sampler->tempoPreparationMisses(),
        "A rapid score onset reached the audio callback without preparation");
  check(heard==expected && !trace.allocations && !trace.deallocations &&
        !engine->takePluginProcessingError(),"Prepared burst changed PCM or allocated on the audio owner");
  for(unsigned i=0;i<burstNotes;++i){
   const auto begin=heard.begin()+2*(burstStart+i*spacing);
   check(std::any_of(begin,begin+2*(spacing-1),[](float value){return std::abs(value)>1e-6f;}),
         "A prepared burst note did not emit any PCM in its scheduled window");
  }
 }
 for(unsigned index=0;index<27;++index){
  const bool capacityEdit=index==23 || index==24,burstHandoff=index==24;
  const bool distantIndependent=index>=25;
  const bool independentTempo=index==21 || index==22 || distantIndependent;
  const bool jointRelease=index>=15 && index<21;
  const auto scene=distantIndependent?index-25:capacityEdit?0:independentTempo?(index-21)*2:jointRelease?index-11:index;
  const bool releaseEdit=scene>=4 && scene<10,curveEdit=scene>=10,sameOnsets=releaseEdit || curveEdit;
  const bool looping=scene==1 || scene==6 || scene==12,cancelled=scene==2 || scene==7 || scene==13;
  const bool late=scene==3 || scene==9 || scene==14;
  const auto beat=[](unsigned frame){return Beat(frame,24000);};
  const unsigned onset=distantIndependent?6400:late || scene==8?800:1200;
  Document before;
  auto &channel=before.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);
  auto &settings=channel.sampler;settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=8;
  settings.rootHz=431.25;settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  const auto heldEnd=releaseEdit?(scene==5 || scene==6?1500u:onset):1900u;
  before.patterns[0].notes={{"held",Beat{},beat(heldEnd),{PitchBinding::AbsoluteHz,431.25}},
                            {"near",beat(sameOnsets?1570:onset),beat(300),{PitchBinding::AbsoluteHz,450}}};
  before.patterns[0].midiControls={{"held-gain",Beat{},channel.id,0,7,100,false},
                                  {"near-expression",beat(1320),channel.id,0,11,83,false}};
  if(scene==8)before.patterns[0].midiControls.clear();
  if(jointRelease){
   auto plain=channel;plain.id="plain";plain.sampler.tempoSync=false;
   before.patterns[0].notes.push_back({"plain-held",Beat{},beat(onset+40),
                                     {PitchBinding::AbsoluteHz,457},.5,plain.id});
   before.clips[0].channelId.clear();
   before.channels.push_back(std::move(plain));
  }
  if(independentTempo){
   auto other=channel;other.id="other-tempo";other.sampler.tempoVoices=2;
   for(unsigned i=0;i<3;++i)
    before.patterns[0].notes.push_back({"other-tempo-"+std::to_string(i),beat(1100+i*250),beat(50),
                                       {PitchBinding::AbsoluteHz,distantIndependent?453.125+i*2:431.25},.5,other.id});
   before.clips[0].channelId.clear();
   before.channels.push_back(std::move(other));
  }
  if(capacityEdit){
   settings.tempoVoices=2;
   before.patterns[0].notes[1].duration=beat(100);
   const std::array<unsigned,3> later{1500,burstHandoff?1700u:1900u,2250};
   for(auto at:later)
    before.patterns[0].notes.push_back({"capacity-"+std::to_string(at),beat(at),beat(50),
                                       {PitchBinding::AbsoluteHz,431.25},.5,channel.id});
  }
  if(curveEdit){
   auto &held=before.patterns[0].notes[0];
   if(scene==10 || scene==12)held.pitchCurve={{Beat{},0,true},{beat(onset),8,false}};
   if(scene!=10)held.pressureCurve={{Beat{},0,true},{beat(onset),.2,false}};
   if(scene!=10)held.brightnessCurve={{Beat{},64./127,true},{beat(onset),.6,false}};
  }
  if(looping){before.loopRange=true;before.loopEnd=beat(distantIndependent?8000:2200);}
  auto after=before;
  if(releaseEdit)after.patterns[0].notes[0].duration=beat(heldEnd==1500?onset:1500);
  else if(curveEdit){
   auto &held=after.patterns[0].notes[0];
   if(!held.pitchCurve.empty())held.pitchCurve.back().cents=80;
   if(!held.pressureCurve.empty())held.pressureCurve.back().value=.8;
   if(!held.brightnessCurve.empty())held.brightnessCurve.back().value=.15;
  }else after.patterns[0].notes[1].pitch.value=476;
  if(jointRelease)after.patterns[0].notes.back().duration=beat(onset+120);
  auto actual=std::make_unique<AudioEngine>(),original=std::make_unique<AudioEngine>(),revised=std::make_unique<AudioEngine>();
  actual->prepare(before,root,48000);original->prepare(before,root,48000,true);revised->prepare(after,root,48000,true);
  for(auto *engine:{actual.get(),original.get(),revised.get()})engine->setLoop(looping);
  auto *owner=dynamic_cast<SamplerInstrument *>(actual->instrument(0));
  auto *plainOwner=jointRelease?actual->instrument(1):nullptr;
  auto *otherOwner=independentTempo?dynamic_cast<SamplerInstrument *>(actual->instrument(1)):nullptr;
  std::array<float,512> a{},b{},c{};
  actual->process(a.data(),256);original->process(b.data(),256);revised->process(c.data(),256);
  check(a==b && b==c,"Nearby-edit references disagree before the change");
  if(independentTempo){
   check(otherOwner,"Independent tempo source missing");
   wait([&]{return otherOwner->tempoOnsetPoolStats().prepared>=1;});
  }
  PlaybackCompiler compiler;std::unique_ptr<PlaybackCompiler::Result> compiled;
  compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),actual->playbackCompileContext());
  wait([&]{compiled=compiler.take();return bool(compiled);});
  check(compiled->update && compiled->update->hasTimedTempoOnsets()==(!sameOnsets && !distantIndependent) &&
        compiled->update->futureNativeVoiceEvents==sameOnsets && compiled->update->safeUntil==onset,
        "Tempo edit selected the wrong preparation or deadline");
  const unsigned stagedOnsets=burstHandoff?3:2;
  if(capacityEdit)check(compiled->update->tempoLoopOnsets.size()==1 &&
      compiled->update->tempoLoopOnsets.front().batch &&
      compiled->update->tempoLoopOnsets.front().batch->entries.size()==stagedOnsets,
      "Dense tempo edit did not reserve enough onsets before refill");
  if(independentTempo && !distantIndependent)check(compiled->update->tempoLoopOnsets.size()==1 &&
      compiled->update->tempoLoopOnsets.front().channel==0,
      "Nearby edit attempted to stage an unchanged tempo track beyond its onset capacity");
  auto receipt=std::make_shared<LoopPlaybackPublication>();
  unsigned position=256;
  if(sameOnsets){
   check(compiled->error.empty() && !compiled->update->adoptionTime && compiled->update->tempoPreparationChanges==0,
         "Release-only edit did not preserve prepared starts");
   const auto arrival=late?onset:onset-1;
   while(position<arrival){
    const auto count=std::min(127u,arrival-position);
    actual->process(a.data(),count);original->process(b.data(),count);revised->process(c.data(),count);
    for(unsigned i=0;i<count*2;++i)check(a[i]==b[i] && b[i]==c[i],"Release-only references disagree before deadline");
    position+=count;
   }
   compiled->update->loopPublication=receipt;
   const auto outcome=actual->queueCompiledPlayback(compiled->update,compiled->generation);
   check(outcome==(late?PlaybackQueueResult::Unsafe:PlaybackQueueResult::Queued),"Release-only edit rejected before or accepted after deadline");
   if(cancelled)check(receipt->cancel(),"Release-only edit could not cancel");
  }else if(distantIndependent){
   check(compiled->error.empty() && !compiled->update->adoptionTime,
         "Distant tempo edit unexpectedly requires a timed handoff");
   check(actual->queueCompiledPlayback(compiled->update,compiled->generation)==PlaybackQueueResult::Queued,
         "Distant tempo edit could not queue");
  }else if(late)check(compiled->retryMidi && !compiled->update->adoptionTime,"Late nearby edit bypassed the deadline");
  else{
   check(compiled->error.empty() && compiled->update->adoptionTime && compiled->update->tempoLoopOnsets.front().batch,
         "Nearby edit did not complete preparation");
   compiled->update->loopPublication=receipt;
   check(actual->queueCompiledPlayback(compiled->update,compiled->generation)==PlaybackQueueResult::Queued,"Prepared nearby edit did not queue");
   if(cancelled)check(receipt->cancel(),"Nearby edit could not cancel");
  }
  probe::Allocations trace;
  const unsigned end=distantIndependent?7000:capacityEdit?2700:looping?4100:1850;
  const auto retiredBefore=owner->tempoOnsetPoolStats().retired;
  const auto otherRetiredBefore=otherOwner?otherOwner->tempoOnsetPoolStats().retired:0;
  double difference=0;
  for(unsigned at=position;at<end;){
   const auto count=std::min(127u,end-at);
   probe::enter(&trace);actual->process(a.data(),count);probe::leave();
   if(sameOnsets && at==position)check(owner->tempoOnsetPoolStats().retired==retiredBefore,
        "Release-only publication retired unchanged prepared onsets");
   original->process(b.data(),count);revised->process(c.data(),count);
   for(unsigned i=0;i<count*2;++i){
    check(std::abs(a[i]-(cancelled || late?b[i]:c[i]))<1e-6,"Nearby edit changed sample alignment or audible history");
    difference=std::max(difference,std::abs(double(b[i])-c[i]));
   }
   at+=count;
   if(distantIndependent && at==position+count){
    actual->mainThreadTick();
    check(!actual->playbackUpdatePending() && !actual->takePlanRejection() &&
          otherOwner->tempoOnsetPoolStats().retired==otherRetiredBefore,
          "Distant edit retired a ready onset on the unchanged track");
    wait([&]{return owner->tempoOnsetPoolStats().prepared>0;});
   }
   if((looping && sameOnsets) || capacityEdit)std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  actual->mainThreadTick();
  if(capacityEdit){
   check(owner->preparedTempoStarts()==5 && owner->tempoOnsetPoolStats().taken==4-stagedOnsets,
       "Later onsets did not use background refill after a bounded handoff");
   std::cout<<"TEMPO_REFILL_HANDOFF prepared=5 staged="<<stagedOnsets
            <<" deferred="<<4-stagedOnsets<<" missed=0\n";
  }
  if(otherOwner)check(otherOwner==actual->instrument(1) && otherOwner->preparedTempoStarts()==3 &&
      !otherOwner->tempoPreparationMisses() && otherOwner->tempoOnsetPoolStats().retired==otherRetiredBefore,
      "Nearby edit invalidated background preparations on the unchanged tempo track");
  check(difference>1e-5 && actual->instrument(0)==owner && (!jointRelease || actual->instrument(1)==plainOwner) &&
        !owner->tempoPreparationMisses() && !actual->takePlanRejection() &&
        !actual->takePluginProcessingError() && !trace.allocations && !trace.deallocations &&
        (distantIndependent || late ||
         receipt->phase()==(cancelled?LoopPlaybackPublication::Phase::Cancelled:LoopPlaybackPublication::Phase::Adopted)),
        "Nearby edit missed a prepared onset, stopped playback or allocated in the callback");
  std::cout<<"TEMPO_NEAR_EDIT looping="<<looping<<" cancelled="<<cancelled<<" late="<<late
           <<" releaseEdit="<<releaseEdit<<" curveEdit="<<curveEdit<<" jointRelease="<<jointRelease<<" independentTempo="<<independentTempo<<" distant="<<distantIndependent<<" hotNewDelete=0\n";
 }
}
static void sharedBurstPriming(TempoStretchVoice &reference,bool shiftProjectFrames=false){
 TempoOnsetPool pool(reference.unpreparedSibling(),1,431.25,0,128);
 const TempoOnset blocker{101,0,0,0,0,431.25,0};
 std::array<TempoOnset,5> notes{{
  {102,0,0,5000,0,440,0},{103,0,0,5000,0,453,0},
  {104,1,0,5000,0,440,0},{105,0,0,5000,.005,440,0},
  {106,0,0,5000,0,440,0}
 }};
 if(shiftProjectFrames)for(std::size_t i=0;i<notes.size();++i){
  const auto shift=std::int64_t(i)*16;
  notes[i].origin+=shift;
  notes[i].at+=shift;
  notes[i].offset+=.000007; // Keep input endpoints clear of integer rounding boundaries.
 }
 auto held=reference.unpreparedSibling();
 std::array<std::unique_ptr<TempoStretchVoice>,notes.size()> voices;
 for(auto &voice:voices)voice=reference.unpreparedSibling();
 check(pool.request(blocker),"Shared priming blocker was rejected");
 wait([&]{return pool.ready(blocker);});
 // Beyond the burst window of the blocker, none of these jobs can
 // claim a slot until all five are queued and the blocker is taken.
 for(const auto &key:notes)check(pool.request(key),"Shared priming request was rejected");
 check(pool.take(blocker,held),"Could not unblock shared priming requests");
 wait([&]{return std::all_of(notes.begin(),notes.end(),[&](const auto &key){return pool.ready(key);});});
 const auto stats=pool.stats();
 check(stats.prepared==6 && stats.reusedPriming==(reference.hasReusablePrimedOnset()?2u:0u) && !stats.failed,
       "Shared priming reused a mismatched onset or repeated a matching seek");
 probe::Allocations trace;
 for(std::size_t n=0;n<notes.size();++n){
  const auto &key=notes[n];
  check(reference.setOriginFrame(key.origin,key.offset) && reference.setPitchFactor(key.hz/431.25) && reference.seek(key.at),
        "Independent reference priming failed");
  std::array<float,2048> expected{},actual{};
  for(unsigned at=0;at<expected.size();at+=512)
   check(reference.process(std::span<float>(expected).subspan(at,512)),"Reference rendering failed");
  probe::enter(&trace);
  const auto taken=pool.take(key,voices[n]);
  bool rendered=taken;
  for(unsigned at=0;rendered && at<actual.size();at+=512)
   rendered=voices[n]->process(std::span<float>(actual).subspan(at,512));
  probe::leave();
  check(rendered && actual==expected && voices[n]->position()==reference.position(),
        "Shared priming changed the rendered onset or kept the donor clock");
  check(std::any_of(actual.begin(),actual.end(),[](float value){return std::abs(value)>.001f;}),
        "Shared priming fixture produced silence");
 }
 check(!trace.allocations && !trace.deallocations,"Shared priming allocated on the audio owner");
 std::cout<<"TEMPO_REFILL_SHARED_PRIMING shifted="<<shiftProjectFrames<<" reused="<<stats.reusedPriming
          <<" onsets=5 samplesPerOnset=2048 hotNewDelete=0\n";
}
static void recurringLoopPriming(TempoStretchVoice &reference){
 constexpr std::uint64_t loopEnd=12000;
 TempoOnsetPool pool(reference.unpreparedSibling(),1,431.25,0,128);
 auto active=reference.unpreparedSibling();
 struct Case {double hz,offset;std::uint64_t revision,end;bool reused;};
 const std::array cases{
  Case{440.,0,1,loopEnd,false}, Case{453.,0,1,loopEnd,false},
  Case{440.,0,1,loopEnd,true}, Case{453.,0,1,loopEnd,true},
  Case{440.,.005,1,loopEnd,false}, Case{458.,0,1,loopEnd,false},
  Case{465.,0,1,loopEnd,false}, Case{465.,0,1,loopEnd,false},
  Case{440.,.005,1,loopEnd,true}, Case{458.,0,1,loopEnd,true},
  Case{440.,0,2,loopEnd,true}, Case{453.,0,2,loopEnd,true},
  Case{440.,.005,2,loopEnd,true}, Case{458.,0,2,loopEnd,true},
  Case{440.,.006,2,loopEnd,false},
  Case{440.,0,2,loopEnd+500,false}, Case{440.,0,2,loopEnd+500,true},
  Case{440.,0,2,UINT64_MAX,false}
 };
 unsigned reused=0;
 probe::Allocations trace;
 for(std::size_t i=0;i<cases.size();++i){
  const auto &test=cases[i];
  const TempoOnset key{i+1,1,0,5000,test.offset,test.hz,(i+1)*loopEnd};
  if(i==10){
   // A matching DSP seed must not make the previous plan's already Ready
   // note handle adoptable. Keep its exact ID, pitch and timing on purpose.
   pool.advance(key.cycle,0,1,{},true,loopEnd);
   check(pool.request(key),"Cannot prepare the previous plan's loop note");
   wait([&]{return pool.ready(key);});
   ++reused;
   pool.advance(key.cycle,0,test.revision,{},true,loopEnd);
   check(!pool.ready(key) && !pool.take(key,active),"A previous plan's loop note crossed the revision");
  }
  pool.advance(key.cycle,0,test.revision,{},test.end!=UINT64_MAX,test.end);
  // Wait and consume after every request. No copies can come from the
  // queued-burst path when the next loop is submitted separately.
  check(pool.request(key),"Recurring loop onset request was rejected");
  wait([&]{return pool.ready(key);});
  check(reference.setOriginFrame(key.origin,key.offset) && reference.setPitchFactor(key.hz/431.25) &&
        reference.seek(key.at),"Recurring loop reference seek failed");
  reused+=test.reused;
  const auto stats=pool.stats();
  check(stats.prepared==i+1+(i>=10) && stats.reusedPriming==(reference.hasReusablePrimedOnset()?reused:0) &&
        !stats.failed,"Recurring loop reused the wrong state or ran an extra preroll");
  std::array<float,512> expected{},actual{};
  check(reference.process(expected),"Recurring loop reference rendering failed");
  probe::enter(&trace);
  const auto taken=pool.take(key,active);
  const auto rendered=taken && active->process(actual);
  probe::leave();
  check(rendered && actual==expected &&
        std::any_of(actual.begin(),actual.end(),[](float value){return std::abs(value)>.001f;}),
        "Recurring loop changed the onset audio");
 }
 check(!trace.allocations && !trace.deallocations,"Recurring loop allocated on the audio owner");
 std::cout<<"TEMPO_REFILL_LOOP_PRIMING requests="<<pool.stats().requests<<" reused="<<pool.stats().reusedPriming
          <<" samplesPerOnset=512 hotNewDelete=0\n";
}
static void recurringAuditionPriming(const std::shared_ptr<SampleAsset> &sample,double ratio){
 Document song;song.bpm=120*ratio;
 TempoStretchVoice reference(sample,TempoWarpMap(song,48000,120),256,true);
 TempoOnsetPool pool(reference.unpreparedSibling(),4,431.25,0);
 auto active=reference.unpreparedSibling();
 struct Case {double hz,offset;bool reused;};
 constexpr double startOffset=.000007,nextOffset=.005007;
 const std::array cases{
  Case{440,startOffset,false}, Case{466,startOffset,false}, Case{494,startOffset,false},
  Case{440,startOffset,true}, Case{466,startOffset,true}, Case{494,startOffset,true},
  Case{440,nextOffset,false}, Case{440,nextOffset,true}, Case{466,startOffset,true}
 };
 unsigned expectedReuse=0;
 probe::Allocations trace;
 for(std::size_t i=0;i<cases.size();++i){
  const auto &test=cases[i];
  const auto at=std::int64_t(512+i*64);
  const TempoOnset key{i+1,90+i,at,at,test.offset,test.hz,0,true};
  check(reference.setOriginFrame(at,test.offset) && reference.setPitchFactor(test.hz/431.25) && reference.seek(at),
        "Standalone audition reference failed to prime");
  const bool shouldReuse=test.reused && reference.hasReusablePrimedOnset();
  if(i==4){
   // A previous plan must invalidate the Ready handle even if its immutable
   // source analysis can be used to prepare the same newly submitted key.
   check(pool.request(key),"Cannot prime the previous audition generation");
   wait([&]{return pool.ready(key);});
   expectedReuse+=shouldReuse;
   check(pool.stats().reusedPriming==expectedReuse,"Prior audition generation did not reuse matching audio");
   pool.advance(0,at,1);
   check(!pool.ready(key) && !pool.take(key,active),"A previous audition handle survived the plan update");
  }
  check(pool.request(key),"Repeated audition request rejected");
  wait([&]{return pool.ready(key);});
  expectedReuse+=shouldReuse;
  check(pool.stats().reusedPriming==expectedReuse && !pool.stats().failed,
        "Audition reused a mismatched pitch or region, or missed the cached priming");
  std::array<float,512> expected{},actual{};
  check(reference.process(expected),"Audition reference failed to render");
  probe::enter(&trace);
  const auto rendered=pool.take(key,active) && active->process(actual);
  probe::leave();
  check(rendered && actual==expected && active->position()==reference.position(),
        "Audition seed reuse changed the samples or project position");
 }
 check(!trace.allocations && !trace.deallocations,"Audition snapshot transfer allocated on audio");
 pool.reset();
 const TempoOnset resetKey{10,99,1088,1088,startOffset,466,0,true};
 check(pool.request(resetKey),"Fresh audition after reset was rejected");
 wait([&]{return pool.ready(resetKey);});
 check(pool.stats().reusedPriming==expectedReuse,"Worker reset kept old audition priming");
 std::cout<<"TEMPO_AUDITION_REUSE ratio="<<ratio<<" requests="<<pool.stats().requests
          <<" reused="<<pool.stats().reusedPriming<<" compared=9 hotNewDelete=0\n";
}
static void distinctPitchChord(const std::shared_ptr<SampleAsset> &sample,bool audition,bool serial=false,bool immediate=false,bool layered=false){
 Document doc;doc.bpm=60;
 TempoStretchVoice reference(sample,TempoWarpMap(doc,48000,120),256,true);
 TempoOnsetPool pool(reference.unpreparedSibling(),4,431.25,0,audition || serial?0u:256u);
 std::array<TempoOnset,4> keys;
 constexpr std::array pitches{440.125,451.75,466.5,491.25};
 for(std::size_t i=0;i<keys.size();++i){
  const auto frame=std::int64_t(512+(audition?11*i:0));
  keys[i]={i+1,layered?93+i:93,frame,frame,.000007,pitches[layered && i==1?0:i],0,audition};
 }
 const auto requested=std::chrono::steady_clock::now();
 const bool staged=!audition && !serial && !immediate;
 probe::Allocations trace;
 probe::enter(&trace);
 const auto request=[&](const auto &key){return pool.tryRequest(key,staged)==TempoOnsetRequest::Accepted;};
 const auto accepted=std::all_of(keys.begin(),keys.end(),request);
 const auto deduplicated=!staged || request(keys.front());
 const auto visibleBeforeFlush=staged && std::any_of(keys.begin(),keys.end(),[&](const auto &key){return pool.ready(key);});
 pool.flushRequests();
 probe::leave();
 check(accepted && deduplicated && !visibleBeforeFlush,"Could not publish one distinct chord together");
 wait([&]{return std::all_of(keys.begin(),keys.end(),[&](const auto &key){return pool.ready(key);});});
 const auto readyMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-requested).count();
 auto active=reference.unpreparedSibling();
 const auto compareOnset=[&](const TempoOnset &key){
  check(reference.setOriginFrame(key.origin,key.offset) && reference.setPitchFactor(key.hz/431.25) &&
        reference.seek(key.at),"Distinct chord reference failed to prime");
  std::array<float,512> expected{},actual{};
  check(reference.process(expected),"Distinct chord reference failed to render");
  probe::enter(&trace);
  const auto rendered=pool.take(key,active) && active->process(actual);
  probe::leave();
  check(rendered && actual==expected && active->position()==reference.position(),
        "Background chord changed pitch, samples or the onset position");
 };
 for(const auto &key:keys)compareOnset(key);
 const auto stats=pool.stats();
 check(stats.taken==keys.size() && stats.requests==keys.size() && !stats.failed && !stats.expired,
       "Distinct chord did not complete four unique preparations");
 // Enqueue the next chord, then cancel only its middle key. Even if the
 // worker already claimed it, unrelated ready nodes remain deliverable.
 auto cancelledKeys=keys;
 for(auto &key:cancelledKeys){key.id+=keys.size();key.at+=256;key.origin+=256;}
 probe::enter(&trace);
 const auto queued=std::all_of(cancelledKeys.begin(),cancelledKeys.end(),request);
 const auto cancelled=pool.cancel(cancelledKeys[1]);
 pool.flushRequests();
 probe::leave();
 check(queued && cancelled,"Could not cancel a single chord key");
 wait([&]{return pool.ready(cancelledKeys[0]) && pool.ready(cancelledKeys[2]) && pool.ready(cancelledKeys[3]);});
 check(!pool.ready(cancelledKeys[1]) && !pool.take(cancelledKeys[1],active),
       "Cancelled key escaped its background preparation");
 check(!trace.allocations && !trace.deallocations,"Distinct chord allocated on audio");
 const auto parallel=audition?stats.parallelAuditionStarts:stats.parallelScoreStarts;
 check(!(serial && parallel),"Serial score chord started a parallel batch");
 if(layered){
  check(stats.reusedPriming>=1,"Layered score chord did not share its repeated onset");
  if(std::thread::hardware_concurrency()>=6)
   check(parallel==3,"Repeated pitch or overlapping clips serialized independent spectral starts");
 }
 unsigned compared=2048;
 if(staged && std::thread::hardware_concurrency()>=6){
  // Reset the coordinator with prepared nodes still outstanding, then
  // submit shifted, detuned notes through the same shared helpers.
  pool.reset();
  const auto previous=pool.stats().parallelScoreStarts;
  for(auto &key:keys){key.id+=8;key.at+=1024;key.origin+=1024;key.hz+=.125;}
  probe::enter(&trace);
  const bool restarted=std::all_of(keys.begin(),keys.end(),request);
  pool.flushRequests();
  probe::leave();
  check(restarted,"Reset score pool refused its next chord");
  wait([&]{return pool.stats().parallelScoreStarts>=previous+3;});
  for(const auto &key:keys){
   wait([&]{return pool.ready(key);});
   compareOnset(key);
  }
  check(!trace.allocations && !trace.deallocations,"Reused chord helpers allocated on audio");
  compared+=2048;
 }
 std::cout<<(audition?"TEMPO_AUDITION_CHORD":"TEMPO_SCORE_CHORD")<<" staged="<<staged<<" readyMs="<<readyMs<<" parallel="<<parallel
          <<" compared="<<compared<<" hotNewDelete=0\n";
}
static void independentlyPublishedChord(const std::shared_ptr<SampleAsset> &sample){
 if(std::thread::hardware_concurrency()<6)return;
 Document doc;doc.bpm=120;
 TempoStretchVoice reference(sample,TempoWarpMap(doc,48000,120),256,true);
 const TempoOnset readyFirst{1,77,0,4800,0,431.25,0};
 const TempoOnset inFlight{2,77,0,4800,0,448.75,0};
 const TempoOnset remaining{3,77,0,4800,0,515.125,0};
 auto fast=reference.unpreparedSibling(),slow=reference.unpreparedSibling();
 for(unsigned attempt=0;attempt<4;++attempt){
  TempoOnsetPool pool(reference.unpreparedSibling(),3,431.25,0,512);
  check(pool.tryRequest(readyFirst,true)==TempoOnsetRequest::Accepted &&
        pool.tryRequest(inFlight,true)==TempoOnsetRequest::Accepted &&
        pool.tryRequest(remaining,true)==TempoOnsetRequest::Accepted,"Early chord fixture could not stage all pitches");
  pool.flushRequests();
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
  bool takenEarly=false;
  probe::Allocations trace;
  while(!pool.stats().parallelScoreStarts && std::chrono::steady_clock::now()<deadline){
   if(pool.ready(readyFirst) && !pool.stats().parallelScoreStarts){
    probe::enter(&trace);
    takenEarly=pool.take(readyFirst,fast);
    const bool cancelled=pool.cancel(inFlight);
    const bool backdatedCancel=pool.cancel(readyFirst);
    probe::leave();
    check(takenEarly && cancelled && !backdatedCancel,"Early handoff lost its ready note or pending cancellation");
    break;
   }
   std::this_thread::yield();
  }
  if(!takenEarly)continue;
  wait([&]{return pool.ready(remaining) && pool.stats().parallelScoreStarts;});
  probe::enter(&trace);
  const bool rest=pool.take(remaining,slow) && !pool.ready(inFlight);
  probe::leave();
  check(rest && pool.stats().taken==2 && pool.stats().cancelled==1 &&
        !trace.allocations && !trace.deallocations,"Early publication changed cancellation or real-time ownership");
  for(const auto *key:{&readyFirst,&remaining}){
   auto &voice=key==&readyFirst?fast:slow;
   std::array<float,512> actual{},expected{};
   check(reference.setOriginFrame(key->origin,key->offset) && reference.setPitchFactor(key->hz/431.25) &&
         reference.seek(key->at) && voice->process(actual) && reference.process(expected) && actual==expected,
         "Early chord publication changed PCM");
  }
  std::cout<<"PASS a completed pitch transfers before its chord finishes; pending cancellation and PCM preserved\n";
  return;
 }
 check(false,"No completed pitch was released before the whole chord finished");
}
int main(int argc,char **argv){try{
 const auto mode=argc==3?std::string_view(argv[2]):std::string_view{};
 check(argc==2 || (argc==3 && (mode=="--audition-chord" || mode=="--score-chord" || mode=="--score-chord-immediate" || mode=="--score-chord-serial" || mode=="--late-score-edit" || mode=="--late-loop-switch" || mode=="--early-score-publish" || mode=="--ready-score-donor")),
       "Output directory and optional chord scenario required");
 auto sample=tone();
 if(argc==2 || mode=="--early-score-publish")independentlyPublishedChord(sample);
 if(mode=="--late-score-edit" || mode=="--late-loop-switch" || mode=="--ready-score-donor"){
  engineScenes(std::filesystem::absolute(argv[1]),*sample,mode);return 0;
 }
 Document doc;doc.bpm=30;const TempoWarpMap map(doc,48000,120);
 if(argc==2 || mode=="--audition-chord")distinctPitchChord(sample,true);
 if(argc==2 || mode=="--score-chord" || mode=="--score-chord-immediate" || mode=="--score-chord-serial")
  distinctPitchChord(sample,false,mode=="--score-chord-serial",mode=="--score-chord-immediate");
 if(argc==2)distinctPitchChord(sample,false,false,false,true);
 if(argc==3)return 0;
 auto reference=std::make_unique<TempoStretchVoice>(sample,map,256,true);TempoOnsetPool pool(reference->unpreparedSibling(),2,431.25,0);
 auto active=reference->unpreparedSibling();std::array<float,512> expected{},actual{};probe::Allocations trace;
 for(unsigned note=0;note<12;++note){
  const TempoOnset key{note+1,77,0,4800+std::int64_t(note)*64,.01,431.25+note*.125,0};
  pool.advance(0,key.at);check(pool.request(key),"Background request rejected");for(unsigned duplicate=0;duplicate<20;++duplicate)check(pool.request(key),"Pending request dedup failed");wait([&]{return pool.ready(key);});
  auto wrong=key;wrong.hz+=.0001;check(!pool.take(wrong,active),"Wrong-frequency state consumed");
  probe::enter(&trace);const bool taken=pool.take(key,active);probe::leave();check(taken,"Ready state not transferred");
  check(reference->setOriginFrame(key.origin,key.offset) && reference->setPitchFactor(key.hz/431.25) && reference->seek(key.at),"Reference start failed");
  for(unsigned block=0;block<12;++block){check(active->process(actual) && reference->process(expected),"Refill processing failed");check(actual==expected,"Recycled/background state changed PCM at extreme stretch");}
 }
 check(pool.stats().taken==12 && pool.stats().requests==12 && pool.stats().failed==0,"Bounded refill or exact-key dedup counts differ");check(trace.allocations==0 && trace.deallocations==0,"Audio ownership transfer allocated/freed a processor");
 check(reference->seek(4800),"Could not ready the shared priming reference");
 sharedBurstPriming(*reference);
 for(const auto bpm:{60.,120.,240.}){
  Document constantTempo;
  constantTempo.bpm=bpm;
  TempoStretchVoice shifted(sample,TempoWarpMap(constantTempo,48000,120),256,true);
  check(shifted.setOriginFrame(0,0) && shifted.setPitchFactor(440./431.25) && shifted.seek(4800),
        "Could not ready the shifted priming reference");
  sharedBurstPriming(shifted,true);
 }
 recurringLoopPriming(*reference);
 {
  TempoOnsetPool independent(reference->unpreparedSibling(),2,431.25,0);
  const TempoOnset live{701,900,0,0,0,431.25,0,true},timeline{702,900,0,12000,0,440,0},pending{703,900,0,0,0,442,0,true};
  independent.advance(0,0,10,90);check(independent.request(live) && independent.request(timeline),"Independent revisions fixture rejected");
  wait([&]{return independent.ready(live) && independent.ready(timeline);});check(independent.request(pending),"Pending audition rejected");
  probe::enter(&trace);independent.advance(2,96000,11,90);probe::leave();
  check(independent.ready(live) && !independent.ready(timeline),"Timeline edit invalidated an unrelated audition or retained obsolete timeline state");
  for(unsigned i=0;i<20;++i)check(independent.request(pending),"Audition dedup failed after timeline edit");
  wait([&]{return independent.ready(pending);});check(independent.stats().requests==3,"Timeline revision requeued a live preparation");
  probe::enter(&trace);check(independent.cancel(pending) && !independent.take(pending,active),"Audition cancellation lost its revision after edit");independent.advance(2,96000,11,91);probe::leave();
  check(!independent.ready(live),"New input session retained an old audition");
  check(independent.request(live),"New audition session cannot reuse a key");wait([&]{return independent.ready(live);});check(independent.take(live,active),"New input revision not consumable");
 }
 {
  TempoOnsetPool toggle(reference->unpreparedSibling(),1,431.25,0);
  const TempoOnset current{770,1,0,1000,0,431.25,0};
  const TempoOnset future{771,1,0,1000,0,440,1};
  check(toggle.request(current),"Loop toggle fixture rejected the current onset");
  wait([&]{return toggle.ready(current);});
  const TempoOnset laterCurrent{772,1,0,1200,0,442,0};
  check(toggle.request(future) && toggle.request(laterCurrent),"Loop toggle fixture rejected a queued onset");
  probe::enter(&trace);
  toggle.advance(0,0,0,{},false);
  toggle.advance(0,0,0,{},true);
  const bool refilled=toggle.request(future),retained=toggle.ready(current);
  probe::leave();
  check(refilled && retained && toggle.stats().requests==4 && toggle.stats().cancelled==1,
        "A cancelled future onset survived quick loop re-enable or the current onset was lost");
  check(toggle.take(current,active),"Current onset could not be taken after the toggle");
  wait([&]{return toggle.ready(laterCurrent);});
  check(toggle.take(laterCurrent,active),"Loop toggle discarded a queued current-cycle onset");
  wait([&]{return toggle.ready(future);});
  check(toggle.stats().prepared==3 && toggle.take(future,active),
        "The replacement future onset was not prepared exactly once");
  check(!trace.allocations && !trace.deallocations,"Loop cancellation allocated on audio owner");
 }

 {
  TempoOnsetPool seam(reference->unpreparedSibling(),1,431.25,0,2400);
  constexpr std::uint64_t loopEnd=16000;
  const TempoOnset before{7901,88,15880,15880,0,431.25,0};
  const TempoOnset after{7902,88,120,120,0,440,loopEnd};
  seam.advance(0,0,0,{},true,loopEnd);
  check(seam.request(before) && seam.request(after),"Could not reserve the loop seam burst");
  wait([&]{return seam.ready(before) && seam.ready(after);});
  // The extra slot obeys the same cancellation and ownership rules as a regular one.
  probe::enter(&trace);
  seam.advance(0,0,0,{},false,UINT64_MAX);
  const auto retained=seam.ready(before),removed=!seam.ready(after),taken=seam.take(before,active);
  probe::leave();
  check(retained && removed && taken && seam.stats().retired==1,
        "Loop toggle retained the reserved future onset or lost the current note");
  check(!trace.allocations && !trace.deallocations,"Bursted loop cancellation changed audio-thread ownership");
 }
 {
  TempoOnsetPool score(reference->unpreparedSibling(),1,431.25,0,2400);
  std::array<TempoOnset,5> bends{};
  std::array<TempoOnset,9> notes{};
  for(std::size_t i=0;i<bends.size();++i)
   bends[i]={8100+i,88,0,1000+std::int64_t(i)*32,0,440,0,false,true};
  for(std::size_t i=0;i<notes.size();++i){
   const auto at=8000+std::int64_t(i)*32;
   notes[i]={8110+i,88,at,at,0,442,0};
  }
  probe::enter(&trace);
  const auto submittedBends=std::all_of(bends.begin(),bends.end(),[&](const auto &key){return score.request(key);});
  const auto submittedNotes=std::all_of(notes.begin(),notes.end(),[&](const auto &key){return score.request(key);});
  probe::leave();
  check(submittedBends && submittedNotes,"The mixed bend and onset requests were rejected");
  wait([&]{return std::all_of(notes.begin(),notes.end(),[&](const auto &key){return score.ready(key);});});
  check(std::all_of(bends.begin(),bends.end()-1,[&](const auto &key){return score.ready(key);}) &&
        !score.ready(bends.back()) && score.stats().full==1,
        "A fifth score bend took a Note On slot or did not yield to the later burst");
  probe::enter(&trace);
  const auto taken=score.take(notes.front(),active);
  probe::leave();
  check(taken && !trace.allocations && !trace.deallocations,
        "Mixed score preparation changed audio-thread ownership");
  const auto &first=notes.front();
  check(reference->setOriginFrame(first.origin,first.offset) && reference->setPitchFactor(first.hz/431.25) &&
        reference->seek(first.at) && active->process(actual) && reference->process(expected) &&
        actual==expected,"Separating score bend capacity changed Note On PCM");
  std::cout<<"TEMPO_SCORE_PITCH_RESERVATION bends=4 skipped=1 noteOn=9 pcmExact=1 hotNewDelete=0\n";
 }
 {
  TempoOnsetPool audition(reference->unpreparedSibling(),32,431.25,0,0,4);
  std::array<TempoOnset,4> pitch{};
  for(unsigned i=0;i<pitch.size();++i){
   pitch[i]={8200u+i,88,0,64,0,442.,0,true,true};
   check(audition.request(pitch[i]),"Full-polyphony audition rejected its reserved pitch preparation");
  }
  const TempoOnset note{8300,88,0,0,0,431.25,0,true};
  check(audition.request(note),"Reserved optional pitches blocked regular audition preparation");
  wait([&]{return std::all_of(pitch.begin(),pitch.end(),[&](const auto &key){return audition.ready(key);}) &&
                  audition.ready(note);});
  probe::enter(&trace);
  bool consumed=audition.take(note,active);
  for(const auto &key:pitch)consumed=audition.take(key,active) && consumed;
  probe::leave();
  check(consumed && audition.stats().taken==5 && !trace.allocations && !trace.deallocations,
        "Full-polyphony audition pitch reservations changed audio-thread ownership");
 }
 // A reset discards in-flight requests and leaves the processor pool reusable.
 TempoOnset next{77,88,0,9600,0,440,1};check(pool.request(next),"Next cycle request rejected");pool.reset();check(!pool.ready(next),"Reset retained a stale ready state");check(pool.request(next),"Reset pool cannot accept new work");wait([&]{return pool.ready(next);});check(pool.take(next,active),"Next-cycle transfer failed");
 pool.reset();pool.advance(0,0,17);TempoOnset revision{78,88,0,12000,0,440,0};check(pool.request(revision),"Revision request rejected");wait([&]{return pool.ready(revision);});
 probe::enter(&trace);pool.advance(0,0,18);probe::leave();check(!pool.ready(revision),"Plan revision retained an obsolete ready state");check(pool.request(revision),"Revision change incorrectly deduplicated against the old plan");wait([&]{return pool.ready(revision);});check(pool.take(revision,active),"New revision state failed to transfer");
 {
  TempoOnsetPool pressure(reference->unpreparedSibling(),1,431.25,0);unsigned accepted=0;bool overflow=false;
  probe::enter(&trace);for(unsigned i=0;i<1000;++i){TempoOnset key{i+1,99,0,1000000+std::int64_t(i),0,431.25,0};if(pressure.request(key))++accepted;else{overflow=true;break;}}probe::leave();check(overflow && pressure.stats().full>0,"Bounded request queue failed to report pressure");
  const auto saturated=pressure.stats();
  const TempoOnset first{1,99,0,1000000,0,431.25,0};
  const TempoOnset last{accepted,99,0,1000000+std::int64_t(accepted)-1,0,431.25,0};
  probe::enter(&trace);
  const bool firstFound=pressure.request(first),lastFound=pressure.request(last);
  probe::leave();
  const auto dedup=pressure.stats();
  check(firstFound && lastFound && dedup.requests==saturated.requests && dedup.full==saturated.full,
        "Duplicate first or last onset consumed a saturated queue slot");
  pressure.advance(1,0);wait([&]{const auto s=pressure.stats();return s.prepared+s.expired+s.failed>=accepted;});check(!pressure.ready({1,99,0,1000000,0,431.25,0}),"Expired cycle remained consumable");
  TempoOnset valid{2000,99,0,4800,0,431.25,1};check(pressure.request(valid),"Queue failed to recover after stale requests");wait([&]{return pressure.ready(valid);});
 }
 check(trace.allocations==0 && trace.deallocations==0,"Queue pressure performed audio allocation/deallocation");
 for(unsigned repeat=0;repeat<24;++repeat){
  TempoOnsetPool stopping(reference->unpreparedSibling(),1,431.25,0);
  check(stopping.request({1,1,0,4800,0,431.25,0}),"Lifecycle request failed");
  if(repeat%3==0){
   stopping.reset();
   check(stopping.request({2,1,0,4800,0,431.25,0}),"Lifecycle request after reset failed");
  }
 }
 {
  TempoOnsetPool live(reference->unpreparedSibling(),1,431.25,0);
  TempoOnset first{501,1,0,0,0,431.25,0,true},later{502,1,0,0,0,440,0,true};
  live.advance(7,96000,3);check(live.request(first),"Audition request expired against playback clock");wait([&]{return live.ready(first);});
  check(live.request(later),"Blocked audition request rejected");
  probe::enter(&trace);const bool cancelled=live.cancel(later);probe::leave();check(cancelled && !live.ready(later),"Pending audition cancellation failed");
  check(live.take(first,active),"Audition state expired while awaiting input");
  check(live.request(later),"Cancelled request prevented a fresh exact-key request");wait([&]{return live.ready(later);});
  check(live.stats().prepared==2,"Cancelled blocked audition was prepared or resurrected");
  probe::enter(&trace);check(live.cancel(later) && !live.take(later,active),"Ready audition cancellation failed");probe::leave();
  check(live.request(first),"Ready cancellation prevented later pool reuse");wait([&]{return live.ready(first);});
  live.advance(7,96000,4);check(!live.ready(first),"Audition survived a playback generation change");
  live.reset();check(live.request(first),"Reset retained cancellation tags");wait([&]{return live.ready(first);});check(live.take(first,active),"Reset audition transfer failed");
 }
 {
  TempoOnsetPool wrap(reference->unpreparedSibling(),2,431.25,0);
  const TempoOnset retained{9001,1,0,0,0,431.25,0,true};
  check(wrap.request(retained),"Retained wrap fixture rejected");wait([&]{return wrap.ready(retained);});
  for(unsigned i=2;i<=128;++i){TempoOnset key{9000+i,1,0,0,0,431.25,0,true};check(wrap.request(key),"Wrap refill rejected");wait([&]{return wrap.ready(key);});check(wrap.take(key,active),"Wrap refill transfer failed");}
  const TempoOnset blocker{9129,1,0,0,0,431.25,0,true},victim{9130,1,0,0,0,440,0,true},fresh{9131,1,0,0,0,442,0,true};
  check(wrap.request(blocker),"Wrap blocker rejected");wait([&]{return wrap.ready(blocker);});
  check(wrap.request(victim),"Wrap pending request rejected");
  probe::enter(&trace);const auto pendingCancelled=wrap.cancel(victim),readyCancelled=wrap.cancel(retained);probe::leave();
  check(pendingCancelled && readyCancelled && wrap.take(blocker,active),"Wrap cancellation setup failed");
  check(wrap.request(fresh),"Wrap recovery rejected");wait([&]{return wrap.ready(fresh);});
  check(!wrap.ready(victim) && wrap.stats().prepared==130 && wrap.stats().cancelled==2 && !wrap.stats().failed,
        "Cancelling an old Ready node overwrote a newer pending cancellation after ring wrap");
 }
 check(trace.allocations==0 && trace.deallocations==0,"Audition cancellation allocated or destroyed DSP on audio");
 for(double ratio:{.5,1.,2.})recurringAuditionPriming(sample,ratio);
 engineScenes(std::filesystem::absolute(argv[1]),*sample);
 std::cout<<"PASS tempo onset pool: 12 refills beyond capacity, exact-key dedup, continuous-frequency PCM identity at 0.25 tempo, no audio allocations, reset/cycle cancellation, bounded queue recovery and pending-worker destruction\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<std::endl;return 1;}}
