// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PlaybackCompiler.h"
#include "PlaybackCursorEngineTestAccess.h"
#include "../tools/RealtimeAllocationTrace.h"
inline void playbackCompilerTests(const std::filesystem::path &plugin){
    auto base=[] {auto d=demoDocument();d.channels[0].kind="raster";for(auto &p:d.patterns)p.notes.clear();return d;};
    auto wait=[](PlaybackCompiler &compiler,std::uint64_t ticket){const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(8);
        for(;;){if(auto result=compiler.take()){check(result->ticket==ticket,"Superseded playback result leaked");return result;}check(std::chrono::steady_clock::now()<until,"Playback compiler result timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
    test("Initial graph score respects cancellation, device rate and document changes",[&]{
        auto d=base();
        d.channels[0].mixer=1;
        d.patterns[0].notes={{newId(),Beat(1,7),Beat(1),Pitch{PitchBinding::AbsoluteHz,438.75},.65}};
        d.mixer[0].compressorEnabled=true;
        d.automation.push_back({newId(),"","builtin-fx:0:compressor-threshold",true,false,
            {{newId(),Beat{},-40},{newId(),Beat(1,5),-15}}});
        const auto snapshot=std::make_shared<const Document>(d);
        auto stage=[&](bool cancel){
            InitialGraphScore input;
            input.start(snapshot,48000,std::make_shared<std::atomic<bool>>(cancel));
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!input.ready()){
                check(std::chrono::steady_clock::now()<until,"Initial score did not complete");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return input;
        };
        auto render=[&](const Document &score,double rate,InitialGraphScore *initial=nullptr,bool offline=false){
            auto engine=std::make_unique<AudioEngine>();
            engine->enableLiveArrangementMix();
            engine->prepare(score,std::filesystem::path(CW_SOURCE_DIR),rate,offline,{},512,false,
                            directVst3PlaybackProtectionFrames,false,{},{},{},nullptr,nullptr,initial);
            std::vector<float> pcm(2*8192);
            for(int i=0;i<8192;i+=256)engine->process(pcm.data()+2*i,256);
            return pcm;
        };
        const auto reference=render(d,48000);
        auto opened=stage(false);
        check(std::ranges::any_of(reference,[](float x){return x!=0;}) && render(d,48000,&opened)==reference,
              "Staged microtonal note or mixer automation changed PCM");
        auto cancelled=stage(true);
        bool rejected=false;
        try{render(d,48000,&cancelled);}catch(const PlaybackCompileCancelled &){rejected=true;}
        check(rejected,"Opening task was ignored or its cancellation was lost");
        auto stale=stage(false);
        auto later=d;
        later.patterns[0].notes.front().start=Beat(1,4);
        auto changed=render(later,48000);
        check(changed!=reference && render(later,48000,&stale)==changed,"A newer score used a stale opening");
        auto otherRate=render(d,44100);
        check(otherRate!=reference && render(d,44100,&stale)==otherRate,"A new sample rate used the old event frames");
        auto exportOnly=stage(true);
        check(render(d,48000,&exportOnly,true)==render(d,48000,nullptr,true),
              "Offline rendering consumed an unrelated live task");
    });
    test("Playback updates compile on a worker and preserve the synchronous event plan",[&]{
        auto before=std::make_shared<const Document>(base());auto after=std::make_shared<Document>(*before);after->patterns[0].notes={{newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,431},.8}};
        after->patterns[0].notes[0].pitchCurve={{Beat(0),32},{Beat(1,2),57}};after->patterns[0].notes[0].pressureCurve={{Beat(0),.25},{Beat(1,2),.75}};
        auto engine=std::make_unique<AudioEngine>();engine->prepare(*before,std::filesystem::path(CW_SOURCE_DIR),48000);const auto context=engine->playbackCompileContext();
        PlaybackCompiler compiler;const auto ticket=compiler.submit(before,after,context);std::array<float,512> running{};engine->process(running.data(),256);
        auto result=wait(compiler,ticket);check(result->error.empty() && result->update && result->compilerThread!=std::this_thread::get_id(),"Compilation ran on caller or failed");
        check(result->update->plan.events==compilePlayback(*after,48000).events && result->update->safeUntil==144000,"Background plan differs from direct compiler");
        check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued && !result->update,"Compiled plan ownership did not transfer");
        std::cout<<"  compiler thread differs from caller; future update "<<result->milliseconds<<" ms\n";
    });
    test("Releasing a playback graph frees bus buffers and invalidates compiled work",[&]{
        auto document=base();
        document.mixer[0].reverbEnabled=document.mixer[0].limiterEnabled=true;
        auto before=std::make_shared<const Document>(document);
        auto after=std::make_shared<Document>(document);
        after->patterns[0].notes={{newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,431},.8}};
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,std::filesystem::path(CW_SOURCE_DIR),48000);
        const auto latency=engine->latencyFrames();
        check(latency && engine->hasPreparedReverb(0) && engine->hasPreparedLimiter(0),"Missing bus DSP fixture");
        engine->reset();
        check(engine->hasPreparedReverb(0) && engine->hasPreparedLimiter(0),"Ordinary reset discarded bus DSP");
        PlaybackCompiler compiler;
        auto result=wait(compiler,compiler.submit(before,after,engine->playbackCompileContext()));
        check(result->update && result->error.empty(),"Failed to prepare update before releasing playback");
        engine->releasePrepared();
        check(!PlaybackCursorEngineTestAccess::hasBusStorage(*engine) && !engine->latencyFrames(),
              "Released graph retained bus delay or spatial storage");
        check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Stale && result->update,
              "Released graph accepted a pending playback update");
        engine->reset();
        check(!PlaybackCursorEngineTestAccess::hasBusStorage(*engine),"Stopped reset rebuilt released bus DSP");
        engine->prepare(document,std::filesystem::path(CW_SOURCE_DIR),48000);
        check(engine->hasPreparedReverb(0) && engine->hasPreparedLimiter(0) && engine->latencyFrames()==latency,
              "Reopened graph failed to restore bus DSP and latency");
        check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Stale && result->update,
              "Reopened graph adopted work from a released graph");
    });
    test("Allocation failure while submitting preserves the previous playback request",[&]{
        const auto before=std::make_shared<const Document>(base());
        auto after=std::make_shared<Document>(*before);
        after->patterns[0].notes={{newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,431},.8}};
        PlaybackCompileContext context{48000,17,std::make_shared<const PlaybackBindings>()};
        PlaybackCompiler compiler;
        const auto prior=compiler.submit(before,after,context);
        probe::Allocations allocations;
        allocations.failAt=0;
        bool failed=false;
        probe::enter(&allocations);
        try{compiler.submit(before,before,std::move(context));}
        catch(const std::bad_alloc &){failed=true;}
        catch(...){probe::leave();throw;}
        probe::leave();
        check(failed,"Submitting a new request did not report allocation failure");
        auto result=wait(compiler,prior);
        check(result->error.empty() && result->update && result->after==after,
              "Failed submission discarded the previous playback result");
    });
    test("Latest playback request supersedes an in-flight 100000-note compilation and cancellation joins",[&]{
        const auto before=std::make_shared<const Document>(base());auto large=std::make_shared<Document>(*before);large->patterns[0].notes.reserve(100000);large->clips[0].length=Beat(100010);
        for(unsigned i=0;i<100000;++i)large->patterns[0].notes.push_back({"compile-note-"+std::to_string(i),Beat(i+1),Beat(1,4),Pitch{PitchBinding::AbsoluteHz,431},.5});
        auto shortScore=std::make_shared<Document>(*before);shortScore->patterns[0].notes={{newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,442},.8}};
        PlaybackCompileContext context{48000,17,std::make_shared<const PlaybackBindings>()};PlaybackCompiler compiler;
        auto active=[&](PlaybackCompiler &worker,std::uint64_t ticket){const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(worker.runningTicket()!=ticket){check(std::chrono::steady_clock::now()<until,"Large compilation never became active");std::this_thread::yield();}};
        const auto first=compiler.submit(before,large,context);active(compiler,first);const auto latest=compiler.submit(before,shortScore,context);
        auto result=wait(compiler,latest);check(result->error.empty() && result->after==shortScore && result->update->plan.events.size()==2 && compiler.cancelledJobs()>0,"In-flight request was not cancelled/coalesced");
        const auto pending=compiler.submit(before,large,context);active(compiler,pending);compiler.cancel();const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(compiler.runningTicket()){check(std::chrono::steady_clock::now()<until,"Cancellation did not leave worker idle");std::this_thread::yield();}check(!compiler.take(),"Cancelled result remained available");
        const auto start=std::chrono::steady_clock::now();{PlaybackCompiler closing;const auto job=closing.submit(before,large,context);active(closing,job);}check(std::chrono::steady_clock::now()-start<std::chrono::seconds(5),"Compiler destruction failed to cancel/join");
    });
    test("Prepared generation and busy ownership guard background publication; late edits reconcile",[&]{
        auto before=std::make_shared<const Document>(base());auto after=std::make_shared<Document>(*before);after->patterns[0].notes={{newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,431},.8}};
        auto engine=std::make_unique<AudioEngine>();engine->prepare(*before,std::filesystem::path(CW_SOURCE_DIR),48000);PlaybackCompiler compiler;
        auto first=wait(compiler,compiler.submit(before,after,engine->playbackCompileContext()));engine->seek(0);
        check(engine->queueCompiledPlayback(first->update,first->generation)==PlaybackQueueResult::Stale && first->update,"Seek accepted a stale plan");
        first=wait(compiler,compiler.submit(before,after,engine->playbackCompileContext()));auto next=std::make_shared<Document>(*after);next->patterns[0].notes[0].pitch.value=442;
        auto second=wait(compiler,compiler.submit(after,next,engine->playbackCompileContext()));
        check(engine->queueCompiledPlayback(first->update,first->generation)==PlaybackQueueResult::Queued,"First publication failed");
        check(engine->queueCompiledPlayback(second->update,second->generation)==PlaybackQueueResult::Busy && second->update,"Busy publisher consumed a newer plan");std::array<float,512> audio{};engine->process(audio.data(),256);
        check(engine->queueCompiledPlayback(second->update,second->generation)==PlaybackQueueResult::Queued,"Retired ownership did not unlock publication");engine->process(audio.data(),256);
        auto past=std::make_shared<Document>(*next);past->patterns[0].notes[0].start=Beat(0);auto late=wait(compiler,compiler.submit(next,past,engine->playbackCompileContext()));
        check(engine->queueCompiledPlayback(late->update,late->generation)==PlaybackQueueResult::Queued,"Late plan was not scheduled for current-state reconciliation");engine->process(audio.data(),256);check(!engine->takePlanRejection() && engine->position()==768,"Late plan reset transport");
        auto invalid=std::make_shared<Document>(*next);invalid->patterns[0].notes[0].pitch.value=std::numeric_limits<double>::quiet_NaN();auto error=wait(compiler,compiler.submit(next,invalid,engine->playbackCompileContext()));check(!error->error.empty() && !error->update,"Invalid model did not return worker error");
        auto recovered=wait(compiler,compiler.submit(next,next,engine->playbackCompileContext()));check(recovered->error.empty() && recovered->update,"Compiler did not recover after an error");
    });
    test("Builtin mixer automation binds and releases without rebuilding the graph",[&]{
        auto before=std::make_shared<Document>(base());
        before->channels[0].mixer=1;
        before->mixer[0].compressorEnabled=true;
        before->mixer[0].ratio=6.;
        before->mixer[2].limiterEnabled=true;
        before->mixer[2].limiterLookaheadMs=1;
        before->patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,445.5},.9}};
        auto after=std::make_shared<Document>(*before);
        after->automation.push_back({newId(),"","builtin-fx:0:compressor-threshold",true,false,
            {{newId(),Beat{},-50},{newId(),Beat(1,7),-30}}});
        const auto canReuse=[](const Document &a,const Document &b){
            return compatiblePlaybackUpdate(a,b,true) && AudioEngine::canRefreshStoppedPlayback(a,b);
        };
        check(canReuse(*before,*after) && canReuse(*after,*before),"Creating or deleting a threshold lane required a new graph");
        auto cold=*after;
        cold.automation.back().parameter="builtin-fx:1:lookahead";
        for(auto &point:cold.automation.back().points)point.value=5;
        check(!compatiblePlaybackUpdate(*before,cold,true) && !AudioEngine::canRefreshStoppedPlayback(*before,cold),
              "An unprepared lookahead lane bypassed the latency budget");
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        engine->prepare(*before,std::filesystem::path(CW_SOURCE_DIR),48000);
        reference->prepare(*after,std::filesystem::path(CW_SOURCE_DIR),48000);
        const auto *source=engine->instrument(0);
        const auto latency=engine->latencyFrames();
        PlaybackCompiler compiler;
        const auto publish=[&](const auto &a,const auto &b,std::size_t lanes){
            auto compiled=wait(compiler,compiler.submit(a,b,engine->playbackCompileContext()));
            check(compiled->error.empty() && compiled->update &&
                  compiled->update->plan.builtinEffectAutomation.size()==lanes,"Lost the updated built-in control plan");
            if(lanes)check(engine->eqInputLatencyFrames(0)==48 &&
                           compiled->update->plan.builtinEffectAutomation[0].latencyOffset==engine->eqInputLatencyFrames(0),
                           "Built-in control ignored the compensated bus clock");
            check(engine->queueCompiledPlayback(compiled->update,compiled->generation)==PlaybackQueueResult::Queued,
                  "Could not apply the built-in control plan");
        };
        publish(before,after,1);
        std::array<float,512> x{},y{};double peak=0;
        for(int i=0;i<48;++i){
            engine->process(x.data(),256);reference->process(y.data(),256);
            check(x==y,"Live threshold control and cold playback differ");
            for(float v:x)peak=std::max(peak,std::abs(double(v)));
        }
        check(peak>1e-5,"Silent threshold test source");
        publish(after,before,0);
        for(int i=0;i<8;++i)engine->process(x.data(),256);
        check(!engine->takePlanRejection() && engine->instrument(0)==source && engine->latencyFrames()==latency &&
              engine->position()==56*256,"Releasing a control changed the graph, PDC or transport");
    });
    test("Background automation retains graph latency bindings and sample-identical audio",[&]{
        auto document=base();document.channels[0].kind="clap";document.channels[0].asset=pathToUtf8(plugin);document.mixer[1].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});document.mixer[1].eqEnabled=true;
        document.mixer[0].limiterEnabled=true;document.mixer[0].limiterLookaheadMs=2;document.mixer[0].limiterReleaseMs=5;
        document.automation={{newId(),document.mixer[1].effects[0].id,"plugin:0",true,false,{{newId(),Beat(0),.5},{newId(),Beat(4),1}}},{newId(),"",eqAutomationKey({1,1,EqParameter::GainDb}),true,false,{{newId(),Beat(0),0},{newId(),Beat(4),6}}}};
        document.patterns[0].notes={{newId(),Beat(0),Beat(1),Pitch{PitchBinding::AbsoluteHz,431},.5}};auto before=std::make_shared<const Document>(document);auto after=std::make_shared<Document>(document);after->patterns[0].notes.push_back({newId(),Beat(6),Beat(1),Pitch{PitchBinding::AbsoluteHz,442},.5});
        auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(*before,std::filesystem::path(CW_SOURCE_DIR),48000);b->prepare(*after,std::filesystem::path(CW_SOURCE_DIR),48000);
        PlaybackCompiler compiler;auto result=wait(compiler,compiler.submit(before,after,a->playbackCompileContext()));check(result->error.empty(),"Bound automation compilation failed");
        check(result->update->plan.pluginAutomation[0].latencyOffset==a->effectInputLatencyFrames(1,0) && result->update->plan.eqAutomation[0].latencyOffset==a->eqInputLatencyFrames(1),"Worker lost automation PDC binding");
        check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Automation plan publication failed");std::array<float,512> x{},y{};double difference=0;
        for(unsigned i=0;i<760;++i){a->process(x.data(),256);b->process(y.data(),256);for(unsigned j=0;j<x.size();++j)difference=std::max(difference,std::abs(double(x[j])-y[j]));}
        near(difference,0,1e-6,"Background automation/audio differs from cold reference");check(!a->takePluginProcessingError() && !b->takePluginProcessingError(),"Automation fixture processing failed");
        a->seek(0);
        const auto latency=a->latencyFrames();
        const auto *receiver=a->instrument(0);
        auto mixed=std::make_shared<Document>(*after);
        mixed->channels[0].gain=.4;
        mixed->mixer[1].eq[1].gainDb=3;
        mixed->masterGain=.6;
        mixed->mixer[0].limiterLookaheadMs=3;
        check(compatiblePlaybackDocuments(*after,*mixed),"Lookahead incorrectly changed routing topology");
        auto outsideBudget=wait(compiler,compiler.submit(after,mixed,a->playbackCompileContext()));
        check(outsideBudget->update && outsideBudget->update->lookaheadChangeMask==1 &&
              outsideBudget->update->requestedLookahead[0]==3,"Worker dropped the lookahead requirement");
        check(a->queueCompiledPlayback(outsideBudget->update,outsideBudget->generation)==PlaybackQueueResult::Unsafe &&
              outsideBudget->update && !a->playbackUpdatePending() && a->latencyFrames()==latency &&
              a->activeLimiterLookaheadMs(0)==2,"Over-budget lookahead altered the prepared graph");

        auto inside=std::make_shared<Document>(*mixed);
        inside->mixer[0].limiterLookaheadMs=1;
        auto insideBudget=wait(compiler,compiler.submit(after,inside,a->playbackCompileContext()));
        check(insideBudget->update && insideBudget->update->lookaheadChangeMask==1 &&
              insideBudget->update->requestedLookahead[0]==1,"Worker lost the within-budget lookahead");
        a->updateMix(*inside);
        check(a->queueCompiledPlayback(insideBudget->update,insideBudget->generation)==PlaybackQueueResult::Queued,
              "Within-budget lookahead blocked the playback plan");
        for(unsigned i=0;i<16;++i)a->process(x.data(),256);
        check(a->activeLimiterLookaheadMs(0)==1,"Within-budget limiter did not finish warming and adopt");
        check(a->latencyFrames()==latency && a->instrument(0)==receiver,"Live lookahead changed PDC or the plugin instance");
        check(a->position()==4096 && !a->takePlanRejection() && !a->takePluginProcessingError(),
              "Live lookahead interrupted transport or rejected the prepared plan");
    });
}
