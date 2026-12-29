// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorker.h"
#include "plugins/RemoteInstrument.h"
#include <cstdlib>
static void isolatedLiveControlsTests(const std::filesystem::path &plugin){
    const auto exe=std::filesystem::path(CW_APP_PATH);
    test("Device bridge latency reaches engine PDC, source staging and offline isolated output",[&]{
        Document document;document.channels[0].kind="clap";document.channels[0].asset=pathToUtf8(plugin);AudioEngine engine;engine.prepare(document,plugin.parent_path(),48000,false,exe,1280);
        check(engine.latencyFrames()==1344 && engine.playbackCompileContext().bridgeFrames==1280,"Device bridge budget lost in engine PDC/context");
        NativeSourceStaging staging;auto a=staging.request(document.channels[0],plugin.parent_path(),48000,false,exe,512);auto b=staging.request(document.channels[0],plugin.parent_path(),48000,false,exe,1280);check(a!=b,"Staging reused a plugin with another bridge budget");staging.pump();staging.pump();staging.pump();
        check(a->phase.load()==PreparedPluginSource::Phase::Ready && b->phase.load()==PreparedPluginSource::Phase::Ready && a->latency==576 && b->latency==1344,"Staged remote delay does not match its descriptor");
        auto remote=makeRemotePlugin(exe,plugin,48000,0,{},1280);remote->setOfflineRender(true);check(remote->noteOn(444,431,.7),"Custom bridge offline note rejected");std::array<float,512> out{};unsigned first=UINT_MAX;
        for(unsigned block=0;block<10;++block){remote->setEventProjectFrame(block*256);remote->render(out.data(),256);check(!remote->takeProcessingError(),"Custom bridge offline processing failed");for(unsigned i=0;i<256;++i)if(std::abs(out[i*2])>1e-7 && first==UINT_MAX)first=block*256+i;}
        check(first>=1344 && first<1600,"Offline remote does not expose the same configured bridge delay");
    });
    auto await=[](PluginWorkerAudioClient &client){std::array<float,512> out{};std::uint32_t voices=0;const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);for(;;){auto result=client.poll(out.data(),voices);if(result!=PluginWorkerAudioClient::Result::Pending)return result;check(std::chrono::steady_clock::now()<until,"Live control worker did not finish");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
    test("Stop discards the old bridge and insert delay up to the first new sample",[&]{
        auto insert=makeRemotePlugin(exe,plugin,48000,0,{},512);
        check(insert->inputBusCount()==1 && insert->latencyFrames()==576,"Expected 512 bridge and 64 plugin frames");
        // Wait for each reply outside the audio callback. Exercise the real-time
        // delay lines without depending on the test machine's scheduling.
        insert->setPlaybackPreparation(true);
        std::array<float,512> input{},audio{};
        const auto render=[&](float level){
            input.fill(level);
            insert->setAudioInput(input.data());
            insert->render(audio.data(),256);
            check(!insert->takeProcessingError(),"Insert failed during the stop transition");
        };
        for(int block=0;block<4;++block)render(.5f);
        const auto old=audio.back();
        check(old>0,"Test insert did not process its input");
        const auto restart=[&](double expected){
            discardStoppedRemoteAudio(*insert);
            for(unsigned block=0;block<3;++block){
                render(.25f);
                for(unsigned i=0;i<audio.size();++i){
                    const auto frame=block*256+i/2;
                    near(audio[i],frame<576?0.:expected,1.e-6,"Stop leaked old audio or lost the new insert gain");
                }
            }
        };
        restart(old*.5);
        // A held voice outlasts the bridge's 576-frame mute. Only an SDK reset
        // can clear it when a removed lane already queued its gain restore.
        check(insert->noteOn(1,440,.75),"Cannot seed persistent CLAP output");
        for(int block=0;block<3;++block)render(0.f);
        check(std::any_of(audio.begin()+128,audio.end(),[](float x){return std::abs(x)>.001f;}),
              "Missing sustained CLAP voice before stop");
        check(insert->setAutomationParameter(0,.625),"Cannot queue pending gain restore");
        restart(.25*.625);
        check(insert->setAutomationParameter(0,.5) && insert->setAutomationParameter(0,.375),
              "Cannot queue successive insert restores");
        restart(.25*.375);
        check(insert->setAutomationParameter(0,.5) && insert->setLiveParameter(0,.75),
              "Cannot queue a GUI edit after the restore");
        restart(.25*.75);
        // The optimistic GUI value hides later automation until its serial is acknowledged.
        check(insert->setAutomationParameter(0,.25),"Cannot resume automation after the GUI edit");
        render(.25f);
        near(insert->parameterSnapshot().at(0).value,.25,1.e-12,"Stopped GUI edit remained unacknowledged");
        insert->setPlaybackPreparation(false);
        insert->stopProcessing();
    });
    test("Isolated parameter snapshots never send RPC and old acknowledgements cannot replace newer GUI intent",[&]{
        PluginWorkerAudioClient client(exe,plugin);check(client.audioSchedulingFlags()!=0,"Worker did not report its scheduler initialization");auto wire=std::make_unique<worker::Wire>();wire->frames=256;wire->eventCount=1;wire->events[0]={0,8,0,.2,0,1};check(client.requestParameter(0,.2,1) && client.submit(*wire),"First manual request rejected");check(client.requestParameter(0,.8,2),"New desired value rejected");
        for(unsigned i=0;i<500;++i)near(client.parameterSnapshot()[0].value,.8,1e-12,"Snapshot overwrote in-flight request");check(await(client)==PluginWorkerAudioClient::Result::Ready,"First live request failed");near(client.parameterSnapshot()[0].value,.8,1e-12,"Older applied value overwrote newest queued GUI value");
        wire->events[0]={0,8,0,.8,0,2};check(client.submit(*wire) && await(client)==PluginWorkerAudioClient::Result::Ready,"Latest manual value failed");near(client.parameterSnapshot()[0].value,.8,1e-12,"Manual acknowledgement lost");
        wire->events[0]={0,5,0,.4,0};check(client.submit(*wire) && await(client)==PluginWorkerAudioClient::Result::Ready,"Automation acknowledgement failed");near(client.parameterSnapshot()[0].value,.4,1e-12,"Host automation not reflected in snapshot");PluginEditEvent edit;check(!client.popPluginEdit(edit),"Host automation was misreported as a user plugin edit");near(client.parameters()[0].value,.4,1e-12,"SDK value differs from confirmed snapshot");
        check(!client.requestParameter(999,.2,3) && !client.requestParameter(0,2,3) && !client.requestParameter(0,.2,0),"Invalid optimistic values accepted");auto wrong=std::async(std::launch::async,[&]{return client.requestParameter(0,.1,4);});check(!wrong.get(),"Worker thread changed GUI parameter intent");
    });
    test("Live GUI control queue rejects overflow explicitly and suspended save flushes the latest value",[&]{
        auto remote=makeRemotePlugin(exe,plugin,48000,0);for(unsigned i=0;i<255;++i)check(remote->setLiveParameter(0,double(i)/255),"Bounded control queue rejected early");check(!remote->setLiveParameter(0,.7) && remote->takePluginEditOverflow(),"Control overflow silently dropped a value");near(remote->parameterSnapshot()[0].value,254./255,1e-12,"Overflow changed last accepted intent");check(!remote->setLiveParameter(999,.4) && !remote->setLiveParameter(0,-1),"Invalid live edit accepted");
        const auto saved=capturePluginState(*remote);auto restored=makeRemotePlugin(exe,plugin,48000,0,saved);near(restored->parameters()[0].value,254./255,1e-12,"Save did not drain queued controls");check(!remote->takeProcessingError(),"GUI overflow stopped healthy audio");
        auto seed=makeRemotePlugin(exe,plugin,48000,0);seed->setParameter(0,.2);const auto initial=capturePluginState(*seed);check(remote->setLiveParameter(0,.9),"State-load queue fixture");restorePluginState(*remote,initial);near(remote->parameterSnapshot()[0].value,.2,1e-12,"Previous GUI intent survived state replacement");check(remote->takeStateDirty(),"Live GUI edit did not report unsaved state");
    });
    test("GUI snapshots and queued sliders coexist with a continuously running separate audio thread",[&]{
        auto remote=makeRemotePlugin(exe,plugin,48000,0);std::vector<float> output(320*128*2);std::atomic<unsigned> blocks{0};std::atomic<bool> done{false};std::exception_ptr error;
        std::jthread audio([&]{try{check(remote->noteOn(7,431,.7),"Concurrent note rejected");for(unsigned block=0;block<320;++block){const auto frame=block*128;const auto ns=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());remote->publishUiEventClock(frame,128,48000,ns);remote->setEventProjectFrame(frame);remote->setTransport(120,frame/24000.,4,4,true,false,0,8);remote->render(output.data()+block*256,128);check(!remote->takeProcessingError(),"Concurrent audio pipeline failed");blocks.store(block+1,std::memory_order_release);std::this_thread::sleep_for(std::chrono::milliseconds(3));}remote->stopProcessing();}catch(...){error=std::current_exception();}done.store(true,std::memory_order_release);});
        unsigned edits=0;bool rejected=false;for(unsigned i=0;i<180 && !done.load(std::memory_order_acquire);++i){const auto value=i==179?.37:double(i%101)/100;if(!remote->setLiveParameter(0,value)){rejected=true;break;}near(remote->parameterSnapshot()[0].value,value,1e-12,"Concurrent GUI snapshot did not retain intent");++edits;std::this_thread::sleep_for(std::chrono::milliseconds(4));}audio.join();if(error)std::rethrow_exception(error);check(!rejected && edits==180 && blocks.load()==320,"GUI controls interrupted continuous processing");near(remote->parameters()[0].value,.37,1e-12,"Final live value not applied to SDK");double peak=0;for(auto v:output){check(std::isfinite(v),"Live control output nonfinite");peak=std::max(peak,std::abs(double(v)));}check(peak>1e-5 && remote->logicalVoices()==1,"Live controls silenced or restarted notes");
    });
    test("Isolated plugin output feedback refreshes snapshots and touch-guarded automation cannot fake acknowledgements",[&]{
        const auto touch=exe.parent_path().parent_path().parent_path()/"test-plugins"/exe.parent_path().filename()/"CentweaveTouchSynth.clap";check(std::filesystem::exists(touch),"Touch fixture unavailable");auto remote=makeRemotePlugin(exe,touch,48000,0);remote->setOfflineRender(true);remote->setParameterTouchGuard(true);remote->noteOn(8,431,.5);std::array<float,256> out{};
        for(unsigned block=0;block<12;++block){remote->setEventProjectFrame(block*128);check(remote->setAutomationParameter(0,0),"Touch source automation rejected");remote->render(out.data(),128);check(!remote->takeProcessingError(),"Touch snapshot audio failed");}
        near(remote->parameterSnapshot()[0].value,.8,1e-12,"Skipped automation acknowledged an unapplied zero or output value was lost");check(remote->takeStateDirty(),"Plugin output edit not dirty");bool began=false,value=false;PluginEditEvent event;while(remote->popPluginEdit(event)){began|=event.kind==PluginEditKind::Begin;value|=event.kind==PluginEditKind::Value && event.value==.8;}check(began && value,"Snapshot consumed plugin automation feedback");
    });
    test("Remote callback clock remains available to GUI readers and invalid clocks are rejected by worker",[&]{
        auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->publishUiEventClock(12000,256,48000,1000000000);check(remote->uiEventFrameAt(1001000000)==12048 && remote->uiEventFrameAt(999999999)==-1 && remote->uiEventFrameAt(1011000000)==-1,"Remote event clock estimate wrong");remote->publishUiEventClock(-1,0,48000,0);check(remote->uiEventFrameAt(1001000000)==-1,"Stopped remote clock remained valid");
        PluginWorkerAudioClient client(exe,plugin);auto wire=std::make_unique<worker::Wire>();wire->clockFrame=0;wire->clockFrames=256;wire->clockRate=44100;check(client.submit(*wire),"Invalid clock validation fixture submit");check(await(client)==PluginWorkerAudioClient::Result::Failed,"Worker accepted mismatched UI-clock sample rate");
        PluginWorkerAudioClient large(exe,plugin);wire->clockRate=48000;wire->clockFrames=1000000;check(large.submit(*wire) && await(large)==PluginWorkerAudioClient::Result::Ready,"Valid large callback clock was restricted by the internal render block size");
    });
    if(const auto *fixture=std::getenv("CENTWEAVE_TEST_SERUM_VST2")){
        test("Serum 1.301 edited VST2 patch matches streamed restore on a just triad",[&]{
            const auto path=pathFromUtf8(fixture);
            PluginWorkerAudioClient seed(exe,path);
            if(std::getenv("CENTWEAVE_TEST_SERUM_24"))
                check(seed.configureMpeOutput({false,15,24,true}),"Serum rejected 24 semitone MPE range");
            const auto parameters=seed.parameters();
            auto change=[&](std::string_view name,double value){
                const auto entry=std::find_if(parameters.begin(),parameters.end(),[&](const auto &p){return p.name==name;});
                check(entry!=parameters.end(),"Expected Serum parameter unavailable");
                near(seed.setParameter(entry->id,value),value,1e-5,"Serum rejected test edit");
            };
            change("MasterVol",.42);
            change("A Vol",.67);
            change("A Pan",.25);
            change("A WTPos",.62);
            change("A RandPhase",0.);
            change("A Phase",.25);
            const auto state=seed.saveProjectState();
            check(!state.empty() && state.size()<=sizeof(worker::Wire::stateChunk),"Expected a startup-size patch");

            // Trailing JSON whitespace forces the same snapshot through the bank-size transfer.
            PluginWorkerAudioClient streamed(exe,path,48000,0,10000,state+std::string(sizeof(worker::Wire::stateChunk),' '));
            PluginWorkerAudioClient startup(exe,path,48000,0,10000,state);
            const auto before=seed.parameters(),control=streamed.parameters(),actual=startup.parameters();
            check(before.size()==control.size() && before.size()==actual.size(),"Parameter table changed on startup");
            for(std::size_t i=0;i<before.size();++i){
                check(before[i].id==control[i].id && before[i].id==actual[i].id,"Serum parameter ID changed");
                near(control[i].value,before[i].value,1e-5,"Streamed restore lost edit");
                near(actual[i].value,before[i].value,1e-5,"Startup restore lost edit");
            }
            check(seed.mpeOutputConfiguration() && seed.mpeOutputConfiguration()==startup.mpeOutputConfiguration() &&
                  seed.mpeOutputConfiguration()==streamed.mpeOutputConfiguration(),"Serum MPE range changed on restore");
            auto render=[](PluginWorkerAudioClient &client){
                client.setOfflineRender(true);
                auto block=std::make_unique<worker::RenderRequest>();
                block->frames=256;
                for(const double ratio:{1.,1.25,1.5}){
                    const auto i=block->eventCount++;
                    block->events[i]={i+1,1,0,261.625565*ratio,.75};
                }
                std::vector<float> pcm(512*96);
                for(unsigned b=0;b<96;++b){
                    std::uint32_t voices=0;
                    block->projectFrame=b*256;
                    check(client.submit(*block) &&
                          client.wait(pcm.data()+512*b,voices,5000)==PluginWorkerAudioClient::Result::Ready,
                          "Serum triad processing failed");
                    block->eventCount=0;
                }
                return pcm;
            };
            const auto reference=render(streamed),result=render(startup);
            double peak=0,maxDiff=0;
            for(std::size_t i=0;i<reference.size();++i){
                check(std::isfinite(reference[i]) && std::isfinite(result[i]),"Nonfinite restored signal");
                peak=std::max(peak,std::abs(double(reference[i])));
                maxDiff=std::max(maxDiff,std::abs(double(result[i])-reference[i]));
            }
            std::cout<<"Serum 1.301 edited state bytes="<<state.size()<<" parameters="<<before.size()
                     <<" peak="<<peak<<" maxDiff="<<maxDiff<<"\n";
            check(peak>1e-4 && maxDiff<1e-6,"Serum startup changed edited triad audio");
        });
    }
    test("Installed VST3 live controls reach isolated processors and survive state capture",[&]{
        const std::array<std::filesystem::path,2> paths={L"C:/Program Files/Common Files/VST3/RasterTone.vst3",L"C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3"};
        for(const auto &path:paths){if(!std::filesystem::exists(path)){std::cout<<"SKIP absent isolated VST3 "<<pathToUtf8(path)<<"\n";continue;}auto remote=makeRemotePlugin(exe,path,48000,0);remote->setOfflineRender(true);const auto parameters=remote->parameterSnapshot();const auto parameter=std::find_if(parameters.begin(),parameters.end(),[&](const auto &p){auto name=p.name;std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return char(std::tolower(c));});return remote->supportsLiveParameter(p.id) && (name.find("output")!=std::string::npos || name.find("volume")!=std::string::npos || name.find("gain")!=std::string::npos);});check(parameter!=parameters.end(),"No measurable continuous output control in installed VST3");check(remote->noteOn(7,431,.7) && remote->setLiveParameter(parameter->id,.67),"Installed VST3 live edit rejected");std::array<float,512> out{};double peak=0;
            for(unsigned block=0;block<20;++block){remote->setEventProjectFrame(block*256);remote->render(out.data(),256);check(!remote->takeProcessingError(),"Installed VST3 live processing failed");for(auto sample:out){check(std::isfinite(sample),"Installed VST3 nonfinite sample");peak=std::max(peak,std::abs(double(sample)));}
                if(!block){const auto values=remote->parameters();const auto immediate=std::find_if(values.begin(),values.end(),[&](const auto &p){return p.id==parameter->id;});check(immediate!=values.end() && std::abs(immediate->value-.67)<1e-5,"Immediate SDK control read raced the asynchronous GUI feedback tick");}}
            near(remote->parameterSnapshot()[parameter-parameters.begin()].value,.67,1e-5,"Installed VST3 acknowledgement lost");const auto current=remote->parameters();const auto actual=std::find_if(current.begin(),current.end(),[&](const auto &p){return p.id==parameter->id;});check(actual!=current.end() && std::abs(actual->value-.67)<1e-5 && peak>1e-5,"Installed VST3 SDK differs from queued control or is silent");const auto state=capturePluginState(*remote);auto restored=makeRemotePlugin(exe,path,48000,0,state);const auto again=restored->parameters();const auto value=std::find_if(again.begin(),again.end(),[&](const auto &p){return p.id==parameter->id;});check(value!=again.end() && std::abs(value->value-.67)<1e-5,"Installed VST3 queued edit lost after reload");std::cout<<"VERIFIED isolated VST3 live control "<<pathToUtf8(path)<<" parameter="<<parameter->name<<" id="<<parameter->id<<" peak="<<peak<<"\n";
        }
    });
    test("Queued isolated controls fail safely after child processing crash",[&]{
        const auto crash=exe.parent_path().parent_path().parent_path()/"test-plugins"/exe.parent_path().filename()/"CentweaveCrashSynth.clap";check(std::filesystem::exists(crash),"Crash fixture unavailable");auto remote=makeRemotePlugin(exe,crash,48000,0);remote->setOfflineRender(true);check(remote->setLiveParameter(0,.3),"Pre-crash queued edit rejected");std::array<float,512> audio{};remote->render(audio.data(),256);check(remote->takeProcessingError() && !remote->setLiveParameter(0,.8),"Failed worker still accepted GUI controls");check(std::string(remote->processingErrorReason()).find("process exited")!=std::string::npos,"Child exit cause was replaced by a generic processing error");near(remote->parameterSnapshot()[0].value,.3,1e-12,"Crash corrupted cached intent");for(auto v:audio)check(v==0,"Crashed live worker emitted stale audio");
    });
}
