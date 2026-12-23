// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerInstrument.h"
#include "engine/AudioEngine.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include <sndfile.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <memory>
using namespace cw;
void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
std::vector<float> audio(IInstrument &s,int frames=4096){std::vector<float> out(frames*2);s.render(out.data(),frames);check(!s.takeProcessingError(),"Sampler processing failed");return out;}
double energy(const std::vector<float> &s,int start=0,int frames=-1,int channel=-1){
    if(frames<0)frames=int(s.size()/2)-start;double sum=0;
    for(int i=start;i<start+frames;++i)for(int c=0;c<2;++c)if(channel<0 || channel==c)sum+=double(s[i*2+c])*s[i*2+c];return sum;
}
void equal(const std::vector<float> &a,const std::vector<float> &b,double tolerance=1e-7){check(a.size()==b.size(),"Audio length mismatch");double error=0,after256=0,after1024=0;for(std::size_t i=0;i<a.size();++i){const auto d=std::abs(double(a[i])-b[i]);error=std::max(error,d);if(i>=512)after256=std::max(after256,d);if(i>=2048)after1024=std::max(after1024,d);}if(error>tolerance)std::cout<<"Audio mismatch peak="<<error<<" after256="<<after256<<" after1024="<<after1024<<std::endl;check(error<=tolerance,"Controller context or restored audio differs");}
void cc(IInstrument &s,MidiControlAddress a,unsigned controller,unsigned value){check(s.controlChange(a,controller,value),"Mapped sampler CC rejected");}
std::vector<float> render(AudioEngine &e,int frames){std::vector<float> out(frames*2);for(int at=0;at<frames;){int count=std::min(frames-at,at%3?73:256);e.process(out.data()+at*2,count);at+=count;}check(!e.takePluginProcessingError(),"Scheduled sampler controller processing failed");return out;}
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");const auto root=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(root);
    const auto file=root/"sine.wav";SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *wave=sf_open(file.string().c_str(),SFM_WRITE,&info);check(wave,"Cannot create mathematical test sample");
    std::vector<float> source(96000);for(int i=0;i<48000;++i){source[2*i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));source[2*i+1]=source[2*i]*.5f;}
    const auto written=sf_writef_float(wave,source.data(),48000);const auto closed=sf_close(wave);check(written==48000 && !closed,"Test sample write failed");
    const MidiControlAddress a{17,2},b{18,2},other{17,11},live{0,2};
    SamplerSettings settings;settings.loop=true;settings.attack=settings.decay=settings.release=0;settings.sustain=1;
    for(auto mode:{SampleLoadMode::Memory,SampleLoadMode::Streaming}){
        auto prior=std::make_unique<SamplerInstrument>(file,48000,settings,false,mode);
        auto edit=settings;
        edit.processing.normalize=true;
        check(!prior->withStoppedSettings(edit),"Sampler retained PCM after processing changed");
        edit=settings;edit.startSeconds=.25;
        if(mode==SampleLoadMode::Streaming){
            check(!prior->withStoppedSettings(edit),"Streaming sampler retained old region pins");
            edit.startSeconds=0;
        }
        edit.reverse=true;edit.fineCents=75;edit.attack=.002;
        auto next=prior->withStoppedSettings(edit);
        check(next && next->usesStreaming()==prior->usesStreaming(),"Stopped sampler could not reuse its source");
        prior.reset();
        SamplerInstrument fresh(file,48000,edit);
        check(next->noteOn(1,440,1) && fresh.noteOn(1,440,1),"Retuned sample did not play");
        equal(audio(*next),audio(fresh));
    }
    {
        SamplerInstrument prior(file,48000,settings);
        auto adjusted=settings;
        adjusted.playbackRate=.9;
        auto next=std::make_unique<SamplerInstrument>(file,48000,adjusted,false);
        adjusted.processing.invertPolarity=true;
        auto inverted=std::make_unique<SamplerInstrument>(file,48000,adjusted,false);
        check(next->noteOn(1,440,1) && inverted->noteOn(1,440,1),"Successive live sampler updates failed");
        auto samples=audio(*next);
        check(energy(samples)>.01,"Silent PCM reuse fixture");
        for(auto &value:samples)value=-value;
        equal(samples,audio(*inverted));
        const auto stamp=std::filesystem::last_write_time(file);
        std::filesystem::last_write_time(file,stamp+std::chrono::seconds(2));
        check(!prior.withStoppedSettings(settings),"Sampler retained stale PCM after source changed");
        std::filesystem::last_write_time(file,stamp);
    }
    {
        SamplerInstrument sourceWithMaster(file,48000,settings,true),reference(file,48000,settings,true);
        check(sourceWithMaster.beginMidiControls(a) && sourceWithMaster.setPlaybackMasterExpression(a,96./127,false) &&
              sourceWithMaster.setPlaybackMasterExpression(a,100./127,true),"Sampler manager setup failed");
        check(sourceWithMaster.noteOnWithMidi(1,440,1,a) && reference.noteOnWithMidi(1,440,1,a),"Sampler expression note failed");
        check(sourceWithMaster.setPressure(1,30./127) && sourceWithMaster.setBrightness(1,40./127) &&
              reference.setPressure(1,96./127) && reference.setBrightness(1,76./127),"Sampler member expression failed");
        const auto altered=audio(sourceWithMaster);equal(altered,audio(reference));
        cc(sourceWithMaster,a,64,127);cc(reference,a,64,127);sourceWithMaster.noteOff(1);
        check(!sourceWithMaster.setPressure(1,1),"Released sampler member accepted a new gesture");
        check(sourceWithMaster.setPlaybackMasterExpression(a,0,false) && sourceWithMaster.setPlaybackMasterExpression(a,0,true) &&
              reference.setPressure(1,30./127) && reference.setBrightness(1,0),"Sampler tail control failed");
        equal(audio(sourceWithMaster),audio(reference));
        const auto state=sourceWithMaster.midiControlState(a);
        check(state.size()==11 && state[3]==2 && state[9]==1 && state[10]==1,"Sampler snapshot lost manager state");
        SamplerInstrument restored(file,48000,settings,true);
        check(restored.restoreMidiControlState(a,state) && restored.midiControlState(a)==state,"Sampler expression snapshot did not roundtrip");
        auto malformed=state;malformed[9]=129;
        check(!restored.restoreMidiControlState(a,malformed) && restored.midiControlState(a)==state,"Malformed sampler snapshot changed state");
        cc(sourceWithMaster,a,64,0);check(energy(audio(sourceWithMaster))==0,"Sampler manager tail survived pedal-up");
    }
    {
        Document d;auto &channel=d.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);channel.sampler=settings;
        channel.gain=1;channel.mixer=0;d.mixer[0].gain=1;d.masterGain=1;d.bpm=120;
        auto &pattern=d.patterns[0];pattern.notes={{newId(),Beat{},Beat(1),{PitchBinding::AbsoluteHz,440},1,channel.id}};
        pattern.notes[0].midiChannel=2;
        pattern.midiControls={{newId(),Beat{},channel.id,2,64,127,false},{newId(),Beat(3),channel.id,2,64,0,false}};
        pattern.masterExpression={{newId(),Beat{},channel.id,2,0,false},{newId(),Beat(3,2),channel.id,2,1,false}};
        d.clips[0].length=Beat(4);
        AudioEngine engine;engine.prepare(d,root,48000,true);
        render(engine,30000);const auto before=render(engine,4096);render(engine,4000);const auto after=render(engine,4096);
        check(energy(before)>1 && std::abs(energy(after)/energy(before)-2.25)<.04,"Scheduled sampler pressure did not reach a pedal-held voice");
        engine.stopProcessing();engine.seek(38096);equal(render(engine,4096),after,1e-6);
        engine.stopProcessing();
        for(bool tempoOverdub:{false,true}){
            auto after=d;after.loopRange=true;after.loopStart=Beat{};after.loopEnd=Beat(4);
            after.channels[0].sampler.tempoSync=tempoOverdub;
            after.channels[0].sampler.sourceBpm=100;
            auto before=after;
            after.patterns[0].id=newId();after.clips[0].id=newId();after.clips[0].patternId=after.patterns[0].id;
            before.patterns[0].notes.clear();before.patterns[0].midiControls.clear();before.patterns[0].masterExpression.clear();
            after.patterns.push_back(before.patterns[0]);after.clips.push_back(before.clips[0]);
            after.patterns[0].masterExpression.push_back({newId(),Beat(2),channel.id,2,100./127,true});
            auto liveEngine=std::make_unique<AudioEngine>(),referenceEngine=std::make_unique<AudioEngine>();
            liveEngine->setLoop(true);liveEngine->prepare(before,root,48000,true);liveEngine->setMidiLoopRecording(true);
            check(liveEngine->queuePlaybackUpdate(before,after,true),"Sampler expression overdub did not queue");
            referenceEngine->prepare(after,root,48000,true);
            render(*liveEngine,96000);
            const auto adopted=render(*liveEngine,66000);
            check(!liveEngine->hasUnappliedPlaybackUpdate() && energy(adopted)>1,"Sampler expression overdub was not adopted");
            const auto referencePcm=render(*referenceEngine,66000);
            if(tempoOverdub){
                const auto &sampler=dynamic_cast<const SamplerInstrument &>(*liveEngine->instrument(0));
                check(sampler.preparedTempoStarts()==1 && sampler.tempoPreparationMisses()==0,
                      "Tempo overdub started its first voice without a prepared processor");
                const auto mismatch=std::mismatch(adopted.begin(),adopted.end(),referencePcm.begin(),[](float a,float b){return std::abs(a-b)<=1e-6;});
                if(mismatch.first!=adopted.end())std::cerr<<"Tempo overdub first difference sample "<<(mismatch.first-adopted.begin())<<" "<<*mismatch.first<<" vs "<<*mismatch.second<<std::endl;
            }
            equal(adopted,referencePcm,1e-6);
            liveEngine->stopProcessing();referenceEngine->stopProcessing();
        }
        d.loopRange=true;d.loopStart=Beat(7,4);d.loopEnd=Beat(11,4);
        for(bool tempo:{false,true}){
            channel.sampler.tempoSync=tempo;channel.sampler.sourceBpm=120;
            auto looping=std::make_unique<AudioEngine>();
            looping->setLoop(true);looping->prepare(d,root,48000,true);looping->seek(42000);
            const auto first=render(*looping,24000),second=render(*looping,24000);
            check(energy(first)>1,"Sampler loop did not restore the pedal-held voice");
            equal(first,second,1e-6);
            const auto level=energy(first,4096,4096);
            check(std::abs(level/energy(before)-2.25)<.04,"Sampler loop lost its chased master pressure");
            looping->stopProcessing();
        }
    }
    for(int quality:{0,1})for(auto mode:{SampleLoadMode::Memory,SampleLoadMode::Streaming}){
        auto config=settings;config.resamplingQuality=quality;
        auto make=[&]{return std::make_unique<SamplerInstrument>(file,48000,config,false,mode);};
        {auto dry=make(),wet=make();check(dry->noteOn(1,431,.8) && wet->noteOnWithMidi(1,431,.8,a),"Sampler note rejected");
            cc(*wet,a,7,50);cc(*wet,a,11,64);cc(*wet,a,10,0);auto plain=audio(*dry),changed=audio(*wet);const double gain=.25*std::pow(64./127,2);
            for(std::size_t i=0;i<plain.size()/2;++i){check(std::abs(changed[2*i]-plain[2*i]*gain)<1e-7 && changed[2*i+1]==0,"CC gain/pan mapping incorrect");}
            const auto snapshot=wet->midiControlState(a);auto restored=make();check(restored->restoreMidiControlState(a,snapshot),"Sampler state restore failed");
            check(restored->seekNoteWithMidi(1,431,.8,{4096./48000,431*4096./48000},a),"Sampler seek with source address failed");
            auto continuous=audio(*wet),chased=audio(*restored);
            if(!quality)equal(continuous,chased);
            else{
                // libsamplerate resets its filter history at a seek. Verify all
                // samples against the same unmodulated seek, then compare the
                // settled result with uninterrupted playback at a stricter bound.
                auto plainSeek=make();check(plainSeek->seekNoteWithHistory(1,431,.8,{4096./48000,431*4096./48000}),"Unmodulated seek baseline failed");
                auto expected=audio(*plainSeek);for(std::size_t i=0;i<expected.size()/2;++i){expected[2*i]=float(expected[2*i]*gain);expected[2*i+1]=0;}
                equal(expected,chased);
                std::fill_n(continuous.begin(),512,0.f);std::fill_n(chased.begin(),512,0.f);equal(continuous,chased);
            }
            for(unsigned index=0;index<snapshot.size();++index){auto bad=snapshot;bad[index]=255;check(!restored->restoreMidiControlState(a,bad) && restored->midiControlState(a)==snapshot,"Malformed sampler snapshot changed state");check(restored->takeProcessingError(),"Invalid snapshot not reported");}
            check(!restored->controlChange(a,1,127) && restored->midiControlState(a)==snapshot,"Unsupported controller changed sampler state");restored->takeProcessingError();
            check(!restored->controlChange(a,7,128) && !restored->beginMidiControls({0,16}),"Invalid sampler controller accepted");restored->takeProcessingError();
        }
        {auto mixed=make(),reference=make();cc(*mixed,a,7,0);cc(*mixed,other,10,127);cc(*reference,other,10,127);
            check(mixed->noteOnWithMidi(1,431,.8,a) && mixed->noteOnWithMidi(2,445,.8,other) && reference->noteOnWithMidi(2,445,.8,other),"Independent source notes rejected");equal(audio(*mixed),audio(*reference));
            cc(*mixed,other,120,0);check(energy(audio(*mixed))==0,"CC120 did not bypass hold or targeted the wrong source");
        }
        {auto s=make();check(s->noteOnWithMidi(1,431,.8,a),"Pedal note rejected");cc(*s,a,66,127);check(s->noteOnWithMidi(2,445,.8,a),"Post-sostenuto note rejected");
            s->noteOff(1);s->noteOff(2);check(!s->isNoteHeld(1) && !s->isNoteHeld(2) && energy(audio(*s))>.01,"Sostenuto did not hold released key");
            cc(*s,a,66,127);check(energy(audio(*s))>.01,"Repeated sostenuto press lost capture");cc(*s,a,64,127);cc(*s,a,66,0);check(energy(audio(*s))>.01,"Lifting one pedal cut the other pedal's hold");
            cc(*s,a,64,0);check(energy(audio(*s))==0,"Both pedals up left stuck voice");
            cc(*s,a,66,127);check(s->noteOnWithMidi(3,431,.8,a),"Post-pedal note rejected");s->noteOff(3);check(energy(audio(*s))==0,"Sostenuto captured a note played after pedal press");
            cc(*s,a,7,50);cc(*s,a,10,0);cc(*s,a,11,0);cc(*s,a,64,127);check(s->noteOnWithMidi(4,431,.8,a),"Reset test note rejected");cc(*s,a,123,0);
            cc(*s,a,11,127);check(energy(audio(*s))>.01,"CC123 bypassed sustain");cc(*s,a,121,0);check(energy(audio(*s))==0,"CC121 did not release pedal-held note");
            const auto state=s->midiControlState(a);check(state[4]==50 && state[5]==127 && state[6]==0 && state[7]==0 && state[8]==0,"Reset changed volume/pan or failed to reset expression/pedals");
        }
        {auto s=make();cc(*s,a,7,0);check(s->noteOnWithMidi(1,431,.8,a) && s->noteOnWithMidi(2,445,.8,b),"Overlapping context notes rejected");check(energy(audio(*s))>.01,"Second Clip inherited muted context");
            cc(*s,b,120,0);check(energy(audio(*s))==0,"Clip controller leaked across instances");s->endMidiControls(a);s->endMidiControls(b);
            check(s->noteOnWithMidi(3,431,.8,a) && s->noteOnWithMidi(4,445,.8,live),"Clear context notes rejected");s->clearMidiControls(true);
            check(!s->isNoteHeld(3) && s->isNoteHeld(4) && energy(audio(*s))>.01,"Playback clear killed live source");s->clearMidiControls();check(energy(audio(*s))==0,"Full clear left notes sounding");
        }
        {auto s=make(),reference=make();for(unsigned c=0;c<16;++c){const MidiControlAddress address{1,c};cc(*s,address,7,c==15?100:0);check(s->noteOnWithMidi(c+1,431+c*.1,.5,address),"Sixteen-source sampler note rejected");}
            check(reference->noteOnWithMidi(16,432.5,.5,{1,15}),"Sixteen-source reference rejected");equal(audio(*s),audio(*reference));
            for(unsigned i=16;i<128;++i)check(s->noteOnWithMidi(i+1,440,.5,b),"Sampler rejected 128 logical voices");
            check(s->logicalVoices()==128 && s->stolen()==0 && !s->noteOnWithMidi(128,440,.5,b),"Sampler logical voice accounting or duplicate ID invalid");
            check(s->noteOnWithMidi(1000,445,.5,b) && s->stolen()==1 && s->logicalVoices()==128,"Sampler deterministic voice stealing failed");s->clearMidiControls();check(energy(audio(*s))==0,"Full sampler controller clear left voice audio");
        }
        {auto s=make();for(unsigned i=0;i<128;++i)check(s->beginMidiControls({i+1,i%16}),"Controller pool below capacity rejected");
            const auto fullSnapshot=s->midiControlState({1,0});
            check(!s->beginMidiControls({9999,0}) && !s->restoreMidiControlState({9999,0},fullSnapshot) && s->midiControlState({1,0})==fullSnapshot,"Sampler controller overflow changed existing state");s->takeProcessingError();s->endMidiControls({1,0});check(s->beginMidiControls({9999,0}),"Controller slot not reclaimed");
        }
        std::cout<<"PASS sampler CC direct quality="<<quality<<" streaming="<<(mode==SampleLoadMode::Streaming)<<"\n";
    }
    {auto config=settings;config.release=.05;SamplerInstrument s(file,48000,config);cc(s,a,10,0);check(s.noteOnWithMidi(1,431,.8,a),"Tail note rejected");audio(s,128);s.endMidiControls(a);cc(s,b,7,0);cc(s,b,10,127);check(s.noteOnWithMidi(2,445,.8,b),"Recycled controller note rejected");auto tail=audio(s,512);check(energy(tail,0,-1,0)>.01 && energy(tail,0,-1,1)==0,"Recycled controller slot modified old release tail");}
    auto base=demoDocument();base.masterGain=.4;base.patterns[0].notes.clear();base.clips[0].length=Beat(4);auto &channel=base.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(file);channel.sampler=settings;
    Note note{newId(),Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,431},.8,channel.id};note.midiChannel=2;base.patterns[0].notes.push_back(note);
    auto add=[](Document &d,double at,unsigned cc,unsigned value){d.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(at),d.channels[0].id,2,cc,value,false});};
    {auto d=base;add(d,1,11,0);auto engineStorage=std::make_unique<AudioEngine>();auto &engine=*engineStorage;engine.prepare(d,root,48000,true);const auto out=render(engine,96000);check(energy(out,4000,12000)>.01 && energy(out,40000,12000)==0,"Scheduled expression not sample-positioned");
        auto noControlsStorage=std::make_unique<AudioEngine>();auto &noControls=*noControlsStorage;noControls.prepare(base,root,48000,true);const auto reference=render(noControls,96000);
        const auto switchFrame=24000+engine.latencyFrames();
        for(std::size_t frame=0;frame<out.size()/2;++frame)for(unsigned side=0;side<2;++side){const double expected=frame<switchFrame?reference[frame*2+side]:0;check(std::abs(double(out[frame*2+side])-expected)<=1e-7,"Sampler CC changed at the wrong sample frame");}
        std::cout<<"CC switch frame "<<switchFrame<<" verified against the unmodulated engine\n";
        const auto project=root/"sampler-cc.cwv";saveProject(d,project);check(loadProject(project)==d,"Sampler CC project roundtrip failed");auto restoredStorage=std::make_unique<AudioEngine>();auto &restored=*restoredStorage;restored.prepare(loadProject(project),root,48000,true);equal(out,render(restored,96000));
        const auto wav=root/"sampler-cc.wav";std::error_code ignored;std::filesystem::remove(wav,ignored);exportWav(d,root,wav,48000,nullptr,0,WavEncoding::Float32);const auto exported=SampleAsset::load(wav);
        double error=0;const auto delay=engine.latencyFrames()*2;for(std::size_t i=0;i+delay<out.size();++i)error=std::max(error,std::abs(double(out[i+delay])-exported.stereo[i]));check(error<=1e-6,"Sampler CC WAV differs from real-time engine");std::cout<<"WAV/engine maximum error "<<error<<'\n';
    }
    {auto d=base;d.clips[0].sourceOffset=Beat(1);d.clips[0].length=Beat(1);d.clips[0].repeat=true;d.clips[0].loopLength=Beat(1,2);add(d,0,11,0);add(d,.5,11,127);add(d,1.25,11,0);auto engineStorage=std::make_unique<AudioEngine>();auto &engine=*engineStorage;engine.prepare(d,root,48000,true);const auto out=render(engine,24000);check(energy(out,1000,3000)>.01 && energy(out,8000,3000)==0 && energy(out,14000,3000)>.01 && energy(out,20000,3000)==0,"Crop/repeat prefix not restored for sampler");}
    for(unsigned pedal:{64u,66u}){auto d=base;d.patterns[0].notes[0].duration=Beat(1,4);add(d,pedal==66?.125:0,pedal,127);add(d,3,pedal,0);auto engineStorage=std::make_unique<AudioEngine>();auto &engine=*engineStorage;engine.prepare(d,root,48000,true);engine.seek(24000);check(energy(render(engine,24000),3000,12000)>.01,"Seek lost pedal-held sampler note");engine.seek(80000);check(energy(render(engine,16000),3000,12000)==0,"Seek revived a released sampler note");
        d.loopRange=true;d.loopStart=Beat(1);d.loopEnd=Beat(2);d.channels[0].sampler.release=.02;auto loopStorage=std::make_unique<AudioEngine>();auto &loop=*loopStorage;loop.prepare(d,root,48000,true);loop.setLoop(true);loop.seek(24000);const auto out=render(loop,72000);for(int at:{3000,27000,51000})check(energy(out,at,12000)>.01,"Loop lost sampler pedal snapshot");
        d.loopRange=false;d.clips[0].sourceOffset=Beat(1);d.clips[0].length=Beat(3);auto croppedStorage=std::make_unique<AudioEngine>();auto &cropped=*croppedStorage;cropped.prepare(d,root,48000,true);const auto trimmed=render(cropped,72000);check(energy(trimmed,6000,12000)>.01 && energy(trimmed,60000,6000)==0,"Cropped pedal-held sampler note not reconstructed");
    }
    for(int quality:{0,1})for(bool reverse:{false,true}){
        auto d=base;d.channels[0].sampler.loop=false;d.channels[0].sampler.reverse=reverse;d.channels[0].sampler.resamplingQuality=quality;
        d.patterns[0].notes[0].duration=Beat(1,4);add(d,0,64,127);add(d,4,64,0);d.clips[0].sourceOffset=Beat(3);d.clips[0].length=Beat(1);
        auto expiredStorage=std::make_unique<AudioEngine>();auto &expired=*expiredStorage;expired.prepare(d,root,48000,true);check(energy(render(expired,24000))==0,"Expired one-shot revived or failed during pedal chase");
        d.clips[0].sourceOffset=Beat(1);d.clips[0].length=Beat(3);auto partialStorage=std::make_unique<AudioEngine>();auto &partial=*partialStorage;partial.prepare(d,root,48000,true);const auto out=render(partial,72000);
        check(energy(out,3000,12000)>.01 && energy(out,40000,12000)==0,"Pedal forced a one-shot to loop beyond its sample boundary");
    }
    {auto d=base;auto second=d.patterns[0];second.id=newId();second.notes[0].id=newId();second.notes[0].pitch.value=445;second.midiControls.push_back({newId(),Beat(0),channel.id,2,7,100,false});add(d,0,7,0);d.patterns.push_back(second);auto clip=d.clips[0];clip.id=newId();clip.patternId=second.id;d.clips.push_back(clip);auto reference=d;reference.clips.erase(reference.clips.begin());auto actualStorage=std::make_unique<AudioEngine>();auto &actual=*actualStorage;auto wantedStorage=std::make_unique<AudioEngine>();auto &wanted=*wantedStorage;actual.prepare(d,root,48000,true);wanted.prepare(reference,root,48000,true);equal(render(actual,48000),render(wanted,48000));}
    std::cout<<"PASS sampler CC: gain/balance, 16 source channels/Clip identities, dual holds, reset/modes, snapshots, slot tails, capacity, memory/stream/sinc, crop/repeat, seek/loop, save and WAV\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
