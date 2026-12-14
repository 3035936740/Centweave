// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "project/ProjectIO.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
using namespace cw;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
void near(double actual,double expected){if(std::abs(actual-expected)>1e-7){std::cerr<<"actual="<<actual<<" expected="<<expected<<'\n';throw std::runtime_error("Source-channel audio mismatch");}}
std::vector<float> render(AudioEngine &engine,unsigned frames){
    std::vector<float> result(frames*2);constexpr unsigned blocks[]{1,73,256,97};unsigned block=0;
    for(unsigned at=0;at<frames;){const auto count=std::min(blocks[block++%4],frames-at);engine.process(result.data()+at*2,count);at+=count;}
    check(!engine.takePluginProcessingError(),"Source-channel engine processing failed");return result;
}
void constant(const std::vector<float> &audio,unsigned first,unsigned count,double expected){expected*=Note::velocityPlaybackGain;for(unsigned f=first;f<first+count;++f){near(audio[f*2],expected);near(audio[f*2+1],expected);}}
}
int main(int argc,char **argv){try{
    check(argc==5,"Usage: test app clap vst3 output");const std::filesystem::path app=argv[1],output=argv[4];std::filesystem::create_directories(output);
    const double base=.1+64./127*.2,both=base+.01+64./127*.02,second=base+64./127*.02;
    for(int kind=0;kind<2;++kind){const std::filesystem::path plugin=std::filesystem::absolute(argv[kind+2]);
        auto seed=makePlugin(plugin,48000,0,{});check(seed->midiNoteChannelMask()==0xffffu,"SDK source-channel mask missing");
        check(seed->sendMidiCC({2,7,127}) && seed->sendMidiCC({11,7,64}),"Fixture CC setup failed");std::array<float,512> block{};seed->render(block.data(),256);const auto state=capturePluginState(*seed);seed.reset();
        for(bool isolated:{false,true}){
            auto receiver=isolated?makeRemotePlugin(app,plugin,48000,0,state):makePlugin(plugin,48000,0,state);receiver->setOfflineRender(true);
            check(receiver->midiNoteChannelMask()==0xffffu,"Restored/offline receiver lost source-channel mask");
            check(!receiver->noteOnWithMidi(1,440,1,{0,16}),"Invalid source channel accepted");
            check(receiver->noteOnWithMidi(1,440,1,{0,2}) && receiver->seekNoteWithMidi(2,440,1,{1,440},{UINT64_MAX,11}),"Performance/seek channel routing rejected");
            for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);
            check(!receiver->takeProcessingError(),"Performance channel routing failed");for(unsigned i=0;i<block.size();++i)near(block[i],both);
            receiver->noteOff(1);for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);for(float sample:block)near(sample,second);
            receiver->noteOff(2);receiver->stopProcessing();receiver.reset();

            Document document;document.masterGain=1;auto &channel=document.channels[0];channel.kind=kind?"vst3":"clap";channel.asset=pathToUtf8(plugin);channel.pluginState=state;
            auto &notes=document.patterns[0].notes;notes={{newId(),Beat(0),Beat(1,8),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id},{newId(),Beat(0),Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id}};notes[0].midiChannel=2;notes[1].midiChannel=11;document.clips[0].length=Beat(4);
            document.loopRange=true;document.loopStart=Beat(1,2);document.loopEnd=Beat(3,2);
            const auto project=output/(std::string(kind?"vst3":"clap")+(isolated?"-isolated.cwv":"-local.cwv"));saveProject(document,project);const auto restored=loadProject(project);check(restored.patterns[0].notes[0].midiChannel==2 && restored.patterns[0].notes[1].midiChannel==11,"Project lost source note channels");
            const auto worker=isolated?app:std::filesystem::path{};
            AudioEngine engine;engine.prepare(restored,plugin.parent_path(),48000,true,worker);auto audio=render(engine,7000);constant(audio,1500,500,both);constant(audio,5000,500,second);
            auto current=restored;
            for(unsigned destination:{2u,11u}){
                auto edited=current;edited.patterns[0].notes[1].midiChannel=destination;
                const auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(current,edited,context);
                check(update && engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Live source-channel edit not queued");
                audio=render(engine,2000);check(!engine.takePlanRejection(),"Live source-channel edit rejected");constant(audio,1200,500,destination==2?base+.01:second);current=std::move(edited);
            }
            engine.seek(12000);audio=render(engine,5000);constant(audio,1800,1000,second);
            engine.setLoop(true);engine.seek(12000);audio=render(engine,74000);for(unsigned frame:{2000u,26000u,50000u,73000u})constant(audio,frame,256,second);
            engine.stopProcessing();

            auto empty=restored;empty.loopRange=false;empty.patterns[0].notes.clear();AudioEngine preview;preview.prepare(empty,plugin.parent_path(),48000,true,worker);
            check(preview.previewNote(1ull<<61,0,440,1,true,2) && preview.previewNote((1ull<<61)+1,0,440,1,true,11),"Live source-channel preview rejected");audio=render(preview,5000);constant(audio,1800,1000,both);
            check(preview.previewNote(1ull<<61,0,440,0,false,2),"Live Note Off rejected");audio=render(preview,5000);constant(audio,1800,1000,second);preview.stopProcessing();
            std::cout<<"PASS "<<(kind?"VST3":"CLAP")<<(isolated?" isolated":" local")<<": source 2/11 same-key notes, project, variable blocks, live channel edits, seek, loop, preview and independent release\n";
        }
    }
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
