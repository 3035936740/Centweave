// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <chrono>
#include <thread>
#include <iostream>
#include <cmath>
using namespace cw;
static void check(bool b,const char *why){if(!b)throw std::runtime_error(why);}
static Document song(const std::filesystem::path &plugin,bool clap,bool opaque,unsigned mode,const std::filesystem::path &sample){
    Document d;d.masterGain=1;d.channels[0].kind=clap?"clap":"vst3";d.channels[0].asset=pathToUtf8(plugin);d.channels[0].gain=1;d.channels[0].mixer=1;
    auto &p=d.patterns[0];p.midiCaptureId="future-controls";
    auto cc=[&](const char *id,unsigned frame,unsigned channel,unsigned value,unsigned order){MidiControlEvent e;e.id=id;e.at=Beat(frame,24000);e.orderAt=e.at;e.order=order;e.channelId=d.channels[0].id;e.midiChannel=channel;e.controller=7;e.value=value;p.midiControls.push_back(e);};
    cc("initial",0,2,90,1);cc("program",32,2,0,3);p.midiControls.back().kind=MidiControlKind::ProgramChange;p.midiControls.back().controller=clap?5:3;
    cc("future-value",1024,2,51,6);cc("future-delete",1408,11,40,7);cc("future-move",2000,2,80,8);
    for(unsigned i=0;i<2;++i){Note n;n.id="held-"+std::to_string(i);n.start=Beat(64,24000);n.duration=Beat(4096,24000);n.channelId=d.channels[0].id;n.midiChannel=i?11:2;n.velocity=i?.5:.7;n.pitch.value=i?567:431;n.midiCaptureId=p.midiCaptureId;n.midiOrder=4+i;n.midiOrderAt=n.start;p.notes.push_back(n);}
    if(opaque)p.midiSysEx={{"opaque-root",Beat{},d.channels[0].id,{0xf0,0x7d,3,7,0xf7},2,Beat{}},{"opaque-later",Beat(2048,24000),d.channels[0].id,{0xf0,0x7d,4,9,0xf7},9,Beat(2048,24000)}};
    d.clips[0].length=Beat(8192,24000);d.clips[0].loopLength=d.clips[0].length;
    if(mode==1){d.clips[0].sourceOffset=Beat(16,24000);d.clips[0].length=Beat(8176,24000);}
    if(mode==2){d.clips[0].repeat=true;d.clips[0].length=Beat(16384,24000);}
    if(mode==3){d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(8192,24000);}
    if(mode==4){
        Channel native;native.id="native-track";native.kind="sampler";native.asset=pathToUtf8(sample);native.gain=1;native.mixer=2;native.sampler.loop=true;native.sampler.attack=native.sampler.decay=native.sampler.release=0;d.channels.push_back(native);
        Note n;n.id="native-held";n.channelId=native.id;n.duration=Beat(8192,24000);n.pitch.value=431;n.velocity=.3;p.notes.push_back(n);
        MidiControlEvent e;e.id="native-initial";e.channelId=native.id;e.controller=7;e.value=100;e.order=20;p.midiControls.push_back(e);
        e.id="native-future";e.at=Beat(1024,24000);e.orderAt=e.at;e.order=21;e.value=60;p.midiControls.push_back(e);
    }
    std::stable_sort(p.midiControls.begin(),p.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
    return d;
}
static Document edited(Document d){auto &p=d.patterns[0];
    for(auto &e:p.midiControls){if(e.id=="future-value")e.value=23;if(e.id=="future-move"){e.at=Beat(1800,24000);e.order=0;e.orderAt=Beat{};}if(e.id=="native-future")e.value=30;}
    std::erase_if(p.midiControls,[](const auto &e){return e.id=="future-delete";});
    MidiControlEvent e;e.id="future-add";e.at=Beat(1536,24000);e.orderAt=e.at;e.order=10;e.channelId=d.channels[0].id;e.midiChannel=11;e.controller=7;e.value=70;p.midiControls.push_back(e);
    std::stable_sort(p.midiControls.begin(),p.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
    p.notes[0].duration=Beat(6144,24000);return d;
}
static std::unique_ptr<PlaybackCompiler::Result> compile(PlaybackCompiler &compiler,const Document &a,const Document &b,PlaybackCompileContext context){
    const auto ticket=compiler.submit(std::make_shared<const Document>(a),std::make_shared<const Document>(b),context);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    for(;;){if(auto result=compiler.take();result && result->ticket==ticket)return result;check(std::chrono::steady_clock::now()<deadline,"Future-control compiler timed out");std::this_thread::yield();}
}
static int realPluginControls(const std::filesystem::path &host,const std::filesystem::path &clap,
                              const std::filesystem::path &vst3,const std::filesystem::path &root){
    std::filesystem::create_directories(root);
    for(const auto &plugin:{clap,vst3})for(bool isolated:{false,true})
    for(const std::string_view edit:{"value","add","move","delete"}){
        const auto worker=isolated?host:std::filesystem::path{};
        Document before;
        before.masterGain=1;
        auto &channel=before.channels.front();
        channel.kind=plugin.extension()==".clap"?"clap":"vst3";
        channel.asset=pathToUtf8(plugin);
        channel.gain=1;
        channel.mixer=0;
        auto &pattern=before.patterns.front();
        Note note;
        note.id="played-note";
        note.channelId=channel.id;
        note.duration=Beat(4096,24000);
        note.pitch.value=440;
        note.velocity=.85;
        note.midiChannel=0;
        pattern.notes={note};
        pattern.midiControls={
            {"volume-at-start",Beat{},channel.id,0,7,110,false},
            {"sustain-down",Beat(1024,24000),channel.id,0,64,127,false},
            {"future-pedal",Beat(6144,24000),channel.id,0,64,127,false},
            {"sustain-up",Beat(12288,24000),channel.id,0,64,0,false}
        };
        before.clips.front().length=Beat(24576,24000);
        auto &controls=pattern.midiControls;
        if(edit=="add")controls.erase(controls.begin()+2);
        if(edit=="move")controls[2].at=Beat(8192,24000);
        if(edit=="move" || edit=="delete")controls[2].value=0;
        auto after=before;
        auto &editedControls=after.patterns.front().midiControls;
        if(edit=="value")editedControls[2].value=0;
        if(edit=="add")editedControls.insert(editedControls.begin()+2,
            {"future-pedal",Beat(6144,24000),channel.id,0,64,0,false});
        if(edit=="move")editedControls[2].at=Beat(6144,24000);
        if(edit=="delete")editedControls.erase(editedControls.begin()+2);
        auto live=std::make_unique<AudioEngine>();
        auto expected=std::make_unique<AudioEngine>();
        auto unedited=std::make_unique<AudioEngine>();
        live->prepare(before,root,48000,false,worker,768);
        expected->prepare(after,root,48000,false,worker,768);
        unedited->prepare(before,root,48000,false,worker,768);
        const auto latency=live->latencyFrames();
        check(expected->latencyFrames()==latency && unedited->latencyFrames()==latency,
              "Real-plugin reference has different latency");
        const auto *identity=live->renderInstrument(0);
        const auto generation=live->playbackGeneration();
        const auto prepared=live->hasPreparedProgramSource(0);
        check(channel.kind!="vst3" || !prepared,"Dexed VST3 did not exercise an ordinary plugin track");
        PlaybackCompiler compiler;
        double error=0,editEnergy=0,signalEnergy=0;
        for(unsigned frame=0;frame<16384;frame+=256){
            if(frame==2048){
                auto result=compile(compiler,before,after,live->playbackCompileContext());
                if(!result->error.empty())std::cerr<<result->error<<'\n';
                check(result->update && result->update->futureMidiMask==1,
                      "Real-plugin CC edit did not compile as a future update");
                check(live->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                      "Real-plugin future CC edit was refused");
            }
            std::array<float,512> actual{},reference{},old{};
            live->mainThreadTick();
            live->process(actual.data(),256);
            expected->process(reference.data(),256);
            unedited->process(old.data(),256);
            check(!live->takePluginProcessingError() && !expected->takePluginProcessingError() &&
                  !unedited->takePluginProcessingError(),"Real-plugin CC case stopped rendering");
            check(live->position()==frame+256 && live->playbackGeneration()==generation &&
                  live->renderInstrument(0)==identity,"Real-plugin CC edit restarted playback");
            for(unsigned sample=0;sample<actual.size();++sample){
                check(std::isfinite(actual[sample]) && std::isfinite(reference[sample]) && std::isfinite(old[sample]),
                      "Nonfinite real-plugin audio");
                error=std::max(error,std::abs(double(actual[sample])-reference[sample]));
                if(frame>=6144+latency && frame<12288+latency){
                    const auto difference=double(reference[sample])-old[sample];
                    editEnergy+=difference*difference;
                    signalEnergy+=double(reference[sample])*reference[sample];
                }
            }
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        live->mainThreadTick();
        const bool rejected=live->takePlanRejection();
        check(!rejected && !live->playbackUpdatePending(),"Real-plugin CC edit did not finish");
        auto pastEdit=compilePlaybackChange(after,before,live->playbackCompileContext());
        check(!pastEdit || live->queueCompiledPlayback(pastEdit,generation)==PlaybackQueueResult::Unsafe,
              "Real-plugin CC path rewrote an already played event");
        std::cout<<"REAL_FUTURE_CC plugin="<<channel.kind<<" isolated="<<isolated<<" prepared="<<prepared
                 <<" edit="<<edit<<" latency="<<latency
                 <<" samples=32768 maxAbsError="<<error<<" editEnergy="<<editEnergy<<" signalEnergy="<<signalEnergy
                 <<" samePlayback=1"<<std::endl;
        check(signalEnergy>1e-6 && editEnergy>1e-6,"Real-plugin case did not test audible sustained CC");
        // Dexed's fixed-point output can differ by one 16-bit sample step.
        check(error<=1.0/32768+1e-7,"Real-plugin live edit differs from the fresh edited project");
        live->stopProcessing();expected->stopProcessing();unedited->stopProcessing();
    }
    return 0;
}
int main(int argc,char **argv){try{
    if(argc==6 && std::string_view(argv[5])=="--real-cc")
        return realPluginControls(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),
                                  std::filesystem::absolute(argv[3]),std::filesystem::absolute(argv[4]));
    check(argc==5 || (argc==6 && (std::string_view(argv[5])=="--last-only" || std::string_view(argv[5])=="--source-only")),"host CLAP VST3 output required");const bool sourceOnly=argc==6 && std::string_view(argv[5])=="--source-only";const bool lastOnly=argc==6;const auto root=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(root);
    const auto sample=root/"native.wav";SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);check(file,"Cannot write native reference sample");std::array<float,4096> wave{};for(unsigned i=0;i<wave.size();++i)wave[i]=float(.1*std::sin(i*6.283185307179586*440/48000));check(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Native sample write failed");sf_close(file);
    unsigned cases=0;std::size_t samples=0;
    if(!lastOnly || sourceOnly){
        for(unsigned kind=0;kind<2;++kind)for(bool remote:{false,true}){
            const auto worker=remote?std::filesystem::absolute(argv[1]):std::filesystem::path{};
            auto before=song(std::filesystem::absolute(argv[2+kind]),!kind,false,0,sample);
            before.channels[0].pan=1;
            Channel source;source.id="replacement-partner";source.kind="sampler";source.asset=pathToUtf8(sample);
            source.pan=-1;source.gain=1;source.mixer=1;source.sampler.loop=true;
            before.channels.push_back(source);
            Note partner;partner.id="replacement-note";partner.channelId=source.id;partner.duration=Beat(8192,24000);
            partner.pitch.value=440;partner.velocity=.3;before.patterns[0].notes.push_back(partner);
            auto follow=before.patterns[0].midiControls.back();follow.id="follow-up";follow.at=Beat(6000,24000);
            follow.orderAt=follow.at;follow.order=30;follow.midiChannel=2;follow.value=73;
            before.patterns[0].midiControls.push_back(follow);
            auto after=before;after.channels[1].sampler.reverse=true;
            for(auto &event:after.patterns[0].midiControls)if(event.id=="future-value")event.value=23;
            auto final=after;
            for(auto &event:final.patterns[0].midiControls)if(event.id=="follow-up")event.value=17;

            auto engine=std::make_unique<AudioEngine>(),original=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            engine->prepare(before,root,48000,true,worker);original->prepare(before,root,48000,true,worker);
            reference->prepare(final,root,48000,true,worker);
            std::array<float,512> a{},b{},c{};
            auto process=[&](unsigned count){
                engine->process(a.data(),count);original->process(b.data(),count);reference->process(c.data(),count);
                check(!engine->takePluginProcessingError() && !original->takePluginProcessingError() &&
                      !reference->takePluginProcessingError(),"Source/CC combination processing failed");
            };
            process(128);
            const auto identity=engine->renderInstrument(0);const auto generation=engine->playbackGeneration();
            PlaybackCompiler compiler;
            auto result=compile(compiler,before,after,engine->playbackCompileContext());
            if(!result->error.empty())std::cerr<<result->error<<'\n';
            check(result->update && result->update->sourceMask==2 && result->update->futureMidiMask==1 &&
                  result->update->replacementMidi,"Combined source and future CC update was not compiled");
            check(result->update->replacementMidi->events==result->update->plan.midiEvents,
                  "Source replacement overwrote the newly compiled future CC cache");
            const auto warm=result->update->sourceWarmFrames;
            check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                  "Combined source and future CC update was not queued");
            unsigned elapsed=0;
            probe::Allocations trace;
            while(elapsed<warm+256+17){
                const auto count=std::min(127u,warm+256+17-elapsed);
                probe::enter(&trace);engine->process(a.data(),count);probe::leave();
                original->process(b.data(),count);reference->process(c.data(),count);
                for(unsigned frame=0;frame<count;++frame){
                    const auto relative=elapsed+frame;
                    const double mix=relative<warm?0.:std::min(1.,double(relative-warm+1)/256);
                    check(std::abs(a[2*frame]-(b[2*frame]*(1-mix)+c[2*frame]*mix))<3e-6,
                          "Combined update changed the source crossfade");
                    check(std::abs(a[2*frame+1]-c[2*frame+1])<3e-6,
                          "Combined update disturbed the plugin CC stream");
                    samples+=2;
                }
                elapsed+=count;
            }
            engine->mainThreadTick();
            check(!engine->playbackUpdatePending() && engine->renderInstrument(0)==identity &&
                  engine->playbackGeneration()==generation,"Combined update failed to retire or rebuilt the plugin");
            const auto cached=engine->playbackCompileContext();
            check(cached.midi && cached.midi->events==compilePlayback(after,48000).midiEvents,
                  "Published MIDI cache did not retain the first CC edit");
            auto next=compile(compiler,after,final,cached);
            check(next->update && next->error.empty(),"Source/CC adoption made the next edit stale");
            check(engine->queueCompiledPlayback(next->update,next->generation)==PlaybackQueueResult::Queued,
                  "Follow-up future CC edit failed after source adoption");
            for(unsigned remaining=10000;remaining;){
                const auto count=std::min(127u,remaining);
                probe::enter(&trace);engine->process(a.data(),count);probe::leave();
                reference->process(c.data(),count);
                for(unsigned i=0;i<2*count;++i){
                    check(std::abs(a[i]-c[i])<3e-6,"Follow-up source/CC output differs from the final reference");
                    ++samples;
                }
                remaining-=count;
            }
            engine->mainThreadTick();
            check(engine->renderInstrument(0)==identity && engine->playbackGeneration()==generation &&
                  !engine->takePlanRejection() && !engine->takePluginProcessingError() &&
                  !engine->playbackUpdatePending() && !trace.allocations && !trace.deallocations,
                  "Source/CC follow-up changed ownership, failed or allocated on audio");
            ++cases;
            std::cout<<"SOURCE_FUTURE_CC kind="<<kind<<" remote="<<remote
                     <<" warm="<<warm<<" subsequentEdit=1 samePlugin=1 hotNew=0 hotDelete=0\n";
        }
        std::cout<<"PASS "<<cases<<" source replacements with independent future plugin CC, "
                 <<samples<<" reference samples and follow-up edit\n";
        if(sourceOnly)return 0;
    }
    for(unsigned kind=0;kind<(lastOnly?0u:2u);++kind)for(bool remote:{false,true})for(bool opaque:{false,true})for(unsigned mode=0;mode<5;++mode){
        const auto worker=remote?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto before=song(std::filesystem::absolute(argv[2+kind]),!kind,opaque,mode,sample),after=edited(before);
        check(compatiblePlaybackDocuments(before,after),"Future plugin CC edit rejected by graph");
        auto changed=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();changed->prepare(before,root,48000,true,worker);reference->prepare(after,root,48000,true,worker);
        if(mode==3){changed->setLoop(true);reference->setLoop(true);}
        auto *identity=changed->renderInstrument(0);const auto generation=changed->playbackGeneration();probe::Allocations trace;
        auto compare=[&](unsigned frames){std::exception_ptr error;std::thread audio([&]{try{std::array<float,512> a{},b{};
            for(unsigned at=0;at<frames;){const auto n=std::min(127u,frames-at);probe::enter(&trace);changed->process(a.data(),n);probe::leave();reference->process(b.data(),n);
                check(!changed->takePluginProcessingError() && !reference->takePluginProcessingError(),"Future CC processing failed");
                for(unsigned i=0;i<2*n;++i){if(std::abs(a[i]-b[i])>3e-6){std::cerr<<"AUDIO kind="<<kind<<" remote="<<remote<<" opaque="<<opaque<<" mode="<<mode<<" at="<<at<<" actual="<<a[i]<<" expected="<<b[i]<<'\n';throw std::runtime_error("Future CC/held-note continuation differs from fresh reference");}++samples;}at+=n;
            }changed->stopProcessing();reference->stopProcessing();}catch(...){probe::leave();error=std::current_exception();changed->stopProcessing();reference->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);};
        compare(128);PlaybackCompiler compiler;
        auto queue=[&](const Document &a,const Document &b){auto result=compile(compiler,a,b,changed->playbackCompileContext());
            if(!result->error.empty())std::cerr<<result->error<<'\n';check(result->update && result->error.empty() && result->update->futureMidiMask==1,"Future CC plan not compiled or classified");
            check(changed->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Future CC plan not queued");};
        queue(before,after);compare(16);changed->mainThreadTick();queue(after,before);compare(16);changed->mainThreadTick();queue(before,after);
        compare(mode==3?19000:mode==2?18000:10000);changed->mainThreadTick();
        check(changed->renderInstrument(0)==identity && changed->playbackGeneration()==generation && !changed->takePlanRejection() && !changed->playbackUpdatePending(),"CC update replaced DSP, reset transport or failed");
        check(!trace.allocations && !trace.deallocations,"CC swap/process allocated or destroyed host storage");
        changed->seek(4096);reference->seek(4096);
        auto late=after;for(auto &e:late.patterns[0].midiControls)if(e.id=="future-value")e.value=17;
        auto request=compilePlaybackChange(after,late,changed->playbackCompileContext());check(request && changed->queueCompiledPlayback(request,changed->playbackGeneration())==PlaybackQueueResult::Unsafe,"Already-played CC was silently rewritten");compare(64);
        if(kind){auto bad=after;MidiControlEvent e;e.id="unsupported";e.channelId=bad.channels[0].id;e.at=Beat(6000,24000);e.orderAt=e.at;e.order=30;e.midiChannel=2;e.controller=64;e.value=127;bad.patterns[0].midiControls.push_back(e);
            auto unsupported=compilePlaybackChange(after,bad,changed->playbackCompileContext());check(unsupported && changed->queueCompiledPlayback(unsupported,changed->playbackGeneration())==PlaybackQueueResult::Unsafe,"Unmapped future CC bypassed cached receiver capabilities");compare(64);}
        ++cases;std::cout<<"FUTURE_CC kind="<<kind<<" remote="<<remote<<" opaque="<<opaque<<" mode="<<mode<<" sameDsp=1 undoRedo=1 heldOffEdit=1 hotNewDelete=0\n";
    }
    // Removing the last ordinary CC must publish the context-only cached
    // event list, so the next edit does not fail the stale-plan identity guard.
    for(unsigned kind=0;kind<2;++kind)for(bool remote:{false,true}){
        auto before=song(std::filesystem::absolute(argv[2+kind]),!kind,true,0,sample);
        auto &p=before.patterns[0];std::erase_if(p.midiControls,[](const auto &e){return e.id!="future-value";});
        for(auto &n:p.notes)n.midiChannel=2;
        auto after=before;after.patterns[0].midiControls.clear();
        const auto worker=remote?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        engine->prepare(before,root,48000,true,worker);reference->prepare(after,root,48000,true,worker);
        auto *identity=engine->renderInstrument(0);std::array<float,256> a{},b{};
        engine->process(a.data(),64);reference->process(b.data(),64);
        auto update=compilePlaybackChange(before,after,engine->playbackCompileContext());
        if(!update){const auto a=compilePlayback(before,48000),b=compilePlayback(after,48000);std::cerr<<"LAST graph="<<compatiblePlaybackDocuments(before,after)<<" receivers="<<a.pluginProgramReceivers.size()<<'/'<<b.pluginProgramReceivers.size()<<" histories="<<a.pluginProgramHistories.size()<<'/'<<b.pluginProgramHistories.size()<<" midi="<<a.midiEvents.size()<<'/'<<b.midiEvents.size()<<'\n';}
        check(update && update->replacementMidi && std::none_of(update->replacementMidi->events.begin(),update->replacementMidi->events.end(),[](const auto &e){return e.kind==0;}),"Last future CC remained in the cached MIDI events");
        check(engine->queueCompiledPlayback(update,engine->playbackGeneration())==PlaybackQueueResult::Queued,"Last future CC removal rejected");
        for(unsigned at=0;at<5000;at+=64){engine->process(a.data(),64);reference->process(b.data(),64);for(unsigned i=0;i<128;++i){check(std::abs(a[i]-b[i])<3e-6,"Last CC removal differs from reference");++samples;}}
        engine->mainThreadTick();check(engine->renderInstrument(0)==identity && !engine->takePlanRejection(),"Last CC removal rebuilt or failed");
        auto further=after;further.patterns[0].notes[0].duration=Beat(6144,24000);
        auto follow=compilePlaybackChange(after,further,engine->playbackCompileContext());check(bool(follow),"Empty MIDI cache broke the next note edit");
        ++cases;std::cout<<"FUTURE_CC_LAST kind="<<kind<<" remote="<<remote<<" sameDsp=1 contextOnlyCache=1 subsequentCompile=1\n";
    }
    // A changed CC may be in the musical future but already consumed while
    // preparing a later Program receiver. That private DSP must be rebuilt.
    for(unsigned kind=0;kind<2;++kind){auto before=song(std::filesystem::absolute(argv[2+kind]),!kind,false,0,sample);auto event=before.patterns[0].midiControls[1];event.id="later-program";event.at=Beat(3000,24000);event.orderAt=event.at;event.order=12;event.controller=2;before.patterns[0].midiControls.push_back(event);
        auto after=edited(before);auto engine=std::make_unique<AudioEngine>();engine->prepare(before,root,48000,true);auto rejected=compilePlaybackChange(before,after,engine->playbackCompileContext());check(!rejected,"Changed future Program preparation reused stale prefix");}
    std::cout<<"PASS "<<cases<<" future CC value/add/delete/move and held Note Off edits, "<<samples<<" sample comparisons, plain/SysEx/trim/repeat/transport-loop/mixed-native, rejected past/capability/changed-prefix, host new=0 delete=0\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
