// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AudioPunchRecording.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "engine/AudioInputBridge.h"
#include "engine/AudioRecorder.h"
#include "engine/RecordingPunchState.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "project/ProjectIO.h"
#include "project/PartStretch.h"
#include "project/ProjectPublication.h"
#include <thread>
#include "../tools/RealtimeAllocationTrace.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <fstream>
#include <iostream>
using namespace cw;using Json=nlohmann::json;
void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid Punch operation accepted");}
void wav(const std::filesystem::path &path,unsigned rate,std::span<const float> pcm){SF_INFO info{};info.samplerate=rate;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_open(path.string().c_str(),SFM_WRITE,&info);check(file,"WAV create failed");const auto frames=sf_writef_float(file,pcm.data(),pcm.size()/2);sf_close(file);check(frames==sf_count_t(pcm.size()/2),"WAV truncated");}
void zipProject(const std::filesystem::path &path,const Json &json){const auto text=json.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,path.string().c_str(),0),"ZIP init failed");const bool okay=mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(okay,"ZIP write failed");}
void equal(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Audio length differs");double peak=0,error=0;for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(b[i])));error=std::max(error,std::abs(double(a[i]-b[i])));}check(peak>.001,"Silent audio reference");if(error>=2e-6)std::cerr<<"Audio maximum error="<<error<<" reference peak="<<peak<<std::endl;check(error<2e-6,"Independent source audio differs");}
Document blank(){auto d=demoDocument();d.masterGain=1;d.channels.resize(1);d.channels[0].kind="sampler";d.channels[0].asset.clear();d.patterns.resize(1);d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();d.clips.clear();d.loopRange=false;return d;}
int main(int argc,char **argv){try{
 check(argc==2,"Output directory required");const auto root=std::filesystem::absolute(argv[1])/newId();std::filesystem::create_directories(root);
 // Physical source offsets do not age ADSR and remain independent of target Hz/fine tuning.
 std::vector<float> source(32768*2);for(unsigned i=0;i<32768;++i){source[2*i]=float(std::sin(i*.117)*.35);source[2*i+1]=float(std::sin(i*.037)*.21);}const auto full=root/"offset-source.wav";wav(full,48000,source);
 for(int quality:{0,1})for(bool reverse:{false,true})for(unsigned rate:{44100u,48000u,96000u}){
  std::cout<<"Offset oracle quality="<<quality<<" reverse="<<reverse<<" rate="<<rate<<std::endl;
  constexpr unsigned offset=1731;const auto slice=root/("offset-slice-"+std::to_string(reverse)+".wav");wav(slice,48000,reverse?std::span<const float>(source).first((32768-offset)*2):std::span<const float>(source).subspan(offset*2));
  SamplerSettings s;s.attack=.01;s.decay=.02;s.sustain=.63;s.release=.01;s.fineCents=37;s.reverse=reverse;s.resamplingQuality=quality;
  SamplerInstrument actual(full,rate,s,true),reference(quality?full:slice,rate,s,true);const bool expected=quality?reference.seekNoteWithHistory(1,431,.8,{0,double(offset)/48000*s.rootHz/std::exp2(s.fineCents/1200),0}):reference.noteOn(1,431,.8);check(actual.seekNoteWithHistory(1,431,.8,{0,0,double(offset)/48000}) && expected,"Offset note rejected");std::vector<float> a(4096*2),b(a.size());actual.render(a.data(),4096);reference.render(b.data(),4096);equal(a,b);
  check(!actual.seekNoteWithHistory(2,440,1,{0,0,-1}) && !actual.seekNoteWithHistory(2,440,1,{0,0,NAN}),"Invalid source offset accepted");
 }
 // Force the streamed path and prefetch a source offset outside the initial pages.
 std::vector<float> longSource(100000*2);for(unsigned i=0;i<100000;++i){longSource[i*2]=float(std::sin(i*.029)*.2);longSource[i*2+1]=float(std::cos(i*.051)*.17);}const auto streamedPath=root/"streamed.wav";wav(streamedPath,48000,longSource);const auto streamedReference=root/"streamed-reference.wav";wav(streamedReference,48000,std::span<const float>(longSource).subspan(50000*2));
 {SamplerSettings settings;settings.attack=settings.decay=settings.release=0;SamplerInstrument streamed(streamedPath,48000,settings,false,SampleLoadMode::Streaming),reference(streamedReference,48000,settings,true);check(streamed.usesStreaming(),"Streaming test did not use cache");const NotePlaybackHistory history{0,0,std::nextafter(50000./48000,INFINITY)};streamed.prefetchNoteWithHistory(440,history,true);check(streamed.noteReadinessWithHistory(440,history)==NoteReadiness::Ready && streamed.seekNoteWithHistory(1,440,1,history) && reference.noteOn(1,440,1),"Source-offset streaming prefetch failed");std::vector<float> a(2048),b(a.size());streamed.render(a.data(),1024);reference.render(b.data(),1024);equal(a,b);}
 // Observing a completed request must also observe its published boundary.
 for(unsigned round=0;round<16;++round){
  RecordingPunchState state;std::atomic<bool> done{false},failed{false};
  std::jthread gui([&]{for(unsigned i=0;i<1024;++i){const bool in=!(i&1);if(!state.request(in)){failed=true;break;}while(state.pending())std::this_thread::yield();if(state.open()!=in){failed=true;break;}}done.store(true,std::memory_order_release);});
  std::uint64_t frame=0;while(!done.load(std::memory_order_acquire)){state.apply(frame++);std::this_thread::yield();}gui.join();check(!failed.load() && state.segments()==512,"Punch acknowledged before its boundary became visible");
 }
 unsigned cases=0;probe::Allocations allocations{};
 for(unsigned rate:{44100u,48000u,96000u})for(bool ramp:{false,true})for(int advance:{-17,0,17})for(unsigned block:{17u,64u,256u,511u}){
  auto d=blank();if(ramp)d.tempo={{newId(),Beat(0),90,true},{newId(),Beat(4),150,false}};const TempoMap tempo(d);const RecordingPunchOrigin origin{std::uint64_t(std::llround(tempo.secondsAt(2)*rate))};
  const auto cut=7000u,tail=unsigned(std::max(0,advance)),frames=cut+tail;std::vector<float> input(frames*2);for(unsigned i=0;i<frames;++i){input[i*2]=float(std::sin(i*.091)*.25);input[i*2+1]=-float(std::cos(i*.031)*.125);}
  const auto path=root/("take-"+std::to_string(cases)+".wav");auto snapshot=path;snapshot+=".cwv";saveProject(d,snapshot);
  auto engine=std::make_unique<AudioEngine>();engine->prepare(d,root,rate);engine->seek(origin.playbackStartFrame);AudioInputBridge bridge(*engine,rate,2);
  AudioRecorder recorder(path,rate,2,frames,32768,{2,pathToUtf8(snapshot.filename()),0,advance,true,std::nullopt,origin});bridge.attachRecorder(&recorder,{0,frames},tail?RecordingPostroll{cut,tail}:RecordingPostroll{});
  unsigned cursor=0;bool monitor=false;std::vector<float> out(block*2);
  auto feed=[&](unsigned end){while(cursor<end){const auto n=std::min(block,end-cursor);probe::enter(&allocations);bridge.process(input.data()+cursor*2,out.data(),n);probe::leave();for(unsigned i=0;i<n*2;++i)check(std::abs(out[i]-(monitor?input[cursor*2+i]:0.f))<1e-7,"Monitoring changed dry input or leaked while disabled");cursor+=n;}};
  const std::vector<std::uint64_t> boundaries{73,997,1297,3101,4059,5903};
  for(unsigned i=0;i<boundaries.size();++i){feed(unsigned(boundaries[i]));monitor=(i%2)==0;engine->setInputMonitor(monitor,0,0);check(recorder.requestPunch(!(i&1)) && recorder.punchPending(),"Punch request rejected");check(!recorder.requestPunch(!(i&1)),"Duplicate pending request accepted");}
  feed(frames);recorder.finish();check(!recorder.punchPending() && !recorder.punchOpen(),"Finished Punch stayed armed/open");
  const auto pcm=SampleAsset::load(path);check(pcm.stereo==input,"Dry WAV changed across punches or monitor toggles");const auto take=readRecordingTake(recordingJournalPath(path));check(take.punch==origin && take.punchBoundaries==boundaries,"Checkpoint lost acknowledged boundaries");
  const auto regions=recordedPunchRegions(d,origin,rate,frames,advance,boundaries);check(regions.size()==3,"Wrong number of Punch pieces");auto actual=addRecordedPunchTrack(d,d,origin,rate,frames,advance,boundaries,pathToUtf8(path),"Punch");check(actual.channels.size()==2 && actual.clips.size()==3,"Punch pieces consumed instrument channels");
  if(cases==0)for(auto &pattern:actual.patterns)for(auto &note:pattern.notes)note.pitchCurve={{Beat{},0},{Beat(1,8),1000}};
  auto expected=d;
  for(std::size_t i=0;i<regions.size();++i){const auto &r=regions[i];check(r.firstFrame==std::uint64_t(std::int64_t(boundaries[i*2])+advance) && r.frames==boundaries[i*2+1]-boundaries[i*2],"Compensation moved Punch edges");check(std::abs(tempo.secondsAt(r.at.value())*rate-double(origin.playbackStartFrame+boundaries[i*2]))<.001,"Punch target is not sample-aligned");
   const auto sliced=root/("reference-"+std::to_string(cases)+"-"+std::to_string(i)+".wav");wav(sliced,rate,std::span<const float>(input).subspan(r.firstFrame*2,cases==0?(frames-r.firstFrame)*2:r.frames*2));Channel channel=actual.channels.back();channel.id=newId();channel.asset=pathToUtf8(sliced);Pattern pattern;pattern.id=newId();pattern.notes={{newId(),Beat{},r.length,{PitchBinding::AbsoluteHz,440},1,channel.id}};Clip clip;clip.id=newId();clip.patternId=pattern.id;clip.channelId=channel.id;clip.start=r.at;clip.length=r.length;clip.row=int(i+1);if(cases==0)pattern.notes[0].pitchCurve={{Beat{},0},{Beat(1,8),1000}};expected.channels.push_back(channel);expected.patterns.push_back(pattern);expected.clips.push_back(clip);
  }
  auto playback=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();playback->prepare(actual,root,rate);reference->prepare(expected,root,rate);playback->seek(origin.playbackStartFrame);reference->seek(origin.playbackStartFrame);std::vector<float> heard(7000*2),wanted(heard.size());playback->process(heard.data(),7000);reference->process(wanted.data(),7000);equal(heard,wanted);for(unsigned frame=0;frame<7000;++frame){bool marked=false;for(unsigned i=0;i<boundaries.size();i+=2)marked|=frame>=boundaries[i] && frame<boundaries[i+1];if(!marked)check(std::abs(heard[frame*2])<1e-7 && std::abs(heard[frame*2+1])<1e-7,"Unmarked recording gap leaked into playback");}
  playback->seek(origin.playbackStartFrame+1500);reference->seek(origin.playbackStartFrame+1500);heard.resize(512*2);wanted.resize(heard.size());playback->process(heard.data(),512);reference->process(wanted.data(),512);equal(heard,wanted);
  saveProject(actual,root/"punch.cwv");check(loadProject(root/"punch.cwv")==actual && Json::parse(documentJson(actual))["formatVersion"]==35,"Punch source offsets did not roundtrip");History history;auto edited=actual;history.commit(d,edited);check(history.undo(edited) && edited==d && history.redo(edited) && edited==actual,"Punch import Undo/Redo failed");
  if(cases==0){
   check(Json::parse(documentJson(d))["formatVersion"]==27,"Ordinary project version unnecessarily upgraded");
   auto forged=Json::parse(documentJson(actual));forged["formatVersion"]=34;zipProject(root/"forged-old.cwv",forged);rejects([&]{loadProject(root/"forged-old.cwv");});
   forged["formatVersion"]=projectData(actual,true).at("formatVersion").get<int>()+1;
   zipProject(root/"future.cwv",forged);rejects([&]{loadProject(root/"future.cwv");});
   auto invalid=actual;invalid.patterns.back().notes[0].sampleOffsetSeconds=NAN;rejects([&]{saveProject(invalid,root/"nan.cwv");});invalid.patterns.back().notes[0].sampleOffsetSeconds=-1;rejects([&]{validate(invalid);});
   const auto portable=collectProject(actual,root/"collected",root);const auto collected=loadProject(portable);for(std::size_t i=0;i<actual.patterns.size();++i)check(collected.patterns[i]==actual.patterns[i],"Collection lost sample offsets or pitch curves");const auto collectedAsset=pathFromUtf8(collected.channels.back().asset);check(SampleAsset::load(collectedAsset.is_absolute()?collectedAsset:portable.parent_path()/collectedAsset).stereo==input,"Collection discarded unmarked original audio");
   const auto recovered=recoverRecording(recordingJournalPath(path),root/"recovered.wav");check(recovered.punch==origin && recovered.punchBoundaries==boundaries,"Recovered Punch lost origin or boundaries");check(SampleAsset::load(recovered.path).stereo==input,"Recovered Punch input changed");
   const auto crash=root/"crash.wav";std::filesystem::copy_file(path,crash);auto checkpoint=Json::parse(std::ifstream(recordingJournalPath(path)));checkpoint["file"]="crash.wav";checkpoint["closed"]=false;checkpoint["confirmed"]=5500u;checkpoint["punchBoundaries"].erase(checkpoint["punchBoundaries"].end()-1);
   {std::ofstream f(recordingJournalPath(crash));f<<checkpoint.dump();}{std::fstream f(crash,std::ios::binary|std::ios::in|std::ios::out);std::array<char,44> damage{};f.write(damage.data(),damage.size());}
   const auto partial=recoverRecording(recordingJournalPath(crash),root/"crash-recovered.wav");const auto pieces=recordedPunchRegions(loadProject(partial.snapshot),*partial.punch,partial.rate,partial.frames,partial.compensationFrames,partial.punchBoundaries);check(pieces.size()==3 && pieces.back().firstFrame+pieces.back().frames==5500,"Open Punch crash recovery did not trim to confirmed prefix");
   auto truncated=std::vector<float>(input.begin(),input.begin()+5500*2);check(SampleAsset::load(partial.path).stereo==truncated,"Damaged header recovery changed input");
   rejects([&]{recordedPunchRegions(d,origin,rate,frames,advance,std::array<std::uint64_t,2>{100,99});});rejects([&]{addRecordedPunchTrack(d,d,origin,rate,frames,advance,{},pathToUtf8(path),"empty");});
  }
  ++cases;
 }
#ifdef _WIN32
 // Real Windows delete-sharing denial, delayed release, cancellation and no overwrite.
 for(bool cancelRequest:{false,true}){
  const auto stage=root/(cancelRequest?"publication-cancel":"publication-retry"),target=root/(cancelRequest?"publication-cancel-result":"publication-result");std::filesystem::create_directory(stage);std::ofstream(stage/"keep.txt")<<"verified content";
  const auto handle=CreateFileW(stage.c_str(),FILE_LIST_DIRECTORY,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);check(handle!=INVALID_HANDLE_VALUE,"Directory sharing-lock fixture failed");
  check(!MoveFileExW(stage.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH),"Directory lock did not block native publication");
  std::atomic<unsigned> attempts{0};std::atomic<bool> cancel{false},released{false};
  std::jthread unlock([&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(attempts.load(std::memory_order_acquire)<2 && std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(1));if(cancelRequest){cancel.store(true,std::memory_order_release);std::this_thread::sleep_for(std::chrono::milliseconds(100));}CloseHandle(handle);released=true;});
  if(cancelRequest)rejects([&]{detail::publishProjectCollection(stage,target,&cancel,&attempts);});else detail::publishProjectCollection(stage,target,&cancel,&attempts);unlock.join();
  check(released.load() && attempts.load()>=2,"Native sharing failure did not exercise retry");check(cancelRequest?(std::filesystem::exists(stage/"keep.txt") && !std::filesystem::exists(target)):(std::filesystem::exists(target/"keep.txt") && !std::filesystem::exists(stage)),"Publication damaged staged content or ignored cancellation");
 }
 {const auto stage=root/"publication-existing-source",target=root/"publication-existing-target";std::filesystem::create_directory(stage);std::filesystem::create_directory(target);std::ofstream(target/"keep.txt")<<"original";rejects([&]{detail::publishProjectCollection(stage,target);});std::string content;std::ifstream(target/"keep.txt")>>content;check(content=="original" && std::filesystem::exists(stage),"Publication replaced an existing destination");}
#endif
 // An open gate closes at the musical cut, before positive-latency tail capture.
 for(bool manual:{false,true}){
  const auto d=blank();const auto path=root/(manual?"manual-tail.wav":"automatic-tail.wav"),snapshot=root/(manual?"manual-tail.cwv":"automatic-tail.cwv");saveProject(d,snapshot);constexpr unsigned cut=640,tail=137,maximum=cut+tail;
  auto engine=std::make_unique<AudioEngine>();engine->prepare(d,root,48000);AudioInputBridge bridge(*engine,48000,2);const auto limit=maximum+(manual?256:0);AudioRecorder recorder(path,48000,2,limit,4096,{0,pathToUtf8(snapshot.filename()),0,tail,true,std::nullopt,RecordingPunchOrigin{0}});bridge.attachRecorder(&recorder,{0,limit},{limit-tail,tail});check(recorder.requestPunch(true),"Tail Punch In rejected");std::vector<float> input((maximum+32)*2,.125f),output(input.size());bridge.process(input.data(),output.data(),cut);if(manual)check(bridge.requestPostroll(),"Manual Punch tail request rejected");bridge.process(input.data()+cut*2,output.data(),tail+32);recorder.finish();const auto take=readRecordingTake(recordingJournalPath(path));check(take.punchBoundaries==std::vector<std::uint64_t>{0,cut} && recorder.frames()==maximum && engine->position()==cut,"Positive tail extended open Punch or lost input");const auto regions=recordedPunchRegions(d,*take.punch,48000,maximum,tail,take.punchBoundaries);check(regions.size()==1 && regions[0].firstFrame==tail && regions[0].frames==cut,"Open gate latency compensation is incorrect");
 }
 // Preserve accepted data and gate provenance after an actual recording overflow.
 {auto d=blank();const auto path=root/"overflow.wav",snapshot=root/"overflow-snapshot.cwv";saveProject(d,snapshot);auto engine=std::make_unique<AudioEngine>();engine->prepare(d,root,48000);AudioInputBridge bridge(*engine,48000,2);AudioRecorder recorder(path,48000,2,128,16,{0,pathToUtf8(snapshot.filename()),0,0,true,std::nullopt,RecordingPunchOrigin{0}});bridge.attachRecorder(&recorder);check(recorder.requestPunch(true),"Overflow fixture Punch rejected");std::array<float,128> input{},output{};input.fill(.125f);bridge.process(input.data(),output.data(),8);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(recorder.checkpointedFrames()<8){check(std::chrono::steady_clock::now()<deadline,"Overflow fixture checkpoint stalled");std::this_thread::sleep_for(std::chrono::milliseconds(2));}bridge.process(input.data(),output.data(),64);rejects([&]{recorder.finish();});const auto take=readRecordingTake(recordingJournalPath(path));check(take.confirmed==8 && take.dropped==64 && take.punchBoundaries==std::vector<std::uint64_t>{0,8},"Overflow lost accepted Punch data");const auto recovered=recoverRecording(recordingJournalPath(path),root/"overflow-recovered.wav");const auto restored=addRecordedPunchTrack(d,loadProject(recovered.snapshot),*recovered.punch,recovered.rate,recovered.frames,recovered.compensationFrames,recovered.punchBoundaries,pathToUtf8(recovered.path),"Recovered");check(restored.channels.size()==2 && restored.clips.size()==1 && SampleAsset::load(recovered.path).frames()==8,"Overflow recovery lost usable Punch piece");}
 // Stretching a loop take creates a new source, not a duplicate set of take IDs.
 {auto d=blank();d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(1);d.channels[0].asset=pathToUtf8(full);const auto loop=compileAudioRecordingLoop(d,48000);d.channels[0].recordedTakes=splitRecordedAudioLoop(d,loop,48000,32768,0);selectRecordedAudioTake(d,0,0);const auto original=d.channels[0].recordedTakes;const auto stretched=root/"stretch-fixture.wav";std::vector<float> pcm(48000*2,.125f);wav(stretched,48000,pcm);const auto result=applyStretchedPart(d,d.clips.back().id,2,stretched);check(result.channels[0].recordedTakes==original && !result.channels.back().recordedTakes,"Stretched source inherited duplicate loop take identities");validate(result);}
 check(allocations.allocations==0 && allocations.deallocations==0,"Measured capture callback allocated C++ memory");
 RecordingPunchState bounded;for(unsigned i=0;i<512;++i){check(bounded.request(true),"Punch capacity lost");bounded.apply(i*3);check(bounded.request(false),"Closing last Punch rejected");bounded.apply(i*3+2);}check(!bounded.request(true) && bounded.snapshot(2000).size()==1024,"Punch capacity exceeded");
 const auto d=blank();auto early=recordedPunchRegions(d,{0},48000,100,-17,std::array<std::uint64_t,2>{0,80});check(early.size()==1 && early[0].firstFrame==0 && early[0].frames==63 && std::abs(early[0].at.value()*24000-17)<.001,"Negative compensation prefix not trimmed correctly");
 Json report={{"captureCases",cases},{"independentOffsetSources",12},{"newAllocations",allocations.allocations.load()},{"deleteCalls",allocations.deallocations.load()}};std::ofstream(root/"report.json")<<report.dump(2);std::cout<<"PASS continuous Punch: "<<cases<<" capture/tempo/latency/block cases; independent sliced audio, ADSR/sinc/reverse, seek, monitoring, save/undo, damaged-header/open-gate recovery; C++ callback allocation/deallocation zero\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
