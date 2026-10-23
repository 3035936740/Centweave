// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "core/Paths.h"
#include "core/NotePitchCurve.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using namespace cw;
namespace {
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
void near(double a,double b,double error,const char *message){check(std::abs(a-b)<=error,message);}
void writeWave(const std::filesystem::path &path,double phase=0){SF_INFO info{};info.channels=2;info.samplerate=44100;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_wchar_open(path.c_str(),SFM_WRITE,&info);check(file,"History fixture open");std::vector<float> samples(44100*6*2);for(unsigned i=0;i<44100*6;++i){const auto x=double(i)/44100;samples[i*2]=float(.2*std::sin(2*std::numbers::pi*431*x+phase));samples[i*2+1]=float(.15*std::cos(2*std::numbers::pi*317*x+phase));}const auto written=sf_writef_float(file,samples.data(),samples.size()/2);check(sf_close(file)==0 && written==samples.size()/2,"History fixture write");}
Document document(const std::filesystem::path &path){Document d;d.masterGain=1;auto &c=d.channels[0];c.kind="sampler";c.asset=pathToUtf8(path);c.sampler.loop=true;c.sampler.fineCents=17;c.sampler.attack=.3;c.sampler.decay=.17;c.sampler.sustain=.6;d.patterns[0].notes={{"history-note",Beat{},Beat(10),Pitch{PitchBinding::AbsoluteHz,220},.8,c.id}};auto &n=d.patterns[0].notes[0];n.glideCents=1200;n.glideBeats=4;n.pitchCurve={{Beat{},0,false},{Beat(1),100,false},{Beat(3),-200,true},{Beat(4),300,false}};d.clips[0].length=Beat(12);return d;}
std::vector<float> render(AudioEngine &engine,unsigned frames){std::vector<float> result(std::size_t(frames)*2);const unsigned sizes[]{17,111,64,256,33};unsigned at=0,index=0;while(at<frames){const auto count=std::min(frames-at,sizes[index++%5]);engine.process(result.data()+at*2,count);check(!engine.takePluginProcessingError(),"History playback error");at+=count;}return result;}
void compare(const std::vector<float> &actual,const std::vector<float> &reference,std::size_t frame,double tolerance,const char *message){double peak=0,error=0;check(frame*2+actual.size()<=reference.size(),"History compare out of range");for(std::size_t i=0;i<actual.size();++i){peak=std::max(peak,std::abs(double(reference[frame*2+i])));error=std::max(error,std::abs(double(actual[i])-reference[frame*2+i]));}if(error>tolerance)std::cerr<<message<<" max="<<error<<'\n';check(peak>1e-4 && error<=tolerance,message);}
}
int main(int argc,char **argv){
    if(argc!=2)return 2;const auto root=std::filesystem::absolute(pathFromUtf8(argv[1]))/newId();std::filesystem::create_directories(root);const auto first=root/"history-a.wav",second=root/"history-b.wav";writeWave(first);writeWave(second,.7);unsigned passed=0,failed=0;
    auto test=[&](const char *name,auto run){try{run();++passed;std::cout<<"PASS "<<name<<'\n';}catch(const std::exception &e){++failed;std::cerr<<"FAIL "<<name<<": "<<e.what()<<'\n';}};
    test("Fractional ADSR times restore the same discrete envelope at stage boundaries",[&]{
        SamplerSettings settings;settings.loop=true;settings.attack=.000731;settings.decay=.000937;settings.sustain=.37;settings.fineCents=13;
        for(unsigned age:{0,1,35,36,37,80,81,100}){SamplerInstrument forward(first,48000,settings),seek(first,48000,settings);check(forward.noteOn(1,431,.8),"Envelope reference note");std::vector<float> reference((age+64)*2);forward.render(reference.data(),age+64);check(seek.seekNote(1,431,.8,double(age)/48000),"Envelope seek note");std::vector<float> actual(128);seek.render(actual.data(),64);compare(actual,reference,age,1e-6,"Fractional ADSR seek changed stage or envelope");}
    });
    test("Glide and stepped pitch-curve seek retains actual source phase and ADSR",[&]{
        auto d=document(first);AudioEngine reference;reference.prepare(d,root,48000);const auto audio=render(reference,128000);
        for(unsigned at:{1,777,24000,57881,79000,105001}){AudioEngine seek;seek.prepare(d,root,48000);seek.seek(at);compare(render(seek,512),audio,at,3e-6,"Glide seek differs from uninterrupted playback");}
    });
    test("Non-grid crop retains past phase and evaluates the exact crop-boundary pitch",[&]{
        auto d=document(first),cropped=d;cropped.clips[0].start=Beat(1,7);cropped.clips[0].sourceOffset=Beat(1,7);cropped.clips[0].length=Beat(69,7);const auto at=unsigned(std::llround(TempoMap(d).secondsAt(1./7)*48000));
        const auto &note=d.patterns[0].notes[0];const auto exactHz=note.pitch.hz(d.referenceHz)*std::exp2((note.glideCents*(1./7)/note.glideBeats+notePitchCurveAt(note,1./7))/1200);
        const auto croppedPlan=compilePlayback(cropped,48000),originalPlan=compilePlayback(d,48000);const auto onset=std::find_if(croppedPlan.events.begin(),croppedPlan.events.end(),[](const auto &e){return e.on;});check(onset!=croppedPlan.events.end(),"Crop onset missing");near(onset->hz,exactHz,1e-10,"Crop onset quantized the musical curve");
        // Independent reference: retain uninterrupted source/envelope state, then
        // apply the exact boundary pitch before resuming the original-grid events.
        AudioEngine reference;reference.prepare(d,root,48000);render(reference,at);const auto original=std::find_if(originalPlan.events.begin(),originalPlan.events.end(),[](const auto &e){return e.on;});check(original!=originalPlan.events.end(),"Original onset missing");reference.instrument(0)->setPitch(original->id,exactHz);const auto audio=render(reference,72000-at);
        AudioEngine engine;engine.prepare(cropped,root,48000);const auto result=render(engine,72000);for(unsigned i=0;i<at*2;++i)check(result[i]==0,"Crop emitted before clip start");std::vector<float> selected(result.begin()+at*2,result.end());compare(selected,audio,0,4e-6,"Crop reset phase/pitch grid/envelope");
        // A later seek must also include the short exact-pitch segment at the crop.
        AudioEngine seek;seek.prepare(cropped,root,48000);seek.seek(at+137);compare(render(seek,512),audio,137,4e-6,"Seek lost the crop-boundary pitch segment");
    });
    test("Tempo ramps, nonzero note origins, reverse, loop and fine tuning retain history",[&]{
        auto d=document(first);d.patterns[0].notes[0].start=Beat(2,7);d.tempo={{newId(),Beat{},120,true},{newId(),Beat(3),80,false},{newId(),Beat(5),140,false}};auto &settings=d.channels[0].sampler;settings.reverse=true;settings.startSeconds=.05;settings.endSeconds=.61;
        AudioEngine reference;reference.prepare(d,root,48000);const auto audio=render(reference,150000);
        for(unsigned at:{12000,24831,56789,81321,121001}){AudioEngine engine;engine.prepare(d,root,48000);engine.seek(at);compare(render(engine,512),audio,at,4e-6,"Tempo/reverse/fine history seek differs");}
    });
    test("Transport loop resumes the held glide at its original phase",[&]{
        auto d=document(first);d.loopRange=true;d.loopStart=Beat(1,7);d.loopEnd=Beat(8,7);const auto plan=compilePlayback(d,48000);AudioEngine loop;loop.prepare(d,root,48000);loop.setLoop(true);const auto audio=render(loop,unsigned(plan.loopEnd)+512);AudioEngine seek;seek.prepare(d,root,48000);seek.seek(plan.loopStart);compare(render(seek,512),audio,plan.loopEnd,4e-6,"Loop held history disagrees with cold seek");
    });
    test("Source replacement resumes a curved note at its history position after the fade",[&]{
        auto before=document(first),after=before;after.channels[0].asset=pathToUtf8(second);AudioEngine engine;engine.prepare(before,root,48000);const unsigned at=57881;render(engine,at);auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && !update->sources.empty(),"Curved source update not prepared");check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Curved source update not queued");const auto actual=render(engine,768);AudioEngine reference;reference.prepare(after,root,48000);reference.seek(at);const auto expected=render(reference,768);std::vector<float> stable(actual.begin()+512,actual.end());compare(stable,expected,256,4e-6,"Source swap lost past pitch history");
    });
    test("Streamed source readiness and reads use integrated position, not current Hz times age",[&]{
        SamplerSettings settings;settings.loop=true;settings.reverse=true;settings.fineCents=23;settings.attack=.1;settings.decay=.2;settings.sustain=.7;SamplerInstrument memory(first,48000,settings,false,SampleLoadMode::Memory),stream(first,48000,settings,false,SampleLoadMode::Streaming);
        const NotePlaybackHistory history{2.5,440*2+880*.5};stream.prefetchNoteWithHistory(220,history,true);check(stream.noteReadinessWithHistory(220,history)==NoteReadiness::Ready,"History source range did not warm");check(memory.seekNoteWithHistory(1,220,.8,history) && stream.seekNoteWithHistory(1,220,.8,history),"History streaming note rejected");std::vector<float> a(512),b(512);memory.render(a.data(),256);stream.render(b.data(),256);compare(b,a,0,1e-7,"Streaming history reads another source page");check(!stream.takeProcessingError(),"History streaming underrun");
    });
    test("Held live key keeps multiple bend segments when its sampler is replaced",[&]{
        auto before=document(first),after=before;before.patterns[0].notes.clear();after.patterns[0].notes.clear();after.channels[0].asset=pathToUtf8(second);
        AudioEngine engine,reference;engine.prepare(before,root,48000);reference.prepare(after,root,48000);
        constexpr auto id=(std::uint64_t(1)<<63)+17;
        for(auto *current:{&engine,&reference}){
            check(current->previewNote(id,0,220,.8,true),"Live history note not queued");render(*current,17011);
            check(current->previewPitch(id,0,660),"Live history first bend not queued");render(*current,24003);
            check(current->previewPitch(id,0,330),"Live history second bend not queued");render(*current,16867);
        }
        auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(before,after,context);
        check(update && !update->sources.empty(),"Live history source not prepared");check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Live history source not queued");
        const auto actual=render(engine,768),expected=render(reference,768);std::vector<float> stable(actual.begin()+512,actual.end());compare(stable,expected,256,4e-6,"Live bend history lost during sampler replacement");
        check(engine.previewNote(id,0,330,.8,false),"Live history note-off not queued");render(engine,256);
    });
    test("History compilation remains cancellable and bounds extremely long cropped glides",[&]{
        auto d=document(first);auto &n=d.patterns[0].notes[0];n.duration=Beat(100000);n.glideBeats=100000;n.pitchCurve.clear();d.clips[0].sourceOffset=Beat(99998);d.clips[0].length=Beat(2);
        bool limited=false;try{compilePlayback(d,48000);}catch(const std::exception &e){limited=std::string(e.what())=="Playback pitch history limit exceeded";}check(limited,"Unbounded cropped pitch history accepted");
        std::atomic<std::uint64_t> revision{1};std::jthread cancel([&]{std::this_thread::sleep_for(std::chrono::milliseconds(3));revision.store(2);});bool cancelled=false;try{compilePlayback(d,48000,{&revision,1});}catch(const PlaybackCompileCancelled &){cancelled=true;}cancel.join();check(cancelled,"Pitch history compiler ignored cancellation");
    });
    std::cout<<"Pitch history tests: "<<passed<<" passed, "<<failed<<" failed\n";return failed?1:0;
}
