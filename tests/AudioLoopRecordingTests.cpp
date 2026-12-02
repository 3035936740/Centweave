// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AudioLoopRecording.h"
#include "core/ChannelEdit.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "engine/AudioInputBridge.h"
#include "engine/AudioRecorder.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <fstream>
#include <iostream>
using namespace cw;
using Json=nlohmann::json;
void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid loop take operation accepted");}
void writeWav(const std::filesystem::path &path,unsigned rate,const std::vector<float> &pcm){
    SF_INFO info{};info.samplerate=int(rate);info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open(path.string().c_str(),SFM_WRITE,&info);check(file,"WAV creation failed");
    const auto written=sf_writef_float(file,pcm.data(),pcm.size()/2);sf_close(file);check(written==sf_count_t(pcm.size()/2),"WAV write truncated");
}
void writeProject(const std::filesystem::path &path,const Json &j){
    const auto payload=j.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,path.string().c_str(),0),"ZIP init failed");
    const bool okay=mz_zip_writer_add_mem(&zip,"document.json",payload.data(),payload.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(okay,"ZIP write failed");
}
void writeJson(const std::filesystem::path &path,const Json &j){std::ofstream f(path,std::ios::binary);f<<j.dump();check(bool(f),"Checkpoint fixture write failed");}
Document blank(){auto d=demoDocument();for(auto &p:d.patterns){p.notes.clear();p.midiControls.clear();}d.clips.clear();d.channels.resize(1);d.channels[0].kind="sampler";d.channels[0].asset.clear();d.loopRange=true;d.loopStart=Beat(2);d.loopEnd=Beat(35,16);return d;}
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");const auto root=std::filesystem::absolute(argv[1])/newId();std::filesystem::create_directories(root);
    unsigned cases=0,regions=0;
    for(unsigned rate:{44100u,48000u,96000u})for(bool ramp:{false,true})for(int advance:{-17,0,17})for(unsigned block:{17u,64u,256u,511u}){
        auto d=blank();if(ramp)d.tempo={{newId(),Beat(0),90,true},{newId(),Beat(4),150,false}};
        const auto loop=compileAudioRecordingLoop(d,rate);check(loop.frames>100,"Loop fixture too short");
        const auto count=std::uint64_t(std::int64_t(loop.frames*2+loop.frames/2)+advance);
        const auto wav=root/("capture-"+std::to_string(cases)+".wav");auto snapshot=wav;snapshot+=".cwv";saveProject(d,snapshot);
        // Distinct deterministic source values expose skipped/duplicated boundaries and cross-pass reads.
        std::vector<float> input((count+block)*2);for(std::size_t i=0;i<input.size()/2;++i){input[i*2]=float((i*37)%1021)/2048;input[i*2+1]=-float((i*13)%509)/1024;}
        auto engine=std::make_unique<AudioEngine>();engine->prepare(d,root,rate);engine->setLoop(true);engine->seek(loop.firstFrame);
        AudioInputBridge bridge(*engine,rate,2);AudioRecorder recorder(wav,rate,2,count,131072,{loop.startBeat,pathToUtf8(snapshot.filename()),0,advance,true,loop});bridge.attachRecorder(&recorder);
        std::vector<float> output(block*2);std::uint64_t cursor=0;
        while(cursor<count){const auto n=unsigned(std::min<std::uint64_t>(block,count-cursor));bridge.process(input.data()+cursor*2,output.data(),n);cursor+=n;}
        check(engine->position()==loop.firstFrame+count%loop.frames,"Accompaniment loop boundary drifted");
        recorder.finish();const auto captured=SampleAsset::load(wav);check(captured.frames()==count,"Continuous capture frame count changed");
        check(std::equal(captured.stereo.begin(),captured.stereo.end(),input.begin()),"Continuous capture skipped/duplicated input");
        auto group=splitRecordedAudioLoop(loadProject(snapshot),loop,rate,count,advance);check(group.regions.size()==3 && group.selected==2,"Full and partial pass grouping failed");
        auto edited=d;auto &channel=edited.channels[0];channel.asset=pathToUtf8(wav);channel.recordedTakes=group;
        channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
        for(unsigned pass=0;pass<group.regions.size();++pass){
            const auto &r=group.regions[pass];check(r.pass==pass && r.frames>=2,"Pass identity or length changed");
            const auto musical=std::int64_t(r.firstFrame)-advance;check(musical>=0 && std::uint64_t(musical)/loop.frames==pass,"Compensation selected wrong source pass");
            const auto offset=std::uint64_t(musical)%loop.frames;
            check(r.frames==std::min(count-r.firstFrame,loop.frames-offset),"Pass source boundary incorrect");
            const TempoMap tempo(d);const auto a=offset?tempo.beatAt(double(loop.firstFrame+offset)/rate):loop.startBeat;
            const auto b=offset+r.frames==loop.frames?loop.endBeat:tempo.beatAt(double(loop.firstFrame+offset+r.frames)/rate);
            check(std::abs(r.offset.value()-(a-loop.startBeat))<2e-9 && std::abs(r.length.value()-(b-a))<2e-9,"Tempo-ramp take placement is inaccurate");
            selectRecordedAudioTake(edited,0,pass);check(edited.channels.size()==1 && edited.patterns.back().notes.size()==1,"Selecting pass duplicated channels/notes");
            const auto slice=root/("reference-"+std::to_string(cases)+".wav");std::vector<float> pcm(input.begin()+r.firstFrame*2,input.begin()+(r.firstFrame+r.frames)*2);writeWav(slice,rate,pcm);
            auto settings=edited.channels[0].sampler;auto referenceSettings=settings;referenceSettings.startSeconds=referenceSettings.endSeconds=0;
            SamplerInstrument actual(wav,rate,settings),reference(slice,rate,referenceSettings);check(actual.noteOn(1,440,1) && reference.noteOn(1,440,1),"Take note rejected");
            std::vector<float> actualAudio((r.frames+3)*2),expected(actualAudio.size());actual.render(actualAudio.data(),int(r.frames+3));reference.render(expected.data(),int(r.frames+3));
            check(actualAudio==expected,"Selected take differs from independent sliced-WAV reference");++regions;
            if(cases==0){
                auto expectedDocument=edited;expectedDocument.channels[0].recordedTakes.reset();expectedDocument.channels[0].asset=pathToUtf8(slice);expectedDocument.channels[0].sampler=referenceSettings;
                auto playback=std::make_unique<AudioEngine>(),referencePlayback=std::make_unique<AudioEngine>();playback->prepare(edited,root,rate);referencePlayback->prepare(expectedDocument,root,rate);
                playback->seek(loop.firstFrame);referencePlayback->seek(loop.firstFrame);std::vector<float> heard((loop.frames+8)*2),referenceHeard(heard.size());
                playback->process(heard.data(),int(loop.frames+8));referencePlayback->process(referenceHeard.data(),int(loop.frames+8));check(heard==referenceHeard,"Arranged take differs from independent sliced-WAV playback");
            }
        }
        History history;const auto before=edited;removeRecordedAudioTake(edited,0);history.commit(before,edited);check(edited.channels[0].recordedTakes->regions.size()==2 && history.undo(edited) && edited==before && history.redo(edited),"Take removal undo/redo failed");
        const auto project=root/("loop-"+std::to_string(cases)+".cwv");saveProject(edited,project);check(loadProject(project)==edited && Json::parse(documentJson(edited))["formatVersion"]==34,"Loop project did not roundtrip in format 34");
        if(cases==0){
            const auto portable=collectProject(edited,root/"collected",root);auto collected=loadProject(portable);check(collected.channels[0].recordedTakes==edited.channels[0].recordedTakes,"Collection lost inactive takes");
            const auto collectedWav=pathFromUtf8(collected.channels[0].asset);const auto resolved=collectedWav.is_absolute()?collectedWav:portable.parent_path()/collectedWav;check(SampleAsset::load(resolved).stereo==captured.stereo,"Collection trimmed the original WAV");
            const auto recovered=recoverRecording(recordingJournalPath(wav),root/"recovered.wav");check(recovered.loop==loop && recovered.rate==rate && recovered.compensationFrames==advance && recovered.snapshot==snapshot,"Recovery lost loop provenance");
            const auto again=splitRecordedAudioLoop(loadProject(recovered.snapshot),*recovered.loop,recovered.rate,recovered.frames,recovered.compensationFrames);check(again.regions.size()==group.regions.size(),"Recovered take pass count changed");
            for(std::size_t i=0;i<again.regions.size();++i){auto a=again.regions[i],b=group.regions[i];a.id=b.id;check(a==b,"Recovery changed source boundaries");}
            auto json=Json::parse(documentJson(edited));json["formatVersion"]=33;writeProject(root/"old.cwv",json);rejects([&]{loadProject(root/"old.cwv");});
            json=Json::parse(documentJson(edited));json["channels"][0]["recordedTakes"]["regions"][0]["pass"]=512;writeProject(root/"bad-pass.cwv",json);rejects([&]{loadProject(root/"bad-pass.cwv");});
            json["channels"][0]["recordedTakes"]["regions"][0]["firstFrame"]=-1;writeProject(root/"negative.cwv",json);rejects([&]{loadProject(root/"negative.cwv");});
            auto bad=edited;bad.channels[0].kind="sf2";rejects([&]{validate(bad);});bad=edited;bad.channels[0].recordedTakes->noteId=d.patterns[0].id; // Recreated note would collide with an existing pattern.
            const auto original=bad;rejects([&]{selectRecordedAudioTake(bad,0,0);});check(bad==original,"Failed take selection changed project");
            auto checkpoint=Json::parse(std::ifstream(recordingJournalPath(wav)));const auto originalCheckpoint=checkpoint;checkpoint["version"]=2;writeJson(recordingJournalPath(wav),checkpoint);rejects([&]{readRecordingTake(recordingJournalPath(wav));});writeJson(recordingJournalPath(wav),originalCheckpoint);
            auto mismatch=d;mismatch.loopEnd=Beat(3);rejects([&]{splitRecordedAudioLoop(mismatch,loop,rate,count,advance);});
            auto cleared=edited;cleared.patterns.erase(std::remove_if(cleared.patterns.begin(),cleared.patterns.end(),[&](const auto &p){return p.id==group.patternId;}),cleared.patterns.end());cleared.clips.clear();selectRecordedAudioTake(cleared,0,0);validate(cleared);check(!cleared.clips.empty(),"Deleted canonical clip not recreated");
        }
        ++cases;
    }
    for(bool manual:{false,true})for(unsigned tail:{17u,4517u}){
        auto doc=blank();const auto origin=compileAudioRecordingLoop(doc,48000);const auto cut=origin.frames*2+origin.frames/2;
        const auto maximum=cut+tail+(manual?1000:0);const auto path=root/("tail-"+std::to_string(manual)+"-"+std::to_string(tail)+".wav");
        auto engine=std::make_unique<AudioEngine>();engine->prepare(doc,root,48000);engine->setLoop(true);engine->seek(origin.firstFrame);AudioInputBridge bridge(*engine,48000,2);
        AudioRecorder recorder(path,48000,2,maximum,131072);bridge.attachRecorder(&recorder,{0,maximum},{maximum-tail,tail});
        std::vector<float> input((cut+tail+512)*2),output(input.size());for(std::size_t i=0;i<input.size();++i)input[i]=float(i%1301)/4096;
        bridge.process(input.data(),output.data(),unsigned(cut));if(manual)check(bridge.requestPostroll(),"Manual loop tail request rejected");
        bridge.process(input.data()+cut*2,output.data(),unsigned(tail+512));recorder.finish();
        check(recorder.frames()==cut+tail && engine->position()==origin.firstFrame+cut%origin.frames,"Loop tail changed cut position or capture length");
        const auto recorded=SampleAsset::load(path);check(std::equal(recorded.stereo.begin(),recorded.stereo.end(),input.begin()),"Loop tail lost input samples");
        const auto takes=splitRecordedAudioLoop(doc,origin,48000,recorder.frames(),tail);check(takes.regions.size()==3 && takes.regions[0].firstFrame==tail && takes.regions.back().frames==origin.frames/2,"Loop latency tail changed musical passes");
    }
    auto d=blank();d.loopStart=Beat(0);d.loopEnd=Beat(1,12000);const auto tiny=compileAudioRecordingLoop(d,48000);check(tiny.frames==2 && loopRecordingLimit(tiny,0,2000)==1024,"512-pass recording bound incorrect");
    check(splitRecordedAudioLoop(d,tiny,48000,1024,0).regions.size()==512,"512 passes not retained");rejects([&]{splitRecordedAudioLoop(d,tiny,48000,1026,0);});
    check(loopRecordingLimit(tiny,17,2000)==1041 && loopRecordingLimit(tiny,-17,2000)==1007,"Compensation not included in capacity bound");
    auto normal=blank();auto loop=compileAudioRecordingLoop(normal,48000);auto one=splitRecordedAudioLoop(normal,loop,48000,loop.frames+1,0);check(one.regions.size()==1,"One-frame tail should remain only in raw WAV");
    rejects([&]{compileAudioRecordingLoop(normal,0);});rejects([&]{splitRecordedAudioLoop(normal,loop,48000,2,17);});
    auto oneDoc=normal;oneDoc.channels[0].recordedTakes=one;selectRecordedAudioTake(oneDoc,0,0);const auto unchanged=oneDoc;rejects([&]{removeRecordedAudioTake(oneDoc,0);});check(oneDoc==unchanged,"Last-take refusal changed project");
    std::cout<<"PASS loop audio: "<<cases<<" capture/rate/tempo/compensation/block cases, "<<regions<<" independent sliced-audio references; versioned save, collection, undo, recovery and bounds\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
