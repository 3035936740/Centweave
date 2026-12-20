// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PatternSourceSlot.h"
#include "plugins/PluginLocalContext.h"
#include "plugins/PluginStopPolicy.h"
#include <cstdlib>

static void pluginDirectPlaybackTests() {
    if(const auto *path=std::getenv("CW_TEST_PIANOTEQ9");path && *path)
        test("Pianoteq 9 keeps two extra bends under one continuous pedal", [=]{
            auto piano=makePlugin(path,pitchTest::sampleRate,0,{});
            check(piano->supportsPedalPitchReserve(),"Piano does not advertise its pedal reserve");
            const auto before=piano->parameters();
            piano->preparePedalPitchReserve();
            piano->preparePedalPitchReserve(); // may be retained across preparations
            const auto after=piano->parameters();
            check(before.size()==after.size(),"Primary parameter set changed");
            for(std::size_t i=0;i<before.size();++i)
                check(before[i].id==after[i].id && before[i].value==after[i].value,
                      "Preparing the spare edited the primary piano");
            piano->setOfflineRender(true);
            piano->setTransport(120.,0.,4,4,true,false,0.,0.);
            std::int64_t frame=0;
            SampleAsset audio;
            audio.sampleRate=pitchTest::sampleRate;
            auto render=[&](int blocks,bool capture=false){
                std::array<float,512> block{};
                while(blocks--){
                    piano->setEventProjectFrame(frame);
                    piano->render(block.data(),256);
                    check(!piano->takeProcessingError() && !piano->takeRestartRequest(),"Piano processing failed");
                    if(capture)audio.stereo.insert(audio.stereo.end(),block.begin(),block.end());
                    frame+=256;
                }
            };
            auto attack=[&](unsigned id,double hz,double velocity){
                check(piano->noteOnFixedPitch(id,hz,velocity,{UINT64_MAX,0}),"Rejected piano key");
            };
            render(32);
            check(piano->sendMidiCC({0,64,95}),"Rejected sustain depth");
            render(32);
            // Very quiet, distinct negative bends occupy all sixteen
            // wheels. Any fallback would flatten the two positive probes.
            for(unsigned k=0;k<16;++k)
                attack(k+1,standardHz(36+k)*std::exp2((double(k)-35)/1200),.001);
            render(2);
            for(unsigned key=1;key<=16;++key)piano->noteOff(key);
            render(2);
            std::array<pitchTest::Reading,2> probes{{
                {"first",standardHz(60)*std::exp2(23./1200)},
                {"second",standardHz(66)*std::exp2(35./1200)}}};
            for(unsigned i=0;i<2;++i)attack(i+17,probes[i].targetHz,.72);
            render(16);
            piano->noteOff(17);piano->noteOff(18);
            check(piano->logicalVoices()==18,"Damper did not retain both extra notes");
            constexpr auto layout=pitchTest::probeLayout(pitchTest::ProbeWindow::Sustain);
            render((layout.fft+2*layout.hop)/256,true);
            check(piano->sendMidiCC({0,64,0}),"Rejected pedal up");
            render(4);
            check(!piano->logicalVoices(),"Pedal up stranded a key on the reserve");
            piano->stopProcessing();
            pitchTest::measure(audio,probes,{true,true,false});
            for(const auto &probe:probes){
                check(probe.status==pitchTest::Reading::Status::Measured,"Unstable extra piano voice");
                std::cout<<"Pianoteq 9 "<<probe.label<<" extra wheel "<<probe.cents()<<" cents\n";
                check(std::abs(probe.cents())<5.,"Extra note did not receive its independent positive bend");
            }
        });
    test("Stopped plugin output waits for a fresh attack", []{
        PluginTransportSound sound;
        check(!sound.stopIfPlaying() && !sound.stopped(),"Fresh plugin was muted");
        sound.play();
        check(sound.stopIfPlaying() && sound.stopped(),"Stopped release reached the mix");
        check(!sound.stopIfPlaying() && sound.stopped(),"Repeated stop reopened the gate");
        sound.play();
        check(!sound.stopped(),"Editor input or new note was muted");
        sound.reset();
        check(!sound.stopIfPlaying(),"New receiver inherited old playback");
    });
#ifdef CW_WIN64_PLUGIN_CONTEXT
    test("Plugin local calls preserve the thread and separate runtime state", []{
        PluginLocalContext first,second;
        first.prime();
        second.prime();
        // Start a disposable callback thread so the test never seeds the
        // main test runner's CRT. Interleave processors as the mixer would.
        std::exception_ptr failure;
        std::thread callback([&]{
            const auto id=GetCurrentThreadId();
            const auto initial=_mm_getcsr();
            std::srand(735);
            const int expected=std::rand();
            std::srand(735);
            PluginLocalContext::deviceStarted();
            try {
                check(IsThreadAFiber(),"Missing device caller");
                auto *caller=GetCurrentFiber();
                for(int i=0;i<16;++i){
                    int a=0,b=0;
                    first.run([&]{
                        check(GetCurrentThreadId()==id && GetCurrentFiber()!=caller,"Plugin changed owner");
                        check(_mm_getcsr()==initial,"Plugin lost the host floating point flags");
                        _mm_setcsr(initial^0x8000u);
                        a=std::rand();
                    });
                    check(_mm_getcsr()==initial,"Plugin modified the caller's floating point flags");
                    second.run([&]{b=std::rand();});
                    check(a==b,"Plugin consumed another instance's random sequence");
                }
                check(expected==std::rand(),"Plugin changed the caller's random sequence");
                rejects([&]{first.run([]{throw std::runtime_error("test");});});
                bool resumed=false;
                first.run([&]{resumed=true;});
                check(resumed && GetCurrentFiber()==caller,"Exception lost the caller");
            } catch(...) {failure=std::current_exception();}
            PluginLocalContext::deviceStopped();
            if(IsThreadAFiber() && !failure)
                failure=std::make_exception_ptr(std::runtime_error("Device retained a caller fiber"));
        });
        callback.join();
        if(failure)std::rethrow_exception(failure);
    });
    test("Plugin audio leaves an existing fiber scheduler intact", []{
        PluginLocalContext context;
        context.prime();
        const bool convert=!IsThreadAFiber();
        if(convert)check(ConvertThreadToFiber(nullptr)!=nullptr,"Test caller conversion failed");
        void *owner=GetCurrentFiber();
        PluginLocalContext::deviceStarted();
        bool ran=false;
        context.run([&]{ran=GetCurrentFiber()!=owner;});
        PluginLocalContext::deviceStopped();
        const bool retained=IsThreadAFiber() && GetCurrentFiber()==owner;
        if(convert && retained)ConvertFiberToThread();
        check(ran && retained,"Device detached another scheduler's caller");
    });
    // Only register tests for the local binaries supplied by the caller.
    // Neither instrument is redistributed with the test suite.
    for(const bool piano:{true,false}){
        const auto *path=std::getenv(piano?"CW_TEST_PIANOTEQ6":"CW_TEST_FAMISYNTH");
        if(!path || !*path)continue;
        test(piano?"Pianoteq 6 held microtones survive offline state restore":
                   "FAMISYNTH-II held microtones survive offline state restore", [=]{
            auto live=makePlugin(path,pitchTest::sampleRate,0,{});
            const auto state=capturePluginState(*live);
            auto restored=makePlugin(path,pitchTest::sampleRate,0,state);
            restored->setOfflineRender(true);
            // Check sustained notes independently of release noise. The full
            // export parity fixture still compares the uninterrupted tail.
            const double root=standardHz(60);
            std::vector<std::vector<double>> targets;
            for(double key:{63.,63.5,64.})targets.push_back({standardHz(key)});
            for(const auto &chord:pitchTest::justRatios){
                auto &notes=targets.emplace_back();
                for(double ratio:chord)notes.push_back(root*ratio);
            }
            auto capture=[&](IInstrument &receiver){
                pitchTest::Renderer renderer(receiver);
                std::vector<SampleAsset> samples;
                for(const auto &notes:targets){
                    samples.push_back(renderer.capture(notes,0,false,{},true));
                    for(std::size_t i=0;i<notes.size();++i)
                        check(renderer.accepted[i],"Pitch test note rejected");
                }
                return samples;
            };
            const auto reference=capture(*live);
            const auto offline=capture(*restored);
            for(std::size_t i=0;i<targets.size();++i){
                check(reference[i].stereo==offline[i].stereo,"Offline state changed the sustained waveform");
                std::vector<pitchTest::Reading> notes;
                for(double hz:targets[i])notes.push_back({"",hz});
                pitchTest::measure(reference[i],notes,{true,true,true});
                for(const auto &note:notes)
                    check(note.status==pitchTest::Reading::Status::Measured && std::abs(note.cents())<5.,
                          "A sustained voice lost its microtonal pitch");
            }
        });
        test(piano?"Pianoteq 6 direct attacks and stopped releases":
                   "FAMISYNTH-II direct attacks and stopped releases", [=]{
            auto a=makePlugin(path,48000,0,{});
            auto b=makePlugin(path,48000,0,{});
            check((piano?vst2StoppedRelease(*a):vst3StoppedRelease(*a))==StoppedRelease::Discard,
                  "Unexpected direct test plugin");
            check(needsDirectVst3Prefill(*a)==!piano,"Incorrect cold start policy");
            check(canShareDirectVst3Transport(*a)==!piano,"Incorrect direct PAT handoff policy");
            std::array<float,512> left{},right{},bus{};
            auto render=[&](IInstrument &instrument,auto &out){
                instrument.render(out.data(),256);
                check(!instrument.takeProcessingError(),"Direct instrument process failed");
                check(instrument.copyOutputBus(0,bus.data(),256) && bus==out,"Dedicated bus differs from stereo");
            };
            for(auto *instrument:{a.get(),b.get()}){
                instrument->silence();
                check(instrument->noteOn(1,444.4,.75),"First microtonal attack failed");
            }
            double x=0,y=0,error=0;
            for(int block=0;block<64;++block){
                render(*a,left);
                render(*b,right);
                for(std::size_t i=0;i<left.size();++i){
                    x+=double(left[i])*left[i];
                    y+=double(right[i])*right[i];
                    const double diff=left[i]-right[i];
                    error+=diff*diff;
                }
            }
            check(x>1e-6 && y>1e-6 && std::abs(10*std::log10(y/x))<.005,"Second plugin output level drifted");
            check(piano ? error/x<1e-4 : error==0,"Second plugin attack diverged");
            check(!needsDirectVst3Prefill(*a) && !needsDirectVst3Prefill(*b),"Warm DSP still requests prefill");
            a->noteOff(1);
            render(*a,left);
            check(std::ranges::any_of(left,[](float s){return s!=0;}),"Natural release truncated");
            a->silence();
            discardStoppedVst2Audio(*a);
            discardStoppedVst3Audio(*a);
            render(*a,left);
            check(std::ranges::all_of(left,[](float s){return s==0;}),"Previous take leaked into silence");
            check(a->noteOn(2,441.5,.8),"Restart failed to accept a tuned note");
            render(*a,left);
            check(std::ranges::any_of(left,[](float s){return s!=0;}),"First new note stayed muted");
        });
    }
    if(const auto *path=std::getenv("CW_TEST_FAMISYNTH");path && *path)
        test("FAMISYNTH-II prefill belongs only to a cold direct transport", [=]{
            auto document=demoDocument();
            auto &channel=document.channels.front();
            channel.kind="vst3";
            channel.asset=path;
            channel.preset=0;
            document.patterns.front().notes.front().pitch=Pitch{PitchBinding::AbsoluteHz,320.2437,std::nullopt};
            auto engine=std::make_unique<AudioEngine>();
            const auto base=std::filesystem::path(path).parent_path();
            engine->prepare(document,base,96000,false,{},128);
            engine->seek(0);
            check(engine->needsPlaybackPrefill() && engine->position()==0,"Cold playback was skipped or consumed");
            std::array<float,256> block{};
            engine->process(block.data(),128);
            check(engine->position()==128 && !engine->needsPlaybackPrefill(),"Opening buffer was not consumed exactly once");
            engine->stopProcessing();
            engine->seek(0);
            check(!engine->needsPlaybackPrefill(),"Seek made a warm receiver cold");
            engine->prepare(document,base,96000,true,{},128);
            check(!engine->needsPlaybackPrefill(),"Offline bounce requested endpoint audio");
            auto twin=channel;
            twin.id="another";
            document.channels.push_back(twin);
            engine->prepare(document,base,96000,false,{},128);
            auto *first=engine->instrument(0);
            auto *second=engine->instrument(1);
            first->render(block.data(),128);
            check(!needsDirectVst3Prefill(*first) && needsDirectVst3Prefill(*second) &&
                  engine->needsPlaybackPrefill(),"A warm receiver suppressed a cold sibling");
            second->render(block.data(),128);
            check(!engine->needsPlaybackPrefill(),"Two warm receivers requested prefill");
            document.channels.pop_back();
            if(const auto *piano=std::getenv("CW_TEST_PIANOTEQ6");piano && *piano){
                Channel other;
                other.id="second";
                other.kind="vst2";
                other.asset=piano;
                other.preset=0;
                document.channels.push_back(other);
                engine->prepare(document,base,48000,false,{},256);
                check(!engine->needsPlaybackPrefill(),"Another plug-in would move before the endpoint clock");
            }
        });
    if(const auto *path=std::getenv("CW_TEST_FAMISYNTH");path && *path)
        test("FAMISYNTH-II only lends its stopped direct receiver to a matching PAT slot", [=]{
            auto document=demoDocument();
            auto &channel=document.channels.front();
            channel.kind="vst3";
            channel.asset=path;
            channel.preset=0;
            const auto base=std::filesystem::path(path).parent_path();
            auto song=std::make_unique<AudioEngine>();
            auto pat=std::make_unique<AudioEngine>();
            song->prepare(document,base,48000,false,{},256);
            auto *original=song->instrument(0);
            const auto prepareSlot=[&](double rate,unsigned frames){
                std::array<InitialGraphPlugin,1> slots{{{channel.id,std::make_unique<PatternSourceSlot>(*original)}}};
                pat->prepare(document,base,rate,false,{},frames,false,directVst3PlaybackProtectionFrames,
                             false,{},{},slots);
            };
            prepareSlot(96000,256);
            check(!song->canExchangeStoppedSource(*pat,0),"Different sample rates allowed a handoff");
            prepareSlot(48000,512);
            check(!song->canExchangeStoppedSource(*pat,0),"Different block sizes allowed a handoff");
            prepareSlot(48000,256);
            for(int pass=0;pass<2;++pass){
                check(song->canExchangeStoppedSource(*pat,0),"Stopped PAT layout rejected");
                song->exchangeStoppedSources(*pat,1);
                check(pat->instrument(0)==original && isPatternSourceSlot(song->instrument(0)),
                      "Wrong direct PAT receiver");
                pat->seek(0);
                check(pat->needsPlaybackPrefill()==(pass==0),"Cold start did not follow the receiver");
                std::array<float,512> block{};
                pat->process(block.data(),256);
                pat->stopProcessing();
                song->exchangeStoppedSources(*pat,1);
                check(song->instrument(0)==original && isPatternSourceSlot(pat->instrument(0)) &&
                      !song->needsPlaybackPrefill(),"PAT did not return its warm receiver");
            }
            pat->prepare(document,base,48000,false,{},256);
            check(!song->canExchangeStoppedSource(*pat,0),"Exchanged independent direct receivers");
        });
    if(const auto *path=std::getenv("CW_TEST_FAMISYNTH");path && *path)
        test("FAMISYNTH-II restart receivers preserve a tuned chord and edited patch", [=]{
            auto original=makePlugin(path,48000,0,{});
            original->setParameter(1,.2); // Attack time on this test instance.
            const auto state=capturePluginState(*original);
            auto replacement=makeVst3ForLatencyRestart(path,48000,0,state);
            auto standby=makeInactiveDirectVst3RestartReceiver(path,48000,0);
            reserveInactiveDirectVst3RestartParameters(*standby,*original);
            restoreInactiveDirectVst3RestartReceiver(*standby,state);
            restorePluginState(*original,state);
            const std::array instruments{original.get(),replacement.get(),standby.get()};
            for(auto *plugin:instruments){
                plugin->silence();
                for(int id=1;id<=3;++id)
                    check(plugin->noteOn(id,261.625565*(id+3)/4.,.75),"Tuned chord was rejected");
            }
            bool heard=false;
            for(int block=0;block<100;++block){
                std::array<float,512> reference{},other{};
                for(auto *plugin:instruments){
                    plugin->render(other.data(),256);
                    check(!plugin->takeProcessingError(),"Restarted chord failed to render");
                    if(plugin==original.get())reference=other;
                    else check(reference==other,"Restart changed the tuned chord");
                }
                heard|=std::ranges::any_of(reference,[](float s){return s!=0;});
            }
            check(heard,"Restart test produced silence");
        });
#endif
}
