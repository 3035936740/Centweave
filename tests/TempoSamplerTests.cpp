// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/SamplerTempo.h"
#include "instruments/sampler/TempoOnsetPool.h"
#include "project/ProjectIO.h"
#include "project/Export.h"
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#else
namespace cw::probe {struct Allocations {unsigned allocations=0,deallocations=0;};inline void enter(Allocations *){}inline void leave(){}}
#endif
#include <sndfile.h>
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <numbers>
#include <algorithm>
#include <fstream>
#include <chrono>
#include <thread>
#include <miniz.h>
using namespace cw;
static void check(bool value,const char *why){if(!value)throw std::runtime_error(why);}
static void badProject(const std::filesystem::path &path,const nlohmann::json &doc){const auto text=doc.dump();mz_zip_archive zip{};check(mz_zip_writer_init_heap(&zip,0,0) && mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),MZ_BEST_SPEED),"Cannot prepare malformed tempo project");void *bytes=nullptr;size_t size=0;check(mz_zip_writer_finalize_heap_archive(&zip,&bytes,&size),"Cannot finalize malformed tempo project");mz_zip_writer_end(&zip);{std::ofstream file(path,std::ios::binary);file.write(static_cast<const char *>(bytes),size);}mz_free(bytes);}
static void wave(const std::filesystem::path &file,unsigned rate,double hz=431.25,unsigned seconds=4){SF_INFO info{};info.channels=2;info.samplerate=rate;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
 auto *handle=sf_wchar_open(file.c_str(),SFM_WRITE,&info);
#else
 auto *handle=sf_open(file.c_str(),SFM_WRITE,&info);
#endif
 check(handle,"Cannot write tempo source");const auto frames=rate*seconds;std::vector<float> data(frames*2);for(unsigned i=0;i<frames;++i){const auto t=double(i)/rate;const auto envelope=.04+.16*std::exp(-.5*std::pow((t-.9)/.02,2));const auto value=float(envelope*std::sin(2*std::numbers::pi*hz*t));data[i*2]=value;data[i*2+1]=-.6f*value;}const auto count=sf_writef_float(handle,data.data(),frames);const auto closed=sf_close(handle);check(count==frames && !closed,"Tempo source write incomplete");}
static double difference(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Tempo audio lengths differ");double error=0;for(std::size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i])-b[i]));return error;}
#ifndef CW_TEMPO_INVERSE_WORKER
static void sharedVoiceEdits(const std::filesystem::path &root) {
 Document song;song.bpm=60;
 SamplerSettings settings;
 settings.tempoSync=true;settings.sourceBpm=120;settings.rootHz=431.25;
 settings.tempoVoices=4;settings.loop=true;
 settings.attack=settings.decay=0;settings.sustain=1;settings.release=.003;
 const auto file=root/"48000.wav";
 SamplerInstrument live(file,48000,settings,false,SampleLoadMode::Automatic,&song);
 SamplerInstrument independent(file,48000,settings,true,SampleLoadMode::Automatic,&song);
 std::array<float,512> actual{},expected{};
 probe::Allocations trace;
 float peak=0;
 const auto render=[&](unsigned frames){
  probe::enter(&trace);
  live.render(actual.data(),int(frames));
  probe::leave();
  independent.render(expected.data(),int(frames));
  check(!live.takeProcessingError() && !independent.takeProcessingError(),"Shared sampler lost a voice");
  check(std::memcmp(actual.data(),expected.data(),frames*2*sizeof(float))==0,
        "A shared tempo voice diverged from its independent processor after an edit");
  for(unsigned sample=0;sample<frames*2;++sample)peak=std::max(peak,std::abs(actual[sample]));
 };
 const auto play=[&](unsigned id,double hz,double velocity){
  probe::enter(&trace);
  const auto accepted=live.noteOn(id,hz,velocity);
  probe::leave();
  check(accepted && independent.noteOn(id,hz,velocity),"Shared sampler rejected a note");
 };
 const auto bend=[&](unsigned id,double hz){
  probe::enter(&trace);live.setPitch(id,hz);probe::leave();independent.setPitch(id,hz);
 };
 const auto release=[&](unsigned id){live.noteOff(id);independent.noteOff(id);};
 play(1,451.37,.70);play(2,451.37,.32);play(3,451.37,.49);play(4,379.71,.29);
 for(auto n:{31u,256u,137u,188u})render(n);
 bend(3,463.21); // Separate a follower partway through a spectral hop.
 for(unsigned i=0;i<60;++i)render(256); // Cross the input-history ring.
 release(1);render(173);render(19); // The old source ends while another note continues.
 play(5,451.37,.26);play(6,451.37,.63); // Reuse a slot, then steal an active one.
 render(73);render(256);bend(5,442.19);
 for(unsigned i=0;i<32;++i)render(256);
 live.silence();independent.silence();render(256);
 // Separate and steal exact root-onset siblings before a single frame is rendered.
 play(7,settings.rootHz,.57);play(8,settings.rootHz,.25);play(9,settings.rootHz,.34);
 render(0);bend(8,settings.rootHz);bend(7,455.63);release(8);
 play(10,settings.rootHz,.61);play(11,394.83,.31);
 for(auto n:{1u,63u,137u,256u,256u})render(n);
 live.silence();independent.silence();
 play(12,425.31,.4);play(13,425.31,.3);play(14,489.17,.6);play(15,489.17,.2);
 render(191);bend(13,416.84);render(237);bend(14,498.37);
 for(unsigned i=0;i<12;++i)render(256);
 // Rotate the ages of a full bank. Three cold starts now steal slots 2, 3,
 // then 0, so the earliest slot needs the last submitted helper group.
 live.silence();independent.silence();
 play(21,402.37,.53);play(22,423.75,.34);play(23,441.7,.5);play(24,468.2,.31);render(173);
 release(21);release(22);render(256);
 play(25,417.31,.48);play(26,487.27,.37);render(17);
 play(27,403.81,.41);play(28,454.33,.59);play(29,471.91,.35);
 render(0);render(1);render(127);render(256);bend(29,478.13);
 for(unsigned i=0;i<12;++i)render(256);
 // Reuse the root's first block at a translated score onset, then bend just
 // one of two notes. A shorter first segment must take the ordinary DSP path.
 live.silence();independent.silence();
 const auto hits=live.reusedNativeTempoBlocks();
 for(unsigned id:{31u,32u}){
  const PlaybackVoiceIdentity location{91,0,5119,0,true};
  live.prepareTempoContext(id,location,5119,{});independent.prepareTempoContext(id,location,5119,{});
  play(id,settings.rootHz,id==31?.41:.32);
 }
 render(256);bend(32,447.91);render(181);render(256);
 check(live.reusedNativeTempoBlocks()==hits+1,"Translated root onset missed its rendered block");
 live.silence();independent.silence();play(33,settings.rootHz,.5);render(17);render(256);
 check(live.reusedNativeTempoBlocks()==hits+1,"A partial first block consumed a complete onset");
 check(peak>.001f && !trace.allocations && !trace.deallocations,"Shared sampler was silent or allocated on audio");
 std::cout<<"PASS shared tempo bends, finished leader, slot reuse, steal and reset against offline PCM\n";
}
static void retainedRootOnset(const std::filesystem::path &root) {
 for(double bpm:{60.,120.,240.}){
  Document doc;doc.bpm=bpm;
  auto &channel=doc.channels[0];
  channel.kind="sampler";channel.asset=pathToUtf8(root/"48000.wav");
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=2;
  settings.rootHz=431.25;settings.fineCents=19.25;settings.loop=true;
  settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  auto live=makeBuiltinInstrument(channel,root,48000,false,{},&doc);
  auto reference=makeBuiltinInstrument(channel,root,48000,true,{},&doc);
  auto *sampler=dynamic_cast<SamplerInstrument *>(live.get());
  check(sampler,"No tempo sampler in retained onset fixture");
  std::array<float,512> actual{},expected{};
  probe::Allocations trace;
  auto compare=[&]{
   actual.fill(0);expected.fill(0);
   probe::enter(&trace);
   live->render(actual.data(),256);
   probe::leave();
   reference->render(expected.data(),256);
   check(std::memcmp(actual.data(),expected.data(),sizeof(actual))==0,"Retained root changed PCM");
  };
  for(const auto [id,hz]:{std::pair{1u,447.5},std::pair{2u,settings.rootHz},std::pair{3u,settings.rootHz}}){
   probe::enter(&trace);
   const auto accepted=live->noteOn(id,hz,.7);
   probe::leave();
   check(accepted && reference->noteOn(id,hz,.7),"Retained root rejected a note");
   compare();
   if(id!=1){live->noteOff(id);reference->noteOff(id);compare();}
  }
  check(sampler->reusedTempoOnsets()==2,"Two root notes after a different first pitch must reuse the retained onset");
  const TempoOnset audition{4,0,0,0,0,settings.rootHz,0,true};
  check(sampler->requestTempoOnset(audition),"Audition refused the retained root");
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!sampler->readyTempoOnset(audition)){
   check(std::chrono::steady_clock::now()<deadline,"Retained root audition preparation expired");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(sampler->tempoAuditionOnsetPoolStats().reusedPriming==1,"Audition did not reuse the retained root");
  probe::enter(&trace);
  const auto accepted=sampler->noteOnPreparedTempo(audition,.7,{});
  probe::leave();
  check(accepted && reference->noteOn(audition.id,audition.hz,.7),"Prepared root audition failed");
  compare();
  check(!trace.allocations && !trace.deallocations,"Retained root allocated in playback");
  std::cout<<"TEMPO_RETAINED_ROOT bpm="<<bpm<<" reused=2 audition=1 pcmError=0 audioNew=0 audioDelete=0\n";
 }
}
static void retainedRecentOnsets(const std::filesystem::path &root) {
 for(double bpm:{60.,120.,240.}){
  Document doc;doc.bpm=bpm;
  auto &channel=doc.channels[0];
  channel.kind="sampler";channel.asset=pathToUtf8(root/"48000.wav");
  auto &settings=channel.sampler;
  settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=2;
  settings.rootHz=431.25;settings.fineCents=19.25;settings.loop=true;
  settings.attack=settings.decay=settings.release=0;settings.sustain=1;
  auto live=makeBuiltinInstrument(channel,root,48000,false,{},&doc);
  auto reference=makeBuiltinInstrument(channel,root,48000,true,{},&doc);
  auto *sampler=dynamic_cast<SamplerInstrument *>(live.get());
  check(sampler,"No tempo sampler in recent onset fixture");
  constexpr double a=447.5,b=411.17,c=469.3;
  const std::array sequence{a,b,a,b,c,a,c,b};
  const std::array expectedHits{0u,0u,1u,2u,2u,2u,3u,3u};
  probe::Allocations trace;
  double hitMs=0,missMs=0;
  for(std::size_t i=0;i<sequence.size();++i){
   const auto id=i+1;
   const auto began=std::chrono::steady_clock::now();
   probe::enter(&trace);
   const bool accepted=live->noteOn(id,sequence[i],.43+i*.05);
   probe::leave();
   const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
   (i && expectedHits[i]!=expectedHits[i-1]?hitMs:missMs)+=elapsed;
   check(accepted && reference->noteOn(id,sequence[i],.43+i*.05),"Recent onset rejected a note");
   check(sampler->reusedTempoOnsets()==expectedHits[i],"Recent onset hit or eviction was incorrect");
   std::array<float,512> actual{},expected{};
   for(int frames:{96,256,160}){
    actual.fill(0);expected.fill(0);
    probe::enter(&trace);
    live->render(actual.data(),frames);
    probe::leave();
    reference->render(expected.data(),frames);
    check(std::memcmp(actual.data(),expected.data(),sizeof(actual))==0,"Recent onset changed PCM");
   }
   live->noteOff(id);reference->noteOff(id);
  }
  check(!trace.allocations && !trace.deallocations,"Recent onset allocated in playback");
  std::cout<<"TEMPO_RECENT_ONSETS bpm="<<bpm<<" retained=3 evictions=3 meanHitMs="<<hitMs/3
           <<" meanMissMs="<<missMs/5<<" pcmError=0 audioNew=0 audioDelete=0\n";
 }
}
#endif
static void auditionControlsDuringSourceReplay(const std::filesystem::path &root){
 constexpr unsigned rate=48000,midi=2;
 constexpr MidiControlAddress address{tempoAuditionScope(0),midi};
 const auto input=root/"audition-control.wav";
 wave(input,rate);
 Document before;
 before.patterns[0].notes.clear();
 before.clips[0].length=Beat(8);
 auto &channel=before.channels[0];
 channel.kind="sampler";
 channel.asset=pathToUtf8(input);
 auto &settings=channel.sampler;
 settings.tempoSync=true;
 settings.sourceBpm=120;
 settings.rootHz=431.25;
 settings.tempoVoices=2;
 settings.loop=true;
 settings.attack=settings.decay=settings.release=0;
 settings.sustain=1;
 auto after=before;
 after.channels[0].sampler.fineCents=7.5;
 auto engine=std::make_unique<AudioEngine>();
 engine->prepare(before,root,rate);
 const auto *original=engine->instrument(0);
 std::array<float,512> output{};
 probe::Allocations trace;
 auto render=[&](unsigned frames=256){
  probe::enter(&trace);
  engine->process(output.data(),frames);
  probe::leave();
  engine->mainThreadTick();
 };
 auto cc=[&](unsigned number,unsigned value){
  check(engine->previewControlChange(0,midi,number,value),"Tempo audition CC did not queue");
 };
 cc(7,52);
 cc(10,127);
 cc(64,127);
 render();
 const auto beforeEdit=original->midiControlState(address);
 const auto generation=engine->playbackGeneration();
 PlaybackCompiler compiler;
 const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),
                                   engine->playbackCompileContext());
 decltype(compiler.take()) result;
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
 while(!(result=compiler.take())){
  check(std::chrono::steady_clock::now()<deadline,"Tempo controller replay compilation timed out");
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 if(!result->error.empty())throw std::runtime_error(result->error);
 check(result->ticket==ticket && result->update && result->update->auditionReplayMask==1 &&
       result->update->adoptionTime,"Tempo source did not prepare the audition scope");
 const auto target=result->update->adoptionTime->frame;
 check(target>engine->position()+32 &&
       engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
       "Tempo source change with an idle pedal failed to queue");
 cc(11,81);
 render(32);
 const auto expected=original->midiControlState(address);
 check(expected!=beforeEdit,"Late audition controller did not reach the outgoing source");
 for(unsigned i=0;i<64 && engine->playbackUpdatePending();++i)render();
 const auto *incoming=dynamic_cast<const SamplerInstrument *>(engine->instrument(0));
 check(incoming && incoming!=original && engine->sourceMatches(0,after.channels[0]) &&
       !engine->playbackUpdatePending() && !engine->takePlanRejection() &&
       incoming->midiControlState(address)==expected && engine->playbackCompileContext().sourcePreviewControlMask==1,
       "Tempo replay lost the control snapshot or failed to adopt");
 constexpr std::uint64_t key=881;
 check(engine->previewNote(key,0,settings.rootHz,.8,true,midi),"Tempo audition note did not queue after replay");
 const auto audibleDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
 while(!incoming->logicalVoices()){
  check(std::chrono::steady_clock::now()<audibleDeadline,"Tempo audition did not start after replay");
  render();
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 for(unsigned i=0;i<8;++i)render();
 check(engine->previewNote(key,0,settings.rootHz,0,false,midi),"Tempo audition note off did not queue after replay");
 for(unsigned i=0;i<32 && !incoming->hasPedalHeldVoice(address.context);++i)render();
 check(incoming->hasPedalHeldVoice(address.context),"Tempo audition lost the pre-existing pedal");
 render();
 float left=0,right=0;
 for(unsigned i=0;i<256;++i){left=std::max(left,std::abs(output[2*i]));right=std::max(right,std::abs(output[2*i+1]));}
 check(left<1e-6f && right>1e-4f,"Tempo audition lost its stereo balance after replay");
 cc(64,0);
 for(unsigned i=0;i<32 && incoming->logicalVoices();++i)render();
 check(!incoming->logicalVoices() && engine->playbackGeneration()==generation && !engine->takePluginProcessingError() &&
       !trace.allocations && !trace.deallocations,"Tempo audition stuck after release or allocated in the callback");
 std::cout<<"TEMPO_REPLAY_AUDITION_CONTROLS target="<<target<<" left="<<left<<" right="<<right
          <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
}
enum class WaitingAuditionCase { Plain, Bend, IncompatibleBend };
static void pendingAuditionDuringSourceReplay(const std::filesystem::path &root,WaitingAuditionCase scenario){
 const bool bend=scenario!=WaitingAuditionCase::Plain;
 const bool expectRejection=scenario==WaitingAuditionCase::IncompatibleBend;
 constexpr unsigned rate=48000,block=256,midi=2,total=16384;
 constexpr std::uint64_t key=991,epoch=1000000000;
 constexpr double noteHz=431.25,bendHz=466.16;
 const auto stamp=[](std::uint64_t frame){return epoch+(frame*1000000000+rate/2)/rate;};
 Document before;
 before.bpm=120;
 before.patterns[0].notes.clear();
 before.clips[0].length=Beat(8);
 auto &channel=before.channels[0];
 channel.kind="sampler";
 channel.asset=pathToUtf8(root/"audition-control.wav");
 auto &settings=channel.sampler;
 settings.tempoSync=true;
 settings.sourceBpm=120;
 settings.rootHz=noteHz;
 settings.tempoVoices=2;
 settings.attack=settings.decay=settings.release=0;
 settings.sustain=1;
 auto after=before;
 after.channels[0].sampler.startSeconds=.03;
 if(expectRejection)after.channels[0].sampler.fineCents=12;
 auto engine=std::make_unique<AudioEngine>();
 engine->prepare(before,root,rate);
 auto *old=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 check(old,"Pending audition fixture lost its old source");
 std::vector<float> heard(total*2),expected(total*2);
 probe::Allocations trace;
 unsigned at=0;
 auto step=[&]{
  check(at+block<=total,"Pending audition exceeded the capture window");
  probe::enter(&trace);
  engine->processInputAt(nullptr,0,heard.data()+at*2,block,stamp(at));
  probe::leave();
  at+=block;
  engine->mainThreadTick();
 };
 const auto send=[&](AudioEngine &receiver,std::uint64_t shift){
  const auto time=[&](unsigned frame){return stamp(frame+shift);};
  check(receiver.previewNote(key,0,noteHz,.8,true,midi,time(block)),"Pending audition did not queue Note On");
  check(receiver.previewControlChange(0,midi,10,127,time(block+31)),"Pending audition did not queue pan");
  if(bend)check(receiver.previewPitch(key,0,bendHz,time(block+80)),"Pending audition did not queue pitch");
  check(receiver.previewNote(key,0,noteHz,0,false,midi,time(block+179)),"Pending audition did not queue Note Off");
 };
 step();
 const TempoOnset blockers[]={{998011,998,0,0,0,noteHz,0,true},{998012,998,0,0,0,440,0,true}};
 for(const auto &request:blockers)check(old->requestTempoOnset(request),"Could not occupy the old audition pool");
 const auto blockedUntil=std::chrono::steady_clock::now()+std::chrono::seconds(3);
 while(!old->readyTempoOnset(blockers[0]) || !old->readyTempoOnset(blockers[1])){
  check(std::chrono::steady_clock::now()<blockedUntil,"Old audition pool did not fill");
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 send(*engine,0);
 step();
 check(engine->tempoAuditionStatus(0)->waiting && !old->logicalVoices(),
       "The source update must catch an unstarted audition");
 PlaybackCompiler compiler;
 const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),
                                   engine->playbackCompileContext());
 decltype(compiler.take()) result;
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
 while(!(result=compiler.take())){
  check(std::chrono::steady_clock::now()<deadline,"Pending audition replay compilation timed out");
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 if(!result->error.empty())throw std::runtime_error(result->error);
 check(result->ticket==ticket && result->update && result->update->adoptionTime &&
       result->update->sources.size()==1,"No prepared Tempo update");
 const auto target=result->update->adoptionTime->frame;
 auto receipt=std::make_shared<LoopPlaybackPublication>();
 result->update->loopPublication=receipt;
 auto *candidate=dynamic_cast<const SamplerInstrument *>(result->update->sources.front().instrument.get());
 check(candidate && candidate!=old &&
       engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
       "Pending audition source replacement did not queue");
 while(at<=target || engine->playbackUpdatePending())step();
 const auto *incoming=dynamic_cast<const SamplerInstrument *>(engine->instrument(0));
 const auto &adopted=expectRejection?before:after;
 const auto expectedPhase=expectRejection?LoopPlaybackPublication::Phase::Rejected:LoopPlaybackPublication::Phase::Adopted;
 check(incoming==(expectRejection?old:candidate) && engine->sourceMatches(0,adopted.channels[0]) &&
       receipt->phase()==expectedPhase && !engine->takePlanRejection(),
       "Playback did not retain the correct audition receiver");
 if(expectRejection)for(const auto &request:blockers)
  check(old->cancelTempoOnset(request),"Rejected update affected the old preparation pool");
 const auto warmUntil=std::chrono::steady_clock::now()+std::chrono::seconds(3);
 // Hold the simulated audio clock while the autonomous preparation worker finishes.
 while(incoming->tempoAuditionOnsetPoolStats().prepared<1u+unsigned(bend)+(expectRejection?2u:0u)){
  check(std::chrono::steady_clock::now()<warmUntil,"Audition receiver did not prepare all events");
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 while(at<total)step();
 const auto status=engine->tempoAuditionStatus(0);
 check(status && !status->waiting && !status->failed &&
       block+status->delayFrames>=target && incoming->preparedTempoStarts()==1 &&
       incoming->preparedTempoPitchStarts()==unsigned(bend) && !incoming->tempoPreparationMisses() &&
       !incoming->logicalVoices() && !engine->takePluginProcessingError() && !engine->midiInputTiming().rejectedNotes &&
       !trace.allocations && !trace.deallocations,"Pending audition lost a control, voice or preparation during replay");
 auto reference=std::make_unique<AudioEngine>();
 reference->prepare(adopted,root,rate,true);
 send(*reference,status->delayFrames);
 for(unsigned frame=0;frame<total;frame+=block)
  reference->processInputAt(nullptr,0,expected.data()+2*frame,block,stamp(frame));
 const auto error=difference(heard,expected);
 check(error<1e-6 && std::ranges::any_of(heard,[](float sample){return std::abs(sample)>1e-4f;}),
       "Replacement changed the timing or audio of the waiting phrase");
 std::cout<<"TEMPO_REPLAY_WAITING_AUDITION bend="<<bend<<" rejected="<<expectRejection
          <<" target="<<target<<" delay="<<status->delayFrames
          <<" frames="<<total<<" pcmError="<<error<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
}
enum class ActiveAuditionCase { MixEdit, HeldReplay, ReleaseReplay, QueuedBend, QueuedNote, LateNote };
static void activeAuditionDuringScoreEdit(const std::filesystem::path &root,ActiveAuditionCase scenario){
 const bool replay=scenario!=ActiveAuditionCase::MixEdit;
 const bool tail=scenario==ActiveAuditionCase::ReleaseReplay;
 const bool bend=scenario==ActiveAuditionCase::QueuedBend;
 const bool late=scenario==ActiveAuditionCase::LateNote;
 const bool nextNote=scenario==ActiveAuditionCase::QueuedNote || late;
 const bool queued=bend || nextNote;
 constexpr unsigned rate=48000,block=256,midi=2;
 constexpr std::uint64_t key=997,nextKey=1007,scope=tempoAuditionScope(0);
 constexpr double hz=431.25,nextHz=466.16;
 Document before;
 before.bpm=queued?120:180;
 auto &channel=before.channels[0];
 channel.kind="sampler";
 channel.asset=pathToUtf8(root/"audition-control.wav");
 auto &settings=channel.sampler;
 settings.tempoSync=true;settings.sourceBpm=120;settings.rootHz=hz;settings.tempoVoices=4;settings.loop=true;
 settings.attack=settings.decay=0;settings.sustain=1;settings.release=.025;
 Note score;
 score.id="mix-score";score.channelId=channel.id;score.pitch.value=hz;
 score.duration=replay?Beat(1,16):Beat(4);score.midiChannel=midi;
 before.patterns[0].notes={score};
 before.patterns[0].midiControls={{"mix-volume",Beat{},channel.id,midi,7,100,false},
                                  {"mix-pan",Beat{},channel.id,midi,10,0,false},
                                  {"mix-expression",Beat{},channel.id,midi,11,120,false}};
 before.clips[0].length=Beat(8);
 if(replay)before.patterns[0].midiControls.push_back({"score-pedal",Beat{},channel.id,midi,64,127,false});
 auto after=before;
 if(replay)after.patterns[0].midiControls.back().value=0;
 else{
  after.patterns[0].midiControls[0].value=54;
  after.patterns[0].midiControls[2].value=65;
 }
 auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
 engine->prepare(before,root,rate);
 reference->prepare(after,root,rate);
 auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 auto *refSampler=dynamic_cast<SamplerInstrument *>(reference->instrument(0));
 check(sampler && refSampler,"Tempo score edit fixture lost its samplers");
 probe::Allocations trace;
 std::array<float,2*block> heard{},expected{};
 auto step=[&](unsigned count=256){
  probe::enter(&trace);engine->process(heard.data(),count);probe::leave();
  reference->process(expected.data(),count);engine->mainThreadTick();
 };
 auto cc=[&](unsigned controller,unsigned value){
  for(auto *receiver:{engine.get(),reference.get()})
   check(receiver->previewControlChange(0,midi,controller,value),"Audition controller did not queue");
 };
 auto note=[&](bool on,std::uint64_t id=0,double pitch=0){
  if(!id){id=key;pitch=hz;}
  for(auto *receiver:{engine.get(),reference.get()})
   check(receiver->previewNote(id,0,pitch,on?.8:0,on,midi),"Audition note did not queue");
 };
 const auto await=[&](const TempoOnset &request,const SamplerInstrument &receiver){
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!receiver.readyTempoOnset(request) || !refSampler->readyTempoOnset(request)){
   check(std::chrono::steady_clock::now()<deadline,"Audition preparation timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
 };
 step();step();
 const auto origin=std::int64_t(engine->position());
 const TempoOnset onset{key,scope,origin,origin,0,hz,0,true};
 if(queued){
  // Establish the same non-zero input delay on both real-time receivers.
  // Future input can then be prepared before its already fixed audible frame.
  std::array<TempoOnset,4> blockers{};
  for(unsigned i=0;i<blockers.size();++i){
   blockers[i]={1100u+i,990,0,0,0,hz+double(i),0,true};
   check(sampler->requestTempoOnset(blockers[i]) && refSampler->requestTempoOnset(blockers[i]),"Cannot occupy audition pool");
  }
  for(const auto &request:blockers)await(request,*sampler);
  cc(10,127);cc(64,127);note(true);
  step();step();
  check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(0)->waiting,
        "The delayed audition must still be waiting");
  for(const auto &request:blockers)
   check(sampler->cancelTempoOnset(request) && refSampler->cancelTempoOnset(request),"Cannot release audition pool");
  await(onset,*sampler);
 }else{
  check(sampler->requestTempoOnset(onset) && refSampler->requestTempoOnset(onset),"Audition preparation did not queue");
  await(onset,*sampler);
  cc(10,127);cc(64,127);note(true);
 }
 for(unsigned i=0;i<8;++i)step();
 if(!queued)note(false);
 step();
 if(queued)check(sampler->isNoteHeld(key) && refSampler->isNoteHeld(key),"Audition must be physically held at the edit");
 else check(sampler->hasPedalHeldVoice(scope) && refSampler->hasPedalHeldVoice(scope),"Audition must be sustained at the edit");
 float leftBefore=0,rightBefore=0;
 for(unsigned i=0;i<block;++i){
  leftBefore=std::max(leftBefore,std::abs(heard[2*i]-expected[2*i]));
  rightBefore=std::max(rightBefore,std::abs(heard[2*i+1]));
  check(std::abs(heard[2*i+1]-expected[2*i+1])<1e-6f,"Reference audition differed before the edit");
 }
 check(leftBefore>.001f && rightBefore>.001f,"Score gain and live audition must both be audible");
 const auto generation=engine->playbackGeneration();
 const auto ctx=engine->playbackCompileContext();
 std::unique_ptr<PlaybackPlanUpdate> packet;
 if(replay){
  PlaybackCompiler compiler;
  const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),ctx);
  const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  decltype(compiler.take()) result;
  while(!(result=compiler.take())){
   check(std::chrono::steady_clock::now()<limit,"Score history replay timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if(!result->error.empty())throw std::runtime_error(result->error);
  check(result->ticket==ticket && result->generation==ctx.generation,"Score history replay returned the wrong request");
  packet=std::move(result->update);
 }else packet=compilePlaybackChange(before,after,ctx);
 check(bool(packet),"Score control edit did not compile");
 SamplerInstrument *targetSampler=sampler;
 auto target=engine->position();
 std::shared_ptr<LoopPlaybackPublication> receipt;
 std::uint64_t fade=0;
 if(replay){
  check(packet->replaySourceMask==1 && packet->sources.size()==1 && packet->adoptionTime,
        "Past pedal edit must replace the playing receiver");
  targetSampler=dynamic_cast<SamplerInstrument *>(packet->sources.front().instrument.get());
  check(targetSampler && targetSampler!=sampler,"Missing private audition destination");
  target=packet->adoptionTime->frame;
  fade=packet->sourceWarmFrames+256;
  receipt=std::make_shared<LoopPlaybackPublication>();
  packet->loopPublication=receipt;
 }else{
  check(packet->midiControlMask==1 && !packet->replaySourceMask && packet->sources.empty() && packet->deltas.empty(),
        "Past mix controls incorrectly requested a voice or source rebuild");
 }
 const auto preparedStarts=targetSampler->preparedTempoStarts();
 check(engine->queueCompiledPlayback(packet,ctx.generation)==PlaybackQueueResult::Queued,"Score edit did not queue");
 float pcmError=0,audibleAfter=0;
 unsigned compared=0;
 bool released=false,expression=false;
 std::uint64_t dueFrame=0,audibleFrame=0;
 TempoOnset queuedRequest;
 std::array<TempoOnset,4> carryBlockers{};
 if(queued){
  const auto delay=engine->tempoAuditionStatus(0)->delayFrames;
  check(delay==2*block && reference->tempoAuditionStatus(0)->delayFrames==delay,
        "Audition input delay was not established before the edit");
  const auto cue=target-(late?640:128);
  while(engine->position()<cue)step(unsigned(std::min<std::uint64_t>(block,cue-engine->position())));
  if(late){
   for(unsigned i=0;i<carryBlockers.size();++i){
    carryBlockers[i]={1200u+i,991,0,0,0,hz+double(i),0,true};
    check(sampler->requestTempoOnset(carryBlockers[i]) && refSampler->requestTempoOnset(carryBlockers[i]),
          "Cannot occupy the audition pool during a held phrase");
   }
   for(const auto &request:carryBlockers)await(request,*sampler);
  }
  if(bend){
   for(auto *receiver:{engine.get(),reference.get()})
    check(receiver->previewPitch(key,0,nextHz),"Prepared bend did not queue");
  }else note(true,nextKey,nextHz);
  step(32);
  queuedRequest={bend?key:nextKey,scope,bend?origin:std::int64_t(cue),std::int64_t(cue),0,nextHz,0,true,bend};
  if(!late)await(queuedRequest,*sampler);
  dueFrame=cue+delay;
  audibleFrame=late?target+fade+64:dueFrame;
  check(engine->position()<target && (late?dueFrame<target:dueFrame>target+fade),
        "The queued preparation did not straddle the intended handoff");
  if(late)check(!sampler->readyTempoOnset(queuedRequest) && !refSampler->readyTempoOnset(queuedRequest),
                "The late audition unexpectedly completed before the handoff");
 }
 const auto starts=preparedStarts+unsigned(nextNote);
 const auto bends=unsigned(bend);
 while(engine->position()<target+fade+(queued?14:10)*block){
  const auto first=engine->position();
  if(!expression && first>=target+2*block){cc(11,75);expression=true;}
  if(!released && (tail?first+block>=target:first>=target+4*block)){
   if(queued)note(false);
   if(nextNote)note(false,nextKey,nextHz);
   cc(64,0);released=true;
  }
  auto count=block;
  if(late && first<target)count=unsigned(std::min<std::uint64_t>(count,target-first));
  if(late && first==target)
   check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(0)->waiting,
         "The second note must already be late when the receiver changes");
  if(queued && first<audibleFrame)count=unsigned(std::min<std::uint64_t>(count,audibleFrame-first));
  if(queued && first==audibleFrame){
   check(engine->instrument(0)==targetSampler && targetSampler->preparedTempoStarts()==preparedStarts &&
         !targetSampler->preparedTempoPitchStarts(),"Queued audition sounded before its expected frame");
   if(late){
    check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(0)->waiting,
          "The delayed note was lost during the handoff");
    for(const auto &request:carryBlockers)
     check(targetSampler->cancelTempoOnset(request) && refSampler->cancelTempoOnset(request),
           "The old in-flight preparation queue was not retained");
    await(queuedRequest,*targetSampler);
   }
   count=1;
  }
  step(count);
  if(queued && first==audibleFrame)
   check(targetSampler->preparedTempoStarts()==starts && targetSampler->preparedTempoPitchStarts()==bends,
         "Transferred preparation missed its expected audible frame");
  for(unsigned s=0;s<count;++s){
   const auto at=first+s;
   // The right channel is audition-only on both score versions. The
   // left channel is allowed to crossfade to the revised score.
   pcmError=std::max(pcmError,std::abs(heard[2*s+1]-expected[2*s+1]));
   if(at>=target){
    ++compared;
    audibleAfter=std::max(audibleAfter,std::abs(heard[2*s+1]));
   }
   if(at>=target+fade)pcmError=std::max(pcmError,std::abs(heard[2*s]-expected[2*s]));
  }
 }
 const auto *adopted=dynamic_cast<const SamplerInstrument *>(engine->instrument(0));
 check(pcmError<1e-6f && audibleAfter>1e-4f && adopted==targetSampler &&
       (!receipt || receipt->phase()==LoopPlaybackPublication::Phase::Adopted) &&
       engine->playbackGeneration()==generation && !engine->playbackUpdatePending() &&
       !engine->takePlanRejection() && !engine->takePluginProcessingError() &&
       !adopted->hasVoiceInScope(scope) && adopted->preparedTempoStarts()==starts &&
       adopted->preparedTempoPitchStarts()==bends && (!queued || adopted->tempoAuditionOnsetPoolStats().taken>=2) &&
       !trace.allocations && !trace.deallocations,"Score edit interrupted or restarted the audition");
 std::cout<<"TEMPO_ACTIVE_AUDITION_SCORE_EDIT replay="<<replay<<" tail="<<tail<<" bend="<<bend
          <<" queuedNote="<<nextNote<<" late="<<late<<" due="<<dueFrame<<" audible="<<audibleFrame
          <<" frames="<<compared
          <<" pcmError="<<pcmError<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
}
static void auditionAcrossSourceChange(const std::filesystem::path &root,bool differentWave){
 constexpr unsigned rate=48000,block=256,midi=2;
 constexpr std::uint64_t held=1501,fresh=1502,reused=1503,scope=tempoAuditionScope(0);
 constexpr double hz=431.25,freshHz=466.16,bendHz=488.75;
 Document before;
 before.bpm=differentWave?120:180;
 auto &channel=before.channels[0];
 channel.kind="sampler";
 channel.asset=pathToUtf8(root/"audition-control.wav");
 auto &shape=channel.sampler;
 shape.tempoSync=true;shape.sourceBpm=120;shape.tempoVoices=4;shape.rootHz=hz;shape.loop=true;
 shape.attack=.001;shape.decay=.002;shape.sustain=.82;shape.release=.02;
 Note score;
 score.id="adsr-score";score.channelId=channel.id;score.pitch.value=hz;score.duration=Beat(4);score.midiChannel=midi;
 before.patterns[0].notes={score};
 if(differentWave){
  auto duringFade=score;duringFade.id="source-fade-onset";duringFade.start=Beat(12736,24000);
  duringFade.duration=Beat(1,8);before.patterns[0].notes.push_back(duringFade);
 }
 before.patterns[0].midiControls={{"adsr-score-pan",Beat{},channel.id,midi,10,0,false}};
 before.clips[0].length=Beat(8);
 auto after=before;
 auto &next=after.channels[0].sampler;
 next.attack=.06;next.decay=.015;next.sustain=.35;next.release=.08;
 if(differentWave){
  const auto replacement=root/"audition-other-wave.wav";
  wave(replacement,rate,659.81,2);
  after.channels[0].asset=pathToUtf8(replacement);
 }
 auto oracle=after;
 oracle.channels.push_back(channel);
 oracle.channels.back().id="original-audition";
 auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
 engine->prepare(before,root,rate);
 reference->prepare(oracle,root,rate);
 auto *outgoing=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 auto *oldOracle=dynamic_cast<SamplerInstrument *>(reference->instrument(1));
 auto *newOracle=dynamic_cast<SamplerInstrument *>(reference->instrument(0));
 check(outgoing && oldOracle && newOracle,"ADSR fixture lost a sampler");
 std::array<float,2*block> heard{},expected{};
 probe::Allocations trace;
 const auto step=[&](unsigned count=256){
  probe::enter(&trace);engine->process(heard.data(),count);probe::leave();
  reference->process(expected.data(),count);engine->mainThreadTick();
 };
 const auto ready=[&](SamplerInstrument &sampler,SamplerInstrument &other,std::uint64_t key,double pitch,std::uint64_t otherScope){
  const auto at=std::int64_t(engine->position());
  TempoOnset request{key,scope,at,at,0,pitch,0,true};
  auto otherRequest=request;otherRequest.scope=otherScope;
  check(sampler.requestTempoOnset(request) && other.requestTempoOnset(otherRequest),"ADSR audition preparation did not queue");
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!sampler.readyTempoOnset(request) || !other.readyTempoOnset(otherRequest)){
   check(std::chrono::steady_clock::now()<deadline,"ADSR audition preparation timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
 };
 const auto note=[&](std::uint64_t key,double pitch,bool on,unsigned refTrack){
  check(engine->previewNote(key,0,pitch,on?.8:0,on,midi) &&
        reference->previewNote(key,refTrack,pitch,on?.8:0,on,midi),"ADSR audition note did not queue");
 };
 step();step();
 const auto heldOrigin=std::int64_t(engine->position());
 ready(*outgoing,*oldOracle,held,hz,scope-1);
 check(engine->previewControlChange(0,midi,10,127) &&
       reference->previewControlChange(1,midi,10,127) &&
       reference->previewControlChange(0,midi,10,127),"ADSR audition pan did not queue");
 note(held,hz,true,1);
 for(unsigned i=0;i<10;++i)step();
 check(outgoing->isNoteHeld(held) && oldOracle->isNoteHeld(held),"Initial audition was not held");
 float scoreDifference=0;
 for(unsigned i=0;i<block;++i)
  scoreDifference=std::max(scoreDifference,std::abs(heard[2*i]-expected[2*i]));
 check(scoreDifference>.001f,"The new ADSR must affect the score's audio");
 const auto ctx=engine->playbackCompileContext();
 PlaybackCompiler compiler;
 const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),ctx);
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
 decltype(compiler.take()) result;
 while(!(result=compiler.take())){
  check(std::chrono::steady_clock::now()<deadline,"ADSR source compile timed out");
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 if(!result->error.empty())throw std::runtime_error(result->error);
 check(result->ticket==ticket && result->update && result->update->adoptionTime &&
       result->update->sources.size()==1 && result->update->replaySourceMask==1,"ADSR change did not prepare source replay");
 auto &packet=result->update;
 auto *candidate=dynamic_cast<SamplerInstrument *>(packet->sources[0].instrument.get());
 check(candidate && candidate!=outgoing,"ADSR candidate was not a replacement");
 const auto starts=candidate->preparedTempoStarts();
 auto receipt=std::make_shared<LoopPlaybackPublication>();
 packet->loopPublication=receipt;
 const auto target=packet->adoptionTime->frame,stable=target+packet->sourceWarmFrames+256;
 check(engine->queueCompiledPlayback(packet,ctx.generation)==PlaybackQueueResult::Queued,"ADSR edit did not queue");
 const auto newOn=stable+128,oldOff=newOn+640,newOff=newOn+4096,end=newOff+4096;
 const auto bendAt=differentWave?newOn+320:UINT64_MAX;
 const auto reusedOn=differentWave?newOn+1920:UINT64_MAX;
 const auto reusedOff=differentWave?reusedOn+1024:UINT64_MAX;
 if(differentWave)check(target<12736 && 12736<stable,"The fixture's second score note must start in the fade");
 float leftError=0,rightError=0,heldPeak=0,overlapPeak=0;
 std::uint64_t firstDifference=UINT64_MAX;
 while(engine->position()<end){
  const auto at=engine->position();
  if(at==newOn){
   check(engine->instrument(0)==candidate && candidate->isNoteHeld(held) &&
         receipt->phase()==LoopPlaybackPublication::Phase::Adopted,"ADSR replay lost the held audition");
   ready(*candidate,*newOracle,fresh,freshHz,scope);
   note(fresh,freshHz,true,0);
  }
  if(at==bendAt){
   const TempoOnset bend{held,scope,heldOrigin,std::int64_t(bendAt),0,bendHz,0,true,true};
   auto originalBend=bend;originalBend.scope=scope-1;
   check(candidate->requestTempoOnset(bend) && oldOracle->requestTempoOnset(originalBend),
         "The old waveform could not prepare the held note's bend");
   const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
   while(!candidate->readyTempoOnset(bend) || !oldOracle->readyTempoOnset(originalBend)){
    check(std::chrono::steady_clock::now()<limit,"The held waveform's bend did not prepare");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
   }
   check(engine->previewPitch(held,0,bendHz) && reference->previewPitch(held,1,bendHz),
         "The held note's bend did not queue");
  }
  if(at==oldOff)note(held,hz,false,1);
  if(at==reusedOn){
   ready(*candidate,*newOracle,reused,hz,scope);
   note(reused,hz,true,0);
  }
  if(at==reusedOff)note(reused,hz,false,0);
  if(at==newOff)note(fresh,freshHz,false,0);
  const auto boundary=[at,end](auto event){return event>at?event:end;};
  const auto nextFrame=std::min({boundary(newOn),boundary(bendAt),boundary(oldOff),boundary(reusedOn),
                                 boundary(reusedOff),boundary(newOff),end});
  const auto count=unsigned(std::min<std::uint64_t>(block,nextFrame-at));
  step(count);
  for(unsigned i=0;i<count;++i){
   const auto frame=at+i;
   const auto right=std::abs(heard[2*i+1]-expected[2*i+1]);
   const auto left=frame>=stable?std::abs(heard[2*i]-expected[2*i]):0.f;
   if(std::max(left,right)>=1e-6f)firstDifference=std::min(firstDifference,frame);
   rightError=std::max(rightError,right);
   leftError=std::max(leftError,left);
   if(frame>=target && frame<newOn)heldPeak=std::max(heldPeak,std::abs(heard[2*i+1]));
   if(frame>=oldOff && frame<oldOff+960)overlapPeak=std::max(overlapPeak,std::abs(heard[2*i+1]));
  }
 }
 const auto error=std::max(leftError,rightError);
 std::cout<<"TEMPO_ACTIVE_SOURCE_ADOPTION differentWave="<<differentWave<<" target="<<target
          <<" newOn="<<newOn<<" bends="<<candidate->preparedTempoPitchStarts()<<" comparedFrames="<<end-target
          <<" pcmError="<<error<<" leftError="<<leftError<<" rightError="<<rightError
          <<" firstDifference="<<firstDifference<<" heldPeak="<<heldPeak<<" overlapPeak="<<overlapPeak
          <<" starts="<<candidate->preparedTempoStarts()-starts<<" active="<<candidate->hasVoiceInScope(scope)
          <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 check(error<1e-6f && heldPeak>.001f && overlapPeak>.001f &&
       engine->sourceMatches(0,after.channels[0]) && candidate->preparedTempoStarts()==starts+(differentWave?3:1) &&
       candidate->preparedTempoPitchStarts()==unsigned(differentWave) && !candidate->hasVoiceInScope(scope) && engine->playbackGeneration()==ctx.generation &&
       !engine->takePlanRejection() && !engine->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
       "ADSR replay changed the old or new audition envelope");
}
enum class WaveResizeCase { Unchanged, TwoWaveforms, SameFirstWaveform, Insufficient, NewSettings };
static void auditionAcrossRepeatedWaveChanges(const std::filesystem::path &root,bool lateStart,
                                               WaveResizeCase resize=WaveResizeCase::Unchanged){
 const bool settingsChange=resize==WaveResizeCase::NewSettings;
 const bool resizing=resize!=WaveResizeCase::Unchanged && !settingsChange;
 const bool rejectResize=resize==WaveResizeCase::Insufficient;
 constexpr unsigned rate=48000,block=256,midi=2;
 constexpr std::uint64_t delay=512,scope=tempoAuditionScope(0),epoch=1000000000;
 const auto stamp=[](std::uint64_t frame){return epoch+(frame*1000000000+24000)/48000;};
 const std::array<std::uint64_t,4> keys{1601,1602,1603,1604},referenceOffset{0,delay,delay,delay};
 const std::array<unsigned,4> referenceTrack{0,1,2,1};
 const std::array<double,4> hz{431.25,431.25,573.3,485.45};
 Document original;original.bpm=120;
 original.patterns[0].notes.clear();original.clips[0].length=Beat(16);
 auto &channel=original.channels[0];channel.kind="sampler";
 channel.asset=pathToUtf8(root/"audition-control.wav");
 auto &settings=channel.sampler;
 settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=4;settings.rootHz=hz[0];
 settings.loop=true;settings.attack=settings.decay=0;settings.release=.025;
 Document middle=original,last=original;
 if(resize!=WaveResizeCase::SameFirstWaveform)
  middle.channels[0].asset=pathToUtf8(root/"audition-other-wave.wav");
 if(resizing)middle.channels[0].sampler.tempoVoices=6;
 if(rejectResize)last.channels[0].sampler.tempoVoices=2;
 middle.channels[0].sampler.attack=.006;middle.channels[0].sampler.decay=.003;
 middle.channels[0].sampler.sustain=.64;middle.channels[0].sampler.release=.015;
 const auto third=root/"audition-third-wave.wav";wave(third,rate,783.99,3);
 last.channels[0].asset=pathToUtf8(third);
 last.channels[0].sampler.attack=.018;last.channels[0].sampler.release=.035;
 if(settingsChange){
  // Keep the same cropped PCM while changing both the map and tuning.
  middle.channels[0].sampler.endSeconds=.04;
  last.channels[0].asset=middle.channels[0].asset;
  auto &target=last.channels[0].sampler;
  target.endSeconds=.04;target.sourceBpm=90;target.loop=false;
  target.rootHz=2020;target.fineCents=20;
 }
 auto oracle=original;
 oracle.channels.push_back(middle.channels[0]);oracle.channels[1].id="reference-middle";
 oracle.channels.push_back(last.channels[0]);oracle.channels[2].id="reference-last";
 auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
 engine->prepare(original,root,rate);reference->prepare(oracle,root,rate);
 auto *current=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 std::array<SamplerInstrument *,3> referenceSampler{};
 for(unsigned i=0;i<referenceSampler.size();++i)
  referenceSampler[i]=dynamic_cast<SamplerInstrument *>(reference->instrument(i));
 check(current && std::ranges::all_of(referenceSampler,[](auto *s){return s!=nullptr;}),"Repeated WAV fixture lost a sampler");
 std::array<float,2*block> heard{},expected{};
 std::array<std::uint64_t,4> origin{};
 probe::Allocations trace;
 float error=0,peak=0;
 std::uint64_t firstDifference=UINT64_MAX;
 const auto step=[&](unsigned count){
  const auto at=engine->position();
  probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data(),count,stamp(at));probe::leave();
  reference->processInputAt(nullptr,0,expected.data(),count,stamp(at));engine->mainThreadTick();
  for(unsigned i=0;i<2*count;++i){
   const auto difference=std::abs(heard[i]-expected[i]);
   if(difference>=1e-6f)firstDifference=std::min(firstDifference,at+i/2);
   error=std::max(error,difference);
   peak=std::max(peak,std::abs(heard[i]));
  }
 };
 const auto until=[&](std::uint64_t end){
  while(engine->position()<end)step(unsigned(std::min<std::uint64_t>(block,end-engine->position())));
 };
 const auto warm=[&](unsigned part,const TempoOnset &key){
  const auto track=referenceTrack[part];
  auto other=key;other.scope=scope-track;
  other.origin+=std::int64_t(referenceOffset[part]);other.at+=std::int64_t(referenceOffset[part]);
  check(current->requestTempoOnset(key) && referenceSampler[track]->requestTempoOnset(other),"WAV audition work could not queue");
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!current->readyTempoOnset(key) || !referenceSampler[track]->readyTempoOnset(other)){
   check(std::chrono::steady_clock::now()<deadline,"WAV audition work did not prepare");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
 };
 const auto note=[&](unsigned part,bool on){
  const auto at=engine->position();
  if(on)origin[part]=at;
  check(engine->previewNote(keys[part],0,hz[part],on?.75:0,on,midi,stamp(at)) &&
        reference->previewNote(keys[part],referenceTrack[part],hz[part],on?.75:0,on,midi,stamp(at+referenceOffset[part])),
        "WAV audition note could not queue");
 };
 const auto start=[&](unsigned part){
  const auto at=std::int64_t(engine->position());
  warm(part,{keys[part],scope,at,at,0,hz[part],0,true});
  note(part,true);
 };
 const auto bend=[&](unsigned part,double pitch){
  const auto at=engine->position();
  warm(part,{keys[part],scope,std::int64_t(origin[part]),std::int64_t(at),0,pitch,0,true,true});
  check(engine->previewPitch(keys[part],0,pitch,stamp(at)) &&
        reference->previewPitch(keys[part],referenceTrack[part],pitch,stamp(at+referenceOffset[part])),
        "WAV audition bend could not queue");
 };
 until(2*block);
 std::array<TempoOnset,4> blockers{};
 for(unsigned i=0;i<blockers.size();++i){
  blockers[i]={1700u+i,881,0,0,0,hz[0]+double(i),0,true};
  warm(0,blockers[i]);
 }
 note(0,true);until(engine->position()+delay);
 check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(0)->waiting,
       "The original note must start with a fixed input delay");
 for(auto &key:blockers){
  check(current->cancelTempoOnset(key),"Cannot release the original audition worker");
  key.scope=scope;
  check(referenceSampler[0]->cancelTempoOnset(key),"Cannot release its reference worker");
 }
 warm(0,{keys[0],scope,std::int64_t(origin[0]),std::int64_t(origin[0]),0,hz[0],0,true});
 until(engine->position()+2*block);
 check(current->isNoteHeld(keys[0]) && engine->tempoAuditionStatus(0)->delayFrames==delay,
       "The held audition does not have the intended input delay");
 const auto generation=engine->playbackGeneration();
 std::vector<TempoOnset> middleBlockers(middle.channels[0].sampler.tempoVoices);
 const auto replace=[&](const Document &a,const Document &b,bool withQueuedBend){
  PlaybackCompiler worker;
  const auto ctx=engine->playbackCompileContext();
  const auto ticket=worker.submit(std::make_shared<const Document>(a),std::make_shared<const Document>(b),ctx);
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  decltype(worker.take()) result;
  while(!(result=worker.take())){
   check(std::chrono::steady_clock::now()<deadline,"Repeated WAV replacement timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if(!result->error.empty())throw std::runtime_error(result->error);
  check(result->ticket==ticket && result->update && result->update->adoptionTime &&
        result->update->sources.size()==1 && result->update->replaySourceMask==1,"WAV replay was not staged");
  auto &packet=result->update;
  auto *candidate=dynamic_cast<SamplerInstrument *>(packet->sources[0].instrument.get());
  auto receipt=std::make_shared<LoopPlaybackPublication>();packet->loopPublication=receipt;
  const auto target=packet->adoptionTime->frame,stable=target+packet->sourceWarmFrames+256;
  check(candidate && engine->queueCompiledPlayback(packet,ctx.generation)==PlaybackQueueResult::Queued,
        "Repeated WAV replacement did not queue");
  if(withQueuedBend){
   until(target-(lateStart?640:192));
   if(lateStart){
    for(unsigned i=0;i<middleBlockers.size();++i){
     auto &key=middleBlockers[i];key={1800u+i,882,0,0,0,hz[1]+double(i),0,true};
     auto other=key;other.scope=scope-1;other.origin+=delay;other.at+=delay;
     check(current->registerTempoAuditionStart(key) && referenceSampler[1]->registerTempoAuditionStart(other),
           "Cannot reserve the middle WAV worker before the late start");
     warm(1,key);
    }
    note(3,true);
   }else start(3);
   until(target-128);
   bend(0,488.75);
   until(target);
   check(!current->preparedTempoPitchStarts() && !current->isNoteHeld(keys[3]),
         "A queued event was delivered before the second handoff");
   if(lateStart)check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(1)->waiting,
                      "The old-wave note did not enter late preparation before the handoff");
  }
  until(stable);
  if(rejectResize && withQueuedBend){
   check(engine->instrument(0)==current && receipt->phase()==LoopPlaybackPublication::Phase::Rejected &&
         engine->sourceMatches(0,a.channels[0]),"A shrink without space for the queued note replaced the old sampler");
   return target;
  }
  check(engine->instrument(0)==candidate && receipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
        engine->sourceMatches(0,b.channels[0]),"WAV replacement did not preserve the held audition");
  current=candidate;
  check(current->tempoPreparationCapacity()==b.channels[0].sampler.tempoVoices,
        "WAV change did not adopt the requested polyphony");
  return target;
 };
 const auto first=replace(original,middle,false);
 start(1);until(engine->position()+delay+block);
 check(current->isNoteHeld(keys[0]) && current->isNoteHeld(keys[1]),"The first two WAVs must both sound");
 const auto second=replace(middle,last,true);
 const auto pendingStart=second+320;
 until(pendingStart);
 check(!current->isNoteHeld(keys[3]),"The old-wave note sounded too early");
 if(lateStart){
  check(engine->tempoAuditionStatus(0)->waiting && reference->tempoAuditionStatus(1)->waiting,
        "Late old-wave preparation was lost while changing receivers");
  for(const auto &key:middleBlockers){
   auto other=key;other.scope=scope-1;other.origin+=delay;other.at+=delay;
   check(current->cancelTempoOnset(key) && referenceSampler[1]->cancelTempoOnset(other),
         "The old-wave pool could not be unblocked after adoption");
   current->forgetTempoAuditionStart(key);referenceSampler[1]->forgetTempoAuditionStart(other);
  }
  warm(3,{keys[3],scope,std::int64_t(origin[3]),std::int64_t(origin[3]),0,hz[3],0,true});
 }
 step(1);check(current->isNoteHeld(keys[3]),"The transferred old-wave note missed its onset");
 const auto bendDue=second-128+delay;
 until(bendDue);check(!current->preparedTempoPitchStarts(),"Queued old-wave bend moved earlier");
 step(1);check(current->preparedTempoPitchStarts()==1,"Queued old-wave bend missed its original frame");
 if(!rejectResize){start(2);until(engine->position()+delay+block);}
 check(current->isNoteHeld(keys[0]) && current->isNoteHeld(keys[1]) && current->isNoteHeld(keys[3]) &&
       (current->isNoteHeld(keys[2])!=rejectResize),"The retained and newly started WAV voices do not match the resize outcome");
 const auto secondBendDue=engine->position()+delay;
 bend(1,522.25);until(secondBendDue);step(1);
 check(current->preparedTempoPitchStarts()==2,"Second retained WAV did not use its own bend processor");
 if(settingsChange){
  const auto at=engine->position();
  check(engine->previewPitch(keys[3],0,455.5,stamp(at)) &&
        reference->previewPitch(keys[3],1,455.5,stamp(at+referenceOffset[3])),"Carried spectral bend did not queue");
  until(at+delay+block);
 }
 for(unsigned i=0;i<keys.size();++i)if(i!=2 || !rejectResize){note(i,false);until(engine->position()+block);}
 until(engine->position()+delay+2048);
 const bool tails=current->hasVoiceInScope(scope), rejected=engine->takePlanRejection(), failed=engine->takePluginProcessingError();
 std::cout<<"TEMPO_MULTI_WAVE_ADOPTION lateStart="<<lateStart<<" resize="<<int(resize)
          <<" first="<<first<<" second="<<second
          <<" pendingStart="<<pendingStart<<" bendAt="<<bendDue
          <<" comparedFrames="<<engine->position()<<" pcmError="<<error<<" firstDifference="<<firstDifference
          <<" tails="<<tails<<" rejected="<<rejected<<" failed="<<failed
          <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 check(error<1e-6f && peak>.001f && !tails && engine->playbackGeneration()==generation && !rejected && !failed &&
       !trace.allocations && !trace.deallocations,"Repeated WAV changes lost audio, timing or a voice gate");
}
static void auditionAcrossTransportLoop(const std::filesystem::path &root,bool pedal,bool recording,bool scoreControls,
                                       bool editRange=false,bool endPassed=false){
 constexpr unsigned rate=48000,block=256,midi=2;
 constexpr std::uint64_t scope=tempoAuditionScope(0),first=2001,second=2002,delay=512;
 constexpr std::uint64_t loopStart=1024,loopEnd=8192,wrap=loopEnd-loopStart;
 constexpr double hz=431.25,nextHz=466.16;
 const auto beat=[](std::uint64_t frame){return Beat(std::int64_t(frame),rate/2);};
 Document document;
 document.bpm=120;document.loopRange=true;document.loopStart=beat(loopStart);document.loopEnd=beat(loopEnd);
 auto &channel=document.channels[0];channel.kind="sampler";
 channel.asset=pathToUtf8(root/"audition-control.wav");
 auto &settings=channel.sampler;
 settings.tempoSync=true;settings.sourceBpm=120;settings.tempoVoices=4;
 settings.rootHz=hz;settings.loop=true;settings.attack=settings.decay=0;settings.release=.02;
 Note held;
 held.id="wrap-score";held.channelId=channel.id;held.midiChannel=midi;
 held.start=Beat{};held.duration=beat(10000);held.pitch.value=hz;held.velocity=.4;
 document.patterns[0].notes={held};
 if(scoreControls)document.patterns[0].midiControls={{"wrap-score-pan",Beat{},channel.id,midi,10,21,false}};
 document.clips[0].length=Beat(8);
 auto edited=document;
 const auto newStart=loopStart+(editRange?512:0);
 if(editRange){
  document.loopEnd=beat(loopEnd+1024);
  edited.loopStart=beat(newStart);
  if(scoreControls){
   document.patterns[0].midiControls.push_back({"after-old-loop-start",beat(loopStart+256),channel.id,midi,11,75,false});
   edited.patterns[0].midiControls=document.patterns[0].midiControls;
  }
 }
 auto liveOnly=document;liveOnly.loopRange=false;liveOnly.patterns[0].notes.clear();liveOnly.patterns[0].midiControls.clear();

 auto engine=std::make_unique<AudioEngine>(),score=std::make_unique<AudioEngine>(),live=std::make_unique<AudioEngine>();
 engine->prepare(document,root,rate);engine->setLoop(true);engine->seek(loopStart);
 engine->setMidiLoopRecording(recording);
 score->prepare(edited,root,rate);score->setLoop(true);score->seek(loopStart);
 score->setMidiLoopRecording(recording);
 if(endPassed)score->setLoop(false);
 live->prepare(liveOnly,root,rate);live->setLoop(false);live->seek(loopStart);
 auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
 auto *reference=dynamic_cast<SamplerInstrument *>(live->instrument(0));
 check(sampler && reference,"Transport loop lost its tempo audition samplers");
 probe::Allocations trace;
 std::array<float,2*block> heard{},arranged{},preview{};
 std::uint64_t elapsed=0;
 float error=0,peak=0;
 const auto stamp=[&]{return 1000000000ull+(elapsed*1000000000ull+rate/2)/rate;};
 const auto step=[&](unsigned count){
  const auto now=stamp();
  probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data(),count,now);probe::leave();
  score->processInputAt(nullptr,0,arranged.data(),count,now);
  live->processInputAt(nullptr,0,preview.data(),count,now);
  for(unsigned i=0;i<2*count;++i){
   error=std::max(error,std::abs(heard[i]-(arranged[i]+preview[i])));
   peak=std::max(peak,std::abs(preview[i]));
  }
  elapsed+=count;
 };
 const auto until=[&](std::uint64_t end){
  while(elapsed<end)step(unsigned(std::min<std::uint64_t>(block,end-elapsed)));
 };
 const auto note=[&](std::uint64_t id,double pitch,bool on){
  for(auto *receiver:{engine.get(),live.get()})
   check(receiver->previewNote(id,0,pitch,on?.65:0,on,midi,stamp()),"Loop audition note did not queue");
 };
 const auto cc=[&](unsigned control,unsigned value){
  for(auto *receiver:{engine.get(),live.get()})
   check(receiver->previewControlChange(0,midi,control,value,stamp()),"Loop audition control did not queue");
 };
 const auto warm=[&](const TempoOnset &request){
  check(sampler->requestTempoOnset(request) && reference->requestTempoOnset(request),"Loop audition onset did not queue");
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(!sampler->readyTempoOnset(request) || !reference->readyTempoOnset(request)){
   check(std::chrono::steady_clock::now()<deadline,"Loop audition onset preparation timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
 };
 until(2*block);
 std::array<TempoOnset,4> blockers{};
 for(unsigned i=0;i<blockers.size();++i){
  blockers[i]={2100u+i,993,0,0,0,hz+i,0,true};
  warm(blockers[i]);
 }
 cc(10,107);cc(11,88);
 const auto origin=std::int64_t(engine->position());
 note(first,hz,true);until(elapsed+delay);
 check(engine->tempoAuditionStatus(0)->waiting && live->tempoAuditionStatus(0)->waiting,
       "Loop audition did not acquire a fixed delay");
 for(const auto &request:blockers)
  check(sampler->cancelTempoOnset(request) && reference->cancelTempoOnset(request),"Cannot release loop audition preparation");
 warm({first,scope,origin,origin,0,hz,0,true});
 until(elapsed+2*block);
 check(sampler->isNoteHeld(first) && engine->tempoAuditionStatus(0)->delayFrames==delay,
       "The first loop audition note has the wrong gate or delay");
 if(pedal){cc(64,127);note(first,hz,false);until(elapsed+delay+block);}
 until(wrap-128);
 const auto project=std::int64_t(engine->position());
 warm({second,scope,project,project,0,nextHz,0,true});note(second,nextHz,true);
 if(!pedal){
  warm({first,scope,origin,project,0,nextHz,0,true,true});
  for(auto *receiver:{engine.get(),live.get()})
   check(receiver->previewPitch(first,0,nextHz,stamp()),"A cross-loop audition bend could not queue");
 }
 const auto generation=engine->playbackGeneration();
 const auto seam=wrap+(endPassed?32u:0u);
 if(editRange){
  const auto editAt=endPassed?seam:wrap-64;
  until(editAt);
  PlaybackCompiler compiler;
  const auto ticket=compiler.submit(std::make_shared<const Document>(document),
      std::make_shared<const Document>(edited),engine->playbackCompileContext());
  auto result=decltype(compiler.take()){};
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(!(result=compiler.take())){
   check(std::chrono::steady_clock::now()<deadline,"Loop range preparation timed out");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(result->ticket==ticket && result->update && result->update->loopRangeEdit && result->error.empty(),
        "Live loop range was not prepared");
  auto receipt=std::make_shared<LoopPlaybackPublication>();
  result->update->loopPublication=receipt;
  check(engine->queueCompiledPlayback(result->update,generation)==PlaybackQueueResult::Queued,"Live loop range could not queue");
  if(endPassed)score->setLoop(true);
  step(1);
  check(receipt->phase()==LoopPlaybackPublication::Phase::Adopted && engine->instrument(0)==sampler &&
        engine->position()==(endPassed?newStart:loopStart+editAt)+1,
        "Range adoption replaced the instrument or redirected the wrong sample");
 }
 until(seam+64);
 check(engine->position()==newStart+64 && score->position()==engine->position() &&
       (pedal?sampler->hasPedalHeldVoice(scope):sampler->isNoteHeld(first)) && !sampler->isNoteHeld(second),
       "The score wrap moved or ended a live gate");
 const auto due=wrap-128+delay;
 until(due);
 check(!sampler->isNoteHeld(second),"The queued audition was advanced");
 step(1);
 check(sampler->isNoteHeld(second) && sampler->preparedTempoPitchStarts()==unsigned(!pedal),
       "The queued audition onset or bend did not take effect at its original render frame");
 cc(11,119);
 if(pedal)cc(64,0);else note(first,hz,false);
 note(second,nextHz,false);
 until(elapsed+delay+2048);
 std::cout<<"TEMPO_LOOP_AUDITION pedal="<<pedal<<" recording="<<recording<<" scoreCC="<<scoreControls
          <<" editRange="<<editRange<<" endPassed="<<endPassed
          <<" frames="<<elapsed<<" onset="<<due<<" error="<<error
          <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 check(error<1e-6f && peak>.001f && !sampler->hasVoiceInScope(scope) &&
       !engine->takePluginProcessingError() && !engine->takePlanRejection() &&
       engine->playbackGeneration()==generation && !trace.allocations && !trace.deallocations,
       "Transport loop changed the live or arrangement PCM, a gate, or the audio memory budget");
}
static void runSamplerTests(const std::filesystem::path &root,bool auditionReplay){
 auditionControlsDuringSourceReplay(root);
 for(const auto scenario:{WaitingAuditionCase::Plain,WaitingAuditionCase::Bend,WaitingAuditionCase::IncompatibleBend})
  pendingAuditionDuringSourceReplay(root,scenario);
 for(const auto scenario:{ActiveAuditionCase::MixEdit,ActiveAuditionCase::HeldReplay,ActiveAuditionCase::ReleaseReplay,
                           ActiveAuditionCase::QueuedBend,ActiveAuditionCase::QueuedNote,ActiveAuditionCase::LateNote})
  activeAuditionDuringScoreEdit(root,scenario);
 for(const bool differentWave:{false,true})auditionAcrossSourceChange(root,differentWave);
 for(const bool lateStart:{false,true}){
  auditionAcrossRepeatedWaveChanges(root,lateStart);
  auditionAcrossRepeatedWaveChanges(root,lateStart,WaveResizeCase::TwoWaveforms);
  auditionAcrossRepeatedWaveChanges(root,lateStart,WaveResizeCase::NewSettings);
 }
 auditionAcrossRepeatedWaveChanges(root,false,WaveResizeCase::SameFirstWaveform);
 auditionAcrossRepeatedWaveChanges(root,false,WaveResizeCase::Insufficient);
 for(bool recording:{false,true})for(bool pedal:{false,true})for(bool scoreControls:{false,true})
  auditionAcrossTransportLoop(root,pedal,recording,scoreControls);
 for(bool endPassed:{false,true})for(bool scoreControls:{false,true})
  auditionAcrossTransportLoop(root,false,false,scoreControls,true,endPassed);
 if(auditionReplay)return;
 for(unsigned sourceRate:{44100u,48000u})for(bool clipped:{false,true})for(bool ramp:{false,true}){
  const auto input=root/(std::to_string(sourceRate)+".wav");wave(input,sourceRate);Document doc;doc.bpm=150;if(ramp){doc.bpm=90;doc.tempo={{"ramp-a",Beat(0),90,true},{"ramp-b",Beat(6),150,false}};}auto &channel=doc.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(input);channel.sampler.tempoSync=true;channel.sampler.sourceBpm=120;channel.sampler.tempoVoices=2;channel.sampler.startSeconds=.2;channel.sampler.endSeconds=3;channel.sampler.rootHz=431.25;channel.sampler.attack=0;channel.sampler.decay=0;channel.sampler.sustain=1;channel.sampler.release=.02;
  Note n;n.id="audio";n.pitch.value=431.25;n.start=Beat(0);n.duration=Beat(4);n.sampleOffsetSeconds=.1;doc.patterns[0].notes={n};doc.clips[0].start=Beat(2);doc.clips[0].length=Beat(4);if(clipped)doc.clips[0].sourceOffset=Beat(1);validate(doc);
  auto engine=std::make_unique<AudioEngine>();engine->prepare(doc,root,48000);std::vector<float> heard(48000*3*2);probe::Allocations trace;probe::enter(&trace);for(unsigned at=0;at<48000*3;){const auto count=std::min(137u,48000*3-at);engine->process(heard.data()+at*2,count);at+=count;}probe::leave();check(!engine->takePluginProcessingError() && trace.allocations==0 && trace.deallocations==0,"Tempo engine failed or allocated in callback");
  const auto expected=TempoMap(doc).secondsAt((clipped?1:2)+1.2);unsigned peak=0;for(unsigned i=unsigned((expected-.15)*48000);i<unsigned((expected+.15)*48000);++i)if(std::abs(heard[i*2])>std::abs(heard[peak*2]))peak=i;const auto error=double(peak)/48000-expected;check(std::abs(error)<.03,"Warped source marker did not follow note/Clip musical origin");
  auto full=std::make_unique<AudioEngine>();full->prepare(doc,root,48000);std::vector<float> continuous(heard.size());full->process(continuous.data(),48000*3);const auto partition=difference(heard,continuous);check(partition<1e-6,"Callback partition changed tempo sample audio");
  const auto scene=std::to_string(sourceRate)+(clipped?"-cut":"-whole")+(ramp?"-ramp":"-fixed");const auto project=root/(scene+".cwv");saveProject(doc,project);check(loadProject(project)==doc && nlohmann::json::parse(documentJson(doc))["formatVersion"]==41,"Tempo sampler project roundtrip failed");
  const auto rendered=root/(scene+"-export.wav");exportWav(doc,root,rendered,48000,nullptr,1);const auto wav=SampleAsset::load(rendered);check(wav.stereo.size()>=heard.size(),"Tempo WAV was truncated");const auto wavError=difference(heard,{wav.stereo.begin(),wav.stereo.begin()+heard.size()});check(wavError<1e-6,"Tempo realtime and offline export differ");
  if(sourceRate==48000 && !clipped && !ramp){const auto portable=loadProject(collectProject(doc,root/"portable",root));check(portable.channels[0].sampler==doc.channels[0].sampler && portable.patterns==doc.patterns,"Resource collection lost tempo/sample metadata");}
  auto sought=std::make_unique<AudioEngine>();sought->prepare(doc,root,48000);const auto seekAt=std::uint64_t(std::llround(std::max(TempoMap(doc).secondsAt(2)+.001,expected-.1)*48000));sought->seek(seekAt);std::vector<float> resumed(48000);sought->process(resumed.data(),24000);check(std::any_of(resumed.begin(),resumed.end(),[](float v){return std::abs(v)>.005f;}),"Tempo seek inside note is silent");unsigned seekPeak=0;for(unsigned i=0;i<24000;++i)if(std::abs(resumed[i*2])>std::abs(resumed[seekPeak*2]))seekPeak=i;check(std::abs(double(seekAt+seekPeak)/48000-expected)<.03,"Seek lost source musical position");
  auto loopDoc=doc;loopDoc.loopRange=true;loopDoc.loopStart=Beat(2);loopDoc.loopEnd=Beat(6);const auto tempo=TempoMap(loopDoc);const auto start=std::uint64_t(std::llround(tempo.secondsAt(2)*48000)),end=std::uint64_t(std::llround(tempo.secondsAt(6)*48000)),period=end-start;auto looping=std::make_unique<AudioEngine>();looping->prepare(loopDoc,root,48000);looping->setLoop(true);looping->seek(start);std::vector<float> loops(std::size_t(period*4));probe::enter(&trace);looping->process(loops.data(),unsigned(period*2));probe::leave();double loopError=0;for(auto at=std::uint64_t(7200);at+2400<period;++at)for(unsigned c=0;c<2;++c)loopError=std::max(loopError,std::abs(double(loops[at*2+c])-loops[(at+period)*2+c]));const bool loopFailed=looping->takePluginProcessingError();if(loopError>=1e-6 || loopFailed || trace.allocations || trace.deallocations)
   std::cerr<<"Loop reconstruction failed: "<<scene<<" pcmError="<<loopError<<" engineError="<<loopFailed<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
  check(loopError<1e-6 && !loopFailed && trace.allocations==0 && trace.deallocations==0,"Tempo loop did not reconstruct source/gates without audio allocation");
  std::cout<<"TEMPO_SAMPLER sourceRate="<<sourceRate<<" clipped="<<clipped<<" ramp="<<ramp<<" markerSeconds="<<double(peak)/48000<<" markerError="<<error<<" partitionError="<<partition<<" wavError="<<wavError<<" loopError="<<loopError<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
 }
#ifndef CW_TEMPO_INVERSE_WORKER
 retainedRootOnset(root);
 sharedVoiceEdits(root);
 retainedRecentOnsets(root);
#endif
 Document control;auto &c=control.channels[0];c.kind="sampler";c.asset=pathToUtf8(root/"48000.wav");c.sampler.tempoSync=true;c.sampler.sourceBpm=120;c.sampler.tempoVoices=2;c.sampler.rootHz=431.25;c.sampler.loop=true;c.sampler.attack=c.sampler.decay=0;c.sampler.sustain=1;c.sampler.release=.02;
 auto sampler=makeBuiltinInstrument(c,root,48000,true,{},&control);const MidiControlAddress address{71,3};check(sampler->beginMidiControls(address),"Tempo CC context failed");prepareSamplerPlaybackContext(*sampler,7,{71,0,1000,0,true},1000,{});check(sampler->noteOnWithMidi(7,431.25,.8,address),"Tempo controlled note failed");check(sampler->controlChange(address,64,127),"Tempo pedal failed");sampler->noteOff(7);std::array<float,1024> samples{};sampler->render(samples.data(),512);check(std::any_of(samples.begin(),samples.end(),[](float v){return std::abs(v)>.005;}),"Tempo sustain pedal lost held sound");
 check(sampler->controlChange(address,7,0),"Tempo volume CC rejected");sampler->render(samples.data(),512);check(std::all_of(samples.begin(),samples.end(),[](float v){return v==0;}),"Tempo CC7 did not silence voice");check(sampler->controlChange(address,7,100) && sampler->controlChange(address,10,0),"Tempo CC restore/pan failed");sampler->render(samples.data(),512);double left=0,right=0;for(unsigned i=0;i<512;++i){left+=std::abs(samples[i*2]);right+=std::abs(samples[i*2+1]);}check(left>1 && right==0,"Tempo pan did not preserve sampler mapping");check(sampler->controlChange(address,64,0),"Tempo pedal release failed");for(unsigned i=0;i<4;++i)sampler->render(samples.data(),512);check(std::all_of(samples.begin(),samples.end(),[](float v){return v==0;}),"Tempo released note did not finish envelope");
#if defined(_WIN32) && defined(CW_TEMPO_INVERSE_WORKER)
 if(const auto *enabled=std::getenv("CENTWEAVE_TEMPO_INVERSE_INTERLEAVE"); enabled && std::getenv("CENTWEAVE_TEMPO_INVERSE_WORKER")){
  const std::string flag=enabled;
  for(double bpm:{60.,120.,240.})for(bool loop:{false,true}){
   auto session=control;
   session.bpm=bpm;
   auto settings=c.sampler;
   settings.loop=loop;
   settings.endSeconds=.16;
   settings.tempoVoices=8;
   settings.attack=.005;
   settings.decay=.01;
   settings.sustain=.8;
   SamplerInstrument candidate(root/"48000.wav",48000,settings,true,SampleLoadMode::Automatic,&session);
   check(_putenv_s("CENTWEAVE_TEMPO_INVERSE_INTERLEAVE","")==0,"Could not select serial tempo render");
   SamplerInstrument reference(root/"48000.wav",48000,settings,true,SampleLoadMode::Automatic,&session);
   check(_putenv_s("CENTWEAVE_TEMPO_INVERSE_INTERLEAVE",flag.c_str())==0,"Could not restore interleaved tempo render");
   for(unsigned i=0;i<8;++i){
    const auto hz=431.25*std::exp2(double(i)/18);
    check(candidate.noteOn(i+1,hz,.25+i*.06) && reference.noteOn(i+1,hz,.25+i*.06),"Cannot start interleaved comparison voices");
   }
   constexpr int sizes[]={256,241,137,128,65,64,63,31,1,311,768};
   std::array<float,1536> serial{},interleaved{};
   probe::Allocations allocation;
   bool heard=false;
   for(unsigned round=0;round<180;++round){
    if(round==14){candidate.setPitch(4,445.5);reference.setPitch(4,445.5);}
    if(round==35 || round==90){
     const unsigned first=round==35?1:5;
     for(unsigned i=first;i<first+4;++i){candidate.noteOff(i);reference.noteOff(i);}
    }
    const int frames=sizes[round%std::size(sizes)];
    probe::enter(&allocation);candidate.render(interleaved.data(),frames);probe::leave();
    reference.render(serial.data(),frames);
    if(std::memcmp(serial.data(),interleaved.data(),frames*2*sizeof(float))!=0){
     std::cerr<<"Tempo render mismatch bpm="<<bpm<<" loop="<<loop<<" round="<<round<<" frames="<<frames<<'\n';
     check(false,"Interleaving changed sampler PCM");
    }
    check(candidate.logicalVoices()==reference.logicalVoices(),"Interleaving shifted voice retirement");
    heard=heard || std::any_of(interleaved.begin(),interleaved.begin()+frames*2,[](float v){return std::abs(v)>.0001f;});
   }
   check(heard && !candidate.logicalVoices() && !reference.logicalVoices() && !candidate.takeProcessingError()
         && !reference.takeProcessingError() && !allocation.allocations && !allocation.deallocations,
         "Interleaved sampler was silent, did not release voices or allocated in render");
   std::cout<<"TEMPO_INTERLEAVE_PCM bpm="<<bpm<<" loop="<<loop<<" blocks=180 pcmError=0 audioNew="
            <<allocation.allocations<<" audioDelete="<<allocation.deallocations<<'\n';
  }
 }
#endif
 c.sampler.tempoVoices=1;auto limited=makeBuiltinInstrument(c,root,48000,true,{},&control);check(limited->noteOn(1,431.25,.8) && limited->noteOn(2,433.25,.8) && limited->logicalVoices()==1 && static_cast<SamplerInstrument *>(limited.get())->stolen()==1,"Tempo polyphony limit/steal differs from settings");limited->silence();
 {
  auto rejected=control;rejected.channels[0].sampler.release=0;
  for(auto &pattern:rejected.patterns){pattern.notes.clear();pattern.midiControls.clear();}
  auto engine=std::make_unique<AudioEngine>();engine->prepare(rejected,root,48000,true);engine->setAuditionOnly(true);
  std::array<double,128> keys{};keys[69]=2500;keys[70]=431.25;engine->configureMidiInput(0,keys,MidiPerformance{},0);
  constexpr std::uint64_t epoch=1000000000;std::array<float,512> audio{};probe::Allocations trace;
  check(engine->enqueueMidiInput({144u|(69u<<8)|(100u<<16),0,epoch}),"Out-of-range audition ingress rejected before the instrument");
  probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data(),256,epoch);probe::leave();
  check(engine->midiInputTiming().rejectedNotes==1 && !engine->takeMidiInputFailure() && !engine->takePluginProcessingError() &&
        engine->instrument(0)->logicalVoices()==0 && std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),
        "Instrument refusal was silent in diagnostics, created a voice, or failed the input route");
  check(engine->enqueueMidiInput({144u|(70u<<8)|(100u<<16),0,epoch+6000000}),"Valid note after refusal rejected");
  probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data(),256,epoch+6000000);probe::leave();
  check(engine->instrument(0)->logicalVoices()==1 && std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>.001f;}),
        "Instrument refusal blocked a later supported note");
  check(engine->enqueueMidiInput({128u|(69u<<8),0,epoch+12000000}) && engine->enqueueMidiInput({128u|(70u<<8),0,epoch+12000000}),"Refused/accepted release ingress failed");
  probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data(),256,epoch+12000000);probe::leave();
  check(engine->previewNote(211,0,431.25,.8,true),"Duplicate-id reference onset rejected");
  engine->processInputAt(nullptr,0,audio.data(),256,epoch+18000000);
  check(engine->instrument(0)->isNoteHeld(211),"Duplicate-id reference voice not held");
  check(engine->previewNote(211,0,440,.8,true),"Duplicate-id queue admission failed");
  probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data(),256,epoch+24000000);probe::leave();
  check(engine->midiInputTiming().rejectedNotes==2 && engine->instrument(0)->isNoteHeld(211),"Rejected retrigger discarded the existing same-ID voice");
  check(engine->previewNote(211,0,431.25,0,false),"Original same-ID release queue failed");
  engine->processInputAt(nullptr,0,audio.data(),256,epoch+30000000);
  check(!engine->instrument(0)->isNoteHeld(211) && !engine->takeMidiInputFailure() && !engine->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
        "Rejection recovery stuck a key, failed the route or allocated in audio");
  engine->configureMidiInput(0,keys,MidiPerformance{},0);
  check(engine->midiInputTiming().rejectedNotes==0,"New input session retained rejected-note diagnostics");
  std::cout<<"PASS audition refusal: source range, diagnostics, supported-note recovery, duplicate ID ownership and realtime allocation trace\n";
 }
 for(bool midi:{false,true}){
  auto live=control;live.masterGain=1;live.bpm=240;live.patterns[0].notes.clear();
  live.channels[0].sampler.tempoVoices=2;live.channels[0].sampler.release=.015;
  auto engine=std::make_unique<AudioEngine>();engine->prepare(live,root,48000);engine->setAuditionOnly(true);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Async audition lost sampler");
  if(midi){std::array<double,128> keys{};keys.fill(431.25);engine->configureMidiInput(0,keys,MidiPerformance{},0);}
  const TempoOnset fillers[]={{900001,900,0,0,0,431.25,0,true},{900002,900,0,0,0,440,0,true}};
  auto await=[&](auto condition){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!condition()){check(std::chrono::steady_clock::now()<deadline,"Audition fixture preparation timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
  for(const auto &key:fillers){check(sampler->requestTempoOnset(key),"Cannot hold audition preparation slots");await([&]{return sampler->readyTempoOnset(key);});}
  constexpr std::uint64_t epoch=1000000000;constexpr unsigned total=24000;std::vector<float> heard(total*2),expected(total*2);probe::Allocations trace;
  auto stamp=[&](unsigned frame){return epoch+(std::uint64_t(frame)*1000000000+24000)/48000;};
  auto enqueue=[&](AudioEngine &e,unsigned offset){
   if(midi && &e==engine.get()){
    check(e.enqueueMidiInput({0xb2u|(7u<<8)|(64u<<16),0,stamp(offset)}) && e.enqueueMidiInput({0x92u|(69u<<8)|(102u<<16),0,stamp(offset)}) && e.enqueueMidiInput({0x82u|(69u<<8),0,stamp(offset+48)}),"Cannot enqueue raw MIDI short audition");return;
   }
   check(e.previewControlChange(0,2,7,64,stamp(offset)) && e.previewNote(711,0,431.25,midi?102./127:.8,true,2,stamp(offset)),"Cannot enqueue short async onset");
   if(!midi)check(e.previewExpression(711,0,.5,false,stamp(offset+16)) && e.previewExpression(711,0,.6,true,stamp(offset+24)),"Cannot enqueue short async expressions");
   check(e.previewNote(711,0,431.25,0,false,2,stamp(offset+48)),"Cannot enqueue short async release");
  };
  enqueue(*engine,0);
  unsigned at=0;auto step=[&]{probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data()+at*2,256,stamp(at));probe::leave();at+=256;};
  step();auto waiting=engine->tempoAuditionStatus(0);check(waiting && waiting->waiting && sampler->logicalVoices()==0 && !sampler->tempoPreparationMisses(),"Unprepared audition fell back to synchronous processing");
  for(const auto &key:fillers)check(sampler->cancelTempoOnset(key),"Cannot release audition fixture slots");
  while(at+256<=total){step();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  const auto status=engine->tempoAuditionStatus(0);check(status && !status->failed && !status->waiting && status->delayFrames>=256 && status->delayFrames<12000,"Async audition delay/status invalid");
  check(!sampler->tempoPreparationMisses() && sampler->preparedTempoStarts()==1 && sampler->logicalVoices()==0 && !trace.allocations && !trace.deallocations && !engine->takePluginProcessingError(),"Async short note lost release, used slow onset or allocated in callback");
  check(std::any_of(heard.begin(),heard.end(),[](float x){return std::abs(x)>1e-5f;}),"Short note released before readiness disappeared");
  auto reference=std::make_unique<AudioEngine>();reference->prepare(live,root,48000,true);reference->setAuditionOnly(true);enqueue(*reference,unsigned(status->delayFrames));
  for(unsigned first=0;first+256<=total;first+=256)reference->processInputAt(nullptr,0,expected.data()+first*2,256,stamp(first));
  const auto delta=difference(heard,expected);check(delta<1e-6,"Async audition changed note duration, pressure/brightness, CC or PCM");
  check(!engine->takeMidiInputFailure() && !engine->midiInputTiming().rejectedNotes,"Async route reported an input failure");
  std::cout<<"TEMPO_ASYNC_AUDITION midi="<<midi<<" delayFrames="<<status->delayFrames<<" pcmError="<<delta<<" prepared="<<sampler->preparedTempoStarts()<<" misses="<<sampler->tempoPreparationMisses()<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
  engine->reset();engine->setAuditionOnly(true);
  for(const auto &key:fillers){check(sampler->requestTempoOnset(key),"Cannot block cancellation fixture");await([&]{return sampler->readyTempoOnset(key);});}
  check(engine->previewNote(712,0,431.25,.8,true),"Pending cancellation onset rejected");
  std::array<float,512> cancelled{};engine->processInputAt(nullptr,0,cancelled.data(),256,epoch);
  check(engine->tempoAuditionStatus(0)->waiting,"Cancellation fixture was not pending");
  engine->reset();engine->setAuditionOnly(true);
  for(const auto &key:fillers)check(sampler->cancelTempoOnset(key),"Cannot release cancellation blockers");
  for(unsigned i=0;i<16;++i){probe::enter(&trace);engine->processInputAt(nullptr,0,cancelled.data(),256,stamp(i*256));probe::leave();check(std::all_of(cancelled.begin(),cancelled.end(),[](float v){return v==0;}),"Stopped pending audition resurrected");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  check(sampler->preparedTempoStarts()==1 && !sampler->logicalVoices() && !trace.allocations && !trace.deallocations,"Pending cancellation transferred a stale voice or allocated");
  engine->releasePrepared();
  check(!engine->instrument(0) && !engine->tempoAuditionStatus(0),"Released sampler still advertised a Tempo audition");
  const auto released=engine->playbackCursorSnapshot();
  check(released && released->mode==PlaybackCursorMode::Unprepared && !released->channels &&
        !released->replayMask && !released->noteReplayMask,"Released sampler still advertised replayable channels");
  engine->releasePrepared();
  engine->prepare(live,root,48000);
  const auto fresh=engine->tempoAuditionStatus(0);
  check(fresh && !fresh->waiting && !fresh->failed && !fresh->delayFrames,"Reopened sampler retained the old audition session");
 }
 for(bool midi:{false,true})for(bool heldBend:{false,true}){
  constexpr double rootHz=431.25;
  constexpr unsigned block=256,total=4096;
  constexpr std::uint64_t epoch=1000000000;
  const auto stamp=[](unsigned frame){return epoch+(std::uint64_t(frame)*1000000000+24000)/48000;};
  auto live=control;
  live.masterGain=1;
  live.bpm=120;
  auto &settings=live.channels[0].sampler;
  settings.sourceBpm=120;
  settings.rootHz=rootHz;
  settings.tempoVoices=1;
  settings.release=.003;
  for(auto &pattern:live.patterns){pattern.notes.clear();pattern.midiControls.clear();}

  const auto makeEngine=[&](bool offline){
   auto engine=std::make_unique<AudioEngine>();
   engine->prepare(live,root,48000,offline);
   engine->setAuditionOnly(true);
   if(midi){
    std::array<double,128> keys{};
    keys.fill(rootHz);
    engine->configureMidiInput(0,keys,MidiPerformance{},0);
   }
   return engine;
  };
  const auto onset=[&](AudioEngine &engine,unsigned start){
   if(midi)check(engine.enqueueMidiInput({0x90u|(69u<<8)|(102u<<16),0,stamp(start)}),"Cannot enqueue captured MIDI note");
   else check(engine.previewNote(713,0,rootHz,.8,true,0,stamp(start)),"Cannot enqueue audition note");
  };
  const auto bends=[&](AudioEngine &engine,unsigned frame){
   if(midi){
    check(engine.enqueueMidiInput({0xe0u|(96u<<16),0,stamp(frame+32)}) &&
          engine.enqueueMidiInput({0xe0u|(48u<<16),0,stamp(frame+64)}) &&
          engine.enqueueMidiInput({0x80u|(69u<<8),0,stamp(frame+128)}),"Cannot enqueue captured MIDI bends");
   }else{
    check(engine.previewPitch(713,0,rootHz*std::exp2(1./12),stamp(frame+32)) &&
          engine.previewPitch(713,0,rootHz*std::exp2(-.5/12),stamp(frame+64)) &&
          engine.previewNote(713,0,rootHz,0,false,0,stamp(frame+128)),"Cannot enqueue audition bends");
   }
  };

  auto engine=makeEngine(false);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));
  check(sampler && sampler->tempoAuditionPitchCapacity()==1,"Pitch preparation must have reserved capacity");
  const auto await=[&](auto ready){
   const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
   while(!ready()){
    check(std::chrono::steady_clock::now()<deadline,"Live pitch fixture preparation timeout");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
   }
  };
  const TempoOnset filler{900010,900,0,0,0,rootHz,0,true};
  check(sampler->requestTempoOnset(filler),"Cannot hold the live onset slot");
  await([&]{return sampler->readyTempoOnset(filler);});
  onset(*engine,0);
  if(!heldBend)bends(*engine,0);

  std::vector<float> heard(total*2),expected(total*2);
  probe::Allocations trace;
  const auto step=[&](unsigned frame){
   probe::enter(&trace);
   engine->processInputAt(nullptr,0,heard.data()+frame*2,block,stamp(frame));
   probe::leave();
  };
  step(0);
  check(engine->tempoAuditionStatus(0)->waiting && !sampler->logicalVoices(),"Live phrase started before the onset was ready");
  check(sampler->cancelTempoOnset(filler),"Cannot release the live onset slot");
  await([&]{return sampler->tempoAuditionOnsetPoolStats().prepared>=(heldBend?2u:3u);});
  unsigned next=block;
  if(heldBend){
   step(block);
   check(sampler->logicalVoices()==1 && sampler->preparedTempoStarts()==1,
         "Expected a sounding note before supplying the first bend");
   const auto requests=sampler->tempoAuditionOnsetPoolStats().requests;
   bends(*engine,2*block);
   step(2*block);
   check(sampler->tempoAuditionOnsetPoolStats().requests==requests+1 &&
         sampler->preparedTempoPitchStarts()==0,
         "First bend on a sounding note was not queued ahead of its audible boundary");
   await([&]{return sampler->tempoAuditionOnsetPoolStats().prepared>=3;});
   next=3*block;
  }
  for(unsigned frame=next;frame<total;frame+=block)step(frame);

  const auto status=engine->tempoAuditionStatus(0);
  check(status && !status->failed && !status->waiting && status->delayFrames==block,"Pitch preparation added delay to the phrase");
  auto reference=makeEngine(true);
  onset(*reference,block);
  bends(*reference,heldBend?3*block:block);
  for(unsigned frame=0;frame<total;frame+=block)
   reference->processInputAt(nullptr,0,expected.data()+frame*2,block,stamp(frame));
  const auto delta=difference(heard,expected);
  check(delta<1e-6 && std::any_of(heard.begin(),heard.end(),[](float v){return std::abs(v)>1e-5f;}),"Prepared live bends or note-off changed PCM");
  check(sampler->preparedTempoStarts()==1 && sampler->preparedTempoPitchStarts()==1 &&
        sampler->tempoAuditionOnsetPoolStats().taken==2 && !sampler->tempoPreparationMisses() &&
        !sampler->logicalVoices() && !trace.allocations && !trace.deallocations &&
        !engine->takePluginProcessingError() && !engine->midiInputTiming().rejectedNotes,
        "Live bend used the wrong preparation, leaked voices, or allocated in the callback");
  std::cout<<"TEMPO_LIVE_PREPARED_BEND midi="<<midi<<" heldBend="<<heldBend
           <<" delayFrames="<<status->delayFrames<<" pcmError="<<delta<<'\n';
 }
 {
  auto before=control;before.patterns[0].notes.clear();before.clips[0].length=Beat(8);
  auto engine=std::make_unique<AudioEngine>();engine->prepare(before,root,48000,false);PlaybackCompiler compiler;
  // Establish the actual playback cursor before requesting a timed handoff.
  engine->process(samples.data(),512);
  for(unsigned step=0;step<3;++step){
   auto after=before;after.channels[0].sampler.tempoSync=step!=1;after.channels[0].sampler.fineCents=double(step+1);
   const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());
   decltype(compiler.take()) result;
   const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
   while(!(result=compiler.take())){check(std::chrono::steady_clock::now()<until,"Tempo source replacement preparation timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
   if(!result->error.empty())throw std::runtime_error("Tempo source replacement compilation failed: "+result->error);
   check(result->ticket==ticket && result->update,"Tempo source replacement produced no update");
   check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Running Tempo source replacement rejected");
   for(unsigned i=0;i<64 && engine->playbackUpdatePending();++i){
    engine->process(samples.data(),512);engine->mainThreadTick();
   }
   const auto pending=engine->playbackUpdatePending(),rejected=engine->takePlanRejection(),enabled=bool(engine->tempoAuditionStatus(0));
   std::cout<<"TEMPO_REBIND step="<<step<<" pending="<<pending<<" rejected="<<rejected<<" enabled="<<enabled<<" expected="<<after.channels[0].sampler.tempoSync<<" sourceChange="<<result->sourceChange<<std::endl;
   check(!pending && !rejected && enabled==after.channels[0].sampler.tempoSync,"Tempo audition did not rebind across source replacement");
   check(engine->previewNote(880+step,0,440,.8,true),"Rebound audition rejected note");
   for(unsigned i=0;i<16;++i){engine->process(samples.data(),512);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
   check(!engine->takePluginProcessingError() && engine->instrument(0)->logicalVoices()>0,"Rebound source did not sound");
   check(engine->previewNote(880+step,0,440,0,false),"Rebound audition rejected release");engine->process(samples.data(),512);before=after;
  }
 }
 {
  auto before=control;before.channels[0].sampler.tempoVoices=2;before.patterns[0].notes.clear();Note future;future.id="edit-future";future.start=Beat(16);future.duration=Beat(1);future.pitch.value=440;before.patterns[0].notes.push_back(future);before.clips[0].length=Beat(32);
  auto engine=std::make_unique<AudioEngine>();engine->prepare(before,root,48000);auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Edit audition source missing");
  constexpr std::uint64_t epoch=1000000000;auto stamp=[&](unsigned at){return epoch+(std::uint64_t(at)*1000000000+24000)/48000;};
  std::vector<float> heard(24000*2),expected(heard.size());unsigned at=0;probe::Allocations trace;
  auto step=[&]{probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data()+at*2,256,stamp(at));probe::leave();at+=256;};step();
  const TempoOnset blockers[]={{998001,998,0,0,0,431.25,0,true},{998002,998,0,0,0,440,0,true}};
  for(const auto &key:blockers){check(sampler->requestTempoOnset(key),"Cannot block edit audition");const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!sampler->readyTempoOnset(key)){if(std::chrono::steady_clock::now()>=until){const auto stats=sampler->tempoOnsetPoolStats();std::cerr<<"BLOCKER id="<<key.id<<" capacity="<<sampler->tempoPreparationCapacity()<<" requests="<<stats.requests<<" prepared="<<stats.prepared<<" taken="<<stats.taken<<" expired="<<stats.expired<<" retired="<<stats.retired<<" failed="<<stats.failed<<std::endl;throw std::runtime_error("Edit audition blocker timeout");}std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
  check(engine->previewNote(991,0,431.25,.8,true,2,stamp(256)) && engine->previewNote(991,0,431.25,0,false,2,stamp(304)),"Cannot queue edit audition");step();check(engine->tempoAuditionStatus(0)->waiting,"Edit did not exercise a pending audition");const auto requests=sampler->tempoOnsetPoolStats().requests;
  auto after=before;after.patterns[0].notes[0].pitch.value=442;PlaybackCompiler compiler;const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());decltype(compiler.take()) update;
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(!(update=compiler.take())){check(std::chrono::steady_clock::now()<until,"Future edit compile timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  check(update->ticket==ticket && update->error.empty() && update->update && !update->sourceChange,"Future edit replaced the source");check(engine->queueCompiledPlayback(update->update,update->generation)==PlaybackQueueResult::Queued,"Future edit not queued");
  step();engine->mainThreadTick();step();check(!engine->playbackUpdatePending() && !engine->takePlanRejection() && engine->tempoAuditionStatus(0)->waiting && sampler->readyTempoOnset(blockers[0]) && sampler->readyTempoOnset(blockers[1]) && sampler->tempoOnsetPoolStats().requests==requests,"Future note edit discarded/requeued the pending audition");
  for(const auto &key:blockers)check(sampler->cancelTempoOnset(key),"Cannot unblock edit audition");while(at+256<=24000){step();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  const auto status=engine->tempoAuditionStatus(0);check(status && !status->waiting && !status->failed && sampler->preparedTempoStarts()==1 && !sampler->tempoPreparationMisses() && !trace.allocations && !trace.deallocations,"Edited audition lost timing or used synchronous preparation");
  auto reference=std::make_unique<AudioEngine>();reference->prepare(after,root,48000,true);check(reference->previewNote(991,0,431.25,.8,true,2,stamp(unsigned(256+status->delayFrames))) && reference->previewNote(991,0,431.25,0,false,2,stamp(unsigned(304+status->delayFrames))),"Edit reference queue failed");
  for(unsigned n=0;n+256<=24000;n+=256)reference->processInputAt(nullptr,0,expected.data()+n*2,256,stamp(n));const auto delta=difference(heard,expected);check(delta<1e-6,"Future edit changed delayed audition PCM");
  std::cout<<"TEMPO_EDIT_AUDITION requests="<<requests<<" delay="<<status->delayFrames<<" pcmError="<<delta<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 }
 for(unsigned pedal:{64u,66u}){
  auto live=control;
  live.masterGain=1;live.bpm=240;live.patterns[0].notes.clear();
  live.channels[0].sampler.tempoVoices=2;live.channels[0].sampler.release=.015;
  auto engine=std::make_unique<AudioEngine>();engine->prepare(live,root,48000);engine->setAuditionOnly(true);
  auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Pedal-first audition lost sampler");
  std::array<double,128> keys{};keys.fill(431.25);keys[70]=466.16;
  engine->configureMidiInput(0,keys,MidiPerformance{},0);
  const TempoOnset occupied[]={{900001,900,0,0,0,431.25,0,true},{900002,900,0,0,0,440,0,true}};
  for(const auto &key:occupied){
   check(sampler->requestTempoOnset(key),"Cannot occupy pedal-first preparation slot");
   const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
   while(!sampler->readyTempoOnset(key)){
    check(std::chrono::steady_clock::now()<deadline,"Pedal-first preparation slot timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
   }
  }
  constexpr unsigned total=24064, start=256;
  auto stamp=[](unsigned frame){return 1000000000ull+(std::uint64_t(frame)*1000000000+24000)/48000;};
  std::vector<float> heard(total*2),expected(heard.size());probe::Allocations trace;unsigned at=0;
  auto step=[&]{
   probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data()+at*2,256,stamp(at));probe::leave();at+=256;
  };
  auto send=[&](unsigned wire,unsigned frame){return engine->enqueueMidiInput({wire,0,stamp(frame)});};
  check(send(0xb2u|(pedal<<8)|(127u<<16),0),"Cannot preload raw MIDI pedal");
  step();
  const auto idle=engine->tempoAuditionStatus(0);
  check(idle && !idle->waiting && !idle->failed && !sampler->logicalVoices(),"Pedal-only input did not settle before Note On");
  check(send(0xb2u|(7u<<8)|(64u<<16),start) && send(0x92u|(69u<<8)|(102u<<16),start) &&
        send(0x92u|(70u<<8)|(89u<<16),start) && send(0x82u|(69u<<8),start+48) &&
        send(0x82u|(70u<<8),start+72) && send(0xb2u|(pedal<<8),start+144),"Cannot enqueue short raw MIDI chord");
  step();
  const auto pending=engine->tempoAuditionStatus(0);
  check(pending && pending->waiting && !pending->failed && !sampler->logicalVoices() &&
        !engine->midiInputTiming().rejectedNotes,"The pedal pressed before a note rejected the chord");
  for(const auto &key:occupied)check(sampler->cancelTempoOnset(key),"Cannot release pedal-first preparation slot");
  while(at<total){step();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  const auto status=engine->tempoAuditionStatus(0);
  check(status && !status->waiting && !status->failed && status->delayFrames>=256 && status->delayFrames<12000 &&
        sampler->preparedTempoStarts()==2 && !sampler->tempoPreparationMisses() && !sampler->logicalVoices() &&
        !trace.allocations && !trace.deallocations && !engine->midiInputTiming().rejectedNotes &&
        !engine->takeMidiInputFailure() && !engine->takePluginProcessingError(),"Pedal-first chord lost notes, controls or real-time safety");
  auto reference=std::make_unique<AudioEngine>();reference->prepare(live,root,48000,true);reference->setAuditionOnly(true);
  const auto delayedStart=start+unsigned(status->delayFrames);
  check(reference->previewControlChange(0,2,pedal,127,stamp(0)) &&
        reference->previewControlChange(0,2,7,64,stamp(delayedStart)) &&
        reference->previewNote(711,0,431.25,102./127,true,2,stamp(delayedStart)) &&
        reference->previewNote(712,0,466.16,89./127,true,2,stamp(delayedStart)) &&
        reference->previewNote(711,0,431.25,0,false,2,stamp(delayedStart+48)) &&
        reference->previewNote(712,0,466.16,0,false,2,stamp(delayedStart+72)) &&
        reference->previewControlChange(0,2,pedal,0,stamp(delayedStart+144)),"Cannot enqueue delayed chord reference");
  for(unsigned n=0;n<total;n+=256)reference->processInputAt(nullptr,0,expected.data()+n*2,256,stamp(n));
  const auto delta=difference(heard,expected);
  check(delta<1e-6 && std::any_of(heard.begin(),heard.end(),[](float x){return std::abs(x)>1e-5f;}),
        "Pedal-first chord differs from the delayed PCM reference or was silent");
  std::cout<<"TEMPO_PEDAL_FIRST controller="<<pedal<<" delayFrames="<<status->delayFrames<<" pcmError="<<delta
           <<" prepared="<<sampler->preparedTempoStarts()<<" misses="<<sampler->tempoPreparationMisses()
           <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
 }
 for(bool pedal:{false,true})for(bool expire:{false,true}){
  auto live=control;live.channels[0].sampler.tempoVoices=2;live.patterns[0].notes.clear();auto engine=std::make_unique<AudioEngine>();engine->prepare(live,root,48000);engine->setAuditionOnly(true);auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(0));check(sampler,"Refusal source missing");
  constexpr std::uint64_t epoch=1000000000;auto stamp=[&](unsigned n){return epoch+(std::uint64_t(n)*1000000000+24000)/48000;};std::vector<float> heard(24000*2),expected(heard.size());unsigned at=0;probe::Allocations trace;
  auto step=[&]{probe::enter(&trace);engine->processInputAt(nullptr,0,heard.data()+at*2,256,stamp(at));probe::leave();at+=256;};step();
  if(pedal)check(engine->previewControlChange(0,2,64,127,stamp(256)),"Cannot hold audition pedal");
  check(engine->previewNote(801,0,431.25,.8,true,2,stamp(256)),"Cannot queue held audition");
  while(!sampler->isNoteHeld(801)){check(at<4096,"Initial audition did not start");step();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  const auto delay=engine->tempoAuditionStatus(0)->delayFrames;unsigned physicalRelease=0;
  auto tailSounding=[&]{return at>=256 && std::any_of(heard.begin()+(at-256)*2,heard.begin()+at*2,[](float value){return std::abs(value)>1e-5f;});};
  if(pedal){physicalRelease=at;check(engine->previewNote(801,0,431.25,0,false,2,stamp(physicalRelease)),"Cannot physically release pedalled audition");while(at<physicalRelease+unsigned(delay)+2048)step();check(!sampler->isNoteHeld(801) && tailSounding(),"Pedal did not retain the released audition");}
  const TempoOnset blockers[]={{997001,997,0,0,0,431.25,0,true},{997002,997,0,0,0,440,0,true}};
  for(const auto &key:blockers){check(sampler->requestTempoOnset(key),"Cannot block late audition");const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!sampler->readyTempoOnset(key)){check(std::chrono::steady_clock::now()<until,"Late audition blocker timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
  const auto second=at;
  const auto preparedBefore=sampler->tempoAuditionOnsetPoolStats().prepared;
  check(engine->previewNote(802,0,440,.8,true,2,stamp(second)) && engine->previewExpression(802,0,.5,false,stamp(second+16)) && engine->previewControlChange(0,2,7,32,stamp(second+24)) && engine->previewExpression(801,0,.6,false,stamp(second+32)) && engine->previewNote(802,0,440,0,false,2,stamp(second+48)) && (pedal?engine->previewControlChange(0,2,64,0,stamp(second+1024)):engine->previewNote(801,0,431.25,0,false,2,stamp(second+1024))),"Cannot queue late overlapping audition");
  while(at<second+unsigned(delay)+256)step();
  check(!engine->midiInputTiming().rejectedNotes && (pedal?tailSounding():sampler->isNoteHeld(801)) &&
        engine->tempoAuditionStatus(0)->waiting && !engine->tempoAuditionStatus(0)->failed &&
        !engine->takeMidiInputFailure(),"Late note disturbed the held audition or was rejected before its deadline");
  if(expire){
   while(at<second+unsigned(delay)+1024)step();
   check(engine->midiInputTiming().rejectedNotes==1 && !engine->tempoAuditionStatus(0)->waiting,
         "Unavailable late note did not expire independently");
  }
  for(const auto &key:blockers)check(sampler->cancelTempoOnset(key),"Cannot release late audition blockers");
  unsigned delayedStart=0;
  if(!expire){
   const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
   while(sampler->tempoAuditionOnsetPoolStats().prepared==preparedBefore){
    check(std::chrono::steady_clock::now()<until,"Late audition did not finish preparation");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
   }
   delayedStart=at;
  }
  while(at+256<=24000){step();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
  auto reference=std::make_unique<AudioEngine>();reference->prepare(live,root,48000,true);reference->setAuditionOnly(true);
  if(pedal)check(reference->previewControlChange(0,2,64,127,stamp(unsigned(256+delay))),"Reference sustain failed");
  check(reference->previewNote(801,0,431.25,.8,true,2,stamp(unsigned(256+delay))) && reference->previewControlChange(0,2,7,32,stamp(unsigned(second+24+delay))) && reference->previewExpression(801,0,.6,false,stamp(unsigned(second+32+delay))) && (pedal?reference->previewControlChange(0,2,64,0,stamp(unsigned(second+1024+delay))):reference->previewNote(801,0,431.25,0,false,2,stamp(unsigned(second+1024+delay)))),"Held audition reference rejected");
  if(pedal)check(reference->previewNote(801,0,431.25,0,false,2,stamp(unsigned(physicalRelease+delay))),"Reference physical release failed");
  if(!expire)check(reference->previewNote(802,0,440,.8,true,2,stamp(delayedStart)) &&
                   reference->previewExpression(802,0,.5,false,stamp(delayedStart+16)) &&
                   reference->previewNote(802,0,440,0,false,2,stamp(delayedStart+48)),
                   "Delayed overlapping audition reference rejected");
  for(unsigned n=0;n+256<=24000;n+=256)reference->processInputAt(nullptr,0,expected.data()+n*2,256,stamp(n));const auto delta=difference(heard,expected);
  check(delta<1e-6 && !sampler->logicalVoices() && sampler->preparedTempoStarts()==(expire?1u:2u) &&
        engine->midiInputTiming().rejectedNotes==(expire?1u:0u) && !sampler->tempoPreparationMisses() &&
        !engine->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
        "Late note changed an existing voice or failed to preserve its own expression and release");
  std::cout<<"TEMPO_SCOPED_WAIT pedal="<<pedal<<" expire="<<expire<<" rejected="<<engine->midiInputTiming().rejectedNotes
           <<" extraDelay="<<(expire?0:delayedStart-second-unsigned(delay))<<" pcmError="<<delta
           <<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 }
 for(unsigned bad=0;bad<7;++bad){auto j=nlohmann::json::parse(documentJson(control));auto &settings=j["channels"][0]["sampler"];if(bad==0)j["formatVersion"]=40;if(bad==1)settings["tempoVoices"]=4294967298ull;if(bad==2)settings["tempoVoices"]=0;if(bad==3)settings["sourceBpm"]=nullptr;if(bad==4)settings["tempoSync"]="true";if(bad==5)settings["sourceBpm"]=0;if(bad==6)settings["tempoVoices"]=1.5;const auto file=root/("bad-tempo-"+std::to_string(bad)+".cwv");badProject(file,j);bool rejected=false;try{loadProject(file);}catch(const std::exception &){rejected=true;}check(rejected,"Invalid tempo project accepted");}
 std::cout<<"PASS tempo sampler: source-rate preparation, musical origin/source offset, clipped notes, resident callback, partition/WAV identity, seek and format41\n";
}

int main(int argc,char **argv){try{
 const bool auditionReplay=argc==3 && std::string_view(argv[2])=="--audition-replay";
 const bool clean=argc==3 && std::string_view(argv[2])=="--clean-on-success";
 check(argc==2 || auditionReplay || clean,"Output directory required");
 std::filesystem::create_directories(argv[1]);
 const auto parent=std::filesystem::canonical(argv[1]);
 const auto root=parent/newId();
 check(std::filesystem::create_directory(root),"Cannot reserve a private sampler test directory");
 std::cout<<"Sampler test output: "<<root<<std::endl;
 runSamplerTests(root,auditionReplay);
 if(clean){
  // All audio and project handles have gone out of scope. Remove only this
  // invocation's private directory. A failed run remains available to inspect.
  std::error_code error;
  if(root.parent_path()==parent && std::filesystem::canonical(root,error)==root && !error){
   std::filesystem::remove_all(root,error);
   if(error)std::cerr<<"Sampler output cleanup: "<<error.message()<<'\n';
  }
 }
 return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
