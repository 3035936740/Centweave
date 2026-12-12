// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginHost.h"
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include <memory>
#include <array>
#include <iostream>
#include <thread>
#include <stdexcept>
#include <cmath>
#include <algorithm>
using namespace cw;
static void check(bool b,const char *s){if(!b)throw std::runtime_error(s);}
int main(int argc,char **argv){try{check(argc==6 || argc==7,"Host, stable, crash, layout-restart, latency-restart and optional VST3 plugins required");
    const auto host=std::filesystem::absolute(pathFromUtf8(argv[1]));std::vector<std::filesystem::path> stableEffects{std::filesystem::absolute(pathFromUtf8(argv[2]))};
    if(argc==7)stableEffects.push_back(std::filesystem::absolute(pathFromUtf8(argv[6])));
    for(const auto &stable:stableEffects)for(bool isolated:{false,true}){
        Document original;original.channels[0].kind="sampler";original.channels[0].asset.clear();original.channels[0].pluginState.clear();
        original.mixer[1].effects.push_back({newId(),pathToUtf8(stable),{},0,true});
        auto engine=std::make_unique<AudioEngine>();engine->prepare(original,host.parent_path(),48000,true,isolated?host:std::filesystem::path{});
        auto captured=original;engine->captureStates(captured);check(!captured.mixer[1].effects[0].state.empty(),"Matching effect did not capture its SDK state");
        for(unsigned change=0;change<3;++change){
            auto replacement=original;auto &slot=replacement.mixer[1].effects[0];slot.state="opaque-state-for-unprepared-effect";
            if(change==0)slot.index=1;else if(change==1)slot.id=newId();else slot.asset+=".replacement";
            const auto expected=replacement;engine->captureStates(replacement);
            check(replacement==expected,"Old effect state overwrote a different unprepared plugin identity");
        }
        std::cout<<"PASS effect snapshot identity format="<<pathToUtf8(stable.extension())<<" isolated="<<isolated<<": exact match captured, changed class index/ID/path preserved\n";
    }
    for(unsigned i=0;i<4;++i){auto source=makeRemotePlugin(argv[1],argv[2+i],48000,0);const auto origin=capturePluginActualState(*source,source->saveState());const auto latency=source->latencyFrames();const auto buses=source->outputBusInfo();source->takeRestartRequest();
        for(unsigned pass=0;pass<3;++pass){source->silence();check(capturePluginActualState(*source,source->saveState())==origin,"Pristine silence advanced DSP or changed its initial state");const auto actual=source->outputBusInfo();const bool same=actual.size()==buses.size() && std::equal(actual.begin(),actual.end(),buses.begin(),[](const auto &a,const auto &b){return a.id==b.id && a.name==b.name && a.channels==b.channels && a.main==b.main && a.stableId==b.stableId;});check(source->latencyFrames()==latency && same && !source->takeRestartRequest() && !source->takeProcessingError(),"Pristine snapshot triggered processing/restart/metadata change");}
        check(source->noteOn(1,431,.7),"Queued note rejected");source->silence();check(source->logicalVoices()==0 && capturePluginActualState(*source,source->saveState())==origin,"Cancelling an unrendered note processed DSP");
        if(!i){source->setOfflineRender(true);check(source->noteOn(2,431,.7),"Played note rejected");std::array<float,512> out{};double peak=0;std::exception_ptr error;
            auto render=[&](bool sound){std::thread audio([&]{try{for(unsigned n=0;n<8;++n){source->render(out.data(),256);for(float x:out)peak=std::max(peak,std::abs(double(x)));}source->stopProcessing();}catch(...){error=std::current_exception();}});audio.join();if(error)std::rethrow_exception(error);check(!source->takeProcessingError(),"Processed panic failed");if(sound)check(peak>1e-5,"Played reference is silent");else for(float x:out)check(std::abs(x)<1e-7,"Silence stopped killing a processed voice");};
            render(true);source->silence();capturePluginActualState(*source,source->saveState());render(false);
        }
        std::cout<<"PRISTINE_REMOTE kind="<<i<<" captures=3 cancelledQueuedNote=1 noUnexpectedProcess=1\n";
    }
    for(bool isolated:{false,true}){
        auto source=isolated?makeRemotePlugin(argv[1],argv[5],48000,0):makePlugin(argv[5],48000,0,{});
        source->setOfflineRender(true);
        const auto oldLatency=source->latencyFrames();
        check(source->configureProjectMidiSource(0,true),"Latency fixture could not bind a private source");
        std::array<float,512> pcm{},previousInput;
        previousInput.fill(.8f);
        check(source->setAudioInputBus(0,previousInput.data()),"Could not feed pre-restart audio to the fixture");
        source->render(pcm.data(),256);
        check(!source->takeRestartRequest() && !source->takeProcessingError(),"Fixture did not retain an old-latency block");
        source->render(pcm.data(),256);
        source->stopProcessing();
        source->mainThreadTick();
        check(source->takeRestartRequest() && source->latencyFrames()==oldLatency,
              "CLAP latency changed before reactivation or failed to request restart");
        check(source->refreshStoppedMetadata() && source->latencyFrames()==oldLatency+64 &&
              !source->takeRestartRequest() && !source->takeProcessingError(),
              "CLAP latency-only reactivation failed or published stale latency");
        check(source->noteOn(7,431,.8),"Reactivated CLAP refused a note");
        const auto latency=source->latencyFrames();
        for(unsigned start=0;start<=latency;start+=256){
            source->render(pcm.data(),256);
            std::array<float,512> mainBus{};
            check(source->copyOutputBus(0,mainBus.data(),256),"Reactivated CLAP main bus unavailable");
            for(unsigned i=0;i<256 && start+i<latency;++i)
                check(pcm[i*2]==0 && pcm[i*2+1]==0 && mainBus[i*2]==0 && mainBus[i*2+1]==0,
                      "Old CLAP audio leaked into the new PDC prefix");
        }
        const auto first=std::size_t(latency%256)*2;
        check(std::abs(pcm[first])+std::abs(pcm[first+2])>1e-5 &&
              !source->takeRestartRequest() && !source->takeProcessingError(),
              "Reactivated CLAP failed to render at its new delay");
        source->stopProcessing();
        std::cout<<"PASS CLAP latency-only metadata refresh isolated="<<isolated<<" latency="<<latency<<'\n';
    }
    std::cout<<"PASS four pristine remote receivers and processed panic regression\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
