// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#ifdef CW_TEMPO_STAGE_TRACE
#include "engine/TempoStageTrace.h"
#endif
#include "engine/SamplerTempoPreparation.h"
#include "engine/AudioEngine.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "core/Paths.h"
#include <nlohmann/json.hpp>
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <numeric>
#include <span>
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
namespace cw::probe {struct Allocations {unsigned allocations=0,deallocations=0;};inline void enter(Allocations *){}inline void leave(){}}
#endif
using namespace cw;
using Clock=std::chrono::steady_clock;
static void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
static double ms(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
static void writeWave(const std::filesystem::path &path,const std::vector<float> &data,unsigned rate){
 SF_INFO info{};info.channels=2;info.samplerate=rate;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
 auto *raw=sf_wchar_open(path.c_str(),SFM_WRITE,&info);
#else
 auto *raw=sf_open(path.c_str(),SFM_WRITE,&info);
#endif
 check(raw,"Cannot create tempo quality fixture");const auto count=sf_writef_float(raw,data.data(),data.size()/2);const auto close=sf_close(raw);check(count==sf_count_t(data.size()/2) && close==0,"Incomplete tempo quality WAV");
}
static double percentile(std::vector<double> values,double q){check(!values.empty(),"Empty callback sample");std::sort(values.begin(),values.end());return values[std::min(values.size()-1,std::size_t(std::ceil(q*values.size()))-1)];}
static std::shared_ptr<SampleAsset> transient(unsigned rate){
 auto source=std::make_shared<SampleAsset>();source->sampleRate=rate;source->stereo.resize(rate*4);
 // Isolated 2 ms pulse at 0.5 s: generated here, no imported recording/license.
 for(unsigned i=0;i<rate*2;++i){const auto x=(double(i)/rate-.5)/.001;const auto v=float(.5*std::exp(-.5*x*x));source->stereo[i*2]=v;source->stereo[i*2+1]=-.6f*v;}
 return source;
}
static std::vector<float> piano(const std::filesystem::path &root,unsigned rate){
 Channel c;c.kind="sf2";c.asset="resources/soundfonts/UprightPianoKW-small.sf2";auto instrument=makeBuiltinInstrument(c,root,rate,true);
 std::vector<float> data(rate*8);std::array<double,4> pitches{261.625565,329.627557,391.995436,523.251131};
 for(unsigned at=0;at<rate*4;){
  for(unsigned note=0;note<4;++note){const auto onset=rate/4+note*rate/2,off=onset+rate*3/4;if(at==onset)check(instrument->noteOn(note+1,pitches[note],.6),"CC0 piano fixture note rejected");if(at==off)instrument->noteOff(note+1);}
  unsigned end=std::min(at+256,rate*4);for(unsigned note=0;note<4;++note)for(unsigned event:{rate/4+note*rate/2,rate/4+note*rate/2+rate*3/4})if(event>at)end=std::min(end,event);
  instrument->render(data.data()+at*2,int(end-at));at=end;
 }
 return data;
}
#ifdef CW_TEMPO_STAGE_TRACE
struct EngineCallbackTrace {
 std::uint64_t wallNs=0,threadCycles=0;
 tempoTrace::Callback stages{};
};
static void writeEngineCallbackTrace(const std::filesystem::path &path,
                                    std::span<const EngineCallbackTrace> rows,unsigned block){
 std::ofstream csv(path);
 csv<<"frame,wallNs,threadCycles";
 for(const auto *name:tempoTrace::stageNames)csv<<','<<name<<"Ns,"<<name<<"Steps,"<<name<<"Lanes";
 csv<<'\n';
 constexpr auto mix=static_cast<std::size_t>(tempoTrace::Stage::BusMix);
 for(std::size_t i=0;i<rows.size();++i){
  const auto &row=rows[i];
  std::uint64_t accounted=0;
  csv<<i*block<<','<<row.wallNs<<','<<row.threadCycles;
  for(const auto &stage:row.stages){
   accounted+=stage.nanoseconds;
   csv<<','<<stage.nanoseconds<<','<<stage.steps<<','<<stage.lanes;
  }
  csv<<'\n';
  check(row.stages[mix].steps && accounted<=row.wallNs,"Invalid or overlapping engine callback stages");
 }
 csv.close();
 check(bool(csv),"Cannot write engine callback trace");
}
#endif
static int measureEnginePlayback(const std::filesystem::path &root,const std::filesystem::path &output){
 constexpr unsigned rate=48000,block=256,voices=8,callbacks=1024;
 constexpr unsigned frames=block*callbacks;
 // TempoStretchVoice configures a 10 ms hop, and these notes start together.
 // Index phases by callback start frame relative to that hop.
 constexpr unsigned hop=rate/100;
 constexpr unsigned phaseStep=std::gcd(block,hop);
 constexpr unsigned phaseCount=hop/phaseStep;
 constexpr double budget=block*1000./rate*.7;
 const auto music=piano(root,rate);
 const auto source=output/"engine-immediate-piano.wav";
 writeWave(source,{music.begin()+rate/4*2,music.end()},rate);
 auto scenes=nlohmann::json::array();
 unsigned overBudget=0;
 for(double ratio:{.5,1.,2.}){
  Document doc;doc.bpm=120*ratio;
  auto &channel=doc.channels[0];
  channel.kind="sampler";channel.asset=pathToUtf8(source);
  auto &sampler=channel.sampler;
  sampler.tempoSync=true;sampler.sourceBpm=120;sampler.tempoVoices=voices;
  sampler.loop=true;sampler.rootHz=440;sampler.attack=sampler.decay=0;sampler.sustain=1;
  doc.clips[0].length=Beat(32);
  for(unsigned index=0;index<voices;++index){
   Note note;
   note.id="engine-tempo-"+std::to_string(index);
   note.duration=Beat(32);
   note.pitch={PitchBinding::AbsoluteHz,440*std::exp2(double(index%3)/12)};
   note.velocity=.0625;
   doc.patterns[0].notes.push_back(note);
  }
  auto engine=std::make_unique<AudioEngine>();engine->setLoop(false);engine->prepare(doc,root,rate);
  const auto *instrument=dynamic_cast<const SamplerInstrument *>(engine->instrument(0));
  check(instrument,"Engine timing fixture lost its sampler");
  std::vector<float> actual(frames*2),reference(frames*2);
  std::vector<double> times;times.reserve(callbacks);
  probe::Allocations trace;
  double firstMs=0;
#ifdef CW_TEMPO_STAGE_TRACE
  std::vector<EngineCallbackTrace> traceRows(callbacks);
#endif
  for(unsigned at=0;at<frames;at+=block){
#ifdef CW_TEMPO_STAGE_TRACE
   auto &row=traceRows[at/block];
   tempoTrace::callback=&row.stages;
#ifdef _WIN32
   ULONG64 firstCycle=0,lastCycle=0;
   const bool cyclesAvailable=QueryThreadCycleTime(GetCurrentThread(),&firstCycle)!=FALSE;
#endif
#endif
   probe::enter(&trace);
   const auto begin=Clock::now();
   engine->process(actual.data()+2*at,block);
   const auto duration=Clock::now()-begin;
   probe::leave();
#ifdef CW_TEMPO_STAGE_TRACE
   tempoTrace::callback=nullptr;
   row.wallNs=std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
#ifdef _WIN32
   if(cyclesAvailable && QueryThreadCycleTime(GetCurrentThread(),&lastCycle) && lastCycle>=firstCycle)
    row.threadCycles=lastCycle-firstCycle;
#endif
#endif
   const auto elapsed=std::chrono::duration<double,std::milli>(duration).count();
   if(!at)firstMs=elapsed;
   else times.push_back(elapsed);
  }
  check(engine->position()==frames && instrument->logicalVoices()==voices &&
        instrument->preparedTempoStarts()==voices && !instrument->tempoPreparationMisses() &&
        !engine->takePluginProcessingError(),"Engine timing fixture did not sustain its eight prepared voices");
  check(!trace.allocations && !trace.deallocations,"Engine render allocated or freed audio-thread storage");
  engine->stopProcessing();
  auto offline=std::make_unique<AudioEngine>();offline->setLoop(false);offline->prepare(doc,root,rate,true);
  offline->process(reference.data(),frames);
  check(actual==reference && std::any_of(actual.begin(),actual.end(),[](float v){return std::abs(v)>.001f;}),
        "Engine callback PCM differed from the audible offline reference");
  const auto p999=percentile(times,.999);
  const auto over=std::count_if(times.begin(),times.end(),[](double elapsed){return elapsed>=budget;});
  std::array<std::vector<double>,phaseCount> timingsByPhase;
  for(std::size_t i=0;i<times.size();++i){
   const auto callbackStart=(i+1)*block;
   timingsByPhase[(callbackStart%hop)/phaseStep].push_back(times[i]);
  }
  auto phases=nlohmann::json::array();
  for(unsigned phase=0;phase<phaseCount;++phase){
   const auto &timings=timingsByPhase[phase];
   if(timings.empty())continue;
   const auto phaseOver=std::count_if(timings.begin(),timings.end(),[](double elapsed){return elapsed>=budget;});
   phases.push_back({{"callbackStartModuloHop",phase*phaseStep},{"count",timings.size()},
                     {"medianMs",percentile(timings,.5)},{"maxMs",*std::max_element(timings.begin(),timings.end())},
                     {"callbacksOverBudget",phaseOver}});
  }
  const bool passed=firstMs<budget && p999<budget;
  if(!passed)++overBudget;
  scenes.push_back({{"ratio",ratio},{"firstMs",firstMs},{"steadyP999Ms",p999},{"callbacksOverBudget",over},
      {"steadyCallbackCount",times.size()},{"timingByHopPhase",std::move(phases)},{"pcmEqual",true},{"audioNew",std::uint64_t(trace.allocations)},
      {"audioDelete",std::uint64_t(trace.deallocations)},{"passed",passed}});
#ifdef CW_TEMPO_STAGE_TRACE
  const auto traceFile="engine-stages-"+std::to_string(ratio)+".csv";
  writeEngineCallbackTrace(output/traceFile,traceRows,block);
  scenes.back()["callbackStageTrace"]=traceFile;
#endif
  std::cout<<"ENGINE_TEMPO ratio="<<ratio<<" firstMs="<<firstMs<<" p999Ms="<<p999
           <<" steadyOver="<<over<<" budgetMs="<<budget<<std::endl;
 }
 const nlohmann::json report={{"sampleRate",rate},{"callbackFrames",block},{"voices",voices},
     {"budgetMs",budget},{"spectralHopFrames",hop},{"scenariosOverBudget",overBudget},{"scenarios",scenes},
     {"scope","Software AudioEngine callbacks and offline PCM comparison. No physical device or driver."}};
 std::ofstream(output/"engine-report.json")<<report.dump(2)<<'\n';
 return overBudget?1:0;
}
int main(int argc,char **argv){try{
 check(argc==3 || argc==4,"Repository root and output directory required (optional --engine or --cold)");
 const std::string_view mode=argc==4?argv[3]:"";
 check(mode.empty() || mode=="--engine" || mode=="--cold","Unknown tempo-quality mode");
 const auto root=std::filesystem::absolute(argv[1]);const auto output=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(output);
 if(mode=="--engine")return measureEnginePlayback(root,output);
 const bool coldOnly=mode=="--cold";
 nlohmann::json report;report["fixtureSources"]={"Generated isolated Gaussian pulse (Centweave test)","FreePats Upright Piano KW small, CC0; existing verified resource"};report["transients"]=nlohmann::json::array();report["callbacks"]=nlohmann::json::array();report["limits"]={{"callbackFraction",.7},{"onsetFraction",.7},{"firstCallbackFraction",.7},{"transientPeakErrorMs",20},{"preEchoFraction",.01}};
 unsigned failures=0;
 if(!coldOnly)for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.5,1.,2.}){
  auto source=transient(rate);Document doc;doc.bpm=120*ratio;TempoWarpMap map(doc,rate,120);TempoStretchVoice voice(source,map,256,false);check(voice.seek(0),"Transient seek failed");
  const auto frames=unsigned(rate*1.5/ratio);std::vector<float> data(frames*2);for(unsigned at=0;at<frames;){const auto n=std::min(256u,frames-at);check(voice.process(std::span<float>(data.data()+at*2,n*2)),"Transient process failed");at+=n;}
  const auto expected=.5/ratio;unsigned peak=0;double total=0,early=0;for(unsigned i=0;i<frames;++i){const auto value=data[i*2];check(std::isfinite(value),"Nonfinite transient");if(std::abs(value)>std::abs(data[peak*2]))peak=i;const auto energy=double(value)*value;total+=energy;if(double(i)/rate<expected-.01)early+=energy;}
  check(total>1e-8,"Transient disappeared");const auto error=std::abs(double(peak)/rate-expected)*1000,preEcho=early/total;const bool passed=error<=20 && preEcho<=.01;if(!passed)++failures;
  report["transients"].push_back({{"rate",rate},{"ratio",ratio},{"peakErrorMs",error},{"preEchoFraction",preEcho},{"passed",passed}});
  writeWave(output/("pulse-"+std::to_string(rate)+"-"+std::to_string(ratio)+".wav"),data,rate);
  std::cout<<"TEMPO_TRANSIENT rate="<<rate<<" ratio="<<ratio<<" peakErrorMs="<<error<<" preEcho="<<preEcho<<std::endl;
 }
 const unsigned rate=48000;const auto music=piano(root,rate);const auto input=output/"piano-source.wav";
 if(!coldOnly)writeWave(input,music,rate);
 const auto immediate=output/"piano-immediate.wav";writeWave(immediate,{music.begin()+rate/4*2,music.end()},rate);
 for(bool dense:{false,true})for(bool usePrepared:{false,true})for(double ratio:{.5,1.,2.})for(unsigned voices:{1u,4u,8u}){
  if(coldOnly && (!dense || usePrepared || voices==1))continue;
  Document doc;doc.bpm=120*ratio;Channel c;c.kind="sampler";c.asset=pathToUtf8(dense?immediate:input);c.sampler.tempoSync=true;c.sampler.sourceBpm=120;c.sampler.tempoVoices=voices;c.sampler.loop=true;c.sampler.rootHz=440;c.sampler.attack=c.sampler.decay=0;c.sampler.sustain=1;
  const auto prepared=Clock::now();auto instrument=makeBuiltinInstrument(c,root,rate,false,{},&doc);
  double onsetBatchMs=0;
  if(usePrepared){
    RenderPlan plan;
    for(unsigned i=0;i<voices;++i){
      PlaybackEvent event{};
      event.id=i+1;event.hz=440*std::exp2(double(i%3)/12);event.velocity=.5;event.on=true;
      plan.events.push_back(event);
    }
    const auto began=Clock::now();
    prepareSamplerTempoPlayback(*instrument,plan,0,rate);
    onsetBatchMs=ms(began);
  }
  const auto preparation=ms(prepared);
  std::vector<float> audio(rate*4);
  std::vector<double> times;times.reserve((rate*2+255)/256);
  probe::Allocations trace;
#ifdef CW_TEMPO_STAGE_TRACE
  tempoTrace::Callback onsetStages{};
  tempoTrace::PrimingTimes priming{};
#endif
  // The first callback pays for both Note On dispatch and rendering.
  // Capture CPU work outside the wall-clock interval. This is diagnostic;
  // deadline acceptance still includes time the OS preempts the audio owner.
#ifdef _WIN32
  const auto callbackThread=GetCurrentThread();
  ULONG64 firstCycle=0,lastCycle=0;
  const auto cycleStartValid=QueryThreadCycleTime(callbackThread,&firstCycle)!=FALSE;
#endif
  probe::enter(&trace);
  const auto firstCallbackStart=Clock::now();
  const auto [notes,onset]=[&]{
#ifdef CW_TEMPO_STAGE_TRACE
   struct TraceBinding {
    TraceBinding(tempoTrace::Callback &stages,tempoTrace::PrimingTimes &times) {
     tempoTrace::callback=&stages;
     tempoTrace::priming=&times;
    }
    ~TraceBinding(){tempoTrace::callback=nullptr;tempoTrace::priming=nullptr;}
   } binding(onsetStages,priming);
#endif
   const auto start=Clock::now();
   bool accepted=true;
   for(unsigned i=0;i<voices;++i)accepted=instrument->noteOn(i+1,440*std::exp2(double(i%3)/12),.5)&&accepted;
   return std::pair{accepted,ms(start)};
  }();
  const auto firstRenderStart=Clock::now();
  instrument->render(audio.data(),256);
  const auto finished=Clock::now();
  probe::leave();
#ifdef _WIN32
  const auto cycleCountValid=cycleStartValid &&
    QueryThreadCycleTime(callbackThread,&lastCycle)!=FALSE && lastCycle>=firstCycle;
#endif
  check(notes,"Benchmark onset rejected");
  const auto firstRender=std::chrono::duration<double,std::milli>(finished-firstRenderStart).count();
  const auto firstCallback=std::chrono::duration<double,std::milli>(finished-firstCallbackStart).count();
  for(unsigned at=256;at<rate*2;){const auto n=std::min(256u,rate*2-at);probe::enter(&trace);const auto begin=Clock::now();instrument->render(audio.data()+at*2,int(n));const auto duration=ms(begin);probe::leave();if(at>=rate/4 && n==256)times.push_back(duration);at+=n;}
  double energy=0,peak=0;for(float v:audio){check(std::isfinite(v),"Nonfinite benchmark music");energy+=double(v)*v;peak=std::max(peak,std::abs(double(v)));}check(energy>1e-6,"Piano quality output silent");
  const auto period=256.*1000/rate,p999=percentile(times,.999),p99=percentile(times,.99);const bool passed=p999<period*.7 && firstCallback<period*.7 && trace.allocations==0 && trace.deallocations==0;if(!passed)++failures;
  auto *sampler=dynamic_cast<SamplerInstrument *>(instrument.get());check(sampler,"Sampler timing probe lost actual instrument");if(usePrepared)check(sampler->preparedTempoStarts()==voices && sampler->tempoPreparationMisses()==0,"Prepared timing path used slow fallback");
  const auto reused= sampler->reusedTempoOnsets();
  report["callbacks"].push_back({{"sourceVariant",dense?"immediate-attack":"leading-silence"},{"prepared",usePrepared},{"preparedHits",sampler->preparedTempoStarts()},{"misses",sampler->tempoPreparationMisses()},{"reusedOnsets",reused},{"rate",rate},{"frames",256},{"voices",voices},{"ratio",ratio},{"prepareMs",preparation},{"onsetBatchMs",onsetBatchMs},{"onsetMs",onset},{"firstRenderMs",firstRender},{"firstCallbackMs",firstCallback},{"callbackCount",times.size()},{"p99Ms",p99},{"p999Ms",p999},{"periodMs",period},{"audioNew",std::uint64_t(trace.allocations)},{"audioDelete",std::uint64_t(trace.deallocations)},{"rms",std::sqrt(energy/audio.size())},{"peak",peak},{"passed",passed}});
  report["callbacks"].back()["rootFirstBlockHits"]=sampler->reusedNativeTempoBlocks();
  report["callbacks"].back()["coldWorkerRequests"]=sampler->tempoColdWorkerRequests();
  report["callbacks"].back()["coldWorkerTakes"]=sampler->tempoColdWorkerTakes();
  report["callbacks"].back()["coldWorkerFullTakes"]=sampler->tempoColdWorkerFullTakes();
  report["callbacks"].back()["coldWorkerPartialTakes"]=sampler->tempoColdWorkerPartialTakes();
#ifdef _WIN32
  auto &threadCycles=report["callbacks"].back()["firstCallbackThreadCycles"];
  if(cycleCountValid)threadCycles=lastCycle-firstCycle;
#endif
#ifdef CW_TEMPO_STAGE_TRACE
  const auto coldVoices=usePrepared?0u:voices-(ratio==1.?((voices+2)/3):0u)-reused;
  check(priming.reset.steps==coldVoices && priming.history.steps==coldVoices &&
        priming.preRoll.steps==coldVoices,"Tempo cold-onset trace missed a voice");
  const auto ns=priming.reset.nanoseconds+priming.history.nanoseconds+priming.preRoll.nanoseconds;
  check(double(ns)<=onset*1e6,"Tempo cold-onset aggregate timers overlapped");
  auto &details=report["callbacks"].back()["onsetTrace"];
  details={{"resetNs",priming.reset.nanoseconds},{"historyNs",priming.history.nanoseconds},
           {"preRollNs",priming.preRoll.nanoseconds},{"coldVoices",coldVoices}};
  for(std::size_t i=0;i<onsetStages.size();++i)
   details["stages"][tempoTrace::stageNames[i]]={{"ns",onsetStages[i].nanoseconds},{"steps",onsetStages[i].steps}};
#endif
  writeWave(output/(std::string(dense?"immediate-":"leading-")+(usePrepared?"prepared-":"unprepared-")+"piano-"+std::to_string(voices)+"-"+std::to_string(ratio)+".wav"),audio,rate);
  std::cout<<"TEMPO_BUDGET source="<<(dense?"immediate":"leading")<<" prepared="<<usePrepared<<" ratio="<<ratio<<" voices="<<voices<<" onsetMs="<<onset<<" firstRenderMs="<<firstRender<<" firstCallbackMs="<<firstCallback<<" p999Ms="<<p999<<" budgetMs="<<period*.7<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<std::endl;
 }
 report["failedScenarios"]=failures;
 report["scope"]=coldOnly?"Unprepared immediate piano attacks, four and eight voices, six software callback scenes":
     "Observed local CPU callback/onset timing, generated transient and CC0 piano artifacts; not an idle-machine/device endurance or perceptual certification";
 std::ofstream(output/"report.json")<<report.dump(2)<<'\n';
 std::cout<<"TEMPO_QUALITY failures="<<failures<<" report="<<pathToUtf8(output/"report.json")<<std::endl;return failures?1:0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<std::endl;return 1;}}
