// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/NativeSourceStaging.h"
#include "instruments/BuiltinFactory.h"
#include "engine/PlaybackCompiler.h"
#include "plugins/RemoteInstrument.h"
#include "platform/MiniaudioBackend.h"
#include <condition_variable>
#include <mutex>
#include <future>
static void nativeSourceSwapTests(const std::filesystem::path &out,const std::filesystem::path &sf2,const std::filesystem::path &plugin){
    auto base=[&]{Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(plugin);d.channels[0].gain=1;d.channels[0].mixer=1;d.patterns[0].notes={{"native-held",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,431},.7,d.channels[0].id}};d.clips[0].length=Beat(8);return d;};
    auto render=[](AudioEngine &e,unsigned n){std::vector<float> v(n*2);e.process(v.data(),n);return v;};
    auto state=[&](double value){auto seed=makePlugin(plugin,48000,0,{});seed->setParameter(0,value);return capturePluginState(*seed);};
    auto prepare=[&](AudioEngine &engine,NativeSourceStaging &bank,PlaybackCompiler &compiler,const Document &before,const Document &after){
        auto context=engine.playbackCompileContext();context.allowNative=true;
        for(std::size_t i=0;i<after.channels.size();++i)if(!sameInstrumentSource(before.channels[i],after.channels[i]) && !isBuiltinInstrument(after.channels[i]))context.nativeSources[i]=bank.request(after.channels[i],context.sourceRoot,context.rate,context.offline,context.workerExecutable);
        const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),context);
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(12);
        for(;;){bank.pump();if(auto result=compiler.take()){check(result->ticket==ticket,"Wrong native source ticket");return result;}if(std::chrono::steady_clock::now()>=until){bank.cancelUnclaimed();compiler.cancel();throw std::runtime_error("Native preparation deadline");}std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    };
    auto seed=makePlugin(plugin,48000,0,{});const auto module=GetModuleHandleW(plugin.c_str());
    auto policy=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
    auto lifecycle=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_lifecycle"));
    check(policy && lifecycle,"Native fixture exports missing");
    struct ResetPolicy {unsigned (*fn)(unsigned);~ResetPolicy(){fn(0);}}reset{policy};policy(0);
    test("Native source staging defers SDK creation, cancels on GUI and rejects cross-thread ownership",[&]{
        NativeSourceStaging bank;auto d=base();const auto live=lifecycle(0),wrong=lifecycle(2);auto a=bank.request(d.channels[0],out,48000,false,{});
        bank.pump();check(a->phase.load()==PreparedPluginSource::Phase::Pending && lifecycle(0)==live,"SDK creation was not deferred");
        bank.cancelUnclaimed();bank.pump();check(a->phase.load()==PreparedPluginSource::Phase::Canceled && lifecycle(0)==live,"Canceled source created an SDK instance");a.reset();bank.pump();
        auto b=bank.request(d.channels[0],out,48000,false,{});bank.pump();bank.pump();check(b->phase.load()==PreparedPluginSource::Phase::Ready && lifecycle(0)==live+1,"Native preparation failed");
        check(bank.request(d.channels[0],out,48000,false,{})==b,"Identical pending source reloaded");
        auto rejected=std::async(std::launch::async,[&]{try{b->claim();return false;}catch(const std::logic_error &){return true;}});check(rejected.get(),"Worker claimed GUI SDK object");
        bank.cancelUnclaimed();check(lifecycle(0)==live && lifecycle(2)==wrong,"Canceled native object destroyed on wrong thread");
        {PlaybackCompiler compiler;auto engine=std::make_unique<AudioEngine>();engine->prepare(d,out,48000);auto after=d;after.channels[0].pluginState=state(.6);auto context=engine->playbackCompileContext();context.allowNative=true;context.nativeSources[0]=bank.request(after.channels[0],out,48000,false,{});compiler.submit(std::make_shared<const Document>(d),std::make_shared<const Document>(after),context);bank.cancelUnclaimed();compiler.cancel();} // Join must not require a GUI pump.
    });
    test("CLAP source warmup and fade match independent old/new renderers with old timeline events",[&]{
        auto before=base();before.channels[0].pluginState=state(.2);before.patterns[0].notes[0].duration=Beat::fromDouble(24031./24000);before.patterns[0].notes.push_back({"old-later",Beat::fromDouble(24031./24000),Beat(3),Pitch{PitchBinding::AbsoluteHz,567},.4,before.channels[0].id});
        auto after=before;after.channels[0].pluginState=state(.6);after.patterns[0].notes[1].pitch.value=601;
        NativeSourceStaging bank;auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
        for(auto *e:{actual.get(),old.get()}){e->prepare(before,out,48000);render(*e,24000);}fresh->prepare(after,out,48000);fresh->seek(24000);
        const auto owner=actual->instrument(0);PlaybackCompiler compiler;auto result=prepare(*actual,bank,compiler,before,after);check(result->error.empty() && result->update,"Native worker compile failed: "+result->error);check(!result->update->sources[0].instrument && result->update->sources[0].native,"Worker owns an SDK object before GUI publication");
        check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Native publication rejected");const auto a=render(*actual,640),b=render(*old,640),c=render(*fresh,640);
        double difference=0;for(unsigned frame=0;frame<640;++frame){const double alpha=frame<64?0:std::min(1.,double(frame-63)/256);for(unsigned side=0;side<2;++side)difference=std::max(difference,std::abs(a[2*frame+side]-(b[2*frame+side]*(1-alpha)+c[2*frame+side]*alpha)));}
        near(difference,0,2e-6,"Warm/fade lost old timeline or altered new source timing");check(actual->instrument(0)==owner && actual->position()==24640,"Native owner reclaimed on audio thread");actual->mainThreadTick();bank.pump();check(actual->instrument(0)!=owner && !actual->playbackUpdatePending() && !actual->takePluginProcessingError() && actual->latencyFrames()==64,"Native transition failed to retire");
    });
    test("Native replacement preserves outgoing live parameters at only the Undo/Redo source boundary",[&]{
        auto before=base();before.channels[0].pluginState=state(.2);auto after=before;after.channels[0].pluginState=state(.6);History history;history.commit(before,after);auto document=after;
        NativeSourceStaging bank;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);e->instrument(0)->setParameter(0,.81);render(*e,24000);PlaybackCompiler compiler;
        auto apply=[&](const Document &a,const Document &b){auto r=prepare(*e,bank,compiler,a,b);check(r->error.empty() && r->update,"History source compile failed");check(e->queueCompiledPlayback(r->update,r->generation)==PlaybackQueueResult::Queued,"History source publication failed");render(*e,512);e->mainThreadTick();std::string error;e->preserveRetiredSourceStates(history,document,error);check(error.empty(),"Outgoing state capture failed: "+error);};
        apply(before,after);near(e->instrument(0)->parameters()[0].value,.6,1e-6,"Requested state overwritten by outgoing state");e->instrument(0)->setParameter(0,.67);render(*e,16);
        auto leaving=document;check(history.undo(document),"Source Undo absent");auto restored=makePlugin(plugin,48000,0,document.channels[0].pluginState);near(restored->parameters()[0].value,.81,1e-6,"Undo lost outgoing native parameter");apply(leaving,document);near(e->instrument(0)->parameters()[0].value,.81,1e-6,"Undo source did not restore live state");
        leaving=document;check(history.redo(document),"Source Redo absent");apply(leaving,document);near(e->instrument(0)->parameters()[0].value,.67,1e-6,"Redo lost outgoing target parameter");
        auto first=before,second=before;first.channels[0].pluginState=state(.1);History edges;edges.commit(first,second);edges.commit(second,after);auto current=after;check(edges.preserveSourceBoundary(current,second.channels[0],after.channels[0],state(.9)),"Source edge not found");check(edges.undo(current),"Source edge undo missing");auto parameterBefore=current;check(edges.undo(current) && current==first,"Source capture rewrote earlier parameter history");
    });
    test("Repeated A/B source selections preserve the current redo edge instead of an older identical edge",[&]{
        auto a=base(),b=a;b.channels[0].pluginState=state(.6);a.channels[0].pluginState=state(.2);History history;history.commit(a,b);history.commit(b,a);history.commit(a,b);auto current=b;check(history.undo(current) && current==a,"Repeated source Undo fixture");const auto live=state(.9);check(history.preserveSourceBoundary(current,b.channels[0],a.channels[0],live),"Repeated source edge absent");check(history.redo(current) && current.channels[0].pluginState==live,"Repeated source capture patched an older undo edge");check(history.undo(current) && current==a,"Repeated source selected wrong previous state");check(history.undo(current) && current==b,"Repeated source capture rewrote older source history");
    });
    test("Native outputs reorder grow and disappear by stable IDs during source transitions",[&]{
        policy(262144|2097152);auto before=base();before.channels[0].pluginOutputIds={100,101,102};before.channels[0].pluginOutputRoutes={-1,2,1};before.mixer[1].muted=true;
        NativeSourceStaging bank;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);auto initial=render(*e,128);near(initial[0],.125*Note::velocityPlaybackGain,1e-7,"Initial output route");near(initial[1],-.25*Note::velocityPlaybackGain,1e-7,"Initial output stereo");const auto latency=e->latencyFrames();PlaybackCompiler compiler;
        policy(262144|2097152|1048576);auto after=before;after.channels[0].pluginState=state(.6);auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Reordered source compile failed");check(result->update->sources[0].routes==std::vector<int>({-1,1,2}),"Reordered routes were assigned by index");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Reordered publication");auto audio=render(*e,512);for(unsigned frame=320;frame<512;++frame){near(audio[2*frame],.125*Note::velocityPlaybackGain,1e-7,"Reordered source output changed");near(audio[2*frame+1],-.25*Note::velocityPlaybackGain,1e-7,"Reordered stereo changed");}e->mainThreadTick();bank.pump();
        const auto full=e->playbackCompileContext().primaryHistory;
        const auto pathBytes=std::uint64_t(primaryHistoryReserveFrames)*2*sizeof(float);
        check(full.sourceBytes[0]==3*pathBytes,"Reordered source lost its three reserved histories");
        before=after;policy(0);after.channels[0].pluginState=state(.5);result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update->sources[0].routes==std::vector<int>({-1}),"Removed ports not retained as inactive routes");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Removed port publication");audio=render(*e,512);for(unsigned i=640;i<audio.size();++i)near(audio[i],0,1e-7,"Removed output leaked to another route");e->mainThreadTick();bank.pump();
        const auto shrunk=e->playbackCompileContext().primaryHistory;
        check(shrunk.sourceBytes[0]==pathBytes && shrunk.bytes+2*pathBytes==full.bytes,"Removed outputs retained delay storage");
        before=after;policy(262144|2097152);after.channels[0].pluginState=state(.4);result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update->sources[0].routes==std::vector<int>({-1,2,1}),"Reappearing output IDs lost routes");
        const auto &incoming=result->update->sources[0];
        check(incoming.delayHistoryBytes==3*pathBytes &&
              std::all_of(incoming.delays->begin(),incoming.delays->begin()+3,[](const auto &delay){
                  return delay.delayFrames()==0 && delay.capacityFrames()==primaryHistoryReserveFrames;
              }),"Replacement prepared zero latency without reusable history");
        auto limited=e->playbackCompileContext();limited.allowNative=true;
        limited.primaryHistory.bytes=primaryHistoryByteBudget;limited.nativeSources[0]=incoming.native;
        bool refused=false;
        try{(void)compilePlaybackChange(before,after,limited);}
        catch(const std::runtime_error &error){refused=std::string_view(error.what()).find("memory budget")!=std::string_view::npos;}
        check(refused && e->playbackCompileContext().primaryHistory.bytes==shrunk.bytes,
              "Over-budget history preparation affected the live graph");
        check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Growing port publication");render(*e,512);e->mainThreadTick();check(e->latencyFrames()==latency && !e->takePluginProcessingError() && e->playbackCompileContext().primaryHistory.bytes==full.bytes,"Output switch rebuilt latency graph or lost its histories");policy(0);
    });
    test("Native latency budget, unsupported automation and staged faults preserve original instances",[&]{
        NativeSourceStaging bank;auto before=base();before.channels[0].kind="sf2";before.channels[0].asset=pathToUtf8(sf2);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);render(*e,2000);const auto owner=e->instrument(0);auto after=base();after.channels[0].id=before.channels[0].id;after.patterns=before.patterns;after.clips=before.clips;PlaybackCompiler compiler;
        auto result=prepare(*e,bank,compiler,before,after);check(!result->error.empty() && result->error.find("latency budget")!=std::string::npos && !result->update,"Larger native source silently changed PDC");check(e->instrument(0)==owner && !e->takePluginProcessingError(),"Rejected source disturbed old source");
        before=base();e->prepare(before,out,48000);after=before;after.channels[0].pluginState=state(.6);
        auto saved=after;e->captureStates(saved);check(saved.channels[0].pluginState==after.channels[0].pluginState,"Save overwrote a requested native state with the outgoing instance");
        auto current=before;e->instrument(0)->setParameter(0,.25);render(*e,32);e->captureStates(current);e->instrument(0)->setParameter(0,.35);render(*e,32);e->captureStates(current);auto restored=makePlugin(plugin,48000,0,current.channels[0].pluginState);near(restored->parameters()[0].value,.35,1e-6,"Repeated Save lost updated live state");
        {
            const auto differentRoot=std::filesystem::absolute(out/"alternate-plugin-root");
            std::filesystem::create_directories(differentRoot);
            std::filesystem::copy_file(plugin,differentRoot/plugin.filename(),std::filesystem::copy_options::overwrite_existing);
            auto relative=after;relative.channels[0].asset=pathToUtf8(plugin.filename());
            auto context=e->playbackCompileContext();context.allowNative=true;
            context.nativeSources[0]=bank.request(relative.channels[0],differentRoot,context.rate,context.offline,context.workerExecutable,context.bridgeFrames);
            bank.pump();bank.pump();
            check(context.nativeSources[0]->phase.load()==PreparedPluginSource::Phase::Ready,"Alternate-root fixture did not load its relative plugin");
            const auto originalSource=e->instrument(0);const auto originalFrame=e->position();
            bool refused=false;
            try{compilePlaybackChange(before,relative,context);}
            catch(const std::runtime_error &error){refused=std::string(error.what()).find("resource root")!=std::string::npos;}
            check(refused,"Replacement accepted a relative plugin prepared from a different project root");
            const auto continued=render(*e,256);
            check(e->instrument(0)==originalSource && e->position()==originalFrame+256 &&
                  !e->playbackUpdatePending() && !e->takePluginProcessingError() &&
                  std::any_of(continued.begin(),continued.end(),[](float value){return std::abs(value)>1e-5f;}),
                  "Rejected resource root disturbed the original playing source");
            bank.cancelUnclaimed();
        }
        result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Staged fault fixture prepare");bank.cancelUnclaimed();rejects([&]{e->queueCompiledPlayback(result->update,result->generation);});check(!e->playbackUpdatePending(),"Canceled stage published");
        auto context=e->playbackCompileContext();context.allowNative=true;after.channels[0].kind="sampler";after.channels[0].asset.clear();after.channels[0].pluginState.clear();check(compatiblePlaybackUpdate(before,after,true),"Native to builtin was unnecessarily rejected");auto builtin=compilePlaybackChange(before,after,context);check(builtin && e->queueCompiledPlayback(builtin,context.generation)==PlaybackQueueResult::Queued,"Native to builtin publication failed");render(*e,512);e->mainThreadTick();check(e->sourceMatches(0,after.channels[0]),"Native to builtin did not finish");
    });
    test("Native automation remains bound and incompatible replacement parameters are rejected",[&]{
        policy(0);auto before=base();before.channels[0].pluginState=state(.2);before.automation={{"native-automation",before.channels[0].id,"plugin:0",true,false,{{"a",Beat(0),.2},{"b",Beat(4),.4}}}};
        NativeSourceStaging bank;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);render(*e,12000);auto after=before;after.channels[0].pluginState=state(.6);PlaybackCompiler compiler;auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Compatible native automation refused");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Automated source publication");render(*e,512);e->mainThreadTick();near(e->instrument(0)->parameters()[0].value,.2+.2*(12511./96000),.0001,"Replacement failed to read original parameter curve");
        policy(268435456);before=after;after.channels[0].pluginState=state(.8);result=prepare(*e,bank,compiler,before,after);check(!result->error.empty() && !result->update,"Read-only replacement silently accepted automation");check(e->sourceMatches(0,before.channels[0]) && !e->takePluginProcessingError(),"Incompatible automation replaced playing source");policy(0);
    });
    test("Installed RasterTone and Magical8bitPlug2 VST3 sources switch without resetting another track",[&]{
        const std::array<std::filesystem::path,2> paths={L"C:/Program Files/Common Files/VST3/RasterTone.vst3",L"C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3"};
        const auto wave=std::filesystem::absolute(out/"native-partner.wav");{SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *f=sf_open(wave.string().c_str(),SFM_WRITE,&info);check(f,"Partner WAV open");std::vector<float> values(48000);for(unsigned i=0;i<values.size();++i)values[i]=float(.1*std::sin(i*2*std::numbers::pi*440/48000));check(sf_writef_float(f,values.data(),values.size())==values.size(),"Partner WAV write");sf_close(f);}
        auto before=base();before.channels[0].pan=-1;Channel partner;partner.id="native-partner";partner.kind="sampler";partner.asset=pathToUtf8(wave);partner.sampler.loop=true;partner.sampler.rootHz=440;partner.pan=1;partner.mixer=1;before.channels.push_back(partner);before.patterns[0].notes.push_back({"partner-note",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,660},.5,partner.id});
        NativeSourceStaging bank;auto e=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();for(auto *a:{e.get(),reference.get()}){a->prepare(before,out,48000);render(*a,12000);}PlaybackCompiler compiler;const auto untouched=e->instrument(1);const auto latency=e->latencyFrames();
        for(const auto &path:paths){if(!std::filesystem::exists(path)){std::cout<<"SKIP unavailable native source "<<pathToUtf8(path)<<"\n";continue;}
            auto after=before;after.channels[0].kind="vst3";after.channels[0].asset=pathToUtf8(path);after.channels[0].pluginState.clear();auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Installed VST3 preparation: "+result->error);check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Installed VST3 source publication");auto actual=render(*e,4096),expected=render(*reference,4096);e->mainThreadTick();bank.pump();double peak=0;for(unsigned i=0;i<4096;++i){near(actual[2*i+1],expected[2*i+1],1e-6,"Unchanged track phase was reset by VST3 replacement");check(std::isfinite(actual[2*i]),"Installed VST3 emitted non-finite audio");if(i>=512)peak=std::max(peak,std::abs(double(actual[2*i])));}check(peak>1e-5 && e->instrument(1)==untouched && e->latencyFrames()==latency && !e->takePluginProcessingError(),"Installed VST3 switch silent, failed, or rebuilt other sources");std::cout<<"VERIFIED native source VST3 "<<pathToUtf8(path)<<" peak="<<peak<<"\n";
            result=prepare(*e,bank,compiler,after,before);check(result->error.empty() && result->update,"VST3-to-CLAP preparation: "+result->error);check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"VST3-to-CLAP publication");actual=render(*e,512);expected=render(*reference,512);e->mainThreadTick();bank.pump();for(unsigned i=0;i<512;++i)near(actual[2*i+1],expected[2*i+1],1e-6,"Unchanged track phase reset while returning to CLAP");check(!e->takePluginProcessingError(),"VST3-to-CLAP runtime failed");
        }
    });
    test("Outgoing native processing/state failures do not stop a healthy replacement",[&]{
        const auto other=std::filesystem::absolute(out/"NativeIndependent.clap");std::filesystem::copy_file(plugin,other,std::filesystem::copy_options::overwrite_existing);
        NativeSourceStaging bank;auto before=base();before.channels[0].pluginState=state(.2);auto after=before;after.channels[0].asset=pathToUtf8(other);after.channels[0].pluginState=state(.6);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);render(*e,256);PlaybackCompiler compiler;auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Independent source prepare");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Independent source publication");policy(64);render(*e,128);check(e->takePreviousSourceError() && !e->takePluginProcessingError(),"Outgoing fault was attributed to healthy replacement");render(*e,512);e->mainThreadTick();bank.pump();check(!e->playbackUpdatePending() && !e->takePluginProcessingError() && e->instrument(0)->logicalVoices()==1,"Outgoing fault stopped replacement");policy(0);
        // A new instance failing during warmup must instead request safe stop.
        result=prepare(*e,bank,compiler,after,before);check(result->error.empty() && result->update,"Incoming failure source prepare");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Incoming failure publication");policy(64);render(*e,128);check(e->takePluginProcessingError(),"Incoming processing fault was swallowed");e->stopProcessing();e->reset();policy(0);
        e->prepare(before,out,48000);e->instrument(0)->setParameter(0,.81);render(*e,256);result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"State refusal source prepare");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"State refusal publication");policy(32);render(*e,512);e->mainThreadTick();History history;history.commit(before,after);std::string error;auto document=after;e->preserveRetiredSourceStates(history,document,error);check(!error.empty() && !e->takePluginProcessingError() && document==after,"State refusal was hidden or replaced requested state");policy(0);
    });
    test("Source transitions during postroll do not trigger the old timeline's future notes",[&]{
        auto before=base();before.channels[0].pluginState=state(.2);before.patterns[0].notes.push_back({"old-postroll-future",Beat::fromDouble(12020./24000),Beat(1),Pitch{PitchBinding::AbsoluteHz,660},.5,before.channels[0].id});auto after=before;after.channels[0].pluginState=state(.6);
        NativeSourceStaging bank;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);render(*e,12000);auto *old=e->instrument(0);PlaybackCompiler compiler;auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Postroll source preparation");auto *next=result->update->sources[0].native->active;check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Postroll source publication");render(*e,1);e->beginPostroll();render(*e,128);check(!old->logicalVoices() && !next->logicalVoices(),"Postroll triggered future timeline notes during source fade");render(*e,512);e->mainThreadTick();check(!e->takePluginProcessingError() && !e->playbackUpdatePending(),"Postroll source transition did not retire");
    });
    test("Native SDK destruction and stop remain on GUI/audio owners across a partial transition",[&]{
        struct AudioThread {
            std::mutex mutex;std::condition_variable cv;std::function<void()> task;bool quit=false;std::thread thread;
            AudioThread():thread([&]{std::unique_lock lock(mutex);for(;;){cv.wait(lock,[&]{return quit || bool(task);});if(quit)return;auto fn=std::move(task);lock.unlock();fn();lock.lock();}}){}
            void run(std::function<void()> fn){auto done=std::make_shared<std::promise<void>>();auto ready=done->get_future();{std::lock_guard lock(mutex);task=[fn=std::move(fn),done]{try{fn();done->set_value();}catch(...){done->set_exception(std::current_exception());}};}cv.notify_one();ready.get();}
            ~AudioThread(){{std::lock_guard lock(mutex);quit=true;}cv.notify_one();thread.join();}
        } audio;
        const auto wrongDestroy=lifecycle(2),wrongStop=lifecycle(3),live=lifecycle(0);NativeSourceStaging bank;
        {auto before=base(),after=before;after.channels[0].pluginState=state(.6);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000);audio.run([&]{render(*e,24000);});PlaybackCompiler compiler;auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Threaded preparation failed");check(e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Threaded publication failed");audio.run([&]{render(*e,97);e->stopProcessing();});e->reset();bank.pump();check(e->sourceMatches(0,after.channels[0]) && !e->playbackUpdatePending(),"Stopped partial transition not reclaimed");}
        bank.pump();check(lifecycle(0)==live && lifecycle(2)==wrongDestroy && lifecycle(3)==wrongStop,"Native instance stopped/destroyed on wrong owner");
    });
    test("Isolated CLAP source replacement uses independent worker and preserves held microtonal voices",[&]{
        const auto worker=std::filesystem::path(CW_APP_PATH);check(std::filesystem::exists(worker),"Worker executable missing");
        NativeSourceStaging bank;auto before=base();before.channels[0].pluginState=state(.3);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true,worker);render(*e,24000);check(e->previewNote((std::uint64_t(1)<<63)+1,0,437,.5,true),"Remote held note queue");render(*e,256);auto after=before;after.channels[0].pluginState=state(.7);PlaybackCompiler compiler;const auto latency=e->latencyFrames();auto result=prepare(*e,bank,compiler,before,after);check(result->error.empty() && result->update,"Isolated source preparation failed: "+result->error);check(result->update->sourceWarmFrames==latency && e->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Isolated source budget wrong");render(*e,latency+512);e->mainThreadTick();bank.pump();check(!e->playbackUpdatePending() && !e->takePluginProcessingError() && e->instrument(0)->logicalVoices()==2 && e->latencyFrames()==latency,"Isolated source lost independent held voices");check(e->previewNote((std::uint64_t(1)<<63)+1,0,437,0,false),"Remote held release queue");render(*e,1024);check(e->instrument(0)->logicalVoices()==1,"Remote held note stuck after source adoption");
    });
}

static void realControlledSourceSwapTests(const std::filesystem::path &out,
                                         const std::filesystem::path &plugin,
                                         const std::filesystem::path &replacement={},bool looping=false,
                                         bool useDevice=false,bool isolatedOnly=false) {
    const char *name=looping?"VST3 module replacement adopts on a loop boundary and preserves sustain":
        replacement.empty()?"FAMISYNTH-II replaces its preset during a held note with scheduled CC":
                            "Live VST3 module replacement preserves a held note and scheduled CC";
    test(name,[&] {
        check(std::filesystem::exists(plugin),"FAMISYNTH-II module is missing");
        constexpr unsigned rate=48000, block=256, future=96000, end=114688;
        constexpr unsigned loopStart=10240,loopEnd=122880,loopSpan=loopEnd-loopStart;
        const unsigned captureEnd=looping?loopEnd+loopSpan+end-loopStart:end;
        constexpr unsigned volumeParameter=38;
        auto preset=[&](double value,double accepted,const std::filesystem::path &worker){
            auto make=[&](const std::string &state){
                return worker.empty()?makePlugin(plugin,rate,0,state):makeRemotePlugin(worker,plugin,rate,0,state);
            };
            auto source=make({});
            source->setParameter(volumeParameter,value);
            const auto snapshot=captureSuspendedProjectPluginState(*source);
            constexpr std::string_view prefix="cwv-plugin-state:";
            check(snapshot.starts_with(prefix),"Missing plugin snapshot envelope");
            auto legacy=nlohmann::json::parse(snapshot.substr(prefix.size()));
            auto &parameters=legacy.at("parameters");
            const auto found=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.at("id")==volumeParameter;});
            check(found!=parameters.end(),"Volume parameter is missing from snapshot");
            near(found->at("value").get<double>(),accepted,1e-5,"Snapshot stored the unquantized volume");
            (*found)["value"]=value;
            for(const auto &saved:{snapshot,std::string(prefix)+legacy.dump()}){
                auto reopened=make(saved);
                const auto restored=reopened->parameters();
                const auto gain=std::find_if(restored.begin(),restored.end(),[](const auto &p){return p.id==volumeParameter;});
                check(gain!=restored.end(),"Volume parameter is missing after restore");
                near(gain->value,accepted,1e-5,"Preset did not restore the accepted controller value");
            }
            std::cout<<"FAMISYNTH-II parameter 38 isolated="<<!worker.empty()<<" requested="<<value
                     <<" saved/restored="<<accepted<<" (current and legacy)\n";
            return snapshot;
        };
        const auto wave=std::filesystem::absolute(out/"controlled-source-partner.wav");
        {
            SF_INFO info{};
            info.samplerate=rate;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
            auto *file=sf_open(wave.string().c_str(),SFM_WRITE,&info);
            check(file,"Could not open reference sampler asset");
            std::array<float,1200> samples{};
            for(unsigned i=0;i<samples.size();++i)
                samples[i]=float(.1*std::sin(i*2*std::numbers::pi/120));
            const auto written=sf_writef_float(file,samples.data(),samples.size());
            sf_close(file);
            check(written==samples.size(),"Could not write reference sampler asset");
        }

        Document before;before.masterGain=1;before.bpm=120;
        if(looping){
            check(!replacement.empty(),"Loop playback requires a second module");
            before.loopRange=true;
            before.loopStart=Beat(loopStart,rate/2);before.loopEnd=Beat(loopEnd,rate/2);
        }
        auto &channel=before.channels.front();
        channel.kind="vst3";channel.asset=pathToUtf8(plugin);
        channel.pan=-1;channel.gain=1;
        auto &clip=before.clips.front();
        clip.length=Beat(6);clip.sourceOffset=Beat(1,100);clip.repeat=false;
        const auto beat=[&](unsigned frame){return Beat(frame+rate/200,rate/2);};
        auto &pattern=before.patterns.front();
        pattern.notes={{"real-source-held",beat(2048),Beat(5),{PitchBinding::AbsoluteHz,440},.8,channel.id}};
        pattern.midiControls={{"past-volume",beat(0),channel.id,0,7,22,false},
                              {"future-volume",beat(future),channel.id,0,7,127,false}};
        if(!replacement.empty()){
            // Dexed responds to sustain. Its default preset does not change
            // this held note's level in response to the fixture's CC7.
            pattern.notes.front().duration=Beat(7,2);
            pattern.midiControls={{"past-sustain",beat(0),channel.id,0,64,127,false},
                                  {"future-sustain-release",beat(future),channel.id,0,64,0,false}};
        }
        if(looping)pattern.notes.push_back({"held-at-wrap",beat(106496),Beat(2),
            {PitchBinding::AbsoluteHz,523.25},.65,channel.id});
        Channel partner;
        partner.id="real-source-partner";partner.kind="sampler";partner.asset=pathToUtf8(wave);
        partner.pan=1;partner.gain=1;partner.sampler.loop=true;partner.sampler.rootHz=400;
        partner.mixer=channel.mixer;
        before.channels.push_back(partner);
        pattern.notes.push_back({"real-source-partner-held",beat(0),Beat(6),
                                 {PitchBinding::AbsoluteHz,411},.7,partner.id});
        for(bool isolated:{false,true}){
            if(isolatedOnly && !isolated)continue;
            const auto worker=isolated?std::filesystem::path(CW_APP_PATH):std::filesystem::path{};
            before.channels.front().pluginState=preset(.82,.875,worker);
            auto after=before;
            auto &target=after.channels.front();
            if(replacement.empty())target.pluginState=preset(.59,.625,worker);
            else{
                target.asset=pathToUtf8(replacement);
                target.pluginState.clear();
            }
            check(!sameInstrumentSource(before.channels.front(),target),"Replacement source did not change");
            auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            const auto publication=std::make_shared<LoopPlaybackPublication>();
            std::vector<float> pcm(captureEnd*2);
            struct CapturedAudio final:AudioCallbackObserver {
                std::vector<float> &pcm;
                const LoopPlaybackPublication &publication;
                std::optional<std::pair<unsigned,unsigned>> adoptedBlock;
                std::atomic<unsigned> written{0};
                std::array<unsigned,12> openingFrames{};
                std::array<std::uint64_t,12> openingNs{};
                std::atomic<unsigned> openingCount{0};
                bool rendered=false;
                CapturedAudio(std::vector<float> &samples,const LoopPlaybackPublication &receipt)
                    :pcm(samples),publication(receipt){}
                void enter() noexcept override {rendered=false;}
                void previewClock(const PreviewClockBlock &,std::uint64_t now) noexcept override {
                    rendered=true;
                    const auto slot=openingCount.load(std::memory_order_relaxed);
                    if(slot<openingNs.size())openingNs[slot]=now;
                }
                void leave(float *output,std::uint32_t frames) noexcept override {
                    if(rendered){
                        const auto slot=openingCount.load(std::memory_order_relaxed);
                        if(slot<openingFrames.size()){
                            openingFrames[slot]=frames;
                            openingCount.store(slot+1,std::memory_order_release);
                        }
                        const auto at=written.load(std::memory_order_relaxed);
                        if(!adoptedBlock && publication.phase()==LoopPlaybackPublication::Phase::Adopted)
                            adoptedBlock=std::pair{at,at+frames};
                        const auto count=std::min<std::size_t>(frames,pcm.size()/2-at);
                        std::copy_n(output,count*2,pcm.data()+at*2);
                        written.store(at+unsigned(count),std::memory_order_release);
                    }
                    std::fill_n(output,std::size_t(frames)*2,0.f);
                }
            } observed(pcm,*publication);
            auto device=useDevice?std::make_unique<MiniaudioBackend>(*actual):nullptr;
            if(device)check(device->sampleRate()==rate,"Source replacement device fixture needs 48 kHz");
            const unsigned bridge=device?device->pluginBridgeFrames():512;
            const unsigned service=device?device->playbackServiceFrames():0;
            const unsigned period=device?device->period():block;
            actual->setLoop(looping);reference->setLoop(looping);
            actual->prepare(before,out,rate,false,worker,bridge);
            reference->prepare(before,out,rate,false,worker,bridge);
            if(device){
                actual->seek(0,service);
                reference->seek(0,service);
                device->enableTiming(true);
                device->attachObserver(&observed);
            }
            check(actual->hasPreparedProgramSource(0),"Control history did not create a private receiver");
            const auto generation=actual->playbackGeneration(); const auto latency=actual->latencyFrames();
            const auto *original=actual->instrument(0),*untouched=actual->instrument(1);
            const auto *timeline=actual->renderInstrument(0);
            // Plugin metadata calls belong to the stopped or detached control owner.
            const auto oldParameters=reference->instrument(0)->parameters();
            unsigned frame=0;
            double partnerPeak=0;
            const auto captureDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            auto comparePartner=[&](unsigned begin,unsigned count,const float *expected){
                for(unsigned i=0;i<count;++i){
                    check(std::isfinite(pcm[(begin+i)*2]),"Plugin emitted a nonfinite sample");
                    const auto delta=double(pcm[(begin+i)*2+1])-expected[i*2+1];
                    if(!(std::abs(delta)<=1e-6))
                        throw std::runtime_error("Replacement changed the other track at frame "+std::to_string(begin+i)+
                                                 " delta="+std::to_string(delta));
                    partnerPeak=std::max(partnerPeak,std::abs(double(expected[i*2+1])));
                }
            };
            auto step=[&]{
                if(device){
                    check(std::chrono::steady_clock::now()<captureDeadline && device->running(),
                          "WASAPI playback stopped making progress");
                    frame=observed.written.load(std::memory_order_acquire);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }else{
                    std::array<float,block*2> expected{};
                    actual->process(pcm.data()+frame*2,block);
                    reference->process(expected.data(),block);
                    comparePartner(frame,block,expected.data());
                    frame+=block;
                    reference->mainThreadTick();
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                }
                actual->mainThreadTick();
                if(actual->takePluginProcessingError()){
                    if(device){
                        std::cout<<"WASAPI startup service="<<service<<" bridge="<<bridge<<" period="<<period;
                        const auto count=observed.openingCount.load(std::memory_order_acquire);
                        for(unsigned i=0;i<count;++i)
                            std::cout<<" ["<<observed.openingFrames[i]<<'/'<<(observed.openingNs[i]-observed.openingNs[0])<<" ns]";
                        std::cout<<std::endl;
                    }
                    throw std::runtime_error("Playing source failed at captured frame "+std::to_string(frame)+
                        " (transport "+std::to_string(actual->position())+"): "+actual->processingErrorReason());
                }
                check(!reference->takePluginProcessingError(),"Reference source failed before comparison");
            };
            if(device)device->start();
            while(frame<12000)step();

            NativeSourceStaging bank;
            PlaybackCompiler compiler;
            auto context=actual->playbackCompileContext();context.allowNative=true;
            context.nativeSources[0]=bank.request(after.channels.front(),context.sourceRoot,
                context.rate,context.offline,context.workerExecutable,context.bridgeFrames);
            check(compiler.submit(std::make_shared<const Document>(before),
                                  std::make_shared<const Document>(after),context)!=0,"Could not submit preset edit");
            const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(12);
            std::unique_ptr<PlaybackCompiler::Result> compiled;
            while(!(compiled=compiler.take())){
                bank.pump();
                check(frame<32000,"Playback advanced too far while staging the real source");
                step();
                if(std::chrono::steady_clock::now()>=timeout){
                    bank.cancelUnclaimed();compiler.cancel();
                    throw std::runtime_error("Real preset preparation timed out");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            check(compiled->error.empty() && compiled->update && compiled->update->programSourceReplacementMask==1 &&
                  compiled->update->loopBoundary==looping,
                  "Controlled preset did not enter the playback-pool replacement path: "+compiled->error);
            compiled->update->loopPublication=publication;
            unsigned adoption=0;
            for(;;){
                // The test owns the audio callback, so nothing can consume the pending plan here.
                auto *published=compiled->update.get();
                const auto result=actual->queueCompiledPlayback(compiled->update,compiled->generation);
                if(result==PlaybackQueueResult::Queued){
                    if(looping)adoption=loopEnd;
                    else{
                        check(bool(published->adoptionTime),"Preset did not get a scheduled handoff");
                        adoption=unsigned(published->adoptionTime->frame);
                    }
                    break;
                }
                check(result==PlaybackQueueResult::Busy,"Real preset publication rejected: "+std::to_string(int(result)));
                check(std::chrono::steady_clock::now()<timeout,"Real preset publication timed out");
                check(frame+block<future,"Playback advanced past the real preset deadline");
                step();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if(looping && !device){
                while(frame<loopEnd-2*period)step();
                check(actual->instrument(0)==original && publication->phase()==LoopPlaybackPublication::Phase::Queued,
                      "Loop replacement adopted before the boundary");
                while(frame<loopEnd+2*period)step();
                check(publication->phase()==LoopPlaybackPublication::Phase::Adopted &&
                      actual->sourceMatches(0,target),"Loop replacement missed the boundary");
            }
            while(frame<captureEnd)step();
            if(device){
                check(device->stop(),"Could not stop the WASAPI source replacement run");
                actual->mainThreadTick();
                const auto timing=device->callbackTiming();
                const auto events=device->deviceEvents();
                const auto adopted=observed.adoptedBlock.value_or(std::pair{UINT32_MAX,UINT32_MAX});
                std::cout<<"WASAPI loop publication phase="<<int(publication->phase())
                         <<" adoptedInCallback=["<<adopted.first<<','<<adopted.second<<")"<<std::endl;
                check(publication->phase()==LoopPlaybackPublication::Phase::Adopted &&
                      adopted.first<=loopEnd && loopEnd<adopted.second,
                      "Loop replacement did not adopt in the WASAPI callback containing the first boundary");
                std::cout<<"CROSS_SOURCE_WASAPI device="<<device->name()<<" isolated="<<isolated
                         <<" rate="<<rate<<" period="<<period<<" bridge="<<bridge<<" callbacks="<<timing.callbacks
                         <<" overBudget="<<timing.overBudget<<'\n';
                check(timing.coherent && timing.callbacks && !timing.invalid && !timing.overBudget &&
                      events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                      "WASAPI source replacement missed a callback budget or changed device session");
                for(unsigned at=0;at<captureEnd;at+=block){
                    std::array<float,block*2> expected{};
                    reference->process(expected.data(),block);
                    reference->mainThreadTick();
                    comparePartner(at,block,expected.data());
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                }
            }
            bank.pump();
            const auto position=actual->position();
            const bool atEnd=position>=end && position<=end+(device?4*period:0);
            check((looping || adoption+latency+4096<future) && actual->instrument(0)!=original &&
                  actual->sourceMatches(0,after.channels.front()) && actual->instrument(1)==untouched &&
                  actual->renderInstrument(0)==timeline && actual->latencyFrames()==latency && actual->playbackGeneration()==generation &&
                  atEnd && !actual->playbackUpdatePending() && !actual->takePlanRejection(),
                  "Controlled preset did not settle continuously with unchanged transport and PDC");
            auto rms=[](const std::vector<float> &audio,unsigned start,unsigned len){
                double square=0;
                for(unsigned i=start;i<start+len;++i)square+=double(audio[i*2])*audio[i*2];
                return std::sqrt(square/len);
            };
            const unsigned secondPassOffset=looping?loopEnd-loopStart:0;
            const unsigned volumeWindow=secondPassOffset+future+latency+2048;
            const auto oldLevel=rms(pcm,looping?loopEnd-4096:8192,2048);
            const auto heldLevel=rms(pcm,adoption+latency+2048,2048);
            const auto raisedLevel=rms(pcm,volumeWindow,4096);
            std::cout<<"REAL CONTROLLED SOURCE loop="<<looping<<" isolated="<<isolated<<" adoption="<<adoption
                     <<" latency="<<latency<<" left RMS old/held/after-control="<<oldLevel<<'/'<<heldLevel<<'/'<<raisedLevel
                     <<" companion peak="<<partnerPeak<<" frames="<<captureEnd<<'\n';
            check(partnerPeak>1e-4 && oldLevel>1e-5 && heldLevel>1e-5,
                  "Held note was missing before or after replacement");
            if(replacement.empty())check(raisedLevel>heldLevel*2,"Updated CC7 did not change FAMISYNTH-II output");
            else{
                auto control=std::make_unique<AudioEngine>();
                std::array<double,2> expected{};
                for(bool withCc:{false,true}){
                    auto independent=after;
                    if(!withCc)independent.patterns.front().midiControls.pop_back();
                    control->setLoop(looping);
                    control->prepare(independent,out,rate,false,worker,bridge);
                    if(device)control->seek(0,service);
                    std::vector<float> audio(captureEnd*2);
                    for(unsigned at=0;at<captureEnd;at+=block){
                        control->process(audio.data()+at*2,block);
                        control->mainThreadTick();
                        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                        check(!control->takePluginProcessingError(),"Independent module playback failed");
                    }
                    expected[withCc]=rms(audio,volumeWindow,4096);
                    if(looping && withCc){
                        const unsigned nextHeld=loopEnd+loopSpan+latency+2048;
                        const auto referenceHeld=rms(audio,nextHeld,2048);
                        const auto nextReleased=rms(pcm,volumeWindow+loopSpan,4096);
                        check(referenceHeld>1e-4 && std::abs(rms(pcm,nextHeld,2048)-referenceHeld)<referenceHeld*.05 &&
                              std::abs(nextReleased-rms(audio,volumeWindow+loopSpan,4096))<1e-5,
                              "The new module's next loop lost its held note or pedal release");
                    }
                }
                std::cout<<"Cc reference without/with event="<<expected[0]<<'/'<<expected[1]<<'\n';
                check(expected[0]>1e-4 && expected[1]<expected[0]*.8 &&
                      std::abs(raisedLevel-expected[1])<expected[0]*.05,
                      "Replacement did not track the incoming module's independent sustain reference");
                const auto newParameters=actual->instrument(0)->parameters();
                const bool newParameter=std::any_of(newParameters.begin(),newParameters.end(),[&](const auto &parameter){
                    return !parameter.readOnly && actual->instrument(0)->supportsParameterAutomation(parameter.id) &&
                        std::none_of(oldParameters.begin(),oldParameters.end(),[&](const auto &old){return old.id==parameter.id;}) &&
                        timeline->supportsParameterAutomation(parameter.id);
                });
                check(newParameter,"Playback receiver did not expose the new module's parameter capabilities");
                actual->seek(future-latency-2048);
                std::vector<float> sought(8192*2);
                for(unsigned at=0;at<8192;at+=block){
                    actual->process(sought.data()+at*2,block);
                    actual->mainThreadTick();
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                    check(!actual->takePluginProcessingError(),"Replacement module failed after seek");
                }
                check(rms(sought,1024,1024)>1e-3,"Replacement module did not render after seek");
            }
        }
    });
}
