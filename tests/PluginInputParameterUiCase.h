// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included inside UiTests::run: exercises the actual host slider and AppShell forwarding.
// Once a linear take ends, the mixer must match an unedited renderer.
// A detached browser clip has no playback curve to reclaim the control.
auto verifyLinearTakeRollback=[&](Document original){
    const bool eq=original.mixer[0].eqEnabled,effect=!original.mixer[0].effects.empty();
    const EqAutomationTarget gain{0,1,EqParameter::GainDb};
    original.loopRange=false;
    original.patterns[0].midiControls.clear();
    original.automation.clear();
    enum class LaneState {Missing,Active,Detached,Disabled};
    for(auto lane:{LaneState::Missing,LaneState::Active,LaneState::Detached,LaneState::Disabled}){
        if(!effect && lane==LaneState::Disabled)continue;
        auto baseline=original;
        if(lane!=LaneState::Missing){
            baseline.automation={{newId(),eq?"":effect?baseline.mixer[0].effects[0].id:baseline.channels[0].id,
                eq?eqAutomationKey(gain):"plugin:0",true,true,{{newId(),Beat{},eq?-6.:.65}}}};
            baseline.automation.front().outsideArrangement=lane==LaneState::Detached;
            baseline.automation.front().enabled=lane!=LaneState::Disabled;
        }
        app.stop();app.document_=baseline;app.history_=History{};app.channelIndex_=app.patternIndex_=0;
        app.loop_=false;app.pluginRecordOutput_=false;
        auto reference=std::make_unique<AudioEngine>();
        for(auto *engine:{&app.engine_,reference.get()}){
            engine->setLoop(false);engine->prepare(baseline,base,48000,false);
            if(effect){
                require(engine->effect(0,0)->setLiveParameter(0,.8),"Cannot seed manual effect gain");
                engine->rememberEffectManualParameter(0,0,0,.8);
            }
        }
        app.preparedDocument_=std::make_shared<const Document>(baseline);
        app.playing_=app.enginePreviewing_=true;app.paused_=false;
        if(!eq && !effect)require(!app.engine_.hasPreparedProgramSource(0),"Expected a direct instrument");
        auto difference=[&]{
            std::array<float,512> actual{},expected{};
            for(int i=0;i<8;++i){
                app.engine_.mainThreadTick();reference->mainThreadTick();
                app.engine_.process(actual.data(),256);reference->process(expected.data(),256);
                require(!app.engine_.takePluginProcessingError() && !reference->takePluginProcessingError(),"Linear take processing failed");
            }
            double peak=0;
            for(std::size_t i=0;i<actual.size();++i)peak=std::max(peak,std::abs(double(actual[i])-expected[i]));
            return peak;
        };
        require(difference()<4e-6,"Linear take reference did not match at start");
        if(effect && lane==LaneState::Missing){
            // Native Value reaches the receiver before its clock is validated.
            // Replay the queue head with a valid gesture and with no clock.
            app.pluginRecordOutput_=true;app.pluginWriteMode_=0;
            for(bool reject:{false,true}){
                app.startPluginAutomationTake(0,0);
                auto feedback=[&](PluginEditKind kind){
                    PluginEditEvent event{kind,0,.23,UINT64_MAX};
                    event.projectFrame=reject?-1:std::int64_t(app.engine_.position());
                    app.pendingPluginEdit_.emplace().event=event;
                    app.pluginAutomationTick();
                };
                if(!reject)feedback(PluginEditKind::Begin);
                require(app.engine_.effect(0,0)->setLiveParameter(0,.23) && difference()>1e-5,
                        "Native effect feedback fixture did not change gain");
                feedback(PluginEditKind::Value);
                if(!reject)feedback(PluginEditKind::End);
                require(app.pluginTake_->failed()==reject && difference()<4e-6,
                        "Released or rejected native effect retained the temporary gain");
                app.finishPluginAutomationTake(false);
                require(app.document_==baseline,"Discarded native feedback changed the project");
            }
            app.pluginRecordOutput_=false;
        }
        auto exercise=[&](int mode,bool keep){
            app.pluginWriteMode_=mode;
            if(eq)app.startEqAutomationTake(0);
            else if(effect)app.startPluginAutomationTake(0,0);
            else app.startPluginAutomationTake();
            auto gesture=[&](PluginEditKind kind){
                const double value=eq?12.:.2;
                if(eq)app.captureEqAutomation(gain,kind,value);
                else if(effect){
                    if(app.captureEffectAutomation(0,0,kind,0,value))
                        require(app.engine_.editLiveEffectParameter(0,0,PluginParameter{0,"Gain",.8},value,true),
                                "Cannot audition the linear effect take");
                }else{
                    app.capturePluginAutomation(0,kind,0,value);
                    if(kind==PluginEditKind::Value){
                        auto *plugin=app.engine_.instrument(0);
                        require(plugin->setLiveParameter(0,value) && app.forwardPluginInputParameter(0,0,value),
                                "Cannot audition the linear take");
                    }
                }
                require(app.pluginTake_ && !app.pluginTake_->failed(),"Linear take gesture failed");
            };
            gesture(PluginEditKind::Begin);
            if((eq || effect) && mode==0)require(difference()<4e-6,"An unmoved mixer Touch interrupted the current curve");
            gesture(PluginEditKind::Value);
            require(difference()>1e-5,"Linear gesture did not change audible gain");
            gesture(PluginEditKind::End);
            if((eq || effect) && mode==0){
                require(difference()<4e-6,"Mixer Touch kept the temporary gain after release");
                const auto at=app.pluginAutomationBeat();
                gesture(PluginEditKind::Value); // A wheel edit has no matching Begin or End.
                require(difference()<4e-6,"An isolated mixer Touch edit latched the manual gain");
                if(effect && lane!=LaneState::Detached){
                    const auto recorded=app.pluginTake_->finish(baseline,app.pluginAutomationBeat());
                    require(std::abs(automationValueAtBeat(recorded.automation.at(0),at,-1)-.2)<1e-9,
                            "Suppressing the live override dropped the wheel punch");
                }
            }
            const bool reject=mode==1;
            if(effect)require(!app.captureEffectAutomation(0,0,PluginEditKind::Value,UINT32_MAX,.3),
                              "An unarmed effect parameter reached live dispatch");
            if(reject){
                app.pluginTake_->invalidate();
                if(effect)require(!app.captureEffectAutomation(0,0,PluginEditKind::Value,0,.3),
                                  "An invalid effect take accepted another live change");
            }
            const auto generation=app.engine_.playbackGeneration();
            app.finishPluginAutomationTake(reject || keep,keep);
            require(difference()<4e-6,"Linear take leaked a live gain edit after recording");
            if(keep && lane!=LaneState::Detached){
                require(app.document_.automation!=baseline.automation,"Linear mixer Keep did not record the gesture");
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(app.playbackCompileTicket_){
                    app.pollPlaybackCompilation();
                    require(std::chrono::steady_clock::now()<deadline,"Mixer Keep failed to publish automation");
                    if(app.playbackCompileTicket_)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                require(difference()<4e-6 && app.playing_ && app.preparedDocument_ &&
                        *app.preparedDocument_==app.document_ && !app.engine_.takePlanRejection() &&
                        app.engine_.playbackGeneration()==generation,"Mixer Keep disrupted playback or used a stale plan");
                require(app.history_.undo(app.document_) && app.document_==baseline,"Mixer Keep was not undoable");
            }else{
                if(keep)require(app.status_.starts_with("No automation recorded."),"Detached automation needs placement guidance");
                require(app.document_==baseline && !app.history_.undo(app.document_),"Uncommitted linear take changed project history");
            }
        };
        for(int mode:{0,1,2})exercise(mode,false);
        if((eq || effect) && lane!=LaneState::Disabled)exercise(2,true);
        reference->stopProcessing();app.stop();
    }
};
if(test=="effect-loop-edge" || test=="effect-loop-edge-isolated"){
    const bool isolated=test.ends_with("-isolated"),vst=fixture.extension()==".vst3";
    const auto worker=isolated?currentExecutable():std::filesystem::path{};
    const auto bridge=PluginRenderPipeline::latencyForDevice(512,512,48000,48000);
    const std::uint32_t gainId=vst?1002u:0u;
    const unsigned first=isolated?48000:24000,period=first-6000,second=first+period,third=second+period,length=third+4096;
    Document baseline;baseline.bpm=120;baseline.tempo.clear();baseline.loopRange=true;
    baseline.loopStart=Beat(1,4);baseline.loopEnd=Beat(first,24000);
    baseline.patterns[0].notes.clear();baseline.clips[0].length=Beat(8);
    baseline.channels[0].mixer=2;
    baseline.mixer[2].limiterEnabled=true;baseline.mixer[2].limiterLookaheadMs=10.0625;
    const auto id=newId();
    baseline.mixer[0].effects={{id,pathToUtf8(std::filesystem::absolute(fixture)),{},0,true}};
    baseline.automation={{newId(),id,"plugin:"+std::to_string(gainId),true,true,
        {{newId(),Beat{},.2},{newId(),Beat(1,4),.65},{newId(),Beat(first-173,24000),.25}}}};
    auto constant=[&](double value){
        auto d=baseline;d.automation[0].points.resize(1);d.automation[0].points[0].value=value;return d;
    };
    const auto updated=constant(.5),added=constant(.35);
    auto removed=baseline;removed.automation.clear();
    auto render=[&](const Document &d,std::vector<float> &pcm,bool change){
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(true);engine->prepare(d,base,48000,false,worker,bridge);
        auto *effect=engine->effect(0,0);
        const auto inputLatency=engine->effectInputLatencyFrames(0,0),delay=engine->latencyFrames();
        require(effect && inputLatency==483 && delay>inputLatency && delay-inputLatency<4096,"Effect seam fixture lost its input or output delay");
        if(change)engine->rememberEffectManualParameter(0,0,gainId,.8);
        unsigned cursor=0;
        auto advance=[&](unsigned end){
            while(cursor<end){
                const auto count=std::min(change?256u:179u,end-cursor);
                engine->process(pcm.data()+cursor*2,count);
                engine->mainThreadTick();
                if(engine->takePluginProcessingError())throw std::runtime_error(engine->processingErrorReason());
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                cursor+=count;
            }
        };
        if(change){
            engine->setMidiLoopRecording(true);
            advance(first);require(engine->queuePlaybackUpdate(d,updated,true),"Effect seam replacement was rejected");
            advance(first+inputLatency-1);require(engine->playbackUpdatePending(),"Replacement retired before the delay prefix");
            advance(first+inputLatency);require(!engine->playbackUpdatePending(),"Replacement did not retire after the delay prefix");
            advance(second);require(engine->queuePlaybackUpdate(updated,removed,true),"Effect seam withdrawal was rejected");
            advance(second+inputLatency);require(engine->playbackUpdatePending(),"Withdrawal retired before restoring the manual value");
            advance(second+inputLatency+1);require(!engine->playbackUpdatePending(),"Withdrawal did not retire after restoring the manual value");
            advance(third);require(engine->queuePlaybackUpdate(removed,added,true),"Effect seam addition was rejected");
        }
        advance(length);engine->stopProcessing();
        require(engine->effect(0,0)==effect && !engine->playbackUpdatePending() && !engine->takePlanRejection(),"Effect seam replaced the instance or rejected an update");
        return delay;
    };
    std::vector<float> wet(length*2),low(length*2),high(length*2);
    const auto delay=render(baseline,wet,true);
    require(render(constant(0),low,false)==delay && render(constant(1),high,false)==delay,"Reference effect latency differed");
    for(const auto edge:{first,second,third})for(const auto offset:{-1,0})
        require(std::abs(high[(edge+delay+offset)*2]-low[(edge+delay+offset)*2])>1e-3,"Effect seam oracle did not distinguish gains");
    double maxError=0;
    for(unsigned frame=delay;frame<length;++frame){
        const auto input=frame-delay;
        const double gain=input>=third?.35:input>=second?.8:input>=first?.5:input>=first-173?.25:input>=6000?.65:.2;
        for(unsigned channel=0;channel<2;++channel){
            const auto sample=frame*2+channel;
            const auto expected=low[sample]+(high[sample]-low[sample])*gain;
            const auto error=std::abs(wet[sample]-expected);maxError=std::max(maxError,error);
            if(error>=4e-6){
                std::cerr<<"EFFECT_EDGE frame="<<frame<<" delay="<<delay<<" gain="<<gain<<" actual="<<wet[sample]<<" expected="<<expected<<'\n';
                throw std::runtime_error("Effect curve handoff differs from the exact delayed sample");
            }
        }
    }
    std::cout<<"EFFECT_EDGE vst="<<vst<<" isolated="<<isolated<<" input=483 total="<<delay<<" samples="<<2*(length-delay)<<" maxError="<<maxError<<" replace=1 remove=1 add=1\n";
    return 0;
}
if(test=="effect-loop-take" || test=="effect-loop-take-isolated"){
    const bool isolated=test.ends_with("-isolated");
    const auto worker=isolated?currentExecutable():std::filesystem::path{};
    if(!isolated){
        Document d;
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};
        d.mixer[0].effects={{newId(),pathToUtf8(std::filesystem::absolute(fixture)),{},0,true}};
        verifyLinearTakeRollback(d);
        // The bypass switch is also available with the parameter pane collapsed.
        // Exercise both dimensions of the target identity with duplicate inserts.
        const auto asset=d.mixer[0].effects[0].asset;
        d.mixer[1].effects.push_back({newId(),asset,{},0,true});
        for(int bus:{0,1}){
            app.stop();app.document_=d;app.history_=History{};
            app.document_.mixer[bus].effects.push_back({newId(),asset,{},0,true});
            app.loop_=false;app.pluginRecordOutput_=false;app.pluginWriteMode_=int(AutomationWriteMode::Latch);
            app.engine_.setLoop(false);app.engine_.prepare(app.document_,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(app.document_);
            app.playing_=app.enginePreviewing_=true;app.paused_=false;
            std::array<float,512> pcm{};
            app.engine_.process(pcm.data(),256);
            app.startPluginAutomationTake(bus,0);
            require(app.captureEffectAutomation(bus,0,PluginEditKind::Value,0,.32),"Cannot latch the bypass test parameter");
            app.engine_.process(pcm.data(),256);
            app.mixerWin_.open=true;app.mixerWin_.rect={250,70,1150,780};gui.bringToFront("mixer");
            auto toggle=[&](int target,const char *number){
                app.mixerSelection_=target;frame();frame();
                auto point=textPoint(number);point.x-=28; // Checkbox left of the slot number.
                click(point);
            };
            toggle(bus,"01");
            require(app.pluginTake_ && app.document_.mixer[bus].effects[0].enabled,"Bypass invalidated the active take");
            toggle(bus,"02");toggle(1-bus,"01");
            const auto beforePause=app.document_;
            require(app.pluginTake_ && !beforePause.mixer[bus].effects[1].enabled && !beforePause.mixer[1-bus].effects[0].enabled,
                    "Recording blocked bypass on an unrelated slot");
            app.pause();
            require(app.document_.automation.size()==1 && app.document_.automation.front().channelId==d.mixer[bus].effects[0].id &&
                    app.history_.undo(app.document_) && app.document_==beforePause,"Pause lost the take or undid a separate bypass edit");
            app.mixerWin_.open=false;
        }
    }
    for(int mode:{0,1,2}){
        app.stop();app.document_=Document{};app.history_=History{};
        auto &d=app.document_;d.bpm=120;d.tempo.clear();d.loopRange=true;d.loopStart=Beat(1,4);d.loopEnd=Beat(2);
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};
        d.clips[0].length=Beat(4);d.channels[0].mixer=2;
        d.mixer[2].limiterEnabled=true;d.mixer[2].limiterLookaheadMs=10;
        const auto effectId=newId();d.mixer[0].effects={{effectId,pathToUtf8(std::filesystem::absolute(fixture)),{},0,true}};
        const auto baseline=d;
        app.loop_=true;app.pluginWriteMode_=mode;app.pluginRecordOutput_=false;
        app.engine_.setLoop(true);app.engine_.prepare(d,base,48000,false,worker,512);
        app.preparedDocument_=std::make_shared<const Document>(d);app.playing_=app.enginePreviewing_=true;app.paused_=false;
        auto *effect=app.engine_.effect(0,0);require(effect && effect->supportsLiveParameter(0),"CLAP fixture missing gain control");
        const auto latency=app.engine_.effectInputLatencyFrames(0,0);require(latency==480,"Effect fixture requires 480 samples of input delay");
        require(effect->setLiveParameter(0,.8),"Manual baseline was rejected");app.engine_.rememberEffectManualParameter(0,0,0,.8);
        std::array<float,512> pcm{};
        auto advance=[&](unsigned frames){while(frames){
            const auto count=std::min(256u,frames);app.engine_.process(pcm.data(),count);
            app.engine_.mainThreadTick();app.pollPlaybackCompilation();
            if(app.engine_.takePluginProcessingError())throw std::runtime_error(app.engine_.processingErrorReason());
            if(app.pluginLoopPreview_ && !app.pluginLoopPreview_->error().empty())throw std::runtime_error(app.pluginLoopPreview_->error());
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            frames-=count;
        }};
        auto until=[&](auto predicate){
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(!predicate()){advance(256);require(std::chrono::steady_clock::now()<deadline,"Effect loop publication timed out");if(!isolated)std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        };
        auto gesture=[&](PluginEditKind kind,double value=0){
            if(app.captureEffectAutomation(0,0,kind,0,value))
                require(effect->setLiveParameter(0,value),"Effect host gesture rejected");
            require(app.pluginTake_ && !app.pluginTake_->failed(),"Effect host gesture failed");
        };
        auto arm=[&]{app.startPluginAutomationTake(0,0);require(app.pluginTake_ && app.pluginTake_->looping() && app.pluginTakeLatency_==latency,"Effect take could not arm");};
        advance(1024);arm();gesture(PluginEditKind::Begin);gesture(PluginEditKind::Value,.2);advance(256);gesture(PluginEditKind::End);
        app.finishPluginAutomationTake(false);until([&]{return !app.pluginLoopPreview_;});advance(2048);
        const auto params=effect->parameterSnapshot();
        const auto gain=std::find_if(params.begin(),params.end(),[](const auto &p){return p.id==0;});
        require(gain!=params.end() && std::abs(gain->value-.8)<1e-6,"Discard before first preview did not restore manual gain");
        require(app.document_==baseline && !app.history_.undo(app.document_),"Early discard changed the document");
        advance(unsigned(47872-app.engine_.capturePosition()));arm();
        const auto compensated=TempoMap(baseline).beatAt(double(47872-latency)/48000);
        require(std::abs(app.pluginAutomationBeat()-compensated)<1e-6,"Effect arm ignored input latency");
        gesture(PluginEditKind::Begin);gesture(PluginEditKind::Value,.3);advance(256);
        require(app.engine_.position()<7000 && !app.pluginLoopPreviewEnd_,"Effect preview closed before delayed input crossed the seam");
        advance(512);gesture(PluginEditKind::End);
        require(app.pluginTake_->readsParameter(0)==(mode==0),"Effect gesture released the wrong read policy");
        require(app.pluginLoopPreviewEnd_.has_value(),"Effect preview missed the completed delayed pass");
        until([&]{return app.pluginLoopPreview_->adoptions()>0;});
        require(app.document_==baseline && !app.preparedDocument_->automation.empty(),"Effect preview failed to adopt without committing");
        app.finishPluginAutomationTake(false);until([&]{return !app.pluginLoopPreview_;});
        require(app.engine_.effect(0,0)==effect && *app.preparedDocument_==baseline && !app.history_.undo(app.document_),"Discard lost the running instance or added Undo");
        auto unsupported=[&](Document broken){
            broken.automation.push_back({newId(),effectId,"plugin:999",true,true,{{newId(),Beat{},.5}}});
            app.pluginLoopPreview_->request(std::make_shared<const Document>(std::move(broken)));
        };
        advance(256);arm();unsupported(baseline);
        until([&]{return !app.pluginLoopPreview_;});
        require(!app.pluginTake_ && app.playing_ && *app.preparedDocument_==baseline &&
            app.document_==baseline && !app.history_.undo(app.document_),"Rejected preview did not recover the running baseline");
        advance(256);arm();gesture(PluginEditKind::Begin);gesture(PluginEditKind::Value,.6);advance(1024);gesture(PluginEditKind::End);
        app.finishPluginAutomationTake(true);until([&]{return !app.pluginLoopPreview_;});
        const auto saved=app.document_;
        require(saved.automation.size()==1 && saved.automation[0].channelId==effectId && saved.patterns==baseline.patterns && *app.preparedDocument_==saved,"Effect Keep lost the target or changed notes");
        require(app.history_.undo(app.document_) && app.document_==baseline && app.history_.redo(app.document_) && app.document_==saved,"Effect Keep was not one Undo transaction");
        const auto path=output/(mode==2?"effect-loop-latch.cwv":mode?"effect-loop-write.cwv":"effect-loop-touch.cwv");saveProject(saved,path);require(loadProject(path)==saved,"Effect loop take failed roundtrip");
        advance(256);arm();gesture(PluginEditKind::Begin);gesture(PluginEditKind::Value,.47);advance(1024);gesture(PluginEditKind::End);
        app.finishPluginAutomationTake(true);
        const auto committed=app.document_;
        require(committed!=saved && app.pluginLoopFinalizing_,"Failed-publication fixture did not commit the take");
        unsupported(committed);
        until([&]{return !app.pluginLoopPreview_;});
        require(!app.playing_ && !app.pluginTake_ && !app.preparedDocument_ && app.document_==committed &&
            app.history_.undo(app.document_) && app.document_==saved && app.history_.redo(app.document_) && app.document_==committed,
            "Rejected final publication did not stop cleanly or preserve the committed edit");
        app.stop();
        std::cout<<"EFFECT_LOOP_TAKE mode="<<mode<<" isolated="<<isolated<<" inputLatency="<<latency<<" earlyDiscard=1 preview=1 discard=1 keepUndoSave=1 previewFailureRecovery=1 finalFailureRecovery=1\n";
    }
    return 0;
}
if(test=="eq-loop-take"){
    {
        Document d;
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};
        d.mixer[0].eqEnabled=true;d.mixer[0].eq[1].hz=440;
        verifyLinearTakeRollback(d);

        // Exercise both shortcut frames. The queued loop edit runs on the
        // second frame and must not replace the result of the first one.
        const auto path=output/"eq-take-save.cwv";
        const EqAutomationTarget gain{0,1,EqParameter::GainDb};
        app.document_=d;app.history_=History{};app.saveTo(path);
        const auto saved=app.savedDocument_;
        app.document_.bpm+=1;app.refreshSaveState();
        const auto arm=[&]{
            app.stop();app.loop_=app.document_.loopRange;app.pluginWriteMode_=0;
            app.engine_.setLoop(app.loop_);app.engine_.prepare(app.document_,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(app.document_);
            app.playing_=app.enginePreviewing_=true;
            std::array<float,512> pcm{};app.engine_.process(pcm.data(),256);
            app.startEqAutomationTake(0);
        };
        app.collectResources();
        require(app.fileRequest_ && app.fileRequest_->kind==FileDialogKind::Folder,"Idle collection did not open a folder picker");
        auto collect=std::move(app.fileRequest_->done);app.fileRequest_.reset();
        arm();app.collectResources();collect(output);
        require(!app.fileRequest_ && !app.exportFuture_.valid() && app.pluginTake_ && app.playing_,
                "Collection opened or captured a project during an automation take");
        app.captureEqAutomation(gain,PluginEditKind::End); // No matching Begin.
        app.queueRecordingLoopRange({Beat(1),Beat(2)});
        key(gui::Key::S,gui::ModCtrl);
        const auto *invalid="Automation take invalid; no curves committed";
        require(!app.pluginTake_ && !app.nextRecordingLoopRange_ && app.document_.loopStart==Beat(1) &&
                app.status_.starts_with(app.L("Project not saved.")) && app.status_.find(app.L(invalid))!=std::string::npos &&
                app.hasUnsavedChanges() && app.savedDocument_==saved && loadProject(path)==*saved,
                "Ctrl+S masked a rejected automation take or overwrote the saved project");
        arm();app.captureEqAutomation(gain,PluginEditKind::End);
        app.queueRecordingLoopRange({Beat(2),Beat(3)});
        key(gui::Key::Space);
        require(!app.playing_ && !app.recordingOwnsTimeline() && !app.nextRecordingLoopRange_ &&
                app.document_.loopStart==Beat(2) && app.document_.loopEnd==Beat(3) && app.status_==invalid,
                "Space lost the take failure while applying the queued loop range");
        arm();key(gui::Key::S,gui::ModCtrl);
        require(!app.hasUnsavedChanges() && app.status_==app.L("Project saved.") && loadProject(path)==app.document_,
                "A genuinely empty automation take blocked saving unrelated edits");
        app.document_.automation={{newId(),"",eqAutomationKey(gain),true,true,{{newId(),Beat{},-6.}}}};
        app.document_.automation.front().outsideArrangement=true;
        const auto detached=app.document_;
        arm();app.captureEqAutomation(gain,PluginEditKind::Value,6);key(gui::Key::S,gui::ModCtrl);
        require(app.status_.starts_with(app.L("No automation recorded. Place the detached clips in the arrangement first.")) &&
                app.document_==detached && loadProject(path)==detached,
                "Saving a detached take lost the placement warning or modified the clip");
        app.stop();
    }
    const auto eqGraphPoint=[&]{
        frame();frame();
        gui::Input input;bool found=false;
        for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
            if(cmd.type==gui::DrawCmd::Circle && cmd.p2==4.5f && cmd.c0==gui.theme().clipColors[1]){
                input.mouse={cmd.p0,cmd.p1};found=true;
            }
        require(found,"Could not locate the second EQ graph point");
        return input;
    };
    // Holding a point and dragging vertically must not write frequency.
    for(int mode:{0,2}){
        app.stop();app.document_=Document{};app.history_=History{};
        auto &d=app.document_;d.patterns[0].notes.clear();d.clips[0].length=Beat(4);
        d.mixer[0].eqEnabled=true;
        d.automation={{newId(),"","eq:0:1:hz",true,false,{{newId(),Beat{},500},{newId(),Beat(1),800}}}};
        const auto frequency=d.automation.front();
        app.loop_=false;app.pluginWriteMode_=mode;
        app.engine_.setLoop(false);app.engine_.prepare(d,base,48000,false);
        app.preparedDocument_=std::make_shared<const Document>(d);app.playing_=app.enginePreviewing_=true;app.paused_=false;
        std::array<float,512> pcm{};
        const auto advance=[&]{app.engine_.process(pcm.data(),256);};
        advance();app.startEqAutomationTake(0);
        app.mixerSelection_=app.builtinEffectTab_=0;app.builtinEffectsOpen_=true;
        auto input=eqGraphPoint();
        // Approach the point on both axes so the press frame has a delta.
        auto approach=input;approach.mouse.x-=3;approach.mouse.y-=3;frame(approach);
        input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=1;frame(input);
        input.presses[0]=0;input.clickCount[0]=0;advance();frame(input);
        require(app.eqDragBand_==1 && app.pluginTake_ && app.pluginTake_->finish(d,app.pluginAutomationBeat())==d,
                "Stationary EQ graph press recorded a control");
        if(mode==2)require(app.pluginTake_->readsParameter(3) && app.pluginTake_->readsParameter(4),
                           "Stationary EQ graph press latched a control");
        input.mouse.y-=16;advance();frame(input);
        if(mode==2)require(app.pluginTake_->readsParameter(3) && !app.pluginTake_->readsParameter(4),
                           "Vertical EQ drag must latch gain only");
        advance();const auto releaseBeat=app.pluginAutomationBeat();
        input.mouse.y-=16;input.buttons[0]=false;input.releases[0]=1;frame(input);advance();
        // This second drag has no intermediate held frame at a new position.
        const auto quickDrag=[&]{
            auto point=eqGraphPoint();
            point.buttons[0]=true;point.presses[0]=1;point.clickCount[0]=1;frame(point);
            point.mouse.y+=48;point.buttons[0]=false;point.presses[0]=point.clickCount[0]=0;
            point.releases[0]=1;frame(point);
        };
        quickDrag();const auto quickBeat=app.pluginAutomationBeat();advance();
        app.finishPluginAutomationTake(true);
        require(d.automation.size()==2 && d.automation[0]==frequency && d.automation[1].parameter=="eq:0:1:db",
                "EQ graph drag overwrote an untouched frequency lane");
        require(automationValueAtBeat(d.automation[1],releaseBeat,0)>10 &&
                automationValueAtBeat(d.automation[1],quickBeat,0)<-5,
                "EQ graph lost the last motion or a release-only drag");
        if(mode==0){
            app.stop();quickDrag();
            require(d.mixer[0].eq[1].gainDb < -15,"Manual EQ graph lost the release position");
        }
        app.builtinEffectsOpen_=false;app.stop();
    }
    for(int mode:{0,1,2}){
        app.stop();app.document_=Document{};app.history_=History{};
        auto &d=app.document_;d.bpm=120;d.tempo.clear();d.loopRange=true;d.loopStart=Beat(1,4);d.loopEnd=Beat(1);
        d.patterns[0].notes.clear();d.clips[0].length=Beat(4);
        d.mixer[0].eqEnabled=true;d.mixer[2].limiterEnabled=true;d.mixer[2].limiterLookaheadMs=10;
        const auto baseline=d;
        app.loop_=true;app.pluginWriteMode_=mode;
        app.engine_.setLoop(true);app.engine_.prepare(d,base,48000,false);
        app.preparedDocument_=std::make_shared<const Document>(d);app.playing_=app.enginePreviewing_=true;app.paused_=false;
        const auto latency=app.engine_.eqInputLatencyFrames(0);require(latency==480,"EQ fixture requires 480 samples of input delay");
        std::array<float,512> pcm{};
        auto advance=[&](unsigned frames){while(frames){const auto count=std::min(256u,frames);app.engine_.process(pcm.data(),count);app.engine_.mainThreadTick();app.pollPlaybackCompilation();if(app.engine_.takePluginProcessingError())throw std::runtime_error(std::string("EQ loop audio: ")+app.engine_.processingErrorReason());if(app.pluginLoopPreview_ && !app.pluginLoopPreview_->error().empty())throw std::runtime_error(std::string("EQ loop publication: ")+app.pluginLoopPreview_->error());frames-=count;}};
        auto until=[&](auto predicate){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!predicate()){advance(256);require(std::chrono::steady_clock::now()<deadline,"EQ loop publication timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
        const EqAutomationTarget gain{0,1,EqParameter::GainDb};
        advance(23872);app.startEqAutomationTake(0);
        require(app.pluginTake_ && app.pluginTake_->looping() && app.pluginTakeLatency_==latency,"Could not arm latency-compensated EQ take");
        const auto compensatedBeat=TempoMap(baseline).beatAt(double(23872-latency)/48000);
        require(std::abs(app.pluginAutomationBeat()-compensatedBeat)<1e-6,"EQ take start used the uncompensated clock");
        app.captureEqAutomation(gain,PluginEditKind::Begin);app.captureEqAutomation(gain,PluginEditKind::Value,6);
        advance(256);require(app.engine_.position()<7000 && !app.pluginLoopPreviewEnd_,"EQ preview closed the pass before delayed input crossed the boundary");
        advance(512);app.captureEqAutomation(gain,PluginEditKind::End);
        require(app.pluginTake_->readsParameter(4)==(mode==0) && app.pluginTake_->readsParameter(3)==(mode!=1),"EQ gesture changed another band's read policy");
        require(app.pluginLoopPreviewEnd_ && !app.pluginTake_->failed(),"EQ pass was not captured after compensated wrap");
        until([&]{return app.pluginLoopPreview_->adoptions()>0;});
        require(app.document_==baseline && app.preparedDocument_->automation!=baseline.automation,"EQ preview did not adopt without editing the document");
        app.finishPluginAutomationTake(false);until([&]{return !app.pluginLoopPreview_;});
        require(app.document_==baseline && *app.preparedDocument_==baseline && !app.history_.undo(app.document_),"EQ discard did not restore baseline without an Undo edge");
        advance(256);app.startEqAutomationTake(0);
        require(bool(app.pluginTake_),"Could not start a second EQ take");
        app.captureEqAutomation(gain,PluginEditKind::Begin);app.captureEqAutomation(gain,PluginEditKind::Value,-6);
        advance(2048);app.captureEqAutomation(gain,PluginEditKind::End);app.finishPluginAutomationTake(true);
        until([&]{return !app.pluginLoopPreview_;});
        const auto saved=app.document_;require(saved.automation!=baseline.automation && *app.preparedDocument_==saved,"EQ Keep did not publish the final take");
        require(app.history_.undo(app.document_) && app.document_==baseline && app.history_.redo(app.document_) && app.document_==saved,"EQ Keep was not one Undo transaction");
        if(mode==2)require(saved.automation.size()==1 && saved.automation[0].parameter==eqAutomationKey(gain),"Latch wrote untouched EQ parameters");
        const auto path=output/(mode==2?"eq-loop-latch.cwv":mode?"eq-loop-write.cwv":"eq-loop-touch.cwv");saveProject(saved,path);require(loadProject(path)==saved,"EQ loop take failed roundtrip");
        app.stop();
        std::cout<<"EQ_LOOP_TAKE mode="<<mode<<" inputLatency="<<latency<<" preview=1 discard=1 keepUndoSave=1\n";
    }
    return 0;
}
if(test=="plugin-loop-parameter-clock" || test=="plugin-loop-parameter-clock-isolated" || test=="plugin-loop-parameter-write" || test=="plugin-loop-parameter-write-isolated"){
    const bool isolated=test.ends_with("-isolated"),write=test.starts_with("plugin-loop-parameter-write"),vst=fixture.extension()==".vst3";
    const std::uint32_t gainId=vst?1002u:0u;const auto worker=isolated?currentExecutable():std::filesystem::path{};
    app.stop();require(fixture.extension()==".clap" || vst,"Clock fixture must be a native instrument");
    Document baseline;baseline.bpm=120;baseline.tempo.clear();baseline.masterGain=1;
    auto &channel=baseline.channels[0];channel.kind=vst?"vst3":"clap";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));channel.gain=1;
    baseline.patterns[0].notes.clear();baseline.patterns[0].midiControls.clear();baseline.clips[0].length=Beat(3);
    baseline.loopRange=true;baseline.loopStart=Beat(1,4);baseline.loopEnd=Beat(1);
    baseline.automation={{"clock-gain",channel.id,"plugin:"+std::to_string(gainId),true,true,{{"clock-start",Beat{},.5},{"clock-outside",Beat(2),.6}}}};
    app.document_=baseline;app.channelIndex_=app.patternIndex_=0;app.history_=History{};app.loop_=true;app.pluginWriteMode_=write?1:0;app.pluginRecordOutput_=false;app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
    app.engine_.setLoop(true);app.engine_.prepare(baseline,base,48000,false,worker,512);app.playing_=app.enginePreviewing_=true;app.preparedDocument_=std::make_shared<const Document>(baseline);
    std::array<float,512> pcm{};std::uint64_t rendered=0,lastNs=0,lastFrame=0,clockJitter=0;
    auto advance=[&](unsigned frames){for(unsigned at=0;at<frames;){const auto count=std::min(256u,frames-at);app.engine_.mainThreadTick();lastFrame=rendered;lastNs=10000000000ull+rendered*1000000000ull/48000+clockJitter;app.engine_.processInputAt(nullptr,0,pcm.data(),count,lastNs);require(!app.engine_.takePluginProcessingError(),"Loop clock audio processing failed");rendered+=count;at+=count;if(app.pluginLoopPreview_){app.pollPlaybackCompilation();std::this_thread::sleep_for(std::chrono::milliseconds(isolated?3:1));}else if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}};
    unsigned armNumber=0;auto arm=[&]{const auto c=app.engine_.playbackCursorSnapshot();std::cerr<<"LOOP_ARM number="<<++armNumber<<" accepting="<<(c?c->accepting:false)<<" mode="<<(c?int(c->mode):-1)<<" pending="<<app.engine_.playbackUpdatePending()<<" frame="<<app.engine_.position()<<std::endl;app.startPluginAutomationTake();};
    advance(61000);require(app.engine_.capturePosition()==rendered && app.engine_.position()!=rendered,"Running loop did not retain unfolded position");
    arm();require(app.pluginTake_ && app.pluginTake_->looping() && app.pluginLoopPreview_,"Public loop parameter recorder did not arm");
    const std::vector<std::pair<std::uint32_t,double>> parameters{{gainId,.5}};
    const auto window=std::pair{baseline.loopStart,baseline.loopEnd};
    PluginAutomationTake oracle(baseline,channel.id,AutomationWriteMode::Touch,0,parameters,48000,std::nullopt,window);
    require(std::abs(app.pluginAutomationBeat()-oracle.beatAtFrame(rendered))<1e-9,"Joining loop used wrapped playback position");
    app.pluginTakeLatency_=512;require(std::abs(app.pluginTakeBeatAt(rendered)-oracle.beatAtFrame(rendered-512))<1e-9,"Input latency was subtracted after loop folding");app.pluginTakeLatency_=0;
    app.document_.bpm=60;require(std::abs(app.pluginAutomationBeat()-oracle.beatAtFrame(rendered))<1e-9,"Live tempo edit changed frozen take clock");app.document_=baseline;
    PluginEditEvent event;event.projectFrame=0;event.timestampNs=lastNs;
    require(app.engine_.instrument(0)->uiEventFrameAt(lastNs)<0,"SDK clock unexpectedly valid while looping");
    require(app.pluginTakeEventFrame(event,false)==0,"CLAP exact audio frame was replaced by a GUI timestamp estimate");
    require(app.pluginTakeEventFrame(event,true)==std::int64_t(lastFrame),"VST3 timestamp failed unfolded host mapping");
    event.timestampNs=0;require(app.pluginTakeEventFrame(event,false)==0,"CLAP exact audio frame unnecessarily required a wall clock");
    event.projectFrame=-1;event.timestampNs=lastNs;require(app.pluginTakeEventFrame(event,false)==std::int64_t(lastFrame),"Missing CLAP audio frame did not use retained callback history");
    event.timestampNs=0;require(app.pluginTakeEventFrame(event,false)<0,"Missing loop timestamp used a wrapped SDK position");event.timestampNs=1;require(app.pluginTakeEventFrame(event,true)<0,"Expired loop timestamp was replaced by current cursor");
    advance(128);event.group=73;event.kind=PluginEditKind::GroupBegin;event.timestampNs=lastNs+1000000;
    const auto grouped=app.pluginTakeEventFrame(event,true);require(grouped>=0,"Grouped VST3 event has no initial callback position");
    clockJitter=1000000;advance(128);event.kind=PluginEditKind::Value;
    require(app.engine_.midiEventFrameAt(event.timestampNs,true)!=grouped,"Grouped fixture did not exercise changed jitter interpolation");
    require(app.pluginTakeEventFrame(event,true)==grouped,"Grouped VST3 edits changed position after callback publication");
    event.kind=PluginEditKind::GroupEnd;require(app.pluginTakeEventFrame(event,true)==grouped,"VST3 group end lost the captured origin");
    event.kind=PluginEditKind::Value;require(app.pluginTakeEventFrame(event,true)<0,"Ended VST3 group reused a stale cached clock");
    if(vst){
        // A 128-frame synthetic callback covers 2.667 ms. The next one arrives
        // 1 ms late, making the event at +3 ms resolvable only on the next poll.
        event.kind=PluginEditKind::GroupBegin;event.group=74;event.timestampNs=lastNs+3000000;
        event.projectFrame=app.pluginTakeEventFrame(event,true);
        require(event.projectFrame==MidiRecordingClock::awaitingCallback && app.deferPluginEdit(event,true),
                "Pending VST3 group was rejected before the next callback");
        const auto waitEnd=app.pendingPluginEdit_->deadline;
        app.pluginTakeOutput_=true;
        app.pluginAutomationTick();
        require(app.pendingPluginEdit_ && app.pendingPluginEdit_->deadline==waitEnd && !app.pluginTake_->failed(),
                "Polling renewed or lost the pending VST3 gesture");
        clockJitter+=1000000;advance(256);
        app.pluginAutomationTick();
        app.pluginTakeOutput_=false;
        event.kind=PluginEditKind::GroupEnd;
        const auto resolved=app.engine_.midiEventFrameAt(event.timestampNs,true);
        require(resolved>=0 && !app.pendingPluginEdit_ && !app.pluginTake_->failed() &&
                app.pluginTakeEventFrame(event,true)==resolved,"Delayed VST3 group lost its original timestamp");

        event.group=0;event.kind=PluginEditKind::Begin;event.timestampNs=lastNs+6000000;
        event.projectFrame=app.pluginTakeEventFrame(event,true);
        require(app.deferPluginEdit(event,true),"Missing pending clock before deadline check");
        app.pendingPluginEdit_->deadline={};
        require(!app.deferPluginEdit(event,true) && !app.pendingPluginEdit_,"Expired wait was extended");
        require(app.deferPluginEdit(event,true) && !app.deferPluginEdit(event,false) && !app.pendingPluginEdit_,
                "Final drain retained an unresolved VST3 event");
        clockJitter+=12000000;advance(256);
        event.projectFrame=app.pluginTakeEventFrame(event,true);
        require(event.projectFrame==MidiRecordingClock::callbackGap && !app.deferPluginEdit(event,true),
                "A confirmed callback gap was treated as a pending VST3 timestamp");
    }
    event.group=0;
    if(!vst)clockJitter=0;
    advance(16900-256-(vst?512:0));const auto before=app.pluginAutomationBeat();app.capturePluginAutomation(0,PluginEditKind::Begin,gainId);app.capturePluginAutomation(0,PluginEditKind::Value,gainId,.3);
    advance(500);const auto after=app.pluginAutomationBeat();require(after>before && std::abs(after-oracle.beatAtFrame(rendered))<1e-9,"Capture clock moved backward at loop boundary");
    app.capturePluginAutomation(0,PluginEditKind::Value,gainId,.8);app.capturePluginAutomation(0,PluginEditKind::End,gainId);require(!app.pluginTake_->failed(),"AppShell rejected continuous cross-boundary gesture");
    const auto completed=app.pluginTake_->completedEndAtFrame(rendered);require(completed.has_value(),"AppShell has no completed parameter pass");
    const auto preview=app.pluginTake_->snapshot(app.document_,*completed);
    require(preview==app.pluginTake_->snapshot(app.document_,*completed) && app.document_==baseline && !app.pluginTake_->failed(),"Preview changed IDs, project or live take");
    require(std::abs(automationValueAtBeat(preview.automation[0],.26,0)-.5)<1e-9,"Preview leaked the incomplete next pass");
    advance(256);app.finishPluginAutomationTake(true);require(!app.pluginTake_ && app.document_.automation!=baseline.automation,"Cross-boundary capture did not commit");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(app.pluginLoopPreview_){app.pollPlaybackCompilation();advance(256);std::this_thread::sleep_for(std::chrono::milliseconds(2));require(std::chrono::steady_clock::now()<deadline,"Public loop take final publication timed out");}
    require(app.preparedDocument_ && *app.preparedDocument_==app.document_,"Final loop take baseline was not adopted");
    const auto saved=app.document_;const auto &lane=saved.automation[0];
    require(std::abs(automationValueAtBeat(lane,2,0)-.6)<1e-9 && saved.patterns==baseline.patterns,"Loop take changed outside curve or notes");
    require(app.history_.undo(app.document_) && app.document_==baseline && app.history_.redo(app.document_) && app.document_==saved,"Loop clock capture failed single Undo/Redo");
    saveProject(saved,output/"loop-clock-take.cwv");require(loadProject(output/"loop-clock-take.cwv")==saved,"Loop clock take failed save/reopen");
    // Record through the public entry a second time, publish a preview, then
    // discard without touching the saved document or its single Undo edge.
    advance(256);arm();require(app.pluginTake_ && app.pluginLoopPreview_,"Cannot record again after final publication");
    app.capturePluginAutomation(0,PluginEditKind::Begin,gainId);app.capturePluginAutomation(0,PluginEditKind::Value,gainId,.17);advance(256);app.capturePluginAutomation(0,PluginEditKind::End,gainId);
    const auto previewDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(!app.pluginLoopPreview_->adoptions()){advance(256);require(std::chrono::steady_clock::now()<previewDeadline,"Recorded loop preview did not adopt");require(app.document_==saved,"Uncommitted loop preview changed document");}
    app.finishPluginAutomationTake(false);require(!app.pluginTake_ && app.pluginLoopPreview_,"Discard skipped asynchronous restore");
    while(app.pluginLoopPreview_){advance(256);require(std::chrono::steady_clock::now()<previewDeadline,"Discard did not restore actual saved playback");}
    require(app.document_==saved && app.preparedDocument_ && *app.preparedDocument_==saved,"Discard changed document or restored the wrong baseline");
    require(app.history_.undo(app.document_) && app.document_==baseline && app.history_.redo(app.document_) && app.document_==saved,"Discard added an Undo edge");
    // Pause and Stop both retain a valid final take once and retire the preview
    // only after the device is quiescent; the next Play must prepare the document.
    advance(256);arm();app.capturePluginAutomation(0,PluginEditKind::Begin,gainId);app.capturePluginAutomation(0,PluginEditKind::Value,gainId,.49);advance(256);app.capturePluginAutomation(0,PluginEditKind::End,gainId);app.pause();
    require(app.paused_ && !app.pluginTake_ && !app.pluginLoopPreview_ && !app.preparedDocument_,"Pause left a transient preview available for resume");
    const auto pausedSaved=app.document_;require(pausedSaved!=saved && app.history_.undo(app.document_) && app.document_==saved && app.history_.redo(app.document_) && app.document_==pausedSaved,"Pause take was not a single transaction");
    app.engine_.stopProcessing();app.engine_.prepare(app.document_,base,48000,false,worker,512);app.engine_.setLoop(true);rendered=0;app.preparedDocument_=std::make_shared<const Document>(app.document_);app.playing_=app.enginePreviewing_=true;app.paused_=false;
    advance(512);arm();app.capturePluginAutomation(0,PluginEditKind::Begin,gainId);app.capturePluginAutomation(0,PluginEditKind::Value,gainId,.62);advance(256);app.capturePluginAutomation(0,PluginEditKind::End,gainId);app.stop();
    require(!app.playing_ && !app.pluginTake_ && !app.pluginLoopPreview_ && !app.engine_.playbackUpdatePending(),"Stop left an unpublished loop preview alive");
    const auto stoppedSaved=app.document_;require(stoppedSaved!=pausedSaved && app.history_.undo(app.document_) && app.document_==pausedSaved && app.history_.redo(app.document_) && app.document_==stoppedSaved,"Stop take was not a single transaction");
    app.engine_.stopProcessing();app.playing_=app.enginePreviewing_=false;
    std::cout<<"LOOP_PARAMETER_CLOCK vst="<<vst<<" isolated="<<isolated<<" write="<<write<<" joinedAfterWraps=1 crossBoundary=1 nativeTimestamp=1 missingExpiredRejected=1 frozenTempo=1 inputLatency=1 undoRedoSave=1 publicLoopRecorder=1 finalPublication=1 discardRestore=1 pauseStop=1\n";return 0;
}
if(test=="plugin-loop-native-parameter" || test=="plugin-loop-native-parameter-isolated" || test=="plugin-loop-native-parameter-short-isolated" ||
   test=="effect-loop-native" || test=="effect-loop-native-isolated"){
#ifndef _WIN32
    throw std::runtime_error("Native fixture window input requires Win32");
#else
    // Concurrent test processes use the same fixture title, including in worker processes.
    const auto owner=CreateWindowExW(0,L"STATIC",L"Centweave loop test owner",WS_OVERLAPPEDWINDOW,
                                    0,0,640,480,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    require(owner!=nullptr,"Cannot create native loop test owner");
    struct LoopEditorOwner {
        HWND window,previous;
        ~LoopEditorOwner(){setApplicationWindowOwner(previous);DestroyWindow(window);}
    } ownerScope{owner,applicationWindowOwner()};
    setApplicationWindowOwner(owner);
    const bool isolated=test.ends_with("-isolated"),vst=fixture.extension()==".vst3",shortLoop=test.find("-short-")!=std::string_view::npos;app.stop();
    const auto path=std::filesystem::absolute(fixture),worker=isolated?currentExecutable():std::filesystem::path{};
    const auto bridge=PluginRenderPipeline::latencyForDevice(512,512,48000,48000);
    const bool effectTest=test.starts_with("effect-");
    const std::uint32_t gainId=vst?1002u:0u;
    auto seed=makePlugin(path,48000,0,{});require(seed->sendMidiCC({2,7,127}),"Cannot seed looping native fixture");
    {std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();}
    Document baseline;baseline.masterGain=1;baseline.bpm=120;baseline.tempo.clear();baseline.loopRange=true;baseline.loopStart=Beat(1,4);baseline.loopEnd=Beat(isolated && !shortLoop?2:1);
    auto &channel=baseline.channels[0];channel.kind=vst?"vst3":"clap";channel.asset=pathToUtf8(path);channel.pluginState=capturePluginState(*seed);channel.gain=1;
    auto &pattern=baseline.patterns[0];pattern.notes.clear();pattern.midiControls.clear();Note n;n.id="loop-native-held";n.channelId=channel.id;n.midiChannel=2;n.start=Beat{};n.duration=Beat(4);n.pitch.value=431;n.velocity=1;pattern.notes.push_back(n);baseline.clips[0].length=Beat(4);
    MidiControlEvent program;program.id="loop-native-program";program.channelId=channel.id;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=vst?7:127;program.at=Beat(100,24000);pattern.midiControls.push_back(program);
    auto targetId=channel.id;
    if(effectTest){
        const auto state=channel.pluginState;
        channel=Document{}.channels[0];channel.mixer=2;
        pattern.notes.clear();pattern.midiControls.clear();
        baseline.mixer[2].limiterEnabled=true;baseline.mixer[2].limiterLookaheadMs=10;
        targetId=newId();
        baseline.mixer[0].effects={{targetId,pathToUtf8(path),state,0,true}};
    }
    baseline.automation={{"loop-native-gain",targetId,"plugin:"+std::to_string(gainId),true,true,{{"initial",Beat{},.5},{"inside",Beat(3000,24000),.75},{"outside",Beat(3),.6}}}};
    for(unsigned mode:{0u,1u}){
        app.document_=baseline;app.history_=History{};app.channelIndex_=app.patternIndex_=0;app.loop_=true;app.pluginWriteMode_=int(mode);app.pluginRecordOutput_=true;app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
        app.engine_.setLoop(true);app.engine_.prepare(baseline,base,48000,false,worker,bridge);app.preparedDocument_=std::make_shared<const Document>(baseline);app.playing_=app.enginePreviewing_=true;app.paused_=false;
        auto low=baseline,high=baseline;
        for(auto *d:{&low,&high}){for(auto &p:d->automation[0].points)p.value=d==&low?0:1;d->automation[0].points.front().value=.5;d->automation[0].points.insert(d->automation[0].points.begin()+1,{"unity-after-identical-attack",Beat(1,24000),d==&low?0.:1.});}
        auto lowEngine=std::make_unique<AudioEngine>(),highEngine=std::make_unique<AudioEngine>();
        for(auto *e:{lowEngine.get(),highEngine.get()})e->setLoop(true);
        lowEngine->prepare(low,base,48000,false,worker,bridge);highEngine->prepare(high,base,48000,false,worker,bridge);
        // Freeze independent low/high references before the single real-time
        // engine runs. Two prepared loops cover its initial and periodic audio;
        // no extra worker engines compete for the live loop preparation deadline.
        const unsigned firstLoopFrames=isolated && !shortLoop?48000:24000,loopFrames=firstLoopFrames-6000,referenceFrames=firstLoopFrames+loopFrames;
        std::vector<float> lowAudio(referenceFrames*2),highAudio(referenceFrames*2);std::atomic<bool> referenceDone=false;std::exception_ptr referenceFailure;
        std::thread referenceAudio([&]{try{for(unsigned at=0;at<referenceFrames;){const auto count=std::min(512u,referenceFrames-at);lowEngine->process(lowAudio.data()+at*2,count);highEngine->process(highAudio.data()+at*2,count);if(lowEngine->takePluginProcessingError() || highEngine->takePluginProcessingError())throw std::runtime_error("Native loop reference processing failed");at+=count;std::this_thread::sleep_for(std::chrono::milliseconds(1));}}catch(...){referenceFailure=std::current_exception();}lowEngine->stopProcessing();highEngine->stopProcessing();referenceDone.store(true,std::memory_order_release);});
        while(!referenceDone.load(std::memory_order_acquire)){lowEngine->mainThreadTick();highEngine->mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}referenceAudio.join();if(referenceFailure)std::rethrow_exception(referenceFailure);lowEngine.reset();highEngine.reset();
        auto editorInstance=[&]{return effectTest?app.engine_.effect(0,0):app.engine_.instrument(0);};
        auto playbackInstance=[&]{return effectTest?app.engine_.effect(0,0):app.engine_.renderInstrument(0);};
        auto *editor=editorInstance();const auto identity=playbackInstance();
        if(effectTest)require(app.engine_.effectInputLatencyFrames(0,0)==480,"Native effect fixture lost upstream latency");
        auto arm=[&]{if(effectTest)app.startPluginAutomationTake(0,0);else app.startPluginAutomationTake();};
        if(effectTest)app.engine_.rememberEffectManualParameter(0,0,gainId,.83);
        require(editor->showEditor(),"Cannot open native gesture fixture editor");
        struct FixtureWindow {HWND owner,child;};
        FixtureWindow fixtureWindow{owner,nullptr};
        EnumWindows(+[](HWND root,LPARAM context)->BOOL{
            auto &window=*reinterpret_cast<FixtureWindow *>(context);
            if(GetWindow(root,GW_OWNER)!=window.owner)return TRUE;
            EnumChildWindows(root,+[](HWND child,LPARAM value)->BOOL{
                wchar_t title[96]{};
                GetWindowTextW(child,title,96);
                if(std::wcscmp(title,L"Centweave native gesture fixture"))return TRUE;
                reinterpret_cast<FixtureWindow *>(value)->child=child;
                return FALSE;
            },context);
            return window.child==nullptr;
        },reinterpret_cast<LPARAM>(&fixtureWindow));
        const auto gestureWindow=fixtureWindow.child;
        require(gestureWindow && IsWindow(gestureWindow),"Native fixture view did not create its input window");
        auto gesture=[&](unsigned action,double value=0){const unsigned x=action==1?50:action==2?100+unsigned(std::lround(value*100)):250;require(PostMessageW(gestureWindow,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(x,20))!=0,"Cannot post native fixture gesture");require(PostMessageW(gestureWindow,WM_LBUTTONUP,0,MAKELPARAM(x,20))!=0,"Cannot release native fixture input");};
        std::atomic<bool> stopAudio=false,audioFailed=false,compare=false;std::atomic<double> expectedGain{.75};std::atomic<std::uint64_t> frames{0},compared{0};std::exception_ptr failure;double maxError=0;
        std::thread audio([&]{try{
            std::array<float,1024> actual{};auto next=std::chrono::steady_clock::now();
            // As in MiniaudioBackend, scheduler jitter must not retrospectively
            // move a gesture when the next callback publishes its timestamp.
            DevicePreviewClock previewClock;
            constexpr auto stall=std::chrono::milliseconds(50);
            while(!stopAudio.load(std::memory_order_acquire)){
                const auto now=std::chrono::steady_clock::now();const auto ns=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
                const auto block=previewClock.next(ns,512,48000,std::chrono::duration_cast<std::chrono::nanoseconds>(stall).count());
                app.engine_.processInputAt(nullptr,0,actual.data(),512,ns,block);
                if(app.engine_.takePluginProcessingError())throw std::runtime_error(std::string("Native loop engine: ")+app.engine_.processingErrorReason());
                if(compare.load(std::memory_order_acquire)){const auto gain=expectedGain.load(std::memory_order_relaxed);for(unsigned i=0;i<1024;++i){const auto frame=frames.load(std::memory_order_relaxed)+i/2;const auto reference=frame<firstLoopFrames?frame:firstLoopFrames+(frame-firstLoopFrames)%loopFrames;const auto lo=lowAudio[reference*2+i%2],hi=highAudio[reference*2+i%2];const auto error=std::abs(double(actual[i])-(lo+(hi-lo)*gain));maxError=std::max(maxError,error);if(error>=4e-6){std::cerr<<"LOOP_NATIVE_MISMATCH vst="<<vst<<" isolated="<<isolated<<" write="<<mode<<" frames="<<frames.load()<<" sample="<<i<<" gain="<<gain<<" actual="<<actual[i]<<" low="<<lo<<" high="<<hi<<" error="<<error<<std::endl;throw std::runtime_error("Loop native manual/preview audio differs from independent held-note reference");}}compared.fetch_add(1024,std::memory_order_relaxed);}
                frames.fetch_add(512,std::memory_order_release);
                if(now>next+stall)next=now;
                next+=std::chrono::nanoseconds(10666667);
                std::this_thread::sleep_until(next);
            }
        }catch(...){failure=std::current_exception();audioFailed.store(true,std::memory_order_release);}
            app.engine_.stopProcessing();
        });
        auto pump=[&]{
            if(audioFailed.load(std::memory_order_acquire)){app.engine_.mainThreadTick();std::rethrow_exception(failure);}
            MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
            app.engine_.mainThreadTick();app.pluginAutomationTick();app.pollPlaybackCompilation();
            if(app.pluginTake_ && app.pluginTake_->failed())throw std::runtime_error(std::string("Native loop capture: ")+app.status_);
            if(app.pluginLoopPreview_ && !app.pluginLoopPreview_->error().empty())throw std::runtime_error(app.pluginLoopPreview_->error());
        };
        auto until=[&](auto predicate,const char *message){const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(30);while(!predicate()){pump();require(std::chrono::steady_clock::now()<end,message);std::this_thread::sleep_for(std::chrono::milliseconds(1));}pump();};
        auto advance=[&](unsigned count){const auto target=frames.load()+count;until([&]{return frames.load()>=target;},"Continuous native loop audio did not advance");};
        auto steady=[&](double gain,unsigned count){compare.store(false,std::memory_order_release);advance(app.engine_.latencyFrames()+2048);expectedGain.store(gain,std::memory_order_relaxed);compare.store(true,std::memory_order_release);advance(count);compare.store(false,std::memory_order_release);};
        auto fresh=[&]{
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            for(;;){
                pump();
                const auto now=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
                PluginEventClock::Snapshot latest{};
                if(app.engine_.latestMidiCallback(latest) && latest.ns && now>=latest.ns &&
                   now-latest.ns<3000000ull && app.engine_.midiEventFrameAt(now,true)>=0)return;
                require(std::chrono::steady_clock::now()<end,"Native loop callback timestamp never became fresh");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        try{
            advance(4096);arm();require(app.pluginTake_ && app.pluginTakeOutput_ && app.pluginTake_->looping(),"Cannot arm native editor looping take");advance(1024);
            until([&]{return app.engine_.position()>=firstLoopFrames-5000 && app.engine_.position()<firstLoopFrames-2000;},"Cannot position native Begin before loop end");fresh();
            gesture(1);gesture(2,.37);
            until([&]{return app.pluginTake_ && app.pluginTake_->touchingParameter(gainId);},"Native SDK Begin did not acquire looping Touch/Write");
            steady(.37,loopFrames*3);until([&]{return app.pluginLoopPreview_ && app.pluginLoopPreview_->adoptions()>0;},"Native loop preview never adopted");require(app.document_==baseline,"Loop preview committed the document");
            fresh();gesture(3);until([&]{return app.pluginTake_ && !app.pluginTake_->touchingParameter(gainId);},"Native End was not captured before finalization");advance(2048);
            // A second Begin inside this same take rejects a missing first
            // End in Write as well as Touch; do not infer End from finalization.
            fresh();gesture(1);gesture(2,.37);until([&]{return app.pluginTake_ && app.pluginTake_->touchingParameter(gainId);},"Second native Begin was not captured");advance(2048);fresh();gesture(3);until([&]{return app.pluginTake_ && !app.pluginTake_->touchingParameter(gainId);},"Second native End was not captured");advance(1024);
            app.finishPluginAutomationTake(false);
            if(effectTest){
                gesture(1);gesture(2,.42);advance(1024);gesture(3);
            }
            until([&]{return !app.pluginLoopPreview_;},"Native loop discard did not restore baseline");require(app.document_==baseline && app.preparedDocument_ && *app.preparedDocument_==baseline,"Native loop discard changed project/playback baseline");steady(.75,loopFrames);
            arm();advance(1024);fresh();gesture(1);gesture(2,.61);
            until([&]{return app.pluginTake_ && app.pluginTake_->touchingParameter(gainId);},"Second native gesture did not acquire parameter");steady(.61,loopFrames*3);
            fresh();gesture(3);until([&]{return app.pluginTake_ && !app.pluginTake_->touchingParameter(gainId);},"Native End was not captured before finalization");advance(2048);app.finishPluginAutomationTake(true);
            until([&]{return !app.pluginLoopPreview_;},"Native loop Keep did not finish publication");steady(.61,loopFrames);
            const auto saved=app.document_;require(saved!=baseline && saved.patterns==baseline.patterns,"Native loop Keep changed note data or omitted automation");
            require(std::abs(automationValueAtBeat(saved.automation[0],3,0)-.6)<1e-9,"Native loop overwrote outside automation");
            require(app.history_.undo(app.document_) && app.document_==baseline && app.history_.redo(app.document_) && app.document_==saved,"Native loop Keep/Discard did not preserve one Undo edge");
            const auto file=output/(mode?"loop-native-write.cwv":"loop-native-touch.cwv");saveProject(saved,file);require(loadProject(file)==saved,"Native loop project did not roundtrip");
            require(editorInstance()==editor && playbackInstance()==identity,"Native loop replaced editable plugin or playback wrapper");
            if(effectTest){
                require(app.engine_.setEffectParameterAutomationRead(0,0,gainId,false) &&
                    app.engine_.restoreEffectManualLive(0,0,gainId),"Cannot read the preserved manual effect baseline");
                steady(.83,loopFrames);
            }
            stopAudio.store(true,std::memory_order_release);audio.join();editor->hideEditor();if(failure)std::rethrow_exception(failure);app.playing_=app.enginePreviewing_=false;app.stop();
            std::cout<<"LOOP_NATIVE effect="<<effectTest<<" vst="<<vst<<" isolated="<<isolated<<" write="<<mode<<" samples="<<compared.load()<<" maxError="<<maxError<<" heldAcrossLoops=1 actualPreview=1 nativeWindowInput=1 nativeBeginValueEnd=1 keepDiscardUndoSave=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';
        }catch(...){compare.store(false,std::memory_order_release);stopAudio.store(true,std::memory_order_release);if(audio.joinable())audio.join();editor->hideEditor();app.playing_=app.enginePreviewing_=false;app.stop();throw;}
    }return 0;
#endif
}
if(test=="plugin-clap-native-parameter-tail"){
    const auto path=pathToUtf8(std::filesystem::absolute(fixture));
    for(bool effect:{false,true}){
        app.stop();app.document_=Document{};app.history_=History{};
        auto &d=app.document_;d.bpm=120;d.tempo.clear();d.loopRange=false;
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};
        d.clips[0].length=Beat(4);
        if(effect)d.mixer[0].effects={{newId(),path,{},0,true}};
        else {d.channels[0].kind="clap";d.channels[0].asset=path;}
        const auto target=effect?d.mixer[0].effects.front().id:d.channels[0].id;
        app.loop_=false;app.channelIndex_=app.patternIndex_=0;app.pluginRecordOutput_=true;
        app.pluginWriteMode_=int(AutomationWriteMode::Latch);
        app.isolatePlugins_=app.isolatePluginsDraft_=true;
        app.engine_.setLoop(false);app.engine_.prepare(d,base,48000,false,currentExecutable(),512);
        app.preparedDocument_=std::make_shared<const Document>(d);
        app.playing_=app.enginePreviewing_=true;app.paused_=false;
        if(effect)app.startPluginAutomationTake(0,0);
        else app.startPluginAutomationTake();
        std::array<float,256> audio{};
        // Pause with just half a bridge packet and no intervening GUI tick.
        app.engine_.process(audio.data(),128);
        app.engine_.stopProcessing();
        require(!app.engine_.takePluginProcessingError(),"CLAP partial packet processing failed");
        app.pause();
        require(!app.pluginTake_ && app.paused_ && d.automation.size()==1 &&
                d.automation.front().channelId==target && d.automation.front().parameter=="plugin:0" &&
                std::any_of(d.automation.front().points.begin(),d.automation.front().points.end(),
                            [](const auto &p){return std::abs(p.value-.8)<1e-9;}),
                effect?"Pause lost the last isolated effect edit":"Pause lost the last isolated instrument edit");
        require(app.history_.undo(d) && d.automation.empty(),"Pause did not commit exactly one undoable take");
    }
    return 0;
}
if(test=="plugin-native-parameter" || test=="plugin-native-parameter-isolated"){
    const bool isolated=test=="plugin-native-parameter-isolated";require(fixture.extension()==".vst3","VST3 native callback fixture required");app.stop();
    if(!isolated){
        // 2008 is inert in DSP but its setter synchronously performs edit 1002.
        // Check the first block before any UI tick or lane can replay the edit.
        alignas(std::atomic_ref<std::uint32_t>::required_alignment) std::uint32_t sharedGuard=latchGuardBit|4u;
        auto probe=makePlugin(std::filesystem::absolute(fixture),48000,0,{});
        constexpr auto firstLatch=latchGuardBit|1u,secondLatch=latchGuardBit|2u,thirdLatch=latchGuardBit|3u;
        probe->setEditorReadGuard(firstLatch);
        probe->setParameterTouchGuard(firstLatch);
        require(probe->setAutomationParameter(1002,.75),"Cannot queue the old VST3 curve");
        probe->setParameter(2007,0);
        require(probe->parameterGestureActive(1002) && !probe->parameterLatched(1002,firstLatch),
                "VST3 Begin acquired Latch before an accepted value");
        require(probe->applyProjectParameter(2008,.375).has_value(),"Nested VST3 edit rejected");
        probe->setParameter(2009,0);
        require(!probe->parameterGestureActive(1002) && probe->parameterLatched(1002,firstLatch) &&
                !probe->parameterLatched(2008,firstLatch),"Fast VST3 gesture lost its latch or latched the outer host edit");
        const auto inner=directVst3ProjectEditSerial(*probe,1002);
        const auto outer=directVst3ProjectEditSerial(*probe,2008);
        std::array<float,512> pcm{},primary{},auxiliary{};
        probe->render(pcm.data(),256);
        // This native fixture also emits an inverted quarter-level auxiliary
        // bus. Check the main attack and both terms of the stereo downmix.
        const auto supplied=probe->copyOutputBus(0,primary.data(),256) &&
                            probe->copyOutputBus(1,auxiliary.data(),256);
        const auto attack=2*probe->latencyFrames();
        require(supplied && !probe->takeProcessingError() && attack<pcm.size() &&
                std::abs(primary[attack]-.0375)<1e-7 &&
                std::abs(auxiliary[attack]+.25*.0375)<1e-7 &&
                std::abs(pcm[attack]-.75*.0375)<1e-7,
                "Nested VST3 edit did not reach the processor in its first block");
        require(inner && outer==inner+1,"Nested VST3 edit lost its project serial");
        const auto rendersGain=[&](double gain){
            probe->render(pcm.data(),256);
            return probe->copyOutputBus(0,primary.data(),256) && !probe->takeProcessingError() &&
                   std::abs(primary[attack]-.1*gain)<1e-7;
        };
        // The editor has armed another take while an older audio block is
        // still in flight. No UI poll occurs between either edit and render.
        probe->setEditorReadGuard(secondLatch);
        probe->setParameterTouchGuard(firstLatch);
        require(!probe->parameterLatched(1002,secondLatch) && probe->setAutomationParameter(1002,.75) && rendersGain(.75),
                "The previous VST3 latch leaked into a new take");
        require(probe->setAutomationParameter(1002,.25),"Cannot queue VST3 curve before Value");
        probe->setParameter(2008,.625);
        require(!probe->parameterGestureActive(1002) && probe->parameterLatched(1002,secondLatch) &&
                rendersGain(.625),"VST3 Value without Begin lost to the old curve");
        probe->setParameterTouchGuard(secondLatch);
        require(probe->setAutomationParameter(1002,.75) && rendersGain(.625),"VST3 Latch ended before a UI poll");
        require(probe->setManualAutomationParameter(1002,.5) && rendersGain(.5),"VST3 Latch swallowed a host edit");
        require(probe->sendMidiCC({2,7,64}) && rendersGain(64./127),"VST3 Latch swallowed mapped MIDI");
        // An insert queues the next curve before updating its audio guard.
        probe->setEditorReadGuard(0);
        require(probe->setAutomationParameter(1002,.75),"VST3 rejected the first curve after Latch");
        probe->setParameterTouchGuard(0);
        require(rendersGain(.75),"The previous VST3 latch suppressed the first block after release");
        // A worker can still be consuming an old packet after the editor
        // receives its next token. Verify both queue and render checks.
        probe->bindEditorReadGuard(&sharedGuard);
        require(probe->setAutomationParameter(1002,.25),"Cannot queue the earlier worker curve");
        probe->setParameter(2008,.375);
        probe->setParameterTouchGuard(secondLatch);
        require(probe->parameterLatched(1002,latchGuardBit|4u) && rendersGain(.375) &&
                probe->setAutomationParameter(1002,.75) && rendersGain(.375),
                "An old VST3 packet overwrote the shared editor's latch");
        std::atomic_ref(sharedGuard).store(1,std::memory_order_release);
        require(probe->setAutomationParameter(1002,.5) && rendersGain(.5),
                "VST3 failed to resume the curve on switching to Touch");
        probe->bindEditorReadGuard(nullptr);
        probe->setEditorReadGuard(thirdLatch);
        probe->setParameterTouchGuard(thirdLatch);
        probe->deferEditorParameter(1002);
        require(probe->applyProjectParameter(1002,.5).has_value() && probe->applyProjectParameter(2008,.375).has_value() &&
                !probe->parameterLatched(1002,thirdLatch) && probe->setAutomationParameter(1002,.75) && rendersGain(.75),
                "A deferred or host VST3 edit prematurely blocked the new curve");
        probe->stopProcessing();
    }
    auto seed=makePlugin(std::filesystem::absolute(fixture),48000,0,{});require(seed->sendMidiCC({2,7,127}),"Cannot seed native fixture");{std::array<float,2> pcm{};seed->render(pcm.data(),1);seed->stopProcessing();seed->mainThreadTick();}
    Document baseline;baseline.masterGain=1;baseline.bpm=120;baseline.tempo.clear();baseline.channels[0].gain=1;baseline.channels[0].kind="vst3";baseline.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));baseline.channels[0].pluginState=capturePluginState(*seed);baseline.loopRange=false;
    auto &pattern=baseline.patterns[0];pattern.notes.clear();pattern.midiControls.clear();Note n;n.id="native-parameter-note";n.channelId=baseline.channels[0].id;n.midiChannel=2;n.start=Beat{};n.duration=Beat(4);n.pitch.value=431;n.velocity=1;pattern.notes.push_back(n);
    MidiControlEvent program;program.id="native-parameter-program";program.channelId=n.channelId;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=7;program.at=Beat(100,24000);pattern.midiControls.push_back(program);baseline.clips[0].length=Beat(4);
    AutomationLane lane;lane.id="native-parameter-gain";lane.channelId=n.channelId;lane.parameter="plugin:1002";lane.step=true;lane.points={{newId(),Beat{},.5},{newId(),Beat(3000,24000),.75}};baseline.automation={lane};
    for(int mode:{0,1}){
        app.document_=baseline;app.channelIndex_=app.patternIndex_=0;app.history_=History{};app.loop_=false;app.pluginWriteMode_=mode;app.pluginRecordOutput_=true;app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
        const auto worker=isolated?currentExecutable():std::filesystem::path{};app.engine_.setLoop(false);app.engine_.prepare(baseline,base,48000,false,worker,512);app.playing_=app.enginePreviewing_=true;app.preparedDocument_=std::make_shared<const Document>(baseline);
        auto low=baseline,high=baseline;for(auto &point:low.automation[0].points)point.value=0;for(auto &point:high.automation[0].points)point.value=1;
        auto lowEngine=std::make_unique<AudioEngine>(),highEngine=std::make_unique<AudioEngine>();lowEngine->prepare(low,base,48000,false,worker,512);highEngine->prepare(high,base,48000,false,worker,512);
        std::array<float,2048> actual{},lowPcm{},highPcm{};unsigned compared=0;double error=0;
        // The two reference engines run sequentially on this test thread. Start the
        // monitored block at the gesture, before their IPC can stall the test clock.
        auto blockStart=[]{
            return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        };
        auto advance=[&](unsigned frames,double gain,std::uint64_t gestureNs=0){
            for(unsigned at=0;at<frames;){
                const auto count=std::min(256u,frames-at);
                app.engine_.mainThreadTick();lowEngine->mainThreadTick();highEngine->mainThreadTick();
                lowEngine->process(lowPcm.data(),count);highEngine->process(highPcm.data(),count);
                if(!at && gestureNs)app.engine_.processInputAt(nullptr,0,actual.data(),count,gestureNs);
                else app.engine_.process(actual.data(),count);
                if(app.engine_.takePluginProcessingError())throw std::runtime_error(std::string("Native monitored engine: ")+app.engine_.processingErrorReason());
                if(lowEngine->takePluginProcessingError())throw std::runtime_error(std::string("Native low reference: ")+lowEngine->processingErrorReason());
                if(highEngine->takePluginProcessingError())throw std::runtime_error(std::string("Native high reference: ")+highEngine->processingErrorReason());
                if(at>=1024)for(unsigned j=0;j<count*2;++j){error=std::max(error,std::abs(double(actual[j])-(lowPcm[j]+(highPcm[j]-lowPcm[j])*gain)));++compared;}
                at+=count;if(isolated && at<frames)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
            if(error>=4e-6)std::cerr<<"NATIVE_PARAMETER mode="<<mode<<" gain="<<gain<<" position="<<app.engine_.position()<<" error="<<error<<" status="<<app.status_<<std::endl;
            require(error<4e-6,"Native gesture did not control independently prepared playback audio");
        };
        advance(2048,.5);app.startPluginAutomationTake();require(app.pluginTake_ && app.pluginTakeOutput_,"Cannot arm native gesture recording");require(app.pluginTakeParameters_.size()>128 && std::none_of(app.pluginTakeParameters_.begin(),app.pluginTakeParameters_.end(),[](auto id){return id>=3000;}),"Native arm omitted ordinary parameters or armed preset selectors");
        if(mode)advance(2048,1);
        auto *editor=app.engine_.instrument(0);
        auto renderGesture=[&](double gain,auto send){
            const auto begin=blockStart();
            send();
            const auto end=blockStart();
            // Simulate the 48 kHz callbacks which a real device would deliver
            // during the synchronous SDK round trip. Never bridge the separate
            // no-callback interval in the expired-event test below.
            for(std::uint64_t block=0;;++block){
                const auto ns=begin+block*256*1000000000ull/48000;
                if(ns>end)break;
                advance(256,gain,ns);
            }
            app.pluginAutomationTick();
            if(app.pluginTake_->failed())throw std::runtime_error(app.status_);
        };
        renderGesture(.5,[&]{editor->setParameter(2007,0);editor->setParameter(2008,.37);});
        require(!app.pluginTake_->readsParameter(1002),"SDK Begin did not acquire Touch/Write parameter");advance(4096,.37);
        renderGesture(.37,[&]{editor->setParameter(2009,0);});
        advance(2048,mode?.37:.75);
        app.finishPluginAutomationTake(true);require(!app.pluginTake_ && app.document_.automation!=baseline.automation,"Native take was not committed");advance(2048,.75);
        const auto saved=app.document_;const auto file=output/(mode?"native-write.cwv":"native-touch.cwv");saveProject(saved,file);require(loadProject(file)==saved,"Native take did not roundtrip");require(app.history_.undo(app.document_) && app.document_.automation==baseline.automation,"Native take Undo failed");require(app.history_.redo(app.document_) && app.document_==saved,"Native take Redo failed");
        advance(256,.75);app.startPluginAutomationTake();std::this_thread::sleep_for(std::chrono::milliseconds(30));
        editor->setParameter(2007,0);editor->setParameter(2008,.22);app.pluginAutomationTick();require(app.pluginTake_ && app.pluginTake_->failed(),"Expired native SDK timestamp was assigned a fabricated project position");
        app.finishPluginAutomationTake(false);editor->setParameter(2009,0);require(app.document_==saved && !app.pluginTake_,"Rejected native event changed the saved project");
        lowEngine->stopProcessing();highEngine->stopProcessing();app.engine_.stopProcessing();app.playing_=app.enginePreviewing_=false;
        std::cout<<"NATIVE_PARAMETER isolated="<<isolated<<" mode="<<mode<<" compared="<<compared<<" maxError="<<error<<" sdkBeginValueEnd=1 armed=157 staleRejected=1 keepUndoRedoSave=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';
    }return 0;
}
if(test=="plugin-timeline-parameter" || test=="plugin-timeline-parameter-isolated" || test=="plugin-clap-native-parameter" || test=="plugin-clap-native-parameter-isolated"){
    const bool native=test=="plugin-clap-native-parameter" || test=="plugin-clap-native-parameter-isolated";const bool isolated=test=="plugin-timeline-parameter-isolated" || test=="plugin-clap-native-parameter-isolated";require(fixture.extension()==".clap","CLAP timeline fixture required");app.stop();
    auto seed=makePlugin(std::filesystem::absolute(fixture),48000,0,{});require(seed->sendMidiCC({2,7,127}),"Cannot seed timeline fixture");
    {std::array<float,2> pcm{};seed->render(pcm.data(),1);seed->stopProcessing();}
    Document baseline;baseline.masterGain=1;baseline.bpm=120;baseline.tempo.clear();baseline.channels[0].gain=1;baseline.channels[0].kind="clap";baseline.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));baseline.channels[0].pluginState=capturePluginState(*seed);baseline.loopRange=false;
    auto &pattern=baseline.patterns[0];pattern.notes.clear();pattern.midiControls.clear();Note n;n.id="manual-ui-note";n.channelId=baseline.channels[0].id;n.midiChannel=2;n.start=Beat{};n.duration=Beat(2);n.pitch.value=431;n.velocity=1;pattern.notes.push_back(n);
    MidiControlEvent program;program.id="manual-ui-program";program.channelId=n.channelId;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=127;program.at=Beat(100,24000);pattern.midiControls.push_back(program);baseline.clips[0].length=Beat(2);
    AutomationLane lane;lane.id="manual-ui-gain";lane.channelId=n.channelId;lane.parameter="plugin:0";lane.step=true;lane.points={{newId(),Beat{},.5},{newId(),Beat(3000,24000),.75}};baseline.automation={lane};
    if(!native && !isolated)verifyLinearTakeRollback(baseline);
    auto panelFrame=[&](gui::Input input={}){clock+=1./30;gui.beginFrame(input,width,height,clock);gui::Rect window{10,10,600,880};if(gui.beginWindow("timeline-parameter","Plugin timeline",window)){
        app.channelSettingsState().pluginPage=3;
        Form form(gui,{20,40,550,830});app.pluginPanel(form);
    }gui.endWindow();gui.endFrame();};
    for(int mode:{0,1,2}){
        app.document_=baseline;app.channelIndex_=app.patternIndex_=0;app.history_=History{};app.loop_=false;app.pluginWriteMode_=mode;app.pluginRecordOutput_=native;app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
        const auto worker=isolated?currentExecutable():std::filesystem::path{};app.engine_.setLoop(false);app.engine_.prepare(baseline,base,48000,false,worker,512);app.playing_=app.enginePreviewing_=true;app.preparedDocument_=std::make_shared<const Document>(baseline);
        auto unit=baseline;unit.automation[0].points.back().value=1;unit.automation[0].points.insert(unit.automation[0].points.begin()+1,{newId(),Beat(1,24000),1});auto reference=std::make_unique<AudioEngine>();reference->prepare(unit,base,48000,false,worker,512);require(app.engine_.hasPreparedProgramSource(0),"Timeline UI lacks private source");
        std::array<float,512> actual{},wanted{};unsigned compared=0;double error=0;
        auto advance=[&](unsigned frames,double gain,bool compare=true){for(unsigned at=0;at<frames;){const auto count=std::min(256u,frames-at);app.engine_.mainThreadTick();reference->mainThreadTick();app.engine_.process(actual.data(),count);reference->process(wanted.data(),count);require(!app.engine_.takePluginProcessingError() && !reference->takePluginProcessingError(),"Timeline UI monitoring failed");if(compare && at>=std::max(512u,unsigned((app.engine_.latencyFrames()+255)/256*256)))for(unsigned j=0;j<count*2;++j){error=std::max(error,std::abs(double(actual[j])-wanted[j]*gain));++compared;}at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}if(error>=4e-6)std::cerr<<"TIMELINE_UI mode="<<mode<<" position="<<app.engine_.position()<<" gain="<<gain<<" maxError="<<error<<" latency="<<app.engine_.latencyFrames()<<" referenceLatency="<<reference->latencyFrames()<<" status="<<app.status_<<std::endl;require(error<4e-6,"Host Touch/Write slider changed display without changing prepared timeline audio");};
        advance(1024,.5);app.startPluginAutomationTake();require(app.pluginTake_ && app.pluginTakeOutput_==native,"Cannot arm parameter recording");
        require(app.pluginTake_->readsParameter(0)==(mode!=1),"Only Write may override a lane before the first gesture");
        if(mode==1)advance(1024,1); // Write must hear its initial values before any gesture.
        if(mode==2)advance(1024,.5);
        if(native){
            require(app.engine_.instrument(0)->logicalVoices()==0 && app.engine_.renderInstrument(0)->logicalVoices()>0,"Native editor was not tested independently of the audible note receiver");
            auto *editor=app.engine_.instrument(0);
            if(mode==2 && !isolated){
                panelFrame();panelFrame();const auto label=textPoint("Gain");
                const auto before=editor->parameterSnapshot()[0].value;
                gui::Input mouse;mouse.mouse={20+150+370*.25f,label.y};panelFrame(mouse);
                mouse.buttons[0]=true;mouse.presses[0]=1;panelFrame(mouse);
                mouse.buttons[0]=false;mouse.presses[0]=0;mouse.releases[0]=1;panelFrame(mouse);panelFrame();
                require(editor->parameterSnapshot()[0].value==before && app.pluginTake_->readsParameter(0),"Host slider bypassed the native automation recorder");
            }
            editor->setParameter(1,0);editor->setParameter(2,.37);
            for(unsigned pump=0;pump<16;++pump){advance(256,.5);app.pluginAutomationTick();if(!app.pluginTake_->readsParameter(0) && std::abs(editor->parameterSnapshot()[0].value-.37)<1e-9)break;}
            require(!app.pluginTake_->failed() && !app.pluginTake_->readsParameter(0),"CLAP request_callback/request_flush did not acquire native Touch/Write");advance(4096,.37);
            editor->setParameter(3,0);for(unsigned pump=0;pump<16;++pump){advance(256,.37);app.pluginAutomationTick();}
            require(!app.pluginTake_->failed(),"CLAP native End invalidated the recording");advance(1024,mode?.37:.75);
            app.finishPluginAutomationTake(true);require(!app.pluginTake_ && app.document_.automation!=baseline.automation,"CLAP native take was not committed");advance(1024,.75);
            const auto saved=app.document_;const auto file=output/(mode==2?"clap-native-latch.cwv":mode?"clap-native-write.cwv":"clap-native-touch.cwv");saveProject(saved,file);require(loadProject(file)==saved,"CLAP native take failed save/reopen");require(app.history_.undo(app.document_) && app.document_.automation==baseline.automation,"CLAP native Undo failed");require(app.history_.redo(app.document_) && app.document_==saved,"CLAP native Redo failed");
            reference->stopProcessing();app.engine_.stopProcessing();app.playing_=app.enginePreviewing_=false;
            std::cout<<"CLAP_NATIVE_PARAMETER isolated="<<isolated<<" mode="<<mode<<" compared="<<compared<<" maxError="<<error<<" mainCallbackAudioFlush=1 requiresProcess=1 keepUndoRedoSave=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';continue;
        }
        panelFrame();panelFrame();const auto label=textPoint("Gain");gui::Input mouse;mouse.mouse={20+150+370*.25f,label.y};panelFrame(mouse);mouse.buttons[0]=true;mouse.presses[0]=1;panelFrame(mouse);
        const auto parameter=app.engine_.instrument(0)->parameterSnapshot()[0];require(parameter.value>.1 && parameter.value<.4 && !app.pluginTake_->readsParameter(parameter.id),"Actual host slider did not begin parameter ownership");
        advance(4096,parameter.value);mouse.buttons[0]=false;mouse.presses[0]=0;mouse.releases[0]=1;panelFrame(mouse);panelFrame();advance(1024,mode?parameter.value:.75);
        require(app.pluginTake_->readsParameter(parameter.id)==(mode==0),"Host slider released the wrong read policy");
        app.finishPluginAutomationTake(true);require(!app.pluginTake_ && app.document_.automation!=baseline.automation,"Keep did not commit host parameter take");advance(1024,.75);
        const auto saved=app.document_;const auto file=output/(mode==2?"latch-timeline.cwv":mode?"write-timeline.cwv":"touch-timeline.cwv");saveProject(saved,file);require(loadProject(file)==saved,"Host timeline take failed save/reopen");
        require(app.history_.undo(app.document_) && app.document_.automation==baseline.automation,"Host timeline take Undo failed");require(app.history_.redo(app.document_) && app.document_==saved,"Host timeline take Redo failed");
        reference->stopProcessing();app.engine_.stopProcessing();app.playing_=app.enginePreviewing_=false;
        std::cout<<"UI_TIMELINE_PARAMETER isolated="<<isolated<<" mode="<<mode<<" compared="<<compared<<" maxError="<<error<<" actualSlider=1 writeInitial=1 release=1 keepUndoRedoSave=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';
    }
    if(native && isolated){
        // A plain pattern should be playable immediately with the already loaded worker.
        app.stop();
        auto plain=baseline;
        plain.patterns.front().midiControls.clear();
        plain.automation.clear();
        app.document_=plain;
        app.headlessAudio_=true;
        app.prepareMainAudio(48000,512);
        auto *owner=app.engine_.instrument(0);
        const auto playPattern=[&]{
            app.playRollRange({plain.patterns.front().id,0.,2.,true},true);
            require(app.auditioning_ && app.rollPreview_,"PAT did not start");
            std::array<float,512> audio{};
            double power=0.;
            auto &transport=app.auditionEngine_;
            for(int block=0;block<32;++block){
                transport.mainThreadTick();
                transport.process(audio.data(),256);
                require(!transport.takePluginProcessingError(),"PAT source failed");
                if(block>7)for(float sample:audio)power+=sample*sample;
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
            transport.stopProcessing();
            return power;
        };
        // Check identity, not wall time. Even a fast second instance is a regression.
        for(const auto length:{Beat(2),Beat(1)}){
            app.document_.patterns.front().notes.front().duration=length;
            const auto power=playPattern();
            require(power>0 && app.auditionEngine_.instrument(0)==owner &&
                    isPatternSourceSlot(app.engine_.instrument(0)),
                    "Cold PAT or duration edit loaded another worker");
            app.stop();
            require(app.engine_.instrument(0)==owner && isPatternSourceSlot(app.auditionEngine_.instrument(0)),
                    "Stop did not return the original worker to the project");
        }
        app.document_=plain;
        app.auditionGraph_.reset();
        app.auditionEngine_.releasePrepared();
        // Now supply an independent warm receiver explicitly. Editing the project
        // owner must still be audible on the first PAT start, even after a save.
        app.preparedRollPlugins_.emplace(AppShell::PreparedRollPlugins{
            std::make_shared<const Document>(plain),{},app.pluginWorkerExecutable(),48000,512});
        app.preparedRollPlugins_->plugins.push_back({n.channelId,makeRemotePlugin(
            app.pluginWorkerExecutable(),std::filesystem::absolute(fixture),48000,0,plain.channels[0].pluginState)});
        const auto initialPower=playPattern();
        auto *standby=app.auditionEngine_.instrument(0);
        require(initialPower>0 && standby!=owner,"PAT needs a separate warm receiver for this regression");
        app.stop();
        owner->setParameter(0,.25);
        app.pluginAutomationTick();
        const auto editedPower=playPattern();
        require(app.auditionEngine_.instrument(0)==owner && editedPower<initialPower*.2 && editedPower>initialPower*.02,
                "PAT ignored the edited project gain or recreated the editor");
        const auto wav=output/("edited-pattern-"+newId()+".wav");
        app.exportScopeIndex_=int(AppShell::ExportScope::Pattern);
        app.exportTailIndex_=int(AppShell::ExportTail::Trim);
        const auto draft=app.document_;
        app.startExport(wav);
        const auto stopped=[&]{
            return !app.playing_ && !app.paused_ && !app.enginePreviewing_ && !app.auditioning_ &&
                !app.rollPreview_ && !app.keyboardId_ && !app.patternSourceMask_ &&
                app.engine_.instrument(0)==owner && app.auditionEngine_.instrument(0)==standby;
        };
        require(app.audioExportActive() && stopped(),"Export did not park PAT and return its live receiver");
        app.toggleTransport();
        app.toggleToolbarPlayback();
        app.keyboardOn(440.,.75);
        require(stopped(),"Playback or click audition restarted during export");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline){
            app.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        require(!app.audioExportActive() && stopped() && app.completedExport_==wav &&
                std::filesystem::is_regular_file(wav) && draft==app.document_,
                "Export failed or rewrote the live document and receivers");
        const auto warmPower=playPattern();
        require(app.auditionEngine_.instrument(0)==owner && app.engine_.instrument(0)==standby &&
                warmPower<initialPower*.2 && warmPower>initialPower*.02,
                "First PAT after export lost its gain or reloaded the plugin");
        const auto saved=output/"pattern-source.cwv";
        app.saveTo(saved);
        require(app.auditionEngine_.instrument(0)==owner,"Saving PAT left the project source parked");
        app.stop();
        require(app.engine_.instrument(0)==owner && app.auditionEngine_.instrument(0)==standby,
                "PAT did not return the original project source");
        auto reopened=makePlugin(std::filesystem::absolute(fixture),48000,0,loadProject(saved).channels[0].pluginState);
        require(std::abs(reopened->parameters()[0].value-.25)<1e-5,"Saved the inactive PAT preset");
        const auto replayPower=playPattern();
        require(app.auditionEngine_.instrument(0)==owner && replayPower<initialPower*.2 && replayPower>initialPower*.02,
                "Saved PAT replay used the wrong receiver");
        app.stop();
        require(app.engine_.instrument(0)==owner && app.auditionEngine_.instrument(0)==standby,
                "Saving during PAT needlessly replaced a warm receiver");
        app.document_=plain;
        app.prepareMainAudio(48000,512);
        playPattern();
        auto *edited=app.patternPluginEditor(n.channelId);
        require(edited!=nullptr,"Missing PAT editor");
        app.patternPluginEditors_[n.channelId]=edited;
        edited->setParameter(0,.5);
        app.saveTo(saved);
        require(app.auditionEngine_.instrument(0)==edited && app.preparedDocument_,
                "Saving a first edit in PAT discarded its warm receiver");
        reopened=makePlugin(std::filesystem::absolute(fixture),48000,0,loadProject(saved).channels[0].pluginState);
        require(std::abs(reopened->parameters()[0].value-.5)<1e-5,"PAT edit lost on save");
        app.stopAtPlaybackAnchor();
        require(app.engine_.instrument(0)==edited && app.preparedDocument_,
                "Editing the PAT receiver forced a reload on the next keyboard click");
        auto &channel=app.document_.channels.front();
        const auto worker=app.pluginWorkerExecutable();
        InitialGraphPlugin fresh{channel.id,makeRemotePlugin(worker,std::filesystem::absolute(fixture),48000,0,channel.pluginState)};
        auto changedRoute=channel;
        changedRoute.pluginOutputRoutes.push_back(1);
        require(!app.engine_.keepStoppedSourceForInsert(0,changedRoute,fresh,app.base_,worker) &&
                app.engine_.instrument(0)==edited,"Retained an incompatible output layout");
        require(app.engine_.keepStoppedSourceForInsert(0,channel,fresh,app.base_,worker) &&
                fresh.source.get()==edited,"Adding another plugin replaced the existing editor");
        app.prepareMainAudio(48000,512,std::move(fresh));
        require(app.engine_.instrument(0)==edited,"Preparing the insert lost the retained source");
        {
            auto next=app.document_;
            next.channels.front()=changedRoute;
            require(!app.engine_.retainedInsertSource(next,channel.id,app.base_,worker),
                    "Retained an old instrument after changing its outputs");
            next=app.document_;
            require(app.engine_.retainedInsertSource(next,channel.id,app.base_,worker)==edited,
                    "Unchanged channel required a duplicate preload");
            std::array<InitialGraphPlugin,1> reuse{{{channel.id,{}}}};
            auto broken=channel;
            broken.id=newId();
            broken.asset="missing-insert-regression.clap";
            next.channels.push_back(broken);
            bool failed=false;
            try{app.engine_.prepare(next,app.base_,48000,false,worker,512,false,directVst3PlaybackProtectionFrames,true,{},{},reuse);}catch(const std::exception &){failed=true;}
            require(failed && app.engine_.instrument(0)==edited,"Failed insert retired the old receiver");
            app.prepareMainAudio(48000,512,{},reuse);
            require(app.engine_.instrument(0)==edited,"Insert constructed a second copy of the existing instrument");
        }
        app.prepareMainAudio(44100,512);
        require(!app.engine_.canExchangeStoppedSource(app.auditionEngine_,0),"Borrowed across sample rates");
        auto *differentRate=app.engine_.instrument(0);
        differentRate->setParameter(0,.25);
        app.pluginAutomationTick();
        const auto fallbackPower=playPattern();
        require(app.auditionEngine_.instrument(0)!=differentRate && !app.patternSourceMask_ &&
                fallbackPower<initialPower*.2 && fallbackPower>initialPower*.02,
                "PAT did not copy the new preset into its independent receiver");
        app.stop();

        // Hold the spare receiver without stalling the GUI. A second Space
        // cancels the pending start; the next request must fire exactly once.
        std::promise<std::vector<AppShell::PreparedProjectPlugin>> pending;
        auto cancelled=std::make_shared<std::atomic<bool>>(false);
        app.patternWarmups_.push_back({{std::make_shared<const Document>(app.document_),{},worker,48000,512},
                                        cancelled,pending.get_future()});
        const AppShell::RollTimeRange whole{app.document_.patterns.front().id,0.,2.,true};
        app.playRollRange(whole,true);
        app.pollPatternWarmups();
        require(app.pendingPatternStart_ && !app.rollPreview_,"PAT blocked or raced the background receiver");
        app.toggleTransport();
        require(!app.pendingPatternStart_ && !app.rollPreview_,"Second Space failed to cancel pending PAT");
        app.playRollRange(whole,true);
        const auto selectedPattern=app.patternIndex_;
        app.patternIndex_=app.document_.patterns.size();
        pending.set_value({});
        app.pollPatternWarmups();
        require(!app.pendingPatternStart_ && !app.rollPreview_,"Stale PAT started after leaving its pattern");
        app.patternIndex_=selectedPattern;

        pending=std::promise<std::vector<AppShell::PreparedProjectPlugin>>{};
        app.patternWarmups_.push_back({{std::make_shared<const Document>(app.document_),{},worker,48000,512},
                                        cancelled,pending.get_future()});
        app.playRollRange(whole,true);
        pending.set_value({});
        app.pollPatternWarmups();
        require(app.rollPreview_ && app.auditioning_ && !app.pendingPatternStart_ &&
                app.patternWarmups_.empty(),"Pending PAT did not start when ready");
        app.stop();

        // An automatically connected keyboard can be idle while the user
        // edits a native preset. Its in-flight standby must not undo that edit.
        app.document_=plain;
        app.prepareMainAudio(48000,512);
        app.engine_.prepareInputOrigins();
        const auto original=app.engine_.automaticInputConfig(0);
        require(original.has_value(),"Missing automatic MIDI origin");
        auto preload=std::make_unique<PluginProgramInputEpoch::Preload>(*original);
        auto different=*original;
        ++different.index;
        require(!preload->matches(different),"Standby matched a different plugin index");
        different=*original;
        different.rate=44100;
        require(!preload->matches(different),"Standby matched a different sample rate");
        app.engine_.instrument(0)->setParameter(0,.375);
        require(app.engine_.startAutomaticPluginInput(0,123,std::move(preload),true),
                "Automatic MIDI did not accept the edited receiver");
        const auto connected=app.engine_.capturePluginInputContinuation(0,false);
        require(connected.deviceSession==123 && connected.origin!=original->origin,
                "Automatic input selected the stale startup preset");
        reopened=makePlugin(std::filesystem::absolute(fixture),48000,0,connected.origin);
        require(std::abs(reopened->parameters()[0].value-.375)<1e-5,
                "Automatic input lost the editor's gain");
        app.stop();
    }
    return 0;
}
if(test=="plugin-loop-history" || test=="plugin-loop-history-isolated" || test=="plugin-loop-first" || test=="plugin-loop-first-isolated"){
    const bool first=test=="plugin-loop-first" || test=="plugin-loop-first-isolated";
    const bool isolated=test=="plugin-loop-history-isolated" || test=="plugin-loop-first-isolated",clap=fixture.extension()==".clap";
    const bool vst3Expression=!clap && std::getenv("CENTWEAVE_TEST_VST3_LOOP_EXPRESSION");
    const bool perNoteExpression=clap || vst3Expression;
    // The runtime VST3 fixture uses channel 2's CC7 to request latency
    // changes. Channel 11 has a passive CC7 and all three expressions.
    const unsigned midiChannel=vst3Expression?11u:2u;
    const auto ccStatus=std::uint8_t(0xb0 | midiChannel);
    const auto programStatus=0xc0 | midiChannel;
    const auto noteOnStatus=0x90 | midiChannel;
    const auto noteOffStatus=0x80 | midiChannel;
    if(clap)require(SDL_setenv_unsafe("CENTWEAVE_TEST_CLAP_EXPRESSION_AUDIO","1",1)==0,
                    "Could not enable CLAP audio expression on the fixture");
    app.stop();app.document_=Document{};app.document_.masterGain=1;app.document_.channels[0].gain=1;app.document_.patterns[0].notes.clear();
    auto &channel=app.document_.channels[0];channel.kind=clap?"clap":"vst3";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
    if(vst3Expression){
        auto seed=makePlugin(fixture,48000,0,{});
        seed->setParameter(1002,.75); // Disable the fixture's automatic latency change on initial DSP.
        seed->setParameter(1013,.3125);
        channel.pluginState=capturePluginState(*seed);
        seed=makePlugin(fixture,48000,0,channel.pluginState);
        require(seed->supportsLivePitch() && seed->supportsPressure() && seed->supportsBrightness(),
                "VST3 fixture did not activate all three audible note expressions");
    }
    MidiControlEvent program;program.id="loop-baseline-program";program.channelId=channel.id;program.midiChannel=midiChannel;program.kind=MidiControlKind::ProgramChange;program.controller=clap?127:7;app.document_.patterns[0].midiControls=first?std::vector<MidiControlEvent>{}:std::vector<MidiControlEvent>{program};
    app.document_.bpm=120;app.document_.tempo.clear();app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);app.document_.clips[0].length=Beat(1);
    app.channelIndex_=app.patternIndex_=0;app.history_=History{};app.preparedDocument_.reset();app.isolatePlugins_=app.isolatePluginsDraft_=isolated;app.loop_=true;app.seekBeat_=0;app.midiCountInBars_=0;
    app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Plugin loop history";app.saveMidiRecordingAdvance(app.midiConnectedName_,0);
    app.midiControlInput_.reset();app.midiControlInput_.consume({ccStatus,7,127});app.startMidiRecording();app.refreshMidiAudio();
    require(app.midiTake_ && app.midiLoop_ && app.midiTakeInputState_ && !app.midiLoopNeedsFullHistory(),"Existing plugin pool did not enable full-history recording publication");
    const auto original=app.document_;const auto identity=app.engine_.renderInstrument(0);const auto editable=app.engine_.instrument(0);const auto latency=app.engine_.latencyFrames();std::vector<float> audio(512);
    require(app.engine_.playbackCompileContext().programMask==(first?0u:1u),"GUI fixture did not start with the expected private-pool mask");
    auto advance=[&](unsigned frames,bool publish){for(unsigned at=0;at<frames;){const auto count=std::min(256u,frames-at);app.engine_.mainThreadTick();app.pollPlaybackCompilation();app.engine_.process(audio.data(),count);require(!app.engine_.takePluginProcessingError(),"Plugin loop recording interrupted SDK audio");if(publish)app.updateMidiLoopPlayback();at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}};
    app.handleMidi(ccStatus|(7<<8)|(51<<16));app.handleMidi(programStatus|((clap?23:3)<<8));app.handleMidi(noteOnStatus|(69<<8)|(100<<16));advance(3000,false);
    const auto expression=[&](unsigned bend,unsigned pressure,unsigned brightness){
        app.handleMidi((0xe0 | midiChannel)|(bend<<16));
        app.handleMidi((0xd0 | midiChannel)|(pressure<<8));
        app.handleMidi(ccStatus|(74<<8)|(brightness<<16));
    };
    if(perNoteExpression)expression(96,37,53);
    advance(3000,false);app.handleMidi(noteOffStatus|(69<<8));advance(18000,false);
    const bool seamControls=first && clap && !isolated && language==Language::English;
    const unsigned controlsPerPass=perNoteExpression?3u:2u;
    if(seamControls){
        require(app.midiRecordingBeat()==1,"Fixture did not reach the completed-pass seam");
        app.handleMidi(ccStatus|(7<<8)|(80<<16));app.handleMidi(programStatus|(31<<8));
        const auto &captured=app.midiControlTake_->events();
        require(captured.size()==controlsPerPass+2 && captured[controlsPerPass].at==Beat(1) &&
                captured[controlsPerPass+1].at==Beat(1),
                "At-seam CC and Program were not captured at their original position");
    }
    app.updateMidiLoopPlayback();require(app.playbackCompileTicket_,"Completed plugin pass did not start background compilation");
    std::shared_ptr<const Document> staged;
    auto waitForStagedPass=[&]{
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(45);
        staged.reset();
        while(app.playbackCompileTicket_){app.engine_.mainThreadTick();app.pollPlaybackCompilation();if(app.playbackReady_)staged=app.playbackReady_->after;require(std::chrono::steady_clock::now()<deadline,"Plugin loop publication preparation timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        if(!app.playbackCompileError_.empty())throw std::runtime_error(app.playbackCompileError_);
        require(staged && app.engine_.playbackUpdatePending() && app.pendingMidiLoopPublication_ &&
                app.pendingMidiLoopPublication_->document==staged,"GUI did not queue the completed plugin history");
    };
    waitForStagedPass();
    require(app.pendingMidiLoopPublication_->end==1 && app.midiLoopPublishedEnd_==-1 && !app.midiLoopPlaybackDocument_,
            "Queued history was marked audible before its receipt");
    if(first && clap && !isolated && language==Language::English){
        const auto cancelled=app.pendingMidiLoopPublication_->receipt;
        require(cancelled->cancel(),"Could not cancel the staged pass before the seam");
        advance(1,false);
        app.engine_.mainThreadTick();app.pollPlaybackCompilation();
        require(!app.pendingMidiLoopPublication_ && !app.midiLoopPlaybackDocument_ && app.midiLoopPublishedEnd_==-1 &&
                app.engine_.renderInstrument(0)==identity && app.midiTake_,"Cancelled pass changed the active history");
        app.updateMidiLoopPlayback();
        require(app.playbackCompileTicket_,"Cancelled pass could not be submitted again");
        waitForStagedPass();
        require(app.pendingMidiLoopPublication_->end==1,"Retry skipped the completed pass");
    }
    auto prepared=staged->patterns.back();require(prepared.notes.size()==1 && prepared.midiControls.size()==controlsPerPass && prepared.pluginInputStates.size()==1 && prepared.pluginInputStates[0]==*app.midiTakeInputState_,"Staged pass omitted or duplicated its initial state, CC, Program or note");
    const auto capturedExpression=[](const Note &note,unsigned pressure,unsigned brightness){
        return !note.pressureCurve.empty() && note.pressureCurve.back().value==double(pressure)/127 &&
               !note.brightnessCurve.empty() && note.brightnessCurve.back().value==double(brightness)/127;
    };
    if(perNoteExpression)require(prepared.notes.front().pitchCurve.size()>=2 && prepared.notes.front().pitchCurve.back().cents==100 &&
                    prepared.notes.front().pitchCurve.back().at==Beat(1,8) && capturedExpression(prepared.notes.front(),37,53),
                    "First pass lost its captured pitch, pressure or brightness");
    require(staged->clips.back().sourceOffset==Beat{} && staged->clips.back().length==Beat(1),"Staged full-history source window was folded or shifted");
    double replayPeak=0;for(unsigned at=0;at<48000;at+=256){advance(256,false);for(float value:audio)replayPeak=std::max(replayPeak,std::abs(double(value)));}
    app.engine_.mainThreadTick();app.pollPlaybackCompilation();
    require(!app.engine_.playbackUpdatePending() && replayPeak>.0001 && app.midiLoopPlaybackDocument_==staged &&
            app.midiLoopPublishedEnd_==1,"Completed plugin pass was not heard after boundary adoption");
    const auto firstAudible=app.midiLoopPlaybackDocument_;
    require(app.document_==original && (first?app.engine_.renderInstrument(0)!=identity:app.engine_.renderInstrument(0)==identity) && app.engine_.instrument(0)==editable && app.engine_.latencyFrames()==latency && app.engine_.playbackCompileContext().programMask==1,"Loop publication committed the document or replaced editable source/PDC");
    if(!seamControls){
        const auto *receiver=app.engine_.renderInstrument(0);
        require(app.midiLoop_->completedEnd(app.engine_.capturePosition())>app.midiLoopPublishedEnd_,
                "Fixture did not complete an idle pass");
        app.updateMidiLoopPlayback();
        require(!app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending() &&
                app.midiLoopPlaybackDocument_==firstAudible && app.engine_.renderInstrument(0)==receiver,
                "Empty passes staged replacement receivers for identical history");
    }
    // A later physical pass has a different CC/Program history. Each source
    // window must keep its own inherited state when replayed together.
    app.handleMidi(ccStatus|(7<<8)|(90<<16));app.handleMidi(programStatus|((clap?41:5)<<8));app.handleMidi(noteOnStatus|(72<<8)|(90<<16));advance(3000,false);
    if(perNoteExpression)expression(32,91,106);
    advance(3000,false);app.handleMidi(noteOffStatus|(72<<8));
    advance(unsigned(24000-app.engine_.capturePosition()%24000),false);app.updateMidiLoopPlayback();
    waitForStagedPass();
    require(app.midiLoopPlaybackDocument_==firstAudible,"Second queued pass replaced audible history before the seam");
    require(staged && app.engine_.playbackUpdatePending() && staged->patterns.back().notes.size()==2 &&
            staged->patterns.back().midiControls.size()==2*controlsPerPass+(seamControls?2u:0u),"Second pass did not publish its complete causal history");
    if(seamControls)require(staged->patterns.back().midiControls[controlsPerPass]==app.midiControlTake_->events()[controlsPerPass] &&
                            staged->patterns.back().midiControls[controlsPerPass+1]==app.midiControlTake_->events()[controlsPerPass+1],
                            "Next pass lost the seam events or their ordering");
    require(staged->patterns.back().pluginInputStates==prepared.pluginInputStates && staged->patterns.back().notes.front()==prepared.notes.front() && std::equal(prepared.midiControls.begin(),prepared.midiControls.end(),staged->patterns.back().midiControls.begin()),"Later pass overwrote the first pass or initial state");
    require(staged->clips.back().sourceOffset==Beat(3) && staged->clips.back().length==Beat(1),"Later plugin pass lost its unfolded source window");
    if(perNoteExpression)require(staged->patterns.back().notes.back().pitchCurve.size()>=2 &&
                    staged->patterns.back().notes.front().pitchCurve==prepared.notes.front().pitchCurve &&
                    staged->patterns.back().notes.back().pitchCurve.back().cents==-100 &&
                    capturedExpression(staged->patterns.back().notes.back(),91,106),
                    "Later pass lost its pitch, pressure or brightness");
    prepared=staged->patterns.back();advance(48000,false);app.engine_.mainThreadTick();app.pollPlaybackCompilation();
    require(!app.engine_.playbackUpdatePending() && app.document_==original && app.midiLoopPlaybackDocument_==staged,
            "Second plugin history was not adopted without committing the project");
    auto reference=std::make_unique<AudioEngine>();reference->setLoop(true);reference->prepare(*staged,base,48000,false,isolated?currentExecutable():std::filesystem::path{},512);reference->seek(app.engine_.position());reference->primePluginInputContinuation(0,app.engine_.capturePluginInputContinuation(0));
    std::vector<float> wanted(512);double maxDifference=0,expectedPeak=0;
    const unsigned referenceFrames=vst3Expression?26624u:4096u;
    for(unsigned at=0;at<referenceFrames;at+=256){
        advance(256,false);reference->mainThreadTick();reference->process(wanted.data(),256);
        if(reference->takePluginProcessingError())
            throw std::runtime_error(std::string("Independent two-pass reference failed: ")+reference->processingErrorReason());
        if(at>=2048)for(unsigned i=0;i<512;++i){
            maxDifference=std::max(maxDifference,std::abs(double(audio[i])-wanted[i]));
            expectedPeak=std::max(expectedPeak,std::abs(double(wanted[i])));
        }
    }
    reference->stopProcessing();std::cout<<"Two-pass reference maxDifference="<<maxDifference<<" peak="<<expectedPeak<<std::endl;require(maxDifference<=3e-6 && expectedPeak>.0001,"Two passes did not preserve independent CC/Program sound histories");
    reference.reset();
    if(perNoteExpression){
        const auto offlineAudio=[&](const Document &project){
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(project,base,48000,true);
            std::vector<float> pcm(2*6000);
            engine->process(pcm.data(),6000);
            require(!engine->takePluginProcessingError(),"Note expression audio reference did not render");
            engine->stopProcessing();
            return pcm;
        };
        const auto withExpression=offlineAudio(*staged);
        const auto verifyAudible=[&](const Document &without,const char *control,unsigned pass){
            const auto dry=offlineAudio(without);
            double difference=0;
            for(std::size_t i=0;i<dry.size();++i)difference=std::max(difference,std::abs(double(dry[i])-withExpression[i]));
            std::cout<<(clap?"CLAP":"VST3")<<" take="<<pass<<' '<<control<<" reference delta="<<difference<<'\n';
            require(difference>1e-4,"Removing a captured loop control did not change the reference audio");
        };
        if(clap){
            for(bool brightness:{false,true}){
                auto without=*staged;
                for(auto &note:without.patterns.back().notes)
                    (brightness?note.brightnessCurve:note.pressureCurve).clear();
                verifyAudible(without,brightness?"brightness":"pressure",0);
            }
        }else {
            const std::array<const char *,5> controls{"pressure","brightness","pitch","CC7","Program"};
            for(unsigned pass:{0u,1u})for(std::size_t control=0;control<controls.size();++control){
                auto without=*staged;
                auto &pattern=without.patterns.back();
                auto &note=pattern.notes[pass];
                if(control==0)note.pressureCurve.clear();
                if(control==1)note.brightnessCurve.clear();
                if(control==2)note.pitchCurve.clear();
                if(control>=3){
                    const auto removed=std::erase_if(pattern.midiControls,[&](const auto &event){
                        return event.at==note.start && (control==3?
                            event.kind==MidiControlKind::Controller && event.controller==7:
                            event.kind==MidiControlKind::ProgramChange);
                    });
                    require(removed==1,"VST3 loop control was not isolated to one input pass");
                }
                verifyAudible(without,controls[control],pass+1);
            }
        }
    }
    shot("plugin-loop-history-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
    require(!app.midiTake_ && app.document_.patterns.size()==original.patterns.size()+1,"Keep did not commit one plugin take");
    const auto &savedTake=app.document_.patterns.back();require(savedTake.notes==prepared.notes && savedTake.midiControls==prepared.midiControls && savedTake.pluginInputStates==prepared.pluginInputStates && savedTake.masterPitch==prepared.masterPitch,"Keep changed the staged source history");
    const auto file=output/"plugin-loop-history.cwv";app.saveTo(file);const auto saved=app.document_;require(loadProject(file)==saved,"Plugin loop history did not roundtrip");
    app.restoreHistory(false);require(app.document_.patterns.size()==original.patterns.size(),"Plugin loop history Undo failed");app.restoreHistory(true);require(app.document_==saved,"Plugin loop history Redo failed");
    app.seekBeat_=0;app.startMidiRecording();app.refreshMidiAudio();app.handleMidi(noteOnStatus|(72<<8)|(90<<16));advance(4096,false);app.handleMidi(noteOffStatus|(72<<8));advance(512,false);
    if(clap && !isolated && language==Language::English){
        // An inherited preset alone also requires unfolded source windows,
        // even when this take contains no fresh raw controller events.
        require(app.midiTakeInputState_ && !app.midiControlTake_->hasRaw(),"Initial-only loop fixture unexpectedly has raw controls");
        const auto &seededControls=app.midiControlTake_->events();
        require(seededControls.size()==2 &&
                std::all_of(seededControls.begin(),seededControls.end(),[](const auto &event){
                    return event.at==Beat{} && event.consumed && event.controller==74;
                }) && seededControls.front().value==53 && seededControls.back().value==106,
                "Initial-only loop fixture lost its consumed CC74 history");
        const auto originalNote=app.midiTake_->snapshot(1).front();advance(unsigned(24000-app.engine_.capturePosition()%24000),false);app.updateMidiLoopPlayback();
        std::shared_ptr<const Document> discardStage;const auto discardDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(45);
        while(app.playbackCompileTicket_){app.engine_.mainThreadTick();app.pollPlaybackCompilation();if(app.playbackReady_)discardStage=app.playbackReady_->after;require(std::chrono::steady_clock::now()<discardDeadline,"Initial-only discard publication timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        if(!app.playbackCompileError_.empty())throw std::runtime_error(app.playbackCompileError_);
        require(discardStage!=nullptr,"Initial-only loop did not publish a staged take");
        const auto &discardPattern=discardStage->patterns.back();
        require(discardPattern.notes.size()==1 && discardPattern.notes.front()==originalNote,"Initial-only loop changed its raw note");
        require(discardPattern.pluginInputStates.size()==1 && discardPattern.midiControls==seededControls,
                "Initial-only loop lost its input state or changed its consumed controls");
        advance(24000,false);app.engine_.mainThreadTick();require(!app.engine_.playbackUpdatePending(),"Discard fixture was not adopted before discarding");
        std::cout<<"UI_PLUGIN_LOOP_INITIAL_ONLY initialRetained=1 unfoldedNote=1 adoptedBeforeDiscard=1\n";
    }
    app.finishMidiRecording(false);
    require(!app.midiTake_ && app.document_.patterns==saved.patterns && app.document_.clips==saved.clips && !app.preparedDocument_,"Discard leaked the staged plugin notes into the saved project");
    std::cout<<"UI_PLUGIN_LOOP_HISTORY "<<(clap?"CLAP":"VST3")<<" isolated="<<isolated<<" firstPool="<<first<<" initial=1 ccProgram=4 passes=2 combinedExpression="<<perNoteExpression<<" comparedFrames="<<referenceFrames-2048<<" maxPcmDifference="<<maxDifference<<" boundaryReplay=1 documentUnchanged=1 sourcePdcStable=1 keepDiscardUndoRedoSave=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';return 0;
}
if(test=="plugin-input-edit-loss" || test=="plugin-input-edit-loss-isolated"){
    const bool isolated=test=="plugin-input-edit-loss-isolated";require(fixture.extension()==".clap","CLAP feedback fixture required");
    const std::string reason="Plugin edit history overflow. Reprepare MIDI input; existing recording is retained.";
    for(bool manual:{false,true}){
        app.detachMidiAudio(false);app.midiInput_.reset();app.stop();app.document_=Document{};app.document_.patterns[0].notes.clear();app.document_.masterGain=1;
        auto &channel=app.document_.channels[0];channel.kind="clap";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
        app.channelIndex_=app.patternIndex_=0;app.history_=History{};app.pluginFailure_=app.nativeMidiFailure_=app.midiHistoryQuarantined_=false;app.midiEventsOpen_=false;app.midiEventError_.clear();app.midiError_.clear();app.midiControlInput_.reset();app.midiInputHistory_.clear();app.midiPerformance_.resetInput([](MidiAction){});
        app.isolatePlugins_=app.isolatePluginsDraft_=isolated;app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
        app.engine_.prepare(app.document_,base,48000,true,isolated?currentExecutable():std::filesystem::path{});app.preparedDocument_=std::make_shared<const Document>(app.document_);app.enginePreviewing_=true;
        app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Native edit loss";app.saveMidiRecordingAdvance(app.midiConnectedName_,0);
        app.startMidiRecording();app.refreshMidiAudio();require(app.midiTake_ && app.midiAudioEngine_==&app.engine_,"Edit-loss recording not attached to its input");
        const auto epoch=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());auto stamp=[&](unsigned frame){return epoch+(std::uint64_t(frame)*1000000000+24000)/48000;};std::array<float,1024> heard{};
        app.engine_.processInputAt(nullptr,0,heard.data(),256,epoch);
        require(app.midiInput_->inject({146u|(69u<<8)|(100u<<16),0,stamp(300)}),"Cannot inject pre-fault note");app.engine_.processInputAt(nullptr,0,heard.data(),512,stamp(256));app.midiTick();
        const auto on=app.engine_.midiEventFrameAt(stamp(300)),off=app.engine_.midiEventFrameAt(stamp(700));require(std::abs(on-300)<=1 && std::abs(off-700)<=1,"Edit-loss fixture input clock not resolved");
        // The driver accepted this raw release before failure, but its audio
        // queue has not yet consumed it. Recovery must retain the driver copy.
        require(app.midiInput_->inject({130u|(69u<<8),0,stamp(700)}),"Cannot inject pending pre-fault release");
        app.engine_.stopProcessing();auto *source=app.engine_.instrument(0);const auto id=source->parameterSnapshot()[0].id;source->setParameter(id,.987654321);(void)capturePluginState(*source);source->mainThreadTick();require(source->parameterSnapshot()[0].value==.7421875,"Edit-loss recording did not exercise real SDK feedback");app.pluginAutomationTick();require(app.engine_.liveProgramInputStatus()->failed,"SDK overflow did not invalidate recording input");
        if(manual){
            app.detachMidiAudio();app.midiInput_.reset();frame();frame();shot("edit-loss-recording-manual");click(textPoint(localized("Keep take and repair MIDI events",language)));
        }else app.midiTick();
        require(!app.midiTake_ && !app.midiInput_ && app.midiHistoryQuarantined_ && app.pluginFailure_ && app.nativeMidiFailure_ && app.midiEventsOpen_,"Edit-loss take was discarded or remained eligible for silent replay");
        require(app.midiEventError_==reason,"Take repair lost the original SDK failure reason");const auto &pattern=app.document_.patterns.back();const TempoMap tempo(app.document_);
        require(pattern.notes.size()==1 && pattern.notes[0].midiChannel==2 && std::abs(pattern.notes[0].start.value()-tempo.beatAt(double(on)/48000))<1e-6 && std::abs(pattern.notes[0].duration.value()-(tempo.beatAt(double(off)/48000)-tempo.beatAt(double(on)/48000)))<1e-6,"Edit-loss recovery lost or shifted an accepted driver note/release");
        require(pattern.pluginInputStates.size()==1,"Edit-loss recovery lost the valid initial preset");
        const auto file=output/(manual?"edit-loss-manual.cwv":"edit-loss-automatic.cwv");app.saveTo(file);const auto saved=app.document_;require(loadProject(file)==saved,"Edit-loss take failed project roundtrip");
        app.restoreHistory(false);require(app.document_.patterns.size()==1 && app.document_.patterns[0].notes.empty(),"Edit-loss take Undo failed");app.restoreHistory(true);require(app.document_==saved,"Edit-loss take Redo changed retained data");frame();shot(manual?"edit-loss-repair-manual":"edit-loss-repair-automatic");
        std::cout<<"UI_EDIT_LOSS_RECORD isolated="<<isolated<<" manual="<<manual<<" originalOn="<<on<<" originalOff="<<off<<" initialPresetRetained=1 reasonRetained=1 saveUndoRedo=1 language="<<(language==Language::Chinese?"zh":"en")<<'\n';
    }
    app.engine_.stopProcessing();return 0;
}
if(test=="plugin-input-parameter" || test=="plugin-input-parameter-isolated"){
    const bool isolated=test=="plugin-input-parameter-isolated";require(fixture.extension()==".clap","CLAP voice fixture required");
    app.document_=Document{};app.document_.patterns[0].notes.clear();app.document_.masterGain=1;app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));
    app.isolatePlugins_=app.isolatePluginsDraft_=isolated;app.channelIndex_=0;
    require(!app.pitchTestReady(0),"Pitch test accepted an unloaded instrument");
    app.engine_.prepare(app.document_,base,48000,true,isolated?currentExecutable():std::filesystem::path{});app.engine_.setAuditionOnly(true);app.preparedDocument_=std::make_shared<const Document>(app.document_);app.enginePreviewing_=true;
    require(app.pitchTestReady(0),"Pitch test did not recognize the prepared instrument");
    app.midiControlInput_.consume({178,7,127});
    app.engine_.primePluginInputDeviceHistory(0,pluginInputDeviceHistory(app.midiControlInput_),app.midiControlInput_.generation());
    std::array<double,128> keys{};keys[69]=431;app.engine_.configureMidiInput(0,keys,MidiPerformance{},0);
    require(app.engine_.previewNote(99,0,431,1,true,2),"UI private note setup failed");
    std::vector<float> samples(4096);app.engine_.process(samples.data(),512);
    auto panelFrame=[&](gui::Input input={}){clock+=1./30;gui.beginFrame(input,width,height,clock);gui::Rect window{10,10,600,880};if(gui.beginWindow("input-parameter","Plugin input",window)){
        app.channelSettingsState().pluginPage=3;
        Form form(gui,{20,40,550,830});app.pluginPanel(form);
    }gui.endWindow();gui.endFrame();};
    panelFrame();panelFrame();
    const auto gain=textPoint("Gain");
    // Parameter labels have width 144; the actual value slider starts 150 px after label x.
    gui::Input mouse;mouse.mouse={20+150+370*.25f,gain.y};panelFrame(mouse);mouse.buttons[0]=true;mouse.presses[0]=1;panelFrame(mouse);mouse.buttons[0]=false;mouse.presses[0]=0;mouse.releases[0]=1;panelFrame(mouse);panelFrame();
    app.engine_.process(samples.data()+1024,1536);app.engine_.mainThreadTick();require(!app.engine_.takeMidiInputFailure() && !app.engine_.takePluginProcessingError(),"Host slider failed to reach private audio receiver");
    const auto value=app.engine_.instrument(0)->parameterSnapshot()[0].value;
    if(!(value>.1 && value<.4))std::cerr<<"SLIDER value="<<value<<" x="<<mouse.mouse.x<<" y="<<mouse.mouse.y<<" status="<<app.status_<<std::endl;
    require(value>.1 && value<.4,"Actual plugin slider did not change parameter");
    const auto latency=app.engine_.latencyFrames();double maximum=0;
    for(unsigned at=0;at<2048;++at){const auto source=std::int64_t(at)-latency;const auto expected=source<0?0:Note::velocityPlaybackGain*.02*(source>=512?value:1)*std::sin(2*3.14159265358979323846*431*source/48000.);maximum=std::max(maximum,std::abs(double(samples[at*2])-expected));}
    require(maximum<4e-6,"Slider changed its display without changing the private receiver waveform");
    panelFrame();surface.resize(int(width),int(height));rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);gui::writePng(surface,output/"plugin-input-parameter.png");
    // Start immediately after another host edit, before its scheduled callback.
    // Keep the processed slider edit and pending edit in their causal positions.
    const auto gainId=app.engine_.instrument(0)->parameterSnapshot()[0].id;
    require(app.forwardPluginInputParameter(0,gainId,.37),"Pending pre-record host edit rejected");
    app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
    app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Parameter continuation";
    app.startMidiRecording();app.refreshMidiAudio();
    require(app.midiTake_ && app.midiAudioEngine_==&app.engine_,"Pre-record parameter session was not attached to recording input");
    const auto initial=app.engine_.capturePluginInputContinuation(0);
    require(!initial.collapsedDevicePrefix && initial.controls.size()>=3,"Recording collapsed the causal host parameter history");
    const auto *lastParameter=std::get_if<PluginPresetParameter>(&initial.controls.back());
    require(lastParameter && lastParameter->id==gainId && lastParameter->value==.37,"Pending edit was lost or reordered at the recording boundary");
    require(app.engine_.position()==0,"Input capture advanced the new recording transport");
    app.handleMidi(146|(69<<8)|(127<<16));
    for(unsigned at=0;at<4096;at+=256){app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    app.handleMidi(130|(69<<8));app.engine_.process(samples.data(),256);app.finishMidiRecording(true);
    const auto &recorded=app.document_.patterns.back();
    require(recorded.notes.size()==1 && recorded.pluginInputStates.size()==1 && recorded.midiControls.empty(),"Host parameter take was lost or duplicated on the timeline");
    const auto &savedParameter=recorded.pluginInputStates[0].controls.back();
    require(savedParameter.kind==Pattern::PluginInputControl::Kind::Parameter && savedParameter.number==gainId && savedParameter.value==.37,"Saved take lost the queued host parameter");
    const auto recordedFile=output/"plugin-input-parameter-take.cwv";app.saveTo(recordedFile);const auto reopened=loadProject(recordedFile);
    require(reopened==app.document_,"Host parameter take changed during save/reopen");
    auto replay=std::make_unique<AudioEngine>();replay->prepare(reopened,base,48000,true,isolated?currentExecutable():std::filesystem::path{});
    double peak=0;for(unsigned at=0;at<4096;at+=256){replay->mainThreadTick();replay->process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)peak=std::max(peak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    require(std::abs(peak-Note::velocityPlaybackGain*.02*.37)<2e-5 && !replay->takePluginProcessingError(),"Reopened take did not replay the captured host gain");
    replay->stopProcessing();
    // Idle keyboard/MIDI audition has a different engine and channel index.
    // A pending edit there must cross Play's reset into the recording engine.
    app.stop();app.document_=Document{};app.document_.masterGain=1;app.document_.patterns[0].notes.clear();app.preparedDocument_.reset();
    app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));
    app.midiControlInput_.reset();app.refreshMidiAudio();
    require(app.midiAudioEngine_==&app.auditionEngine_,"Idle audition input route was unavailable");
    app.handleMidi(178|(7<<8)|(127<<16)); // Calibration fixture starts with CC7 muted.
    require(app.forwardPluginInputParameter(0,gainId,.19),"Idle audition parameter route was unavailable");
    app.startMidiRecording();app.refreshMidiAudio();
    const auto idleInitial=app.engine_.capturePluginInputContinuation(0);
    require(idleInitial.controls.size()==2 && std::get<MidiCCMessage>(idleInitial.controls[0]).value==127 && std::get<PluginPresetParameter>(idleInitial.controls[1]).value==.19,"Idle pending controls were dropped, reordered or duplicated during Play");
    app.handleMidi(146|(69<<8)|(127<<16));
    for(unsigned at=0;at<4096;at+=256){app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    app.handleMidi(130|(69<<8));app.engine_.process(samples.data(),256);app.finishMidiRecording(true);
    const auto idleFile=output/"plugin-input-idle-parameter-take.cwv";app.saveTo(idleFile);const auto idleReopened=loadProject(idleFile);
    require(idleReopened==app.document_ && idleReopened.patterns.back().pluginInputStates.size()==1,"Idle host parameter take failed save/reopen");
    replay=std::make_unique<AudioEngine>();replay->prepare(idleReopened,base,48000,true,isolated?currentExecutable():std::filesystem::path{});
    peak=0;for(unsigned at=0;at<4096;at+=256){replay->mainThreadTick();replay->process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)peak=std::max(peak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    require(std::abs(peak-Note::velocityPlaybackGain*.02*.19)<2e-5 && !replay->takePluginProcessingError(),"Idle host parameter take replay changed gain");replay->stopProcessing();
    auto second=app.document_.channels[0];second.id=newId();second.name="Independent input B";app.document_.channels.push_back(second);
    app.refreshMidiAudio();require(app.forwardPluginInputParameter(0,gainId,.23),"Track A cache parameter setup failed");
    app.selectChannel(1);app.refreshMidiAudio();require(app.channelIndex_==1 && app.midiInputHistory_.size()==1,"Switching tracks did not retain the previous plugin history");
    app.handleMidi(178|(7<<8)|(96<<16));require(app.forwardPluginInputParameter(1,gainId,.61),"Track B cache parameter setup failed");
    unsigned listenIndex=0;const auto listen=[&](double expected){
        app.handleMidi(146|(69<<8)|(127<<16));double heard=0;
        for(unsigned at=0;at<4096;at+=256){app.auditionEngine_.mainThreadTick();app.auditionEngine_.process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)heard=std::max(heard,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
        ++listenIndex;if(std::abs(heard-expected)>=2e-5)std::cerr<<"TRACK_LISTEN index="<<listenIndex<<" track="<<app.channelIndex_<<" heard="<<heard<<" expected="<<expected<<" cohort="<<app.midiControlInput_.generation()<<" status="<<app.status_<<" midiError="<<app.midiError_<<'\n';
        require(std::abs(heard-expected)<2e-5 && !app.auditionEngine_.takePluginProcessingError(),"Track cache restored another track's gain or controller state");
    };
    app.selectChannel(0);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*.23);
    require(app.forwardPluginInputParameter(0,gainId,.29),"Pre-stop track parameter setup failed");app.stop();app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*.29);
    require(app.forwardPluginInputParameter(1,gainId,.47),"Inactive track parameter forwarding failed");
    app.selectChannel(1);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*(96./127)*.47);
    const auto originalAsset=app.document_.channels[1].asset;app.document_.channels[1].asset+=".replacement";
    require(!app.forwardPluginInputParameter(1,gainId,.2),"An outgoing source edited the replacement input session");app.document_.channels[1].asset=originalAsset;
    require(app.midiInputHistory_.size()==2 && app.midiInputHistory_.hits()>=2,"Track histories were not reused independently");
    app.seekBeat_=1;app.play();app.refreshMidiAudio();require(app.forwardPluginInputParameter(1,gainId,.53),"Pre-pause track parameter setup failed");
    app.pause();const auto pauseAt=app.engine_.position();app.play();app.refreshMidiAudio();
    require(app.engine_.position()==pauseAt,"Input history recovery moved the paused song position");
    app.startMidiRecording();app.refreshMidiAudio();
    const auto restoredB=app.engine_.capturePluginInputContinuation(1);
    auto *recordingInput=app.midiInput_.get();const auto recordingCohort=app.midiControlInput_.generation();bool changingTakeRejected=false;
    try{app.replaceMidiInput(MidiInputPort::createLoopback(),"Disallowed recording replacement");}catch(const std::exception &){changingTakeRejected=true;}
    require(changingTakeRejected && app.midiInput_.get()==recordingInput && app.midiControlInput_.generation()==recordingCohort,"Changing input during a take discarded recording device ownership");
    require(restoredB.controls.size()==4 && std::get<MidiCCMessage>(restoredB.controls[0]).value==96 && std::get<PluginPresetParameter>(restoredB.controls[1]).value==.61 && std::get<PluginPresetParameter>(restoredB.controls[2]).value==.47 && std::get<PluginPresetParameter>(restoredB.controls[3]).value==.53,"Cached track B history lost an inactive/pause edit or did not enter recording exactly once");
    app.handleMidi(146|(69<<8)|(127<<16));double recordedPeak=0;for(unsigned at=0;at<4096;at+=256){app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)recordedPeak=std::max(recordedPeak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    require(std::abs(recordedPeak-Note::velocityPlaybackGain*.02*(96./127)*.53)<2e-5,"Pause recovery changed the recorded track gain");
    app.handleMidi(130|(69<<8));app.engine_.process(samples.data(),256);app.finishMidiRecording(true);
    const auto &bTake=app.document_.patterns.back();require(bTake.notes.size()==1 && bTake.notes[0].channelId==second.id && bTake.pluginInputStates.size()==1 && bTake.pluginInputStates[0].channelId==second.id && bTake.midiControls.empty(),"Cached recording was assigned to the wrong track or duplicated its prefix");
    const auto cacheFile=output/"plugin-input-track-cache.cwv";app.saveTo(cacheFile);require(loadProject(cacheFile)==app.document_,"Cached track recording failed save/reopen");
    app.stop();app.refreshMidiAudio();require(app.forwardPluginInputParameter(1,gainId,.57),"Pre-reconnect pending host edit failed");
    const auto oldCohort=app.midiControlInput_.generation();app.replaceMidiInput(MidiInputPort::createLoopback(),"Replacement device");
    require(app.midiControlInput_.generation()!=oldCohort && app.midiControlInput_.history().empty() && app.midiInputHistory_.size()==2,"Device replacement kept old observations or cleared track histories");
    app.selectChannel(0);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*.29);
    app.selectChannel(1);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*(96./127)*.57);
    app.handleMidi(178|(7<<8)|(80<<16));listen(Note::velocityPlaybackGain*.02*(80./127)*.57);
    app.replaceMidiInput(nullptr);require(!app.midiInput_ && app.midiConnectedName_.empty(),"Disconnect retained the old device");listen(Note::velocityPlaybackGain*.02*(80./127)*.57);
    app.replaceMidiInput(MidiInputPort::createLoopback(),"Reconnected device");listen(Note::velocityPlaybackGain*.02*(80./127)*.57);
    const auto connected=app.auditionEngine_.capturePluginInputContinuation(0,true);
    require(connected.inheritedControls==connected.controls.size() && connected.controls.size()==6 && connected.rejectedDeviceControls.empty(),"Repeated reconnect lost ordered host edits or duplicated inherited controls");
    // Isolate the newly monitored input from the earlier takes at the same seek position.
    for(auto &clip:app.document_.clips)clip.muted=true;
    app.startMidiRecording();app.refreshMidiAudio();const auto reconnectInitial=app.engine_.capturePluginInputContinuation(1);
    require(savePluginInputState(app.document_.channels[1],reconnectInitial)==savePluginInputState(app.document_.channels[1],connected) && reconnectInitial.inheritedControls==connected.inheritedControls,"Recording discarded the inherited reconnect prefix");
    app.handleMidi(146|(69<<8)|(127<<16));double reconnectPeak=0;for(unsigned at=0;at<4096;at+=256){app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)reconnectPeak=std::max(reconnectPeak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    if(std::abs(reconnectPeak-Note::velocityPlaybackGain*.02*(80./127)*.57)>=2e-5)std::cerr<<"RECONNECT_RECORD heard="<<reconnectPeak<<" expected="<<Note::velocityPlaybackGain*.02*(80./127)*.57<<'\n';
    require(std::abs(reconnectPeak-Note::velocityPlaybackGain*.02*(80./127)*.57)<2e-5,"Recorded reconnect input used the default sound instead of inherited gain");
    app.handleMidi(130|(69<<8));app.engine_.process(samples.data(),256);app.finishMidiRecording(true);
    const auto reconnectFile=output/"plugin-input-reconnect.cwv";app.saveTo(reconnectFile);const auto reconnectProject=loadProject(reconnectFile);
    require(reconnectProject==app.document_ && reconnectProject.patterns.back().pluginInputStates[0].controls.size()==6,"Reconnect recording failed save/reopen or duplicated old receipts");
    std::cout<<"UI_DEVICE_RECONNECT isolated="<<isolated<<" tracks=2 disconnected=1 rerecorded=1 peak="<<reconnectPeak<<" expected="<<Note::velocityPlaybackGain*.02*(80./127)*.57<<'\n';
    app.stop();app.refreshMidiAudio();app.handleMidi(178|(64<<8)|(127<<16));listen(Note::velocityPlaybackGain*.02*(80./127)*.57);
    app.handleMidi(130|(69<<8));app.auditionEngine_.process(samples.data(),256);
    const auto panicCohort=app.midiControlInput_.generation();app.releaseMidiNotes(true);
    double afterPanicPeak=0;for(unsigned at=0;at<2048;at+=256){app.auditionEngine_.mainThreadTick();app.auditionEngine_.process(samples.data(),256);if(at>=1024)for(unsigned i=0;i<512;++i)afterPanicPeak=std::max(afterPanicPeak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    require(afterPanicPeak<1e-7 && !app.midiPerformance_.voices() && app.midiInputHistory_.size()==2 && app.midiControlInput_.generation()==panicCohort,"Panic left a held note, erased another track or changed physical device generation");
    app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*(100./127)*.57);
    app.selectChannel(0);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*(100./127)*.29);
    app.selectChannel(1);app.refreshMidiAudio();listen(Note::velocityPlaybackGain*.02*(100./127)*.57);
    for(auto &clip:app.document_.clips)clip.muted=true; // Isolate the new Panic take from prior takes.
    app.startMidiRecording();app.refreshMidiAudio();app.handleMidi(146|(69<<8)|(127<<16));
    for(unsigned at=0;at<4096;at+=256){app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    app.releaseMidiNotes(true);app.engine_.process(samples.data(),256);app.finishMidiRecording(true);
    if(app.document_.patterns.back().notes.size()!=1 || app.document_.patterns.back().midiControls.size()!=112)std::cerr<<"PANIC_TAKE notes="<<app.document_.patterns.back().notes.size()<<" controls="<<app.document_.patterns.back().midiControls.size()<<'\n';
    require(app.document_.patterns.back().notes.size()==1 && app.document_.patterns.back().midiControls.size()==112 && !app.document_.patterns.back().pluginInputStates.empty(),"Panic did not record its final release and accepted reset commands exactly once");
    const auto panicFile=output/"plugin-input-panic.cwv";app.saveTo(panicFile);const auto panicProject=loadProject(panicFile);require(panicProject==app.document_,"Panic recording failed project roundtrip");
    replay=std::make_unique<AudioEngine>();replay->prepare(panicProject,base,48000,true,isolated?currentExecutable():std::filesystem::path{});
    replay->seek(std::uint64_t(TempoMap(panicProject).secondsAt(panicProject.clips.back().start.value())*48000));double panicReplayPeak=0;
    for(unsigned at=0;at<4096;at+=256){replay->mainThreadTick();replay->process(samples.data(),256);for(unsigned i=0;i<512;++i)panicReplayPeak=std::max(panicReplayPeak,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    require(std::abs(panicReplayPeak-Note::velocityPlaybackGain*.02*(100./127)*.57)<2e-5 && !replay->takePluginProcessingError(),"Panic recording reopened with different host gain or controller volume");replay->stopProcessing();
    std::cout<<"UI_DEVICE_PANIC isolated="<<isolated<<" tracks=2 heldReleased=1 recordedResets=112 peak="<<panicReplayPeak<<" expected="<<Note::velocityPlaybackGain*.02*(100./127)*.57<<'\n';
    const auto previousProject=app.midiInputProject_;app.pendingProjectAction_=AppShell::ProjectAction::New;app.completeProjectAction();
    require(app.midiInputProject_!=previousProject && app.midiInputHistory_.size()==0 && pluginInputDeviceHistory(app.midiControlInput_,app.midiInputOwner(app.document_.channels[0].id)).empty(),"New project reused cached input or controls from an old track with the same ID");
    // Pure note editing must not require a connected physical/loopback MIDI port.
    app.midiInput_.reset();app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));app.document_.patterns[0].notes.clear();app.document_.masterGain=1;
    const auto virtualPhrase=[&](bool main,double gain){
        if(main)app.ensurePluginPreview();
        else {
            app.prepareKeyboardAudition();
            // No device is attached, so prime the input session for this
            // synthetic CC7 just as attaching a MIDI source would do.
            app.primeMidiControls(app.auditionEngine_,app.keyboardChannel_);
        }
        app.handleMidi(176|(7<<8)|(127<<16));app.keyboardOn(431);
        if(main)require(app.engine_.instrument(0)->setLiveParameter(gainId,gain),"Ordinary virtual-keyboard editor parameter failed");
        require(app.forwardPluginInputParameter(0,gainId,gain),"Virtual-keyboard parameter forwarding failed");
        auto &target=main?app.engine_:app.auditionEngine_;double heard=0;
        for(unsigned at=0;at<4096;at+=256){target.mainThreadTick();target.process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)heard=std::max(heard,std::abs(double(samples[i])));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
        // keyboardOn uses velocity .8; the calibrated source amplitude is .02.
        if(std::abs(heard-Note::velocityPlaybackGain*.016*gain)>=2e-5)std::cerr<<"VIRTUAL_PARAMETER main="<<main<<" isolated="<<isolated<<" actual="<<heard<<" expected="<<Note::velocityPlaybackGain*.016*gain<<'\n';
        require(std::abs(heard-Note::velocityPlaybackGain*.016*gain)<2e-5 && !target.takePluginProcessingError(),"Virtual keyboard ignored its host parameter without a MIDI input port");
        std::cout<<"VIRTUAL_INPUT main="<<main<<" isolated="<<isolated<<" gain="<<gain<<" peak="<<heard<<" connected=0\n";app.keyboardOff();app.stop();
    };
    virtualPhrase(false,.41);virtualPhrase(true,.32);
    app.prepareKeyboardAudition();app.releaseMidiNotes();app.midiControlInput_.reset();app.midiInputHistory_.clear();app.midiInput_=MidiInputPort::createLoopback();app.refreshMidiAudio();
    require(app.auditionEngine_.capturePluginInputContinuation(0).deviceSession==app.midiControlInput_.generation(),"A newly connected MIDI device reused the virtual keyboard's previous device cohort");
    // Actual CLAP output feedback exceeds its host ring outside automation
    // recording. It must poison the private input prefix, not silently reuse it.
    app.stop();app.document_.channels.resize(1);app.document_.channels[0].pluginState.clear();app.document_.patterns[0].notes.clear();app.midiInputHistory_.clear();app.midiControlInput_.reset();
    app.engine_.prepare(app.document_,base,48000,true,isolated?currentExecutable():std::filesystem::path{});app.engine_.setAuditionOnly(true);app.enginePreviewing_=true;
    app.engine_.primePluginInputDeviceHistory(0,{},app.midiControlInput_.generation());app.engine_.configureMidiInput(0,keys,MidiPerformance{},0);
    const auto validPrefix=app.engine_.capturePluginInputContinuation(0);auto otherTrack=app.document_.channels[0];otherTrack.id="unrelated-edit-history";
    require(app.midiInputHistory_.put(app.document_.channels[0],base,validPrefix).stored && app.midiInputHistory_.put(otherTrack,base,validPrefix).stored && app.midiInputHistory_.size()==2,"Cannot seed edit-overflow cache witnesses");
    require(!app.pluginTake_ && app.engine_.pluginInputParameterEpoch(0),"Edit overflow was not tested outside automation with an attached input");
    require(app.engine_.previewNote(990,0,431,1,true,2),"Cannot start overflow input voice");app.engine_.process(samples.data(),512);app.engine_.stopProcessing();
    app.engine_.instrument(0)->setParameter(gainId,.987654321);(void)capturePluginState(*app.engine_.instrument(0));app.engine_.instrument(0)->mainThreadTick();
    require(app.engine_.instrument(0)->parameterSnapshot()[0].value==.7421875,"SDK feedback flood was not flushed before the UI drain");app.pluginAutomationTick();
    const auto overflow=app.engine_.liveProgramInputStatus();
    require(overflow && overflow->failed && !app.engine_.pluginInputParameterEpoch(0) && app.engine_.capturePluginInputContinuation(0).failed,"Native feedback overflow outside automation retained a healthy input continuation");
    require(app.midiInputHistory_.size()==1 && !app.midiInputHistory_.get(app.document_.channels[0],base,app.midiControlInput_.generation()) && app.midiInputHistory_.get(otherTrack,base,app.midiControlInput_.generation()),"Feedback overflow kept the corrupt track cache or erased another track");
    require(app.midiError_=="Plugin edit history overflow. Reprepare MIDI input; existing recording is retained.","Feedback overflow did not explain recovery");
    double overflowTail=0;for(unsigned at=0;at<4096;at+=256){app.engine_.process(samples.data(),256);if(at>=2048)for(unsigned i=0;i<512;++i)overflowTail=std::max(overflowTail,std::abs(double(samples[i])));}
    require(overflowTail<1e-7 && !app.engine_.takePluginProcessingError(),"Feedback overflow left a stuck private voice or failed ordinary plugin processing");
    std::cout<<"UI_NATIVE_EDIT_OVERFLOW isolated="<<isolated<<" automationRecording=0 corruptCacheRemoved=1 otherCacheRetained=1 inputFailed=1 tail="<<overflowTail<<" language="<<(language==Language::Chinese?"zh":"en")<<'\n';
    app.engine_.stopProcessing();app.enginePreviewing_=false;
    std::cout<<"PASS host slider -> AppShell -> timestamped engine queue -> private CLAP receiver; main and idle pending edits -> recording -> save/reopen audio; track cache A/B gain, ownership and recording; inactiveEdit=1 staleSourceRejected=1 language="<<(language==Language::Chinese?"zh":"en")<<" isolated="<<isolated<<" value="<<value<<" maxError="<<maximum<<"\n";return 0;
}
