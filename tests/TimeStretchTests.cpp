// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/TimeStretch.h"
#include "analysis/Spectrum.h"
#include "project/PartStretch.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <future>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <vector>
namespace {
void check(bool okay,const char *message){if(!okay)throw std::runtime_error(message);}
SNDFILE *open(const std::filesystem::path &path,int mode,SF_INFO &info){
#ifdef _WIN32
 return sf_wchar_open(path.c_str(),mode,&info);
#else
 return sf_open(path.c_str(),mode,&info);
#endif
}
void write(const std::filesystem::path &path,const std::vector<float> &samples,int channels){
 SF_INFO info{};info.samplerate=48000;info.channels=channels;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
 auto *file=open(path,SFM_WRITE,info);check(file,"Cannot create test input");
 const auto count=sf_writef_float(file,samples.data(),sf_count_t(samples.size()/channels));const auto error=sf_close(file);
 check(count==sf_count_t(samples.size()/channels) && !error,"Fixture write failed");
}
std::vector<float> read(const std::filesystem::path &path,std::uint64_t frames,int channels){
 SF_INFO info{};auto *file=open(path,SFM_READ,info);check(file,"Missing stretched output");
 check(info.frames==sf_count_t(frames) && info.channels==channels && info.samplerate==48000,"Incorrect stretched metadata/length");
 std::vector<float> data(std::size_t(frames)*channels);const auto count=sf_readf_float(file,data.data(),info.frames);const auto error=sf_close(file);
 check(count==sf_count_t(frames) && !error,"Stretched read failed");for(auto v:data)check(std::isfinite(v),"Nonfinite stretched sample");return data;
}
double frequency(const std::vector<float> &data,int channel,int channels){
 const auto frames=data.size()/channels;std::vector<double> crossings;
 for(std::size_t i=frames/5+1;i<frames*4/5;++i){const auto a=data[(i-1)*channels+channel],b=data[i*channels+channel];if(a<=0 && b>0)crossings.push_back(i-1+double(-a)/(b-a));}
 check(crossings.size()>20,"Stretched tone was lost");
 // Strong stretching can create extra crossings around small waveform ripples.
 // Measure the dominant spectral fundamental rather than counting those ripples
 // as additional cycles; retain the crossing result as a separate diagnostic.
 const auto crossingHz=48000*(crossings.size()-1)/(crossings.back()-crossings.front());
 cw::SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(frames*2);
 for(std::size_t i=0;i<frames;++i)sample.stereo[2*i]=sample.stereo[2*i+1]=data[i*channels+channel];
 cw::SpectrumSettings settings;settings.fftSize=256;while(settings.fftSize<65536 && settings.fftSize*2<=frames/2)settings.fftSize*=2;
 settings.hop=settings.fftSize;settings.maxWindows=1;settings.minimumHz=200;settings.maximumHz=2000;settings.maxPeaks=8;
 settings.startSeconds=double((frames-settings.fftSize)/2)/48000;settings.durationSeconds=double(settings.fftSize)/48000;
 const auto spectrum=cw::analyzeSpectrum(sample,settings);check(!spectrum.peaks.empty(),"Stretched spectrum lost tone");
 const auto peak=std::max_element(spectrum.peaks.begin(),spectrum.peaks.end(),[](const auto &a,const auto &b){return a.db<b.db;});
 std::cout<<"crossingHz="<<crossingHz<<" spectralHz="<<peak->hz<<' ';return peak->hz;
}
void checkStretchedPlayback(const std::filesystem::path &root,const std::string &run,const std::filesystem::path &source){
 using namespace cw;
 Document d;
 d.bpm=120;
 auto &channel=d.channels.front();
 channel.kind="sampler";channel.asset=std::filesystem::absolute(source).string();
 channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
 auto &pattern=d.patterns.front();
 pattern.audioClip.emplace().channelId=channel.id;
 pattern.arrangementOnly=true;
 pattern.notes={{newId(),Beat{},Beat(4),Pitch{},1,channel.id}};
 Clip clip;
 clip.id=newId();clip.channelId=channel.id;clip.patternId=pattern.id;clip.row=4;clip.length=Beat(4);
 clip.channelScoped=clip.audioSource=true;
 d.clips={clip};
 const auto render=[&](const Document &doc,const std::string &tag){
  const auto path=root/(run+tag+".wav");
  exportWav(doc,root,path,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,{},0.,4.);
  return read(path,96000,2);
 };
 const auto original=render(d,"-before");
 check(*std::max_element(original.begin(),original.end())>.01,"Audio part fixture is silent");
 const auto dry=root/(run+"-unity.wav");
 renderStretchedPart(d,clip.id,4,{},dry);
 const auto applied=applyStretchedPart(d,clip.id,4,dry);
 const auto after=render(applied,"-after");
 check(after==original,"Unity stretch changed audio clip playback");
 d.arrangementSoloRows={clip.row};
 d.arrangementTracks.push_back({0,{.muted=true}});
 const auto solo=root/(run+"-solo.wav");
 renderStretchedPart(d,clip.id,4,{},solo);
 check(read(solo,96000,2)==read(dry,96000,2),"Solo of the source row silenced the stretch render");
 check(render(applyStretchedPart(d,clip.id,4,solo),"-solo-result")==original,"Solo muted the replacement clip");
}
void checkClipSlices(const std::filesystem::path &root){
 using namespace cw;
 Document original;
 auto &source=original.channels.front();source.kind="sampler";source.asset="sample.wav";
 auto &pattern=original.patterns.front();
 pattern.notes.push_back({newId(),Beat{},Beat(7),Pitch{},1,source.id});
 pattern.notes.front().sampleOffsetSeconds=.125;
 pattern.midiControls.push_back({newId(),Beat(2),source.id,0,64,127});
 auto &clip=original.clips.front();
 clip.start=Beat(2);clip.length=Beat(9);clip.sourceOffset=Beat(1);clip.repeat=true;
 clip.channelId=source.id;clip.channelScoped=true;clip.audioSource=true;
 const auto plan=compilePlayback(original,48000);
 auto [left,right]=sliceClip(clip,Beat(9,2));
 check(left.id==clip.id && left.length==Beat(5,2) && right.length==Beat(13,2),"Incorrect split position or lengths");
 check(right.repeatPhase==Beat(5,2) && right.sourceOffset==Beat(1) && right.audioSource && right.channelScoped,
       "Slice lost loop phase, source offset or channel binding");
 auto cut=original;cut.clips={left,right};
 const auto joined=projectClipPlayback(cut);
 check(joined && *joined==original,"Adjacent in-place slices did not project back to the original document");
 const auto cutPlan=compilePlayback(cut,48000);
 if(plan.events!=cutPlan.events){
    const auto [before,after]=std::mismatch(plan.events.begin(),plan.events.end(),cutPlan.events.begin(),cutPlan.events.end());
    std::cerr<<"Original / cut event count "<<plan.events.size()<<" / "<<cutPlan.events.size()<<'\n';
    const auto dump=[](const PlaybackEvent &e){
        std::cerr<<"frame="<<e.frame<<" id="<<e.id<<" on="<<e.on<<" hz="<<e.hz<<" velocity="<<e.velocity
                 <<" pitch="<<e.pitch<<" elapsed="<<e.elapsedSeconds<<" expression="<<e.expression
                 <<" pitchOrigin="<<e.pitchOriginFrame<<" integral="<<e.frequencySeconds<<" midi="<<e.midi.context<<':'<<e.midi.channel
                 <<" held="<<e.midiReleased<<':'<<e.midiSostenuto<<" offset="<<e.sampleOffsetSeconds
                 <<" birth="<<e.playback.scope<<':'<<e.playback.iteration<<':'<<e.playback.originFrame
                 <<':'<<e.playback.sourceBeat<<':'<<e.playback.valid<<'\n';
    };
    if(before!=plan.events.end())dump(*before);
    if(after!=cutPlan.events.end())dump(*after);
 }
 check(plan.events==cutPlan.events,"An in-place cut changed held audio notes");
 check(plan.midiEvents==cutPlan.midiEvents,"An in-place cut changed MIDI events");
 const auto project=root/(newId()+"-slices.cwv");
 saveProject(cut,project);
 const auto reopened=loadProject(project);
 check(reopened==cut && compilePlayback(reopened,48000).events==plan.events,"Cut project did not round-trip");

 cut.clips[1].start=Beat(12);
 const auto moved=projectClipPlayback(cut);
 check(moved && moved->clips.size()==3,"Moved repeat lost its partial opening or subsequent loops");
 const auto &opening=moved->clips[1];
 const auto &tail=moved->clips[2];
 check(!opening.repeat && opening.start==Beat(12) && opening.length==Beat(3,2) && opening.sourceOffset==Beat(7,2),
       "Moved repeat has the wrong partial opening");
 check(tail.repeat && tail.start==Beat(27,2) && tail.length==Beat(5) && tail.sourceOffset==Beat(1),
       "Moved repeat changed later cycles");
 const auto preview=clipNotes(cut.clips[1],pattern);
 check(preview.size()==3 && preview[0].elapsed==3.5 && preview[1].start==1.5 && preview[1].elapsed==1,
       "Moved repeat thumbnail lost its source phase");
 (void)compilePlayback(cut,48000);

 auto raw=clip;raw.repeat=false;raw.muted=true;
 const auto parts=sliceClip(raw,Beat(9,2));
 check(parts.second.sourceOffset==Beat(7,2) && parts.first.muted && parts.second.muted,
       "Nonrepeating cut lost source time or mute");
 bool rejected=false;
 try{(void)sliceClip(clip,clip.start);}catch(const std::invalid_argument &){rejected=true;}
 check(rejected,"Cut on the clip edge created an empty part");
 std::cout<<"PASS clip slices: source phase, seamless notes and MIDI, moved repeat, and project round-trip\n";
}
}
int main(int argc,char **argv){
 try{
  if(argc==3 && std::string_view(argv[1])=="--clip-slices"){
   const auto root=std::filesystem::path(argv[2]);std::filesystem::create_directories(root);checkClipSlices(root);return 0;
  }
  check(argc==2,"output directory required");const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);
  checkClipSlices(root);
  constexpr unsigned frames=96000;std::vector<float> input(frames*2);
  for(unsigned i=0;i<frames;++i){input[2*i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));input[2*i+1]=float(.13*std::sin(2*std::numbers::pi*660*i/48000+.31));}
  const auto source=root/"source.wav";write(source,input,2);
  // Repeated test runs use fresh names without deleting unrelated output files.
  const auto run=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  checkStretchedPlayback(root,run,source);
  for(double ratio:{.25,.5,.75,1.,1.25,1.5,2.,4.}){
   const auto target=std::uint64_t(std::llround(frames*ratio));const auto path=root/(run+"-"+std::to_string(ratio)+".wav");
   cw::timeStretchFile(source,path,target);const auto data=read(path,target,2);
   for(int ch=0;ch<2;++ch){const auto hz=frequency(data,ch,2),expected=ch?660.:440.;const auto cents=1200*std::log2(hz/expected);std::cout<<"ratio="<<ratio<<" channel="<<ch<<" hz="<<hz<<" cents="<<cents<<std::endl;check(std::abs(cents)<1,"Time stretch changed sustained pitch");}
   if(ratio==1)check(data==input,"Unity stretch altered audio");
  }
  const auto mono=root/(run+"-mono.wav");std::vector<float> silence(48000);const auto silent=root/(run+"-silence.wav");write(silent,silence,1);
  const auto odd=root/(run+"-odd-source.wav"),oddOut=root/(run+"-odd-stretch.wav");
  std::vector<float> oddData(input.begin(),input.begin()+32769*2);write(odd,oddData,2);cw::timeStretchFile(odd,oddOut,8193);read(oddOut,8193,2);
  cw::timeStretchFile(silent,mono,72000);const auto quiet=read(mono,72000,1);check(std::all_of(quiet.begin(),quiet.end(),[](float v){return v==0;}),"Silence produced noise");
  const auto a=root/(run+"-deterministic-a.wav"),b=root/(run+"-deterministic-b.wav");cw::timeStretchFile(source,a,120000);cw::timeStretchFile(source,b,120000);check(read(a,120000,2)==read(b,120000,2),"Stretch is nondeterministic");
  bool rejected=false;try{cw::timeStretchFile(source,a,120000);}catch(const std::runtime_error &){rejected=true;}check(rejected,"Existing result overwritten");
  std::atomic<bool> cancel{true};const auto cancelled=root/(run+"-cancelled.wav");rejected=false;try{cw::timeStretchFile(source,cancelled,120000,&cancel);}catch(const std::runtime_error &){rejected=true;}check(rejected && !std::filesystem::exists(cancelled),"Pre-cancel published output");
  cancel=false;std::atomic<float> progress{0};auto job=std::async(std::launch::async,[&]{try{cw::timeStretchFile(source,cancelled,384000,&cancel,&progress);return false;}catch(const std::runtime_error &){return true;}});
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(progress.load()<.02f && job.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready && std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(1));
  cancel=true;check(job.get() && !std::filesystem::exists(cancelled) && !std::filesystem::exists(cancelled.string()+".stretch.tmp"),"Mid-render cancellation left output");
  check(read(source,frames,2)==input,"Stretch changed source file");
  auto document=cw::demoDocument();document.channels.resize(1);document.patterns.resize(1);document.clips.resize(1);
  auto &channel=document.channels[0];channel.kind="sampler";channel.asset=std::filesystem::absolute(source).string();channel.gain=.5;channel.pan=.2;channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
  auto &part=document.clips[0];part.start=cw::Beat(6);part.length=cw::Beat(4);part.channelId=channel.id;part.row=0;
  document.patterns[0].notes.clear();document.patterns[0].notes.push_back({cw::newId(),cw::Beat(0),cw::Beat(4),{cw::PitchBinding::AbsoluteHz,431,{}},1,channel.id});
  document.tempo={{cw::newId(),cw::Beat(6),120,true},{cw::newId(),cw::Beat(10),150,false}};
  document.mixer[1].eqEnabled=true;document.mixer[1].eq[0].gainDb=3;
  document.automation={{cw::newId(),channel.id,"gainDb",true,false,{{cw::newId(),cw::Beat(0),-6},{cw::newId(),cw::Beat(9),-3}}}};
  document.automation.front().anchorPatternId=part.patternId;
  document.automation.front().anchorClipId=part.id;
  const auto original=document;const auto clipId=part.id;const auto stretched=root/(run+"-part.wav");
  cw::renderStretchedPart(document,clipId,6,{},stretched);
  const cw::TempoMap tempo(document);const auto expected=std::uint64_t(std::llround(tempo.secondsAt(12)*48000)-std::llround(tempo.secondsAt(6)*48000));
  const auto rendered=read(stretched,expected,2);check(std::abs(1200*std::log2(frequency(rendered,0,2)/431))<1,"Part stretch lost microtonal pitch");
  check(document==original,"Part render changed project");auto applied=cw::applyStretchedPart(document,clipId,6,stretched);
  check(applied.clips[0].muted && applied.clips.back().length==cw::Beat(6) && applied.clips.back().start==part.start,"Stretched part positioning failed");
  check(applied.channels.back().mixer==channel.mixer && applied.channels.back().gain==channel.gain && applied.channels.back().pan==channel.pan && applied.mixer==document.mixer,"Stretch lost routing or changed/doubled mixer processing");
  check(applied.automation.size()==2 && applied.automation.back().channelId==applied.channels.back().id && applied.automation.back().points[0].value==-6,"Stretch did not preserve gain automation");
  check(applied.automation.back().anchorPatternId==applied.patterns.back().id &&
        applied.automation.back().anchorClipId==applied.clips.back().id,"Stretched automation still follows the muted clip");
  check(applied.patterns[0]==document.patterns[0] && applied.markers==document.markers && applied.tempo==document.tempo,"Stretch mutated original notes or timeline");
  const auto saved=applied;cw::History history;history.commit(document,applied);check(history.undo(applied) && applied==original,"Stretch undo did not restore original");check(history.redo(applied) && applied==saved && std::filesystem::exists(stretched),"Stretch redo lost managed audio");
  const auto project=root/(run+"-part.cwv");cw::saveProject(applied,project);check(cw::loadProject(project)==applied,"Stretched part project roundtrip failed");
  std::cout<<"PASS pitch-preserving stretch: exact duration, independent stereo, silence, unity, deterministic output and cancellation\n";return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
