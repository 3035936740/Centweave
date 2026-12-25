// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/DrumKit.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/DrumKitFile.h"
#include "project/ProjectIO.h"
#include "project/ResourceRelink.h"
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#endif
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <set>

using namespace cw;
namespace fs=std::filesystem;
namespace {
void require(bool ok,const char *problem){if(!ok)throw std::runtime_error(problem);}
template<class F>void rejects(F fn){
    try{fn();}catch(const std::exception &){return;}
    throw std::runtime_error("Invalid drum state was accepted");
}
float peak(const std::vector<float> &v){
    float value=0;
    for(float sample:v){
        require(std::isfinite(sample),"Non-finite audio");
        value=std::max(value,std::abs(sample));
    }
    return value;
}
std::vector<float> render(IInstrument &instrument,int count){
    std::vector<float> data(std::size_t(count)*2);
    instrument.render(data.data(),count);
    return data;
}
}

int main(int argc,char **argv)try{
    require(argc==3,"Drum kit test requires resources and output directories");
    const auto base=fs::absolute(pathFromUtf8(argv[1]));
    const auto out=fs::absolute(pathFromUtf8(argv[2]))/newId();
    fs::create_directories(out);
    const auto factory=exampleDrumKit();
    auto kit=factory;
    require(kit.padFor(36)==0 && kit.padFor(38)==1 && kit.padFor(42)==3 && kit.padFor(46)==4,"Wrong factory mapping");
    kit.map(2,36);
    require(kit.padFor(36)==2 && kit.padFor(39)==0,"Key swap lost a pad");
    kit.map(2,39);
    auto &pad=kit.pads[0];
    pad.layers[1]={kit.pads[1].layers[0].asset,49};
    pad.layers[2]={kit.pads[2].layers[0].asset,72};
    pad.layers[3]={kit.pads[3].layers[0].asset,106};
    require(pad.layerFor(48)==0 && pad.layerFor(49)==1 && pad.layerFor(71)==1 &&
            pad.layerFor(72)==2 && pad.layerFor(106)==3,"Wrong velocity boundary");
    kit.name="Test kit";pad.name="Test hit";pad.choke=4;pad.cents=-42.1531;pad.pan=.23;
    pad.gain=.592;pad.muted=true;pad.solo=true;pad.oneShot=false;
    pad.attack=.004;pad.decay=.25;pad.sustain=.79;pad.release=.096;
    require(readDrumKit(writeDrumKit(kit))==kit,"Drum configuration lost precision");
    auto invalid=nlohmann::json::parse(writeDrumKit(kit));
    invalid["pads"][1]["key"]=pad.key;rejects([&]{readDrumKit(invalid.dump());});
    invalid["pads"][1]["key"]=38;invalid["pads"][0]["layers"][2]["velocity"]=49;
    rejects([&]{readDrumKit(invalid.dump());});
    saveDrumKit(kit,out/"test.cwkit",base,false);
    require(loadDrumKit(out/"test.cwkit",base)==kit,"Saved drum kit failed round trip");
    saveDrumKit(kit,out/"factory.cwkit",base,true);
    require(loadDrumKit(out/"factory.cwkit",base)==kit && !fs::exists(out/"factory.samples"),"Export copied built-in samples");

    auto portable=kit;
    for(int i=0;i<2;++i){
        const auto path=out/std::to_string(i)/"external.wav";
        fs::create_directories(path.parent_path());
        fs::copy_file(base/pathFromUtf8(factory.pads[i].layers[0].asset),path);
        portable.pads[18+i].layers[0].asset=pathToUtf8(path);
    }
    const auto package=out/"package";
    fs::create_directory(package);
    saveDrumKit(portable,package/"kit.cwkit",base,true);
    saveDrumKit(portable,package/"kit.cwkit",base,true);
    require(std::distance(fs::directory_iterator(package/"kit.samples"),fs::directory_iterator{})==2,
            "Identical filenames overwrote one another or duplicated data");
    const auto moved=out/"elsewhere";
    fs::copy(package,moved,fs::copy_options::recursive);
    auto restored=loadDrumKit(moved/"kit.cwkit",base);
    for(int i=0;i<2;++i){
        const auto path=pathFromUtf8(restored.pads[18+i].layers[0].asset);
        require(path.parent_path()==moved/"kit.samples" &&
                fs::file_size(path)==fs::file_size(base/pathFromUtf8(factory.pads[i].layers[0].asset)),
                "Moved kit lost its audio");
    }

    Document doc;
    auto &channel=doc.channels.front();
    channel.kind="drumpad";channel.asset.clear();channel.name="Drums";
    channel.pluginState=writeDrumKit(factory);
    require(isBuiltinInstrument(channel) && isPercussion(channel),"Not recognized as built-in percussion");
    doc.clips.front().length=Beat(2);
    doc.patterns.front().notes={{"hit",Beat(0),Beat(1,64),Pitch{PitchBinding::AbsoluteHz,standardHz(36)},.8,channel.id}};
    validate(doc);
    auto schema=projectData(doc,false);
    require(schema.at("formatVersion")==98,"Drum kit needs format 98");
    schema["formatVersion"]=97;
    rejects([&]{parseProjectData(schema);});
    saveProject(doc,out/"drums.cwv",base);
    require(loadProject(out/"drums.cwv")==doc,"Drum project changed on reopen");
    const auto refs=projectResourceReferences(doc,base);
    require(refs.size()==5 && refs.front().target==ResourceTarget::DrumSample,"Drum resources not listed");
    auto relink=planResourceRelink(doc,refs[0],refs[2].resolved);
    validateResourceRelink(relink);
    auto redirected=doc;
    applyResourceRelinks(redirected,{relink});
    const auto updated=readDrumKit(redirected.channels[0].pluginState);
    require(updated.pads[0].layers[0].asset==pathToUtf8(refs[2].resolved) &&
            updated.pads[1]==factory.pads[1],"Resource replacement changed the wrong pad");
    saveProject(redirected,out/"builtin.cwv",base);
    require(readDrumKit(loadProject(out/"builtin.cwv").channels[0].pluginState).pads[0].layers[0]==
            factory.pads[2].layers[0],"Relinked built-in sample saved as absolute");
    auto packed=loadProject(collectProject(doc,out/"collected",base));
    for(const auto &r:projectResourceReferences(packed,base))
        require(fs::is_regular_file(r.resolved) && r.resolved.parent_path().filename()=="project-assets",
                "Collected kit has broken links");

    auto one=makeBuiltinInstrument(channel,base,48000);
    auto two=makeBuiltinInstrument(channel,base,48000,true);
    for(const auto &p:factory.pads)if(p.assigned()){
        one->silence();two->silence();
        require(one->noteOn(1,standardHz(p.key),.82),"Pad refused a trigger");
        one->noteOff(1);
        require(!one->isNoteHeld(1) && one->logicalVoices()==1,"One-shot was cut off at note end");
        const auto a=render(*one,4096);
        require(peak(a)>.0001f,"Factory pad is silent");
        two->noteOn(1,standardHz(p.key),.82);
        auto b=render(*two,512);
        auto c=render(*two,3584);
        b.insert(b.end(),c.begin(),c.end());
        require(a==b,"Real-time and offline drum samples differ");
    }
    one->silence();one->noteOn(10,standardHz(46),1);one->noteOn(11,standardHz(42),1);
    render(*one,256);
    require(one->logicalVoices()==1 && one->isNoteHeld(11),"Hat choke failed");
    one->silence();one->noteOn(12,standardHz(88),1);
    require(peak(render(*one,1024))==0,"Unassigned key played a sample");
    kit=factory;
    kit.pads[0].layers[1]={kit.pads[1].layers[0].asset,60};
    kit.pads[0].oneShot=false;kit.pads[0].release=.001;
    channel.pluginState=writeDrumKit(kit);
    auto gated=makeBuiltinInstrument(channel,base,48000);
    gated->noteOn(1,standardHz(36),.9);
    two->silence();two->noteOn(1,standardHz(38),.9);
    require(render(*gated,512)==render(*two,512),"Velocity selected the wrong sample");
    gated->noteOff(1);render(*gated,128);require(!gated->logicalVoices(),"Gate did not release");
    std::array<float,512> block{};
#ifdef _WIN32
    probe::Allocations trace;probe::enter(&trace);
#endif
    for(unsigned i=0;i<129;++i)one->noteOn(100+i,standardHz(36),.05);
    one->render(block.data(),256);
    one->releaseAllNotes();
#ifdef _WIN32
    probe::leave();
    require(!trace.allocations && !trace.deallocations,"Drum callback performed heap work");
#endif
    require(one->logicalVoices()==128,"Voice limit failed");

    channel.pluginState=writeDrumKit(factory);
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(doc,base,48000);
    std::vector<float> live(48000*2);
    engine->process(live.data(),48000);
    require(peak(live)>.001f,"Engine did not route the drum sample");
    require(peak(live)<=.80001f,"Unity drum pad added gain to a mastered sample");
    exportWav(doc,base,out/"hit.wav",48000,nullptr,.25);
    const auto wave=SampleAsset::load(out/"hit.wav");
    require(wave.stereo.size()>=live.size(),"Drum WAV truncated");
    for(std::size_t i=0;i<live.size();++i)require(std::abs(live[i]-wave.stereo[i])<1e-6,"Drum WAV differs from playback");
    std::cout<<"32 pads, 5 samples, layers, choke, gate, 128 voices, portable kit, project, relink and WAV verified\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
