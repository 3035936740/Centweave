// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioInputBridge.h"
#include "plugins/RemoteInstrument.h"
inline void recordingPostrollTests(const std::filesystem::path &out,const std::filesystem::path &sf2,const std::filesystem::path &plugin){
    test("Manual post-roll keeps exactly the extra raw stereo frames across callback sizes",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,48000,2);
        const auto path=out/("postroll-manual-"+newId()+".wav");AudioRecorder recorder(path,48000,2,10000,16384);
        bridge.attachRecorder(&recorder,{0,10000},{9815,185});
        unsigned cursor=0;auto feed=[&](unsigned count){std::vector<float> in(count*2),audio(count*2);for(unsigned i=0;i<count;++i){in[i*2]=float(cursor+i)/16384;in[i*2+1]=-in[i*2];}bridge.process(in.data(),audio.data(),count);cursor+=count;};
        feed(1000);check(bridge.requestPostroll(),"Post-roll request refused");feed(17);
        check(recorder.accepting() && bridge.recordingPhase()==RecordingPhase::Postroll && bridge.recordingWindow().last==1185,"Post-roll cut not acknowledged");
        check(bridge.requestPostroll(),"Repeated stop should be harmless");feed(111);feed(256);feed(64);
        check(recorder.frames()==1185 && !recorder.accepting() && bridge.recordingPhase()==RecordingPhase::Complete,"Post-roll extended twice or wrote excess frames");
        recorder.finish();const auto wav=SampleAsset::load(path);for(unsigned i=0;i<1185;++i){near(wav.stereo[i*2],float(i)/16384,0,"Post-roll left sample");near(wav.stereo[i*2+1],-float(i)/16384,0,"Post-roll right sample");}
    });
    test("Automatic maximum-duration post-roll cuts accompaniment inside one callback and preserves monitoring",[&]{
        auto d=demoDocument();for(auto &p:d.patterns)p.notes.clear();d.channels[0].kind="sampler";d.channels[0].asset.clear();d.masterGain=1;
        auto engine=std::make_unique<AudioEngine>();engine->prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine->setInputMonitor(true,0,0);
        AudioInputBridge bridge(*engine,48000,1);const auto path=out/("postroll-auto-"+newId()+".wav");AudioRecorder recorder(path,48000,1,1185,4096);bridge.attachRecorder(&recorder,{0,1185},{1000,185});
        std::vector<float> input(1513),output(3026);for(unsigned i=0;i<input.size();++i)input[i]=float(i)/8192;bridge.process(input.data(),output.data(),1513);
        check(engine->position()==1000 && recorder.frames()==1185 && !recorder.accepting(),"Automatic post-roll boundary or visible cursor wrong");
        for(unsigned i=0;i<input.size();++i)near(output[2*i],input[i],1e-7,"Post-roll split repeated/skipped monitoring input");
        recorder.finish();check(SampleAsset::load(path).frames()==1185,"Automatic post-roll WAV length wrong");
    });
    test("Post-roll preserves pending limiter samples, suppresses future notes and captures delayed final sample",[&]{
        const auto source=out/("postroll-source-"+newId()+".wav");SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(source.string().c_str(),SFM_WRITE,&info);check(file!=nullptr,"Post-roll source create");std::vector<float> pcm(4096,.1f);pcm[999]=.7f;check(sf_writef_float(file,pcm.data(),pcm.size())==sf_count_t(pcm.size()),"Post-roll source write");sf_close(file);
        auto d=demoDocument();d.masterGain=1./Note::velocityPlaybackGain; // Keep the impulse below the limiter threshold.
        d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(std::filesystem::absolute(source));d.channels[0].sampler.attack=0;d.channels[0].sampler.release=0;d.channels[0].sampler.rootHz=440;
        d.patterns[0].notes={{"held",Beat(0),Beat::fromDouble(2000./24000),Pitch{PitchBinding::AbsoluteHz,440},1},{"future",Beat::fromDouble(1050./24000),Beat(1),Pitch{PitchBinding::AbsoluteHz,440},1}};
        d.mixer[0].limiterEnabled=true;d.mixer[0].limiterLookaheadMs=1;
        auto referenceDoc=d;referenceDoc.patterns[0].notes.resize(1);referenceDoc.patterns[0].notes[0].duration=Beat::fromDouble(1000./24000);
        auto reference=std::make_unique<AudioEngine>();reference->prepare(referenceDoc,std::filesystem::path(CW_SOURCE_DIR),48000);std::vector<float> expected(2800);reference->process(expected.data(),1400);
        auto engine=std::make_unique<AudioEngine>();engine->prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);check(engine->latencyFrames()==48,"Limiter post-roll fixture latency");
        AudioInputBridge bridge(*engine,48000,1);const auto path=out/("postroll-loopback-"+newId()+".wav");AudioRecorder recorder(path,48000,1,1185,4096);bridge.attachRecorder(&recorder,{0,1185},{1000,185});
        std::vector<float> input(1400),actual(2800);for(unsigned i=137;i<input.size();++i)input[i]=expected[(i-137)*2];
        bridge.process(input.data(),actual.data(),1000);
        check(engine->previewNote(777,0,440,1,true),"Post-roll preview queue fixture");bridge.process(input.data()+1000,actual.data()+2000,400);
        for(unsigned i=0;i<actual.size();++i)near(actual[i],expected[i],1e-6,"Post-roll reset latency or emitted a future note");
        check(engine->position()==1000 && !engine->instrument(0)->logicalVoices(),"Post-roll restarted notes or moved visible cut");
        recorder.finish();const auto raw=SampleAsset::load(path);check(raw.frames()==1185,"Delayed tail length");near(raw.stereo[1184*2],.7,1e-6,"Final musical sample lost to latency");
        check(engine->midiEventFrameAt(std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()))<0,"Post-roll published a recording clock");
        engine->reset();engine->process(actual.data(),64);check(engine->position()==64 && engine->instrument(0)->logicalVoices()==1,"Post-roll state leaked into next playback");
    });
    test("Post-roll releases native, CLAP, isolated CLAP and available VST3 voices without resetting audio history",[&]{
        SamplerSettings settings;settings.attack=0;settings.release=.05;
        const auto sample=out/("postroll-release-"+newId()+".wav");SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_open(sample.string().c_str(),SFM_WRITE,&info);check(file!=nullptr,"Release source create");std::array<float,4096> source{};source.fill(.125f);sf_writef_float(file,source.data(),source.size());sf_close(file);
        std::vector<std::function<std::unique_ptr<IInstrument>()>> factories;
        factories.push_back([&]{return std::make_unique<SamplerInstrument>(sample,48000,settings);});
        factories.push_back([&]{return std::make_unique<RasterInstrument>(48000,0,settings);});
        factories.push_back([&]{return std::make_unique<Sf2Instrument>(sf2,48000);});
        factories.push_back([&]{return makePlugin(plugin,48000,0,{});});
        factories.push_back([&]{auto i=makeRemotePlugin(std::filesystem::path(CW_APP_PATH),plugin,48000,0);i->setOfflineRender(true);return i;});
        const std::filesystem::path vst=L"D:/Tools/Lovely Composer 2.0.0/app/lovely-vst/dist/RasterTone.vst3";
        if(std::filesystem::exists(vst))factories.push_back([&]{return makeVst3(vst,48000,0);});
        for(std::size_t kind=0;kind<factories.size();++kind){const auto &factory=factories[kind];auto all=factory(),manual=factory();std::array<float,512> a{},b{};for(auto *i:{all.get(),manual.get()}){check(i->noteOn(1,431,.5) && i->noteOn(2,440,.5),"Release voices rejected");i->render(a.data(),256);}
            all->releaseAllNotes(0);check(all->logicalVoices()==2,"Selective release killed IDs above the bound");
            all->releaseAllNotes(1);manual->noteOff(1);check(all->logicalVoices()==1,"Selective release lost the other held voice");
            for(unsigned block=0;block<8;++block){all->render(a.data(),256);manual->render(b.data(),256);for(unsigned i=0;i<a.size();++i)near(a[i],b[i],1e-6,"Selective release reset unrelated voice or audio history");}
            all->releaseAllNotes();manual->noteOff(2);
            check(!all->logicalVoices(),"Release kept held voices");for(unsigned block=0;block<8;++block){all->render(a.data(),256);manual->render(b.data(),256);for(unsigned i=0;i<a.size();++i)near(a[i],b[i],1e-6,"Release all differs from individual Note Off");}check(!all->takeProcessingError(),"Release generated plugin error");std::cout<<"  release-path "<<kind<<" audio matches individual Note Off\n";}
    });
    test("Post-roll validates reserved frames, supports null input and leaves zero-compensation capture unchanged",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,48000,1);const auto path=out/("postroll-limits-"+newId()+".wav");AudioRecorder recorder(path,48000,1,100,1024);
        rejects([&]{bridge.attachRecorder(&recorder,{0,101},{90,11});});rejects([&]{bridge.attachRecorder(&recorder,{1,100},{90,10});});rejects([&]{bridge.attachRecorder(&recorder,{0,100},{0,100});});rejects([&]{bridge.attachRecorder(&recorder,{0,100},{90,11});});
        bridge.attachRecorder(&recorder,{0,100},{90,10});std::array<float,220> output{};bridge.process(nullptr,output.data(),110);check(recorder.frames()==100 && !recorder.accepting() && bridge.missingFrames()==110,"Null tail did not end exactly");recorder.finish();
        bridge.attachRecorder(nullptr);check(!bridge.requestPostroll(),"Detached bridge still accepts tail request");
        const auto direct=out/("postroll-zero-"+newId()+".wav");AudioRecorder unchanged(direct,48000,1,100,1024);bridge.attachRecorder(&unchanged);check(!bridge.requestPostroll(),"Zero compensation invented tail");bridge.process(nullptr,output.data(),110);check(unchanged.frames()==100 && !unchanged.accepting(),"Zero-compensation maximum changed");unchanged.finish();
    });
}
