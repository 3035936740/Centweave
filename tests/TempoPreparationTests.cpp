// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/SamplerTempoPreparation.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "engine/TempoWarp.h"
#include "core/Paths.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/TempoOnsetPool.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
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
static void write(const std::filesystem::path &file){SF_INFO info{};info.channels=2;info.samplerate=48000;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
 auto *f=sf_wchar_open(file.c_str(),SFM_WRITE,&info);
#else
 auto *f=sf_open(file.c_str(),SFM_WRITE,&info);
#endif
 check(f,"Cannot create preparation fixture");std::vector<float> audio(48000*6);
 for(unsigned i=0;i<48000*3;++i){const auto v=float((.05+.15*std::exp(-std::pow((double(i)/48000-.7)/.05,2)))*std::sin(2*std::numbers::pi*431.25*i/48000));audio[i*2]=v;audio[i*2+1]=-.6f*v;}
 const auto n=sf_writef_float(f,audio.data(),48000*3);const auto closed=sf_close(f);check(n==48000*3 && !closed,"Preparation fixture incomplete");}
static void start(SamplerInstrument &sampler,const TempoOnset &key){
 const PlaybackVoiceIdentity identity{key.scope,key.cycle,key.origin,0,true};const auto age=double(key.at-key.origin)/48000;
 sampler.prepareTempoContext(key.id,identity,key.at,{age,key.hz*age,key.offset});check(sampler.noteOn(key.id,key.hz,.7),"Prepared onset rejected");
}
static double compare(SamplerInstrument &a,SamplerInstrument &b){std::array<float,274> x{},y{};double error=0;for(unsigned block=0;block<40;++block){a.render(x.data(),137);b.render(y.data(),137);for(unsigned i=0;i<x.size();++i)error=std::max(error,std::abs(double(x[i])-y[i]));}return error;}
static void checkPreparedPitchTransition(const std::filesystem::path &file,unsigned bendAt){
 constexpr unsigned rate=48000,block=256,total=2048;
 Document song;song.masterGain=1;
 auto &track=song.channels.front();
 track.kind="sampler";track.asset=pathToUtf8(file);
 auto &settings=track.sampler;
 settings.rootHz=431.25;settings.tempoSync=true;settings.tempoVoices=1;settings.sourceBpm=120;
 settings.attack=settings.decay=0;settings.sustain=1;settings.loop=true;
 auto &note=song.patterns.front().notes.emplace_back();
 note.id="scheduled-pitch";note.channelId=track.id;note.duration=Beat(2200,24000);
 note.pitch={PitchBinding::AbsoluteHz,settings.rootHz};note.velocity=.7;note.sampleOffsetSeconds=.012;
 note.pitchCurve={{Beat{},0,true},{Beat(bendAt,24000),80,true},
                  {Beat(bendAt+64,24000),0,true},{Beat(bendAt+128,24000),-90,true}};
 const auto plan=compilePlayback(song,rate);
 const auto pitchEvent=std::ranges::find_if(plan.events,[](const auto &event){return event.tempoPitchFromIdentity;});
 check(pitchEvent!=plan.events.end() && pitchEvent->frame==bendAt &&
       std::ranges::count_if(plan.events,[](const auto &event){return event.tempoPitchFromIdentity;})==2,
       "The score did not identify both departures from the original pitch");
 auto engine=std::make_unique<AudioEngine>();engine->setLoop(false);engine->prepare(song,file.parent_path(),rate);
 auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 check(sampler,"Engine did not create the Tempo sampler");
 std::array<float,total*2> actual{},expected{};
 probe::Allocations trace;
 for(unsigned at=0;at<total;at+=block){
  probe::enter(&trace);
  engine->process(actual.data()+at*2,block);
  probe::leave();
  if(!at && bendAt>=block){
   const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
   while(!sampler->tempoOnsetPoolStats().prepared){
    check(std::chrono::steady_clock::now()<deadline,"Scheduled pitch transition was never prepared");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
   }
  }
 }
 check(sampler->preparedTempoStarts()==1 && sampler->preparedTempoPitchStarts()==1 &&
       !sampler->tempoPreparationMisses() && !engine->takePluginProcessingError(),
       "The score missed the prepared pitch handoff or replaced an already spectral voice");
 check(!trace.allocations && !trace.deallocations,"Pitch handoff changed heap ownership on the callback");
 auto reference=std::make_unique<SamplerInstrument>(file,rate,settings,true,SampleLoadMode::Automatic,&song);
 unsigned at=0;
 for(const auto &event:plan.events){
  if(event.frame>=total)break;
  while(at<event.frame){
   const auto frames=std::min<std::uint64_t>(block,event.frame-at);
   reference->render(expected.data()+at*2,int(frames));
   at+=unsigned(frames);
  }
  // Match the score's note-volume events while keeping pitch changes synchronous.
  if(event.expression)dispatchExpression(*reference,event);
  else if(event.pitch)reference->setPitch(event.id,event.hz); // Original synchronous transition.
  else if(event.on)check(restorePlaybackNote(*reference,event,event.frame,rate,0),"Reference Note On failed");
 }
 while(at<total){
  const auto frames=std::min(block,total-at);
  reference->render(expected.data()+at*2,int(frames));
  at+=frames;
 }
 double maxError=0;
 for(std::size_t i=0;i<actual.size();++i)maxError=std::max(maxError,std::abs(double(actual[i])-expected[i]));
 check(maxError<=1e-6 && std::abs(actual.back())>1e-6,"Prepared pitch handoff changed audio or the score clock");
 std::cout<<"TEMPO_PREPARED_PITCH frame="<<bendAt<<" preparedPitch="<<sampler->preparedTempoPitchStarts()
          <<" pcmError="<<maxError<<" hotNewDelete=0\n";
}
static void checkLateLoopPitchHandoffs(const std::filesystem::path &file){
 constexpr unsigned rate=48000,block=256,voices=4;
 constexpr auto beforeWrap=11936u,loopEntrance=6000u,firstBend=loopEntrance+64;
 Document song;
 song.masterGain=1;
 song.loopRange=true;song.loopStart=Beat(1,4);song.loopEnd=Beat(1,2);
 auto &channel=song.channels.front();
 channel.kind="sampler";channel.asset=pathToUtf8(file);
 auto &settings=channel.sampler;
 settings.tempoSync=true;settings.tempoVoices=voices;settings.rootHz=431.25;settings.sourceBpm=120;
 settings.attack=settings.decay=settings.release=0;settings.sustain=1;
 for(unsigned i=0;i<voices;++i){
  auto &note=song.patterns.front().notes.emplace_back();
  note.id="loop-pitch-"+std::to_string(i);note.channelId=channel.id;
  note.start=song.loopStart;note.duration=Beat(1,8);note.velocity=.35;
  note.pitch={PitchBinding::AbsoluteHz,settings.rootHz};
  note.sampleOffsetSeconds=.005*i;
  note.pitchCurve={{Beat{},0,true},{Beat(64,24000),43.+21.*i,true}};
 }
 const auto plan=compilePlayback(song,rate);
 check(std::ranges::count_if(plan.events,[](const auto &event){
  return event.tempoPitchFromIdentity && event.frame==firstBend;
 })==voices,"Fixture must schedule four simultaneous first bends");
 auto live=std::make_unique<AudioEngine>();
 auto reference=std::make_unique<AudioEngine>();
 for(auto *engine:{live.get(),reference.get()}){
  engine->setLoop(false);
  engine->prepare(song,file.parent_path(),rate,engine==reference.get());
  engine->seek(beforeWrap);
 }
 auto *sampler=dynamic_cast<SamplerInstrument *>(live->instrument(0));
 check(sampler,"Loop preparation fixture lost its sampler");
 std::array<float,block*2> actual{},expected{};
 probe::Allocations trace;
 for(unsigned pass=1;pass<=2;++pass){
  live->setLoop(true);reference->setLoop(true);
  probe::enter(&trace);
  live->process(actual.data(),block);
  probe::leave();
  reference->process(expected.data(),block);
  check(actual==expected && live->position()==6192 &&
        std::ranges::any_of(actual.begin()+256,actual.end(),[](float value){return value!=0;}),
        "Late loop pitch handoff changed audio or position");
  std::cout<<"TEMPO_LATE_LOOP_PITCH_SEAM pass="<<pass<<" bends="<<sampler->preparedTempoPitchStarts()
           <<" preparedNotes="<<sampler->preparedTempoStarts()<<" noteMisses="<<sampler->tempoPreparationMisses()<<std::endl;
  check(sampler->preparedTempoPitchStarts()==pass*voices && !live->takePluginProcessingError(),
        "Late loop pitch handoff ran a cold bend on the audio owner");
  if(pass==2)break;
  live->setLoop(false);reference->setLoop(false);
  while(live->position()<beforeWrap){
   const auto frames=unsigned(std::min<std::uint64_t>(block,beforeWrap-live->position()));
   live->process(actual.data(),frames);reference->process(expected.data(),frames);
   check(std::equal(actual.begin(),actual.begin()+frames*2,expected.begin()),
         "Linear playback after the first loop handoff changed audio");
  }
 }
 check(!trace.allocations && !trace.deallocations,"Loop pitch handoff changed heap ownership");
 std::cout<<"TEMPO_LATE_LOOP_PITCH seams=2 prepared="<<sampler->preparedTempoPitchStarts()
          <<" pcmEqual=1 hotNewDelete=0"<<std::endl;
}
static void checkPitchPreparationKeepsOnsetSlots(const std::filesystem::path &file){
 Document song;
 SamplerSettings settings;
 settings.tempoSync=true;settings.sourceBpm=song.bpm;settings.tempoVoices=1;settings.rootHz=431.25;
 auto sampler=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&song);
 RenderPlan plan;
 constexpr unsigned count=1+SamplerInstrument::maxExtraOpeningTempoStarts;
 PlaybackEvent pendingPitch{16,400,440,.5,false,0,true};
 pendingPitch.tempoPitchFromIdentity=true;
 plan.events.push_back(pendingPitch);
 for(unsigned i=0;i<count;++i)
  plan.events.push_back({32u+i*16u,401u+i,431.25,.5,true});
 PlaybackCancellation cancel;
 prepareSamplerTempoHandoff(*sampler,plan,48000,0,0,256,false,cancel);
 for(unsigned i=0;i<count;++i){
  const auto at=32+std::int64_t(i)*16;
  check(sampler->readyTempoOnset({401u+i,0,at,at,0,431.25,0}),
        "An optional pitch preparation displaced a required Note On");
 }
 check(!sampler->readyTempoOnset({400,0,16,16,0,440,0,false,true}),
       "The pitch handoff consumed a reserved note slot");
 std::cout<<"TEMPO_PITCH_PREPARATION_PRIORITY required="<<count<<"\n";
}
#ifndef CW_TEMPO_INVERSE_WORKER
static void checkColdWorkerStopFallback(const std::filesystem::path &file){
 constexpr unsigned rate=48000,frames=256;
 Document song;song.bpm=60;
 SamplerSettings settings;
 settings.tempoSync=true;settings.tempoVoices=4;settings.sourceBpm=120;
 settings.attack=settings.decay=settings.release=0;settings.sustain=1;settings.loop=true;
 auto live=std::make_unique<SamplerInstrument>(file,rate,settings,false,SampleLoadMode::Automatic,&song);
 auto reference=std::make_unique<SamplerInstrument>(file,rate,settings,true,SampleLoadMode::Automatic,&song);
 std::array<float,frames*2> actual{},expected{};
 probe::Allocations trace;
 const auto compare=[&](bool discard){
  bool accepted=true;
  probe::enter(&trace);
  accepted=live->noteOn(1,451.75,.43) && live->noteOn(2,466.5,.71) && live->noteOn(3,451.75,.2);
  if(discard)live->silence();
  else live->stopProcessing();
  live->render(actual.data(),frames);
  probe::leave();
  check(accepted && reference->noteOn(1,451.75,.43) && reference->noteOn(2,466.5,.71) &&
        reference->noteOn(3,451.75,.2),"Cold worker fallback fixture rejected a note");
  if(discard)reference->silence();
  reference->render(expected.data(),frames);
  check(actual==expected && !live->takeProcessingError() && !live->tempoColdWorkerTakes(),
        "Stopped or cancelled cold work changed the first rendered block");
  check(std::ranges::any_of(actual,[](float sample){return sample!=0;})!=discard,
        "Cold worker stop or silence produced the wrong onset");
 };
 compare(true);
 compare(false);
 check(!trace.allocations && !trace.deallocations,"Cold worker fallback allocated or freed DSP state on audio");
}
static void checkSharedColdPitchHandoffs(const std::filesystem::path &file){
 constexpr unsigned rate=48000,frames=256,voices=4;
 Document song;
 SamplerSettings settings;
 settings.rootHz=431.25;settings.tempoSync=true;settings.tempoVoices=voices;settings.sourceBpm=120;
 settings.attack=settings.decay=0;settings.sustain=1;settings.loop=true;
 const auto create=[&](unsigned capacity,bool offline){
  auto config=settings;config.tempoVoices=capacity;
  return std::make_unique<SamplerInstrument>(file,rate,config,offline,SampleLoadMode::Automatic,&song);
 };
 auto chord=create(voices,false);
 std::array<std::unique_ptr<SamplerInstrument>,voices> references;
 const auto target=settings.rootHz*std::exp2(67.5/1200);
 const std::array<TempoOnset,voices> keys{{
  {1,40,0,0,.012,settings.rootHz},
  {2,41,0,0,.012,settings.rootHz},
  {3,42,84567,84567,.012,settings.rootHz},
  {4,43,0,0,.031,settings.rootHz}
 }};
 for(unsigned i=0;i<voices;++i){
  references[i]=create(1,true);
  start(*chord,keys[i]);
  start(*references[i],keys[i]);
 }
 probe::Allocations trace;
 double maxError=0;
 const auto compareBlock=[&]{
  std::array<float,frames*2> actual{},expected{},single{};
  probe::enter(&trace);chord->render(actual.data(),frames);probe::leave();
  for(auto &reference:references){
   reference->render(single.data(),frames);
   for(unsigned i=0;i<expected.size();++i)expected[i]+=single[i];
  }
  for(unsigned i=0;i<expected.size();++i)
   maxError=std::max(maxError,std::abs(double(actual[i])-expected[i]));
  check(std::abs(actual.back())>1e-6,"Cold bend fixture unexpectedly silent");
 };
 compareBlock();
 const auto begin=std::chrono::steady_clock::now();
 probe::enter(&trace);
 for(const auto &key:keys)chord->setPitch(key.id,target);
 probe::leave();
 const auto bendMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
 for(unsigned i=0;i<voices;++i)references[i]->setPitch(keys[i].id,target);
 for(unsigned i=0;i<5;++i)compareBlock();
 // Returning to unity retains the already-computed spectral history.
 for(double hz:{settings.rootHz,target*1.003,target}){
  probe::enter(&trace);chord->setPitch(keys[1].id,hz);probe::leave();
  references[1]->setPitch(keys[1].id,hz);
  for(unsigned i=0;i<4;++i)compareBlock();
 }
 std::cout<<"TEMPO_COLD_BEND_SHARED voices="<<voices<<" reused="<<chord->reusedTempoOnsets()
          <<" bendMs="<<bendMs<<" pcmError="<<maxError<<'\n';
 check(maxError<=1e-6 && !chord->takeProcessingError(),"Shared cold pitch handoff changed audio");
 check(!trace.allocations && !trace.deallocations,"Shared cold pitch handoff allocated or reclaimed DSP");
 check(chord->reusedTempoOnsets()==2,"Equivalent cold pitch handoffs did not share the first spectral state");
}
#endif
int main(int argc,char **argv){try{
 check(argc==2,"Output directory required");const auto root=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(root);const auto file=root/"source.wav";write(file);
#ifndef CW_TEMPO_INVERSE_WORKER
 checkColdWorkerStopFallback(file);
 checkSharedColdPitchHandoffs(file);
 if(std::getenv("CENTWEAVE_TEST_TEMPO_COLD_BEND_SHARE"))return 0;
#endif
 for(unsigned frame:{64u,1200u})checkPreparedPitchTransition(file,frame);
 checkPitchPreparationKeepsOnsetSlots(file);
 checkLateLoopPitchHandoffs(file);
 Document doc;doc.bpm=90;doc.tempo={{"a",Beat(0),90,true},{"b",Beat(4),150,false}};SamplerSettings settings;settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=8;settings.rootHz=431.25;settings.attack=settings.decay=0;settings.sustain=1;settings.loop=true;
 auto baseline=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);
 auto prepared=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);
 std::array<TempoOnset,8> keys;for(unsigned i=0;i<keys.size();++i)keys[i]={i+1,70,4800,24000,.1,431.25*std::exp2(double(i)/53)};
 std::exception_ptr error;std::thread::id owner;std::thread worker([&]{try{owner=std::this_thread::get_id();prepared->prepareTempoOnsets(keys);}catch(...){error=std::current_exception();}});worker.join();if(error)std::rethrow_exception(error);check(owner!=std::this_thread::get_id(),"Preparation did not use a separate owner");
 // A cancellation raised during a large replacement must be observed on
 // its preparation owner and must leave the previous generation consumable.
 auto interruptedKeys=keys;
 for(auto &key:interruptedKeys)key.id+=1000;
 const auto transactionOwner=std::this_thread::get_id();
 unsigned polls=0;
 bool interrupted=false;
 try{
  prepared->prepareTempoOnsets(interruptedKeys,[&]{
   check(std::this_thread::get_id()==transactionOwner,"Tempo cancellation callback escaped its owner");
   if(++polls==20)throw PlaybackCompileCancelled{};
  });
 }catch(const PlaybackCompileCancelled &){interrupted=true;}
 check(interrupted,"Eight-voice preparation did not observe mid-priming cancellation");
 for(const auto &key:keys)check(prepared->readyTempoOnset(key),"Parallel cancellation consumed an old ready onset");
 for(const auto &key:interruptedKeys)check(!prepared->readyTempoOnset(key),"Parallel cancellation published an incomplete batch");
 for(const auto &key:keys)start(*baseline,key);
 probe::Allocations trace;probe::enter(&trace);const auto begin=std::chrono::steady_clock::now();for(const auto &key:keys)start(*prepared,key);const auto onset=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();probe::leave();
 check(prepared->preparedTempoStarts()==8 && prepared->tempoPreparationMisses()==0,"Prepared keys missed");check(trace.allocations==0 && trace.deallocations==0,"Prepared onset allocated/freed DSP state");
 const auto audioError=compare(*baseline,*prepared);check(audioError<1e-6,"Prepared eight-voice audio differs from ordinary seek");
 std::cout<<"TEMPO_PREPARED voices=8 onsetMs="<<onset<<" audioError="<<audioError<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 // Exact-key readiness distinguishes every occurrence. A different ID or
 // scope can copy compatible DSP state without taking the other occurrence.
 for(unsigned field=0;field<6;++field){
  auto a=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc),b=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);a->prepareTempoOnsets(std::span(keys.data(),1));auto changed=keys[0];
  if(field==0)++changed.id;if(field==1)++changed.scope;if(field==2)changed.origin+=64;if(field==3)changed.at+=64;if(field==4)changed.offset+=.01;if(field==5)changed.hz+=.03125;
  check(!a->readyTempoOnset(changed),"Exact readiness accepted a changed onset key");
  start(*a,changed);start(*b,changed);
  const bool compatible=field<2;
  check(a->preparedTempoStarts()==(compatible?1u:0u) && a->tempoPreparationMisses()==(compatible?0u:1u) &&
        a->readyTempoOnset(keys[0]) && compare(*a,*b)<1e-6,
        "A changed onset key consumed the original preparation or used an incompatible state");
 }
 auto once=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);once->prepareTempoOnsets(std::span(keys.data(),1));
 unsigned checks=0;bool cancelled=false;try{once->prepareTempoOnsets(keys,[&]{if(++checks==2)throw std::runtime_error("cancel");});}catch(const std::runtime_error &){cancelled=true;}check(cancelled,"Cancellation not observed between priming operations");
 start(*once,keys[0]);check(once->preparedTempoStarts()==1,"Cancellation discarded the prior complete batch");once->silence();start(*once,keys[0]);check(once->preparedTempoStarts()==1 && once->tempoPreparationMisses()==1,"Consumed state was reused at a loop/restart");
 bool invalid=false;try{auto key=keys[0];key.id=0;once->prepareTempoOnsets(std::span(&key,1));}catch(const std::invalid_argument &){invalid=true;}check(invalid,"Invalid preparation key accepted");
 // A failed/redundant batch must preserve the asynchronous store too, not just
 // the initial static batch. Keep a distinct future key ready before editing.
 for(unsigned variant=0;variant<6;++variant){
  auto actual=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc),reference=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);
  actual->prepareTempoOnsets(std::span(keys.data(),1));auto future=keys[0];future.id=900+variant;future.hz+=31.25;
  check(actual->requestTempoOnset(future),"Cannot prepare future transaction witness");const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!actual->readyTempoOnset(future)){check(std::chrono::steady_clock::now()<deadline,"Future transaction witness timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  auto replacement=keys[0];replacement.id=1000+variant;replacement.hz+=17.5;unsigned checks=0;bool rejected=false;
  try{
   if(variant==0){auto bad=replacement;bad.id=0;actual->prepareTempoOnsets(std::span(&bad,1));}
   else if(variant==1 || variant==2)actual->prepareTempoOnsets(std::span(&replacement,1),[&]{if(++checks==(variant==1?2u:3u))throw std::runtime_error("cancel transaction");});
   else if(variant==5)actual->prepareTempoOnsets(std::span(&replacement,1),[&]{
    if(++checks==5)throw PlaybackCompileCancelled{};
   });
   else if(variant==3)actual->prepareTempoOnsets(std::span(keys.data(),1));
   else actual->prepareTempoOnsets(std::span(&replacement,1));
  }catch(const PlaybackCompileCancelled &){check(variant==5 && checks==5,"Unexpected compilation cancellation");rejected=true;}
  catch(const std::exception &){check(variant!=5,"Priming replaced the original cancellation type");rejected=true;}
  check(rejected==(variant<3 || variant==5),"Preparation missed cancellation before committing the new batch");
  if(variant==4){check(!actual->readyTempoOnset(future) && !actual->readyTempoOnset(keys[0]) && actual->readyTempoOnset(replacement),"Successful replacement did not retire old preparation stores");continue;}
  check(actual->readyTempoOnset(keys[0]) && actual->readyTempoOnset(future),"Failed/redundant preparation discarded ready static or asynchronous state");
  probe::Allocations transactionTrace;probe::enter(&transactionTrace);start(*actual,keys[0]);start(*actual,future);probe::leave();start(*reference,keys[0]);start(*reference,future);
  check(actual->preparedTempoStarts()==2 && actual->tempoPreparationMisses()==0 && actual->tempoOnsetPoolStats().taken==1,"Preserved future onset fell back to synchronous DSP preparation");
  check(!transactionTrace.allocations && !transactionTrace.deallocations && compare(*actual,*reference)<1e-6,"Preserved preparation changed PCM or allocated/freed on onset");
 }
 std::cout<<"PASS tempo preparation transaction: invalid/cancel-before/cancel-at-commit/reuse preserve ready future PCM and zero-allocation hits; successful replacement retires both stores\n";
 {
  auto actual=std::make_unique<SamplerInstrument>(file,48000,settings,true,SampleLoadMode::Automatic,&doc);
  auto reference=std::make_unique<SamplerInstrument>(file,48000,settings,true,SampleLoadMode::Automatic,&doc);
  actual->prepareTempoOnsets(std::span(keys.data(),2));
  TempoOnsetBatch saved;
  actual->swapTempoOnsets(saved);
  const auto *retained=saved.entries[1].processor.get();
  actual->swapTempoOnsets(saved);
  const std::array replacement{keys[1],keys[2]};
  bool cancelled=false;
  unsigned checks=0;
  try{actual->prepareTempoOnsets(replacement,[&]{if(++checks==5)throw PlaybackCompileCancelled{};});}
  catch(const PlaybackCompileCancelled &){cancelled=true;}
  check(cancelled && actual->readyTempoOnset(keys[0]) && actual->readyTempoOnset(keys[1]) &&
        !actual->readyTempoOnset(keys[2]),"Cancelled partial reuse changed the old onset batch");
  actual->prepareTempoOnsets(replacement);
  actual->swapTempoOnsets(saved);
  check(saved.entries.size()==2 && saved.entries.front().processor.get()==retained &&
        saved.entries[1].processor,"Partially overlapping batch recreated a reusable processor");
  actual->swapTempoOnsets(saved);
  for(const auto &key:replacement){start(*actual,key);start(*reference,key);}
  check(actual->preparedTempoStarts()==2 && !actual->tempoPreparationMisses() &&
        compare(*actual,*reference)==0,"Partial preparation reuse changed the resulting PCM");
 }
#ifndef CW_TEMPO_INVERSE_WORKER
 {
  auto loop=std::make_unique<SamplerInstrument>(file,48000,settings,true,SampleLoadMode::Automatic,&doc);
  auto reference=std::make_unique<SamplerInstrument>(file,48000,settings,true,SampleLoadMode::Automatic,&doc);
  loop->prepareTempoLoopEntrance(std::span(keys.data(),3));
  // Both replacement seeds already exist. Cancel while copying the second
  // one, after the first spare was prepared at its new index.
  const std::array replacement{keys[1],keys[2]};
  unsigned polls=0;bool cancelled=false;
  try{loop->prepareTempoLoopEntrance(replacement,[&]{if(++polls==6)throw PlaybackCompileCancelled{};});}
  catch(const PlaybackCompileCancelled &){cancelled=true;}
  check(cancelled,"Loop preparation ignored cancellation during copy");
  auto first=keys[0];first.cycle=1;
  start(*loop,first);start(*reference,first);
  check(loop->preparedTempoStarts()==1 && !loop->tempoPreparationMisses() && compare(*loop,*reference)<1e-6,
        "Cancelled loop replacement lost the original entrance or changed its audio");
  loop->silence();reference->silence();
  loop->prepareTempoLoopEntrance(replacement);
  auto next=keys[1];next.cycle=2;
  start(*loop,next);start(*reference,next);
  check(loop->preparedTempoStarts()==2 && !loop->tempoPreparationMisses() && compare(*loop,*reference)<1e-6,
        "Retry after cancelled loop replacement did not prepare the new entrance");
 }
#endif
 // Exercise the same compiler/dispatcher bridge used by AudioEngine::prepare.
 auto bridge=std::make_unique<SamplerInstrument>(file,48000,settings,false,SampleLoadMode::Automatic,&doc);RenderPlan plan;
 for(unsigned i=0;i<keys.size();++i){const auto &k=keys[i];PlaybackEvent e{};e.frame=k.at;e.id=k.id;e.hz=k.hz;e.velocity=.7;e.on=true;e.elapsedSeconds=double(k.at-k.origin)/48000;e.sampleOffsetSeconds=k.offset;e.playback={k.scope,0,k.origin,0,true};plan.events.push_back(e);}
 auto ignored=plan.events[0];ignored.id=99;ignored.channel=1;auto &events=plan.events.edit();events.insert(events.begin(),ignored);prepareSamplerTempoPlayback(*bridge,plan,0,48000);
 for(const auto &event:plan.events)if(event.channel==0)check(restorePlaybackNote(*bridge,event,event.frame,48000,0),"Prepared dispatch failed");check(bridge->preparedTempoStarts()==8 && bridge->tempoPreparationMisses()==0,"Compiler bridge keys differ from dispatcher keys");
 Document song=doc;song.channels[0].kind="sampler";song.channels[0].asset=pathToUtf8(file);song.channels[0].sampler=settings;song.patterns[0].notes.clear();
 for(unsigned i=0;i<8;++i){Note n;n.id="prepared-"+std::to_string(i);n.pitch.value=keys[i].hz;n.start=Beat(0);n.duration=Beat(2);song.patterns[0].notes.push_back(n);}
 auto engine=std::make_unique<AudioEngine>();engine->prepare(song,root,48000);auto *actual=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(actual,"Engine did not create sampler");std::array<float,512> first{};
 probe::enter(&trace);const auto engineBegin=std::chrono::steady_clock::now();engine->process(first.data(),256);const auto engineMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-engineBegin).count();probe::leave();
 check(actual->preparedTempoStarts()==8 && actual->tempoPreparationMisses()==0 && trace.allocations==0 && trace.deallocations==0,"Actual engine did not consume prepared onsets without audio allocation");
 std::cout<<"TEMPO_PREPARED_ENGINE voices=8 firstCallbackMs="<<engineMs<<" cacheHits="<<actual->preparedTempoStarts()<<" misses="<<actual->tempoPreparationMisses()<<std::endl;
 engine->seek(0);check(actual->preparedTempoStarts()==16 && actual->tempoPreparationMisses()==0,"Stopped-device seek/restart did not refill and consume the onset batch");
 auto future=song;
 // Place the future notes inside the real timed handoff lookahead.
 const auto startBeat=Beat::fromDouble(TempoMap(future).beatAt(11000./48000));
 for(auto &n:future.patterns[0].notes)n.start=startBeat;
 engine->prepare(future,root,48000);engine->process(first.data(),256);
 auto after=future;after.channels[0].sampler.fineCents=17;
 PlaybackCompiler compiler;
 const auto ticket=compiler.submit(std::make_shared<const Document>(future),std::make_shared<const Document>(after),engine->playbackCompileContext());
 decltype(compiler.take()) update;
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
 while(!(update=compiler.take())){check(std::chrono::steady_clock::now()<deadline,"Replacement sampler preparation timed out");std::this_thread::yield();}
 if(!update->error.empty())throw std::runtime_error(update->error);
 check(update->ticket==ticket && update->update && update->update->adoptionTime &&
       update->update->sources.size()==1 && update->update->adoptionTime->frame<11000,"Worker did not prepare the timed sampler handoff");
 auto *replacement=dynamic_cast<SamplerInstrument *>(update->update->sources[0].instrument.get());
 check(replacement && engine->queueCompiledPlayback(update->update,update->generation)==PlaybackQueueResult::Queued,
       "Timed replacement sampler was not queued");
 while(engine->position()<11520){engine->process(first.data(),256);engine->mainThreadTick();}
 check(engine->instrument(0)==replacement && !engine->takePlanRejection() &&
       replacement->preparedTempoStarts()==8 && replacement->tempoPreparationMisses()==0,
       "Worker replacement did not prepare matching future onsets");
 // A newly prepared processor must also own enough library capacity for
 // live transpose and later seek, even when its first seek used identity PCM.
 for(bool identity:{false,true}){
  auto source=std::make_shared<SampleAsset>();source->sampleRate=48000;source->stereo.resize(96000);
  for(unsigned i=0;i<48000;++i)source->stereo[i*2]=source->stereo[i*2+1]=float(.2*std::sin(2*std::numbers::pi*431.25*i/48000));
  Document song;song.bpm=identity?120:90;
  TempoStretchVoice prototype(source,TempoWarpMap(song,48000,120),256,true);
  auto prepared=prototype.preparedAt(0,12000,0,1);
  TempoStretchVoice expected(source,TempoWarpMap(song,48000,120),256,true);
  check(expected.seek(12000),"Prepared capacity reference seek failed");
  std::array<float,512> a{},b{};probe::Allocations capacity;
  probe::enter(&capacity);
  bool ok=prepared->process(a);
  probe::leave();check(expected.process(b) && ok && a==b,"First prepared block changed spectral/identity PCM");
  for(double pitch:{.25,4.,1.}){
   check(expected.setPitchFactor(pitch) && expected.seek(12345),"Reference transpose seek failed");
   probe::enter(&capacity);
   ok=prepared->setPitchFactor(pitch) && prepared->seek(12345) && prepared->process(a);
   probe::leave();check(expected.process(b) && ok && a==b,"Prepared transpose/seek changed audio");
  }
  check(!capacity.allocations && !capacity.deallocations,"Prepared spectral pipeline allocated after publication");
 }
 {
  auto edgeSettings=settings;
  edgeSettings.tempoVoices=1;
  // Find a case using this platform's exp2 rounding. A fixed Hz from a
  // different C runtime can land one ULP on either side of the boundary.
  double hz=0;
  for(int step=-384;step<=384 && !hz;++step){
   edgeSettings.fineCents=double(step)/4;
   const auto fine=std::exp2(edgeSettings.fineCents/1200);
   const auto boundary=edgeSettings.rootHz*.25/fine;
   for(double candidate:{boundary,std::nextafter(boundary,0.),std::nextafter(boundary,INFINITY)}){
    if((candidate*fine)/edgeSettings.rootHz==.25 && candidate/edgeSettings.rootHz*fine<.25){
     hz=candidate;
     break;
    }
   }
  }
  check(hz>0,"Fixture did not find a minimum pitch rounded differently by the two paths");
  const TempoOnset key{777,70,0,0,0,hz};
  SamplerInstrument immediate(file,48000,edgeSettings,true,SampleLoadMode::Automatic,&doc);
  SamplerInstrument staged(file,48000,edgeSettings,true,SampleLoadMode::Automatic,&doc);
  SamplerInstrument background(file,48000,edgeSettings,false,SampleLoadMode::Automatic,&doc);
  staged.prepareTempoOnsets(std::span(&key,1));
  check(background.requestTempoOnset(key),"Background pool refused the supported tuned pitch boundary");
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!background.readyTempoOnset(key)){
   check(std::chrono::steady_clock::now()<until,"Background pitch boundary did not become ready");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  start(immediate,key);start(staged,key);start(background,key);
  check(staged.preparedTempoStarts()==1 && background.preparedTempoStarts()==1 &&
        !staged.tempoPreparationMisses() && !background.tempoPreparationMisses(),
        "Supported tuned pitch boundary fell back from prepared playback");
  std::array<float,512> a{},b{},c{};
  bool audible=false;
  for(unsigned block=0;block<16;++block){
   immediate.render(a.data(),256);staged.render(b.data(),256);background.render(c.data(),256);
   check(a==b && a==c,"Fine tuning boundary differs among the three onset paths");
   audible|=std::any_of(a.begin(),a.end(),[](float sample){return std::abs(sample)>.001f;});
  }
  check(audible,"Minimum tuned pitch produced no audible PCM");
 }
 auto cappedSettings=settings;cappedSettings.tempoVoices=2;auto capped=std::make_unique<SamplerInstrument>(file,48000,cappedSettings,false,SampleLoadMode::Automatic,&doc);capped->prepareTempoOnsets(keys);start(*capped,keys[0]);start(*capped,keys[1]);start(*capped,keys[2]);check(capped->preparedTempoStarts()==2 && capped->tempoPreparationMisses()==1 && capped->logicalVoices()==2,"Preparation pool exceeded the configured voice bound");
 std::cout<<"PASS tempo onset preparation: worker ownership, eight continuous pitches, PCM identity, six key mismatches, cancellation transaction, single-use restart, invalid key and compiler/dispatcher bridge\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<std::endl;return 1;}}
