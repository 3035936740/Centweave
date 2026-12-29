// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
static int checkDirectPluginSave(const std::filesystem::path &base,const std::filesystem::path &output,
                                 const std::filesystem::path &fixture){
    // The second insert notifies during its own save. Its hook also models
    // input arriving on the first receiver's SDK loop after that snapshot.
    struct Insert : IInstrument {
        std::function<void()> duringSave;
        bool dirty=false,fail=false;
        std::uint8_t value=1;
        std::vector<std::uint8_t> saveState() override {
            dirty=true;
            if(duringSave)duringSave();
            if(fail)throw std::runtime_error("fixture refused save");
            return {value};
        }
        bool takeStateDirty() override {return std::exchange(dirty,false);}
        bool noteOn(std::uint64_t,double,double) override{return false;}
        void noteOff(std::uint64_t) override{}
        void releaseAllNotes(std::uint64_t) override{}
        void silence() override{}
        void render(float *,int) override{}
        std::size_t logicalVoices() const override{return 0;}
    };
    std::filesystem::create_directories(output);
    const bool clap=fixture.extension()==".clap";
    if(clap){
        // A different SONG clock leaves the only copy of this edit on PAT.
        // Adding a mixer insert must not commit if the editor refuses its snapshot.
        struct Song : Insert {std::vector<std::uint8_t> saveState() override{return {2};}};
        auto shell=std::make_unique<AppShell>(base,output/"pat-user-data",false,true);
        auto &app=*shell;
        app.isolatePlugins_=false;
        app.document_=Document{};
        auto &channel=app.document_.channels.front();
        channel.kind="clap";
        channel.asset=pathToUtf8(fixture);
        const auto id=channel.id;
        app.prepareMainAudio(44100,512,{id,std::make_unique<Song>()});
        auto editor=std::make_unique<Insert>();
        auto *probe=editor.get();
        const auto expected=capturePluginState(*probe);
        probe->takeStateDirty();
        probe->fail=true;
        app.auditionEngine_.prepare(app.document_,base,48000,false,{},512,false,directVst3PlaybackProtectionFrames,
                                    false,{},{id,std::move(editor)});
        app.auditionGraph_=AppShell::AuditionGraph{std::make_shared<const Document>(app.document_),base,{},
                                                   app.auditionEngine_.playbackGeneration(),true};
        app.rollPreview_=AppShell::RollTimeRange{app.document_.patterns.front().id,0.,2.,true};
        app.auditioning_=true;
        app.patternPluginEditors_[id]=probe;
        require(!app.patternSourceMask_ && !app.engine_.canExchangeStoppedSource(app.auditionEngine_,0) &&
                app.patternPluginEditor(id)==probe,"Expected an independent PAT editor");
        const auto original=app.document_;
        app.addMixerInsert();
        require(app.audioGraphEdit_.has_value(),"Mixer edit did not start");
        app.audioGraphEdit_->presented=true;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(app.audioGraphEdit_ && std::chrono::steady_clock::now()<deadline){
            app.pollAudioGraphEdit();
            if(app.audioGraphEdit_)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(!app.audioGraphEdit_ && app.status_=="fixture refused save" && app.document_==original &&
                !app.history_.canUndo() && !app.history_.canRedo(),"Failed PAT snapshot committed a mixer edit");
        require(!app.patternSourceMask_ && app.patternPluginEditor(id)==probe && app.patternPluginEditors_.at(id)==probe,
                "Failed mixer edit discarded the independent PAT editor");
        bool exportRefused=false;
        try{(void)app.audioExportSnapshot();}
        catch(const std::exception &error){exportRefused=std::string_view(error.what())=="fixture refused save";}
        require(exportRefused && app.patternPluginEditor(id)==probe && app.patternPluginEditors_.at(id)==probe &&
                app.document_==original && app.pluginStateUnsaved_,"Export used stale PAT state or discarded the pending edit");
        probe->fail=false;
        const auto project=output/"pat-retry.cwv";
        app.saveTo(project);
        require(loadProject(project).channels.front().pluginState==expected && !app.hasUnsavedChanges() &&
                !app.history_.canUndo(),"Retry did not save the PAT preset cleanly");

        // A new PAT patch forces a rebuild. Both the project and Undo must
        // also include the live state of an unrelated SONG insert.
        const auto fx=newId();
        app.document_.mixer[0].effects.push_back({fx,pathToUtf8(fixture),{},0,true});
        auto live=std::make_unique<Song>();
        auto prior=app.document_;
        prior.mixer[0].effects[0].state=capturePluginState(*live);
        std::array<InitialGraphPlugin,1> inserts{{{fx,std::move(live)}}};
        app.prepareMainAudio(44100,512,{id,std::make_unique<Insert>()},inserts);
        probe->value=3;
        prior.channels.front().pluginState=capturePluginState(*probe);
        require(app.patternPluginEditor(id)==probe && app.preparedDocument_ &&
                prior.channels.front().pluginState!=expected,"PAT import fixture did not change its patch");

        gui::Font font;
        gui::Gui gui(font);
        using Slot=AppShell::PreparedProjectPlugin;
        auto plugin=std::make_unique<Slot>();
        plugin->native=std::make_unique<Insert>();
        std::promise<std::unique_ptr<Slot>> ready;
        app.pluginImports_.push_back({fixture,AppShell::PluginDestination::Effect,{}});
        app.pluginImportTask_=ready.get_future();
        ready.set_value(std::move(plugin));
        app.pluginImportRate_=48000;
        app.pluginImportCancel_=std::make_shared<std::atomic<bool>>(false);
        require(app.beginAudioGraphEdit("Add effect",{}),"Cannot start PAT import");
        app.audioGraphEdit_->presented=true;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(app.audioGraphEdit_ && std::chrono::steady_clock::now()<until){
            app.g_=app.pluginImports_.empty()?nullptr:&gui;
            app.pollAudioGraphEdit();
            // Skip playback of the synthetic patches after import.
            if(app.audioGraphEdit_ && app.pluginImports_.empty())app.audioGraphEdit_->pattern.reset();
            if(app.audioGraphEdit_)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        app.g_=nullptr;
        require(!app.audioGraphEdit_ && app.pluginImports_.empty() &&
                app.history_.undoSnapshots().size()==1 && app.history_.undoSnapshots().back()==prior &&
                app.document_.mixer[0].effects.size()==2 && app.document_.mixer[0].effects[0]==prior.mixer[0].effects[0] &&
                app.document_.channels.front().pluginState==prior.channels.front().pluginState,
                "Effect import lost a PAT or SONG edit in the project or Undo");
    }
    auto library=clap?std::make_unique<SharedLibrary>(fixture):nullptr;
    using Dirty=bool (*)();
    const auto markDirty=clap?reinterpret_cast<Dirty>(library->symbol("cw_test_dirty")):nullptr;
    require(!clap || markDirty,"Missing CLAP dirty notification fixture");
    auto shell=std::make_unique<AppShell>(base,output/"user-data",false,true);
    auto &app=*shell;
    app.isolatePlugins_=false;
    auto &owner=app.replacementThreads_.available();
    auto source=owner.invoke([&]{return makePlaybackPlugin(fixture,48000,0,{},512);});
    auto *first=source.get();
    auto probe=std::make_unique<Insert>();
    auto *second=probe.get();
    auto &document=app.document_;
    document=Document{};
    auto &channel=document.channels.front();
    auto &effects=document.mixer[0].effects;
    const auto asset=pathToUtf8(fixture);
    if(clap)effects.push_back({newId(),asset,{},0,true});
    else {channel.kind="vst3";channel.asset=asset;}
    const auto id=clap?effects.front().id:channel.id;
    effects.push_back({newId(),asset,{},0,true});
    std::vector<InitialGraphPlugin> loaded;
    loaded.push_back({id,std::move(source)});
    loaded.push_back({effects.back().id,std::move(probe)});
    app.prepareMainAudio(48000,512,{},loaded);
    require((clap?app.engine_.effect(0,0):app.engine_.instrument(0))==first &&
            app.engine_.effect(0,clap?1:0)==second && directPluginOwner(*first)==&owner,
            "Direct save fixture did not bind its source and insert");
    const auto path=output/"owner.cwv";
    const auto saved=[&]{
        auto project=loadProject(path);
        return clap?project.mixer[0].effects[0].state:project.channels[0].pluginState;
    };
    const auto edit=[&](double value){
        owner.invoke([&]{
            require(first->applyProjectParameter(clap?0u:1000u,value)==value,"Direct edit rejected");
            if(clap)require(markDirty(),"CLAP editor dirty notification failed");
        });
    };
    edit(.625);
    app.saveTo(path);
    const auto before=saved();
    require(!app.hasUnsavedChanges() && !app.engine_.takePluginStateDirty() && before==capturePluginState(*first),
            "Saving a self-notifying receiver did not settle the project");
    app.pluginStateUnsaved_=true;
    app.requestProjectAction(AppShell::ProjectAction::Close);
    second->duringSave=[&]{edit(.875);};
    app.resolveProjectAction(AppShell::SaveChoice::Save,path);
    require(!app.closeApproved_ && app.pendingProjectPopup_ && app.pluginStateUnsaved_ && saved()==before,
            "A late direct edit was cleared or the project closed on an older snapshot");
    app.resolveProjectAction(AppShell::SaveChoice::Cancel);
    second->duringSave={};
    second->fail=true;
    bool failed=false;
    try{app.saveTo(path);}
    catch(const std::runtime_error &e){failed=std::string_view(e.what())=="fixture refused save";}
    require(failed && app.hasUnsavedChanges() && saved()==before,"Failed save lost a pending direct edit");
    second->fail=false;
    app.saveTo(path);
    const auto after=saved();
    require(!app.hasUnsavedChanges() && after!=before && after==capturePluginState(*first),
            "Retry did not save the current direct parameter");
    auto restored=owner.invoke([&]{return makePlaybackPlugin(fixture,48000,0,after,512);});
    const auto parameters=restored->parameters();
    require(std::ranges::any_of(parameters,[&](const auto &p){return p.id==(clap?0u:1000u) && p.value==.875;}),
            "Late edit did not survive project reopen");
    // A native modal loop may own the SDK thread on the exact frame of
    // mouse release. The control must finish without losing or blocking it.
    using namespace std::chrono_literals;
    gui::Font font;
    gui::Gui gui(font);
    app.g_=&gui;
    const auto pid=clap?0u:1000u;
    const auto limit=std::chrono::steady_clock::now()+3s;
    for(;;){
        const PluginParameterDisplay warm(*first,false,{});
        if(warm.fresh && std::ranges::find(warm.values,pid,&PluginParameter::id)!=warm.values.end())break;
        require(std::chrono::steady_clock::now()<limit,"Direct slider did not populate");
        std::this_thread::sleep_for(1ms);
    }
    std::promise<void> busy,unblock;
    auto running=busy.get_future();
    auto job=owner.submit([ready=std::move(busy),done=unblock.get_future()]() mutable {
        ready.set_value();
        return done.wait_for(3s)==std::future_status::ready;
    });
    running.get();
    const PluginParameterDisplay held(*first,false,{});
    const auto at=std::ranges::find(held.values,pid,&PluginParameter::id);
    require(!held.fresh && at!=held.values.end(),"Expected cached parameter while the editor was busy");
    gui::Input up;
    up.mouse={50.f,11.f};up.releases[0]=1;
    gui.beginFrame(up,320,200,1.);
    gui.setActive(gui.id("value"));
    bool automate=false;
    double value=at->value;
    const bool now=app.parameterSlider(held,*first,*at,{0,0,132,22},false,false,false,automate,value,0,clap?0u:SIZE_MAX);
    gui.endFrame();
    app.pollPanelCommits();
    require(!now && app.panelCommits_.size()==1 && app.panelCommits_.front().value==.375 && app.hasUnsavedChanges(),
            "Mouse release was lost or entered a busy SDK");
    bool blocked=false;
    try{app.checkPluginCapture();}catch(const std::runtime_error &){blocked=true;}
    unblock.set_value();
    require(job.get() && blocked,"Busy editor blocked release or permitted a stale save");
    const auto drainPanel=[&]{
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(!app.panelCommits_.empty() && std::chrono::steady_clock::now()<deadline){
            app.pollPanelCommits();
            std::this_thread::sleep_for(1ms);
        }
        require(app.panelCommits_.empty(),"Direct slider release did not settle");
    };
    const auto read=[&](double expected=.375){
        const auto current=first->parameters();
        return std::ranges::any_of(current,[&](const auto &p){return p.id==pid && p.value==expected;});
    };
    drainPanel();
    require(read() && app.pluginStateUnsaved_,"Deferred slider did not reach its owner");
    // A native editor may still be in its modal loop when export starts.
    // Cancellation must keep the graph locked until the close job retires,
    // without starting a snapshot on the other insert or rendering a file.
    {
        const auto original=app.document_;
        const auto wav=output/("cancel-"+newId()+".wav");
        auto temp=wav;
        temp+=".tmp";
        app.exportFormatIndex_=int(AppShell::ExportFormat::Wav);
        app.exportScopeIndex_=int(AppShell::ExportScope::Song);
        second->dirty=false;
        std::promise<void> entered,release;
        auto started=entered.get_future();
        auto editor=owner.submit([signal=std::move(entered),resume=release.get_future()]() mutable {
            signal.set_value();
            return resume.wait_for(3s)==std::future_status::ready;
        });
        started.get();
        app.startExport(wav);
        app.pollExport();
        app.exportCancel_=true;
        app.pollExport();
        const bool pending=app.exportCapture_ && app.audioExportActive() && app.exportFuture_.valid() &&
                           app.exportFuture_.wait_for(0s)==std::future_status::timeout &&
                           app.exportProgress_.load()==0 && app.engine_.effect(0,clap?1:0)==second && !second->dirty;
        release.set_value();
        require(editor.get(),"Export or cancellation waited for a busy native editor on the GUI thread");
        require(pending,"Export released the graph or started capture before the native editor closed");
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline){
            app.pluginMainTasks_.pump();
            app.pollExport();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.exportFuture_.valid() && !app.exportCapture_ && !app.audioExportActive() &&
                app.status_=="Export cancelled" && app.completedExport_.empty() &&
                !std::filesystem::exists(wav) && !std::filesystem::exists(temp),
                "Cancelling editor close left a pending export or wrote audio");
        require(app.document_==original && app.pluginStateUnsaved_ &&
                (clap?app.engine_.effect(0,0):app.engine_.instrument(0))==first &&
                app.engine_.effect(0,clap?1:0)==second && !second->dirty && read(),
                "Cancelled export captured an insert, replaced a receiver or lost an unsaved edit");
    }
    auto *other=dynamic_cast<DirectPluginOwner *>(restored.get());
    require(other!=nullptr,"Missing alternate owner");
    app.panelCommits_.push_back({other->lifetime(),0,clap?0u:SIZE_MAX,pid,.125});
    app.pollPanelCommits();
    require(app.panelCommits_.empty() && read(),"A stale release changed the replacement plugin");
    auto *editOwner=dynamic_cast<DirectPluginOwner *>(first);
    require(editOwner!=nullptr,"Missing edit owner");
    if(!clap){
        // Exercise the two transport locations of one receiver independently
        // of the production allowlist for sharing a particular VST3.
        auto pattern=app.document_;
        pattern.mixer[0].effects.clear();
        std::array<InitialGraphPlugin,1> slots{{{id,std::make_unique<PatternSourceSlot>(*first)}}};
        app.auditionEngine_.prepare(pattern,base,48000,false,{},512,false,directVst3PlaybackProtectionFrames,
                                    false,{},{},slots);
        app.patternSourceMask_=1u;
        app.engine_.exchangeStoppedSources(app.auditionEngine_,app.patternSourceMask_);
        require(app.auditionEngine_.instrument(0)==first && isPatternSourceSlot(app.engine_.instrument(0)),
                "Missing borrowed PAT receiver");
        app.panelCommits_.push_back({editOwner->lifetime(),0,SIZE_MAX,pid,.625});
        drainPanel();
        require(read(.625),"Deferred release did not follow the borrowed PAT receiver");
        app.panelCommits_.push_back({editOwner->lifetime(),0,SIZE_MAX,pid,.375});
        app.returnPatternSources();
        drainPanel();
        require(app.engine_.instrument(0)==first && read(),"Deferred release did not return to SONG");
    }
    const auto slot=clap?std::size_t{}:SIZE_MAX;
    const auto liveId=clap?app.document_.mixer.at(0).effects.at(0).id:app.document_.channels.at(0).id;
    app.pluginWriteMode_=int(AutomationWriteMode::Latch);
    app.channelIndex_=0;
    std::optional<PluginParameterDisplay> live;
    const auto livePage=[&]() -> const PluginParameterDisplay &{
        const auto deadline=std::chrono::steady_clock::now()+3s;
        for(;;){
            auto &page=live.emplace(*first,true,KeepHiddenPluginParameter{});
            if(page.fresh)return page;
            require(std::chrono::steady_clock::now()<deadline,"No page for the live drag");
            std::this_thread::sleep_for(1ms);
        }
    };
    const auto gesture=[&](PluginEditKind kind){
        if(clap)app.captureEffectAutomation(0,0,kind,pid);
        else app.capturePluginAutomation(0,kind,pid);
    };
    const auto sample=[&](const PluginParameterDisplay &view,float x,bool down,IInstrument *receiver=nullptr){
        const auto control=std::ranges::find(view.values,pid,&PluginParameter::id);
        require(control!=view.values.end(),"Missing slider during live drag");
        gui::Input input;
        input.mouse={x,11.f};
        input.buttons[0]=down;
        input.presses[0]=down;
        input.releases[0]=!down;
        gui.beginFrame(input,320,200,1.);
        value=control->value;
        const bool write=app.parameterSlider(view,receiver?*receiver:*first,*control,{0,0,132,22},view.fresh,true,false,automate,value,0,slot);
        gui.endFrame();
        return write;
    };
    // The final Latch value belongs to the mouse-up frame, even at beat
    // zero. Only the earlier drag can reach the SDK before the modal loop.
    enum class MonitorTest { None, Resume, Close };
    const auto recordRelease=[&](bool space,bool drag,MonitorTest monitor=MonitorTest::None){
        const auto original=app.document_;
        if(monitor!=MonitorTest::None)app.startInputSession(nullptr,true);
        app.playing_=true;
        app.paused_=false;
        app.startPluginAutomationTake(clap?0u:SIZE_MAX,slot);
        const auto &page=livePage();
        const auto param=std::ranges::find(page.values,pid,&PluginParameter::id);
        require(param!=page.values.end() && param->value==.375,"Missing take baseline");
        require(sample(page,drag?82.f:50.f,true)==drag && value==(drag?.625:.375),"Incorrect first take sample");
        gesture(PluginEditKind::Begin);
        if(drag){
            if(clap){
                require(app.captureEffectAutomation(0,0,PluginEditKind::Value,pid,value) &&
                        app.engine_.editLiveEffectParameter(0,0,*param,value,true),"Temporary insert edit was rejected");
            }else{
                app.capturePluginAutomation(0,PluginEditKind::Value,pid,value);
                app.applyInstrumentParameter(0,first,*param,value,true);
            }
            require(read(.625),"Temporary drag did not reach the receiver");
        }
        std::promise<void> entered,release;
        auto started=entered.get_future();
        auto editor=owner.submit([signal=std::move(entered),resume=release.get_future()]() mutable {
            signal.set_value();
            return resume.wait_for(3s)==std::future_status::ready;
        });
        started.get();
        const PluginParameterDisplay frozen(*first,true,{},true);
        const bool inlineWrite=sample(frozen,106,false);
        gesture(PluginEditKind::End);
        require(!frozen.fresh && !inlineWrite && app.panelCommitPending(*first) && app.panelCommits_.front().value==.8125 &&
                app.panelCommits_.front().kind==AppShell::PanelCommit::Monitor,"Dropped or synchronously replayed an active release");
        if(space)app.toggleTransport();
        else require(app.pause()==AppShell::TakeResult::Finished,"Pause failed to finish the automation take");
        if(space && clap){
            const auto status=app.status_;
            app.mixerSelection_=0;
            app.effectsExpanded_.insert(liveId);
            gui.beginFrame({},520,420,1.);
            app.mixerInsertPanel({0,0,520,420});
            gui.endFrame();
            app.effectsExpanded_.erase(liveId);
            require(app.status_==status && !app.enginePreviewing_ && app.engine_.effect(0,0)==first,
                    "An expanded insert tried to reload the busy receiver after Space");
        }
        if(drag){
            bool refused=false;
            try{app.ensurePluginPreview();}catch(const std::runtime_error &){refused=true;}
            require(refused && app.takeRestorePending(),"Preview bypassed the pending take restore");
        }
        bool rejected=false;
        try{app.checkPluginCapture();}catch(const std::runtime_error &){rejected=true;}
        if(monitor!=MonitorTest::None){
            auto *bridge=app.headlessInput_.get();
            app.tick();
            require(bridge && app.inputSession_ && !app.inputRunning_ && !app.enginePreviewing_ &&
                    app.inputError_.empty() && app.headlessInput_.get()==bridge && app.takeRestorePending(),
                    "The input monitor restarted on a temporary take value");
            if(monitor==MonitorTest::Close)app.closeInputSession();
        }
        release.set_value();
        require(editor.get(),space?"Space waited for the native editor":"Pause waited for the native editor");
        require(!app.playing_ && app.paused_!=space && !app.pluginTake_,"Transport left the take running");
        require(!drag || rejected,"Save accepted a temporary drag before the manual value was restored");
        if(monitor!=MonitorTest::None){
            const auto until=std::chrono::steady_clock::now()+3s;
            do{
                app.tick();
                require(std::chrono::steady_clock::now()<until,"A stopped duplex take could not restore its controls");
                std::this_thread::sleep_for(1ms);
            }while(app.takeRestorePending());
            const bool active=monitor==MonitorTest::Resume;
            require(app.inputSession_==active && app.inputRunning_==active && app.enginePreviewing_==active &&
                    !app.playing_ && app.inputError_.empty() && read(),
                    "Input monitoring failed to resume or ignored a user close");
            auto *bridge=app.headlessInput_.get();
            app.tick();
            require(app.headlessInput_.get()==bridge && app.inputRunning_==active,
                    "The same monitor restart ran twice");
            if(active)app.closeInputSession();
        }else drainPanel();
        app.checkPluginCapture();
        require(read(),"Stopped take left a temporary value or replayed a pending monitor edit");
        require(std::ranges::any_of(app.document_.automation,[&](const auto &curve){
            return curve.channelId==liveId && curve.parameter=="plugin:"+std::to_string(pid) &&
                   std::ranges::any_of(curve.points,[](const auto &p){return p.value==.8125;});
        }),"A delayed live release was missing from the recorded curve");
        if(space && monitor!=MonitorTest::Close){
            // The saved preset is .875, the live manual value is .375, and
            // the new recorded lane ends at .8125. All three must stay distinct.
            require(app.preparedDocument_ && *app.preparedDocument_==(monitor==MonitorTest::Resume?app.document_:original),
                    "Space discarded the stopped take's manual baseline");
            app.play();
            require(app.playing_ && app.preparedDocument_ && *app.preparedDocument_==app.document_ &&
                    (clap?app.engine_.effect(0,0):app.engine_.instrument(0))==first &&
                    app.engine_.effect(0,clap?1:0)==second &&
                    app.engine_.playbackCompileContext().bindings->plugins.size()==1 &&
                    read(),"Playing a first take lost its unsaved manual state or reloaded a receiver");
            app.stop();
        }
        require(app.history_.undoSnapshots().size()==1 && app.history_.undo(app.document_) && app.document_==original,
                "The recorded release was not a single undoable edit");
    };
    recordRelease(false,false); // First motion occurs on mouse-up.
    recordRelease(false,true);
    recordRelease(true,true,MonitorTest::Close);
    recordRelease(true,true,clap?MonitorTest::Resume:MonitorTest::None);
    // Both an older cached page and a newly delivered page can contain
    // the value from before the press. Only actual motion should count.
    {
        const auto &page=livePage();
        const auto control=std::ranges::find(page.values,pid,&PluginParameter::id);
        require(control!=page.values.end() && control->value==.375,"Missing live drag baseline");
        const PluginParameterDisplay cached(*first,true,{},true);
        require(sample(page,106,true) && value==.8125 && sample(page,50,false) && value==.375,
                "A late live page swallowed the drag back to its starting value");
        require(!sample(page,50,true) && !sample(cached,50,false) && app.panelCommits_.empty(),
                "A stationary drag started an empty parameter edit");
        require(sample(page,106,true) && !sample(page,82,false,restored.get()) && app.panelCommits_.empty(),
                "A live drag leaked to a replacement with the same parameter ID");
        // A take on a different insert must not disable manual releases here.
        const auto &chain=app.document_.mixer[0].effects;
        app.playing_=true;
        app.pluginTakeBus_=0;
        app.pluginTakeSlot_=chain.size()-1;
        app.pluginTake_=std::make_unique<PluginAutomationTake>(app.document_,chain.back().id,AutomationWriteMode::Latch,0.,
            std::vector<std::pair<std::uint32_t,double>>{{pid,.375}});
        require(sample(page,106,true) && value==.8125,"Manual drag did not begin during a different take");
        require(first->setLiveParameter(pid,value),"Manual live drag was rejected");
        require(!sample(cached,50,false) && app.panelCommits_.size()==1 && app.panelCommits_.front().value==.375 &&
                app.panelCommits_.front().kind==AppShell::PanelCommit::Manual,"Cached release lost or recorded on another insert");
        drainPanel();
        require(read() && app.pluginTake_->finish(app.document_,1.)==app.document_,"Manual release affected another take");
        app.playing_=false;
        app.pluginTake_.reset();
        app.pluginTakeBus_=app.pluginTakeSlot_=SIZE_MAX;
    }
    // A temporarily rejected, or no longer valid, parameter must not be
    // acknowledged by the same save attempt that found the rejection.
    app.panelCommits_.push_back({editOwner->lifetime(),0,slot,UINT32_MAX,.5});
    const auto failureBy=std::chrono::steady_clock::now()+2s;
    while(!app.panelCommits_.empty() && std::chrono::steady_clock::now()<failureBy){
        bool rejected=false;
        try{app.checkPluginCapture();}catch(const std::runtime_error &){rejected=true;}
        require(rejected,"Rejected parameter edit was acknowledged by Save");
        std::this_thread::sleep_for(1ms);
    }
    require(app.panelCommits_.empty() && read(),"Rejected control blocked future edits");
    app.g_=nullptr;
    // Once an SDK parameter read has started, its completion must be
    // independent of the GUI frame that initiated it. Block the getter,
    // not the command queue, so a pre-dispatch timeout cannot pass the test.
    struct SlowDisplay : Insert,DirectPluginOwner {
        std::promise<void> entered,release;
        unsigned reads=0;
        bool timedOut=false;
        explicit SlowDisplay(DirectPluginThread &owner):DirectPluginOwner(owner){}
        std::vector<PluginParameter> displayParameters(bool,const KeepHiddenPluginParameter &keep) override {
            if(!reads++){
                entered.set_value();
                timedOut=release.get_future().wait_for(std::chrono::seconds(3))!=std::future_status::ready;
            }
            if(keep && keep(29))return {{8,"Amount",.75},{29,"Hidden",.125,false,true}};
            return {{8,"Amount",.75}};
        }
    } slow(owner);
    auto entered=slow.entered.get_future();
    for(int attempt=0;attempt<30;++attempt){
        const PluginParameterDisplay fade(slow,true,{});
        if(entered.wait_for(5ms)==std::future_status::ready)break;
    }
    require(entered.wait_for(0s)==std::future_status::ready,"SDK parameter getter did not start");
    for(int i=0;i<12;++i){
        const PluginParameterDisplay waiting(slow,true,{});
        require(!waiting.fresh,"Pending SDK read presented a writable value");
    }
    slow.release.set_value();
    owner.submit([]{}).get();
    require(!slow.timedOut && slow.reads==1,"The parameter panel waited on the SDK or queued redundant queries");
    // Force a caption cache miss for an already prepared editor.
    first->setEditorAppearance({});
    app.showPresetNames_=false;
    std::promise<void> modalStarted,modalDone;
    auto modalReady=modalStarted.get_future();
    auto modal=owner.submit([&]{
        modalStarted.set_value();
        return modalDone.get_future().wait_for(3s)==std::future_status::ready;
    });
    modalReady.get();
    const PluginParameterDisplay stalePage(slow,true,{});
    // Open from the actual preview UI while a sibling holds its SDK thread.
    app.g_=&gui;
    app.enginePreviewing_=true;
    app.pendingPluginEditorId_=liveId;
    app.pollPluginEditor();
    const bool queued=app.openingPluginEditors_.contains(liveId) && app.openingPluginEditors_.at(liveId)==first &&
                      first->pollEditorOpen()==PluginEditorOpenResult::Pending;
    first->cancelEditorOpen();
    app.enginePreviewing_=false;
    modalDone.set_value();
    require(modal.get() && !stalePage.fresh,"Busy SDK blocked the editor request or enabled stale writes");
    app.pollOpeningPluginEditors();
    app.g_=nullptr;
    require(queued && app.openingPluginEditors_.empty() && !first->editorVisible(),
            "Opening a prepared editor bypassed the asynchronous request or ignored cancellation");
    const auto readyBy=std::chrono::steady_clock::now()+2s;
    for(;;){
        const PluginParameterDisplay resumed(slow,true,{});
        if(resumed.fresh){
            require(resumed.values.size()==1 && resumed.values[0].value==.75 && slow.reads==1,
                    "A deferred parameter page did not reach the next GUI frame");
            break;
        }
        require(std::chrono::steady_clock::now()<readyBy,"The SDK did not resume after a modal loop");
        std::this_thread::sleep_for(1ms);
    }
    const auto ownerUiId=std::this_thread::get_id();
    const auto showHidden=[&](unsigned id){
        require(std::this_thread::get_id()==ownerUiId,"The SDK owner inspected GUI focus");
        return id==29;
    };
    for(bool show:{true,false}){
        const auto hiddenBy=std::chrono::steady_clock::now()+2s;
        for(;;){
            const PluginParameterDisplay page(slow,true,show?KeepHiddenPluginParameter(showHidden):KeepHiddenPluginParameter{});
            if(page.fresh){
                require(page.values.size()==(show?2u:1u) && (!show || page.values.back().id==29),
                        "A pending hidden control was dropped or remained visible after release");
                break;
            }
            const PluginParameterDisplay background(slow,true,{},true);
            require(!background.fresh,"Normal redraw consumed a pending hidden parameter query");
            require(std::chrono::steady_clock::now()<hiddenBy,"Hidden control refresh did not converge");
            std::this_thread::sleep_for(1ms);
        }
    }
    return 0;
}
static int checkDirectPluginCancellation(const std::filesystem::path &base,const std::filesystem::path &output,
                                          const std::filesystem::path &fixture){
    using namespace std::chrono_literals;
    using Slot=AppShell::PreparedProjectPlugin;
    gui::Font font;
    gui::Gui gui(font);
    auto shell=std::make_unique<AppShell>(base,output/"user-data",false,true);
    auto &app=*shell;
    app.g_=&gui;
    app.isolatePlugins_=app.pluginImportIsolated_=false;
    const auto before=app.document_;
    auto &owner=app.replacementThreads_.available();
    // The loader can fail inside a native base constructor. No SDK owner
    // subobject exists yet. The original exception must reach the caller.
    for(auto suffix:{".clap",".dll",".vst",".vst3"}){
        const auto missing=output/("missing-"+newId()+suffix);
        bool rejected=false;
        try{owner.invoke([&]{return makePlaybackPlugin(missing,48000,0,{},512);});}
        catch(const std::exception &){rejected=true;}
        require(rejected,"A missing direct module was accepted");
    }
    const auto prepare=[&]{
        Slot slot;
        slot.path=fixture;
        owner.invoke([&]{slot.loadNative(48000,512,false);});
        require(slot.native && directPluginOwner(*slot.native)==&owner,"Missing SDK-owned CLAP instance");
        return slot;
    };
    // Shutdown can retire a stopped graph before its queued metadata read.
    // Force this order on one SDK owner without racing the UI.
    {
        InitialGraphPlugin entry;
        auto plugin=prepare().native;
        auto *receiver=plugin.get();
        std::promise<void> gate;
        auto deleted=owner.submit([source=std::move(plugin),start=gate.get_future()]() mutable {
            if(start.wait_for(3s)!=std::future_status::ready)return false;
            source.reset();
            return true;
        });
        entry.stageControls(receiver,true);
        gate.set_value();
        require(deleted.get() && entry.controls.valid() && !entry.controls.get().receiver,
                "A late control snapshot accessed a retired plug-in");
    }
    // One result belongs to the completed PAT task. Another was already
    // parked before PAT requested its missing instruments.
    std::promise<std::vector<Slot>> warmup;
    auto &job=app.patternWarmups_.emplace_back();
    job.cancel=std::make_shared<std::atomic<bool>>(true);
    job.task=warmup.get_future();
    job.result.plugins.push_back({"parked",prepare().native});
    std::vector<Slot> loaded;
    loaded.push_back(prepare());
    warmup.set_value(std::move(loaded));
    auto cancelled=prepare(),stale=prepare(),sibling=prepare();
    const auto pollImport=[&](Slot slot,bool cancel){
        std::promise<std::unique_ptr<Slot>> ready;
        app.pluginImports_.push_back({fixture,AppShell::PluginDestination::Replacement,before.channels.front().id});
        app.pluginImportTask_=ready.get_future();
        ready.set_value(std::make_unique<Slot>(std::move(slot)));
        app.pluginImportRate_=cancel?48000:44100;
        app.pluginImportCancel_=std::make_shared<std::atomic<bool>>(false);
        if(cancel)app.cancelPluginImports();
        app.pollPluginImports();
        require(app.pluginImports_.empty()==cancel && !app.pluginImportTask_.valid(),
                "Cancelled import must leave the queue and a stale rate must request a fresh load");
        app.cancelPluginImports();
    };
    // Hold the owner until all GUI polls return. A synchronous destructor
    // waits for this gate and fails the test even with a fast fixture.
    std::promise<void> resume,entered;
    auto started=entered.get_future();
    auto gate=owner.submit([start=std::move(entered),release=resume.get_future()]() mutable {
        start.set_value();
        return release.wait_for(2s)==std::future_status::ready;
    });
    started.get();
    app.pollPatternWarmups();
    pollImport(std::move(cancelled),true);
    pollImport(std::move(stale),false);
    {
        auto &failedLoad=app.projectAudioLoad_.emplace();
        failedLoad.presented=true;
        failedLoad.rate=48000;failedLoad.bridge=512;
        failedLoad.project=std::make_shared<const Document>(before);
        failedLoad.sources={{nullptr,nullptr},{&failedLoad.project->channels.front(),nullptr}};
        failedLoad.loaded.push_back({"sibling",std::move(sibling.native)});
        std::promise<InitialGraphPlugin> failure;
        failedLoad.sourceTask=failure.get_future();
        failure.set_exception(std::make_exception_ptr(std::runtime_error("fixture failed")));
        app.pollProjectAudioLoad();
        require(!app.projectAudioLoad_,"Failed load retained its plugin batch");
    }
    resume.set_value();
    require(gate.get(),"Cancelled or stale preload waited on its SDK thread");
    const auto limit=std::chrono::steady_clock::now()+2s;
    while(!owner.idle() && std::chrono::steady_clock::now()<limit)std::this_thread::sleep_for(1ms);
    require(owner.idle() && app.patternWarmups_.empty() && !app.preparedRollPlugins_ && app.document_==before,
            "Discarded receivers survived retirement or entered the project");

    // PAT creates private inserts on demand. Hold the native owner busy
    // after creation to test both adoption and cancellation between stages.
    for(bool cancelAfterLoad:{false,true}){
        auto snapshot=std::make_shared<Document>(before);
        auto effect=prepare();
        effect.id=newId();
        snapshot->mixer[0].effects.push_back({effect.id,pathToUtf8(fixture),{},0,true});
        const auto *receiver=effect.native.get();
        auto &pending=app.patternWarmups_.emplace_back();
        pending.result.project=snapshot;
        pending.result.rate=48000;
        pending.result.bridge=512;
        pending.cancel=std::make_shared<std::atomic<bool>>(false);
        std::promise<std::vector<Slot>> constructed;
        pending.task=constructed.get_future();
        std::vector<Slot> slots;
        slots.push_back(std::move(effect));
        constructed.set_value(std::move(slots));

        std::promise<void> entered,release;
        auto started=entered.get_future();
        auto blocked=owner.submit([signal=std::move(entered),gate=release.get_future()]() mutable {
            signal.set_value();
            return gate.wait_for(3s)==std::future_status::ready;
        });
        started.get();
        for(int pass=0;pass<3;++pass)app.pollPatternWarmups();
        require(app.patternWarmupPending() && !app.preparedRollPlugins_ &&
                pending.result.plugins.size()==1 && !pending.result.plugins.front().controlsReady(),
                "PAT published a direct insert before its metadata was ready");
        if(cancelAfterLoad){
            pending.cancel->store(true);
            app.pollPatternWarmups();
            require(app.patternWarmups_.empty() && !app.preparedRollPlugins_,"Cancelled PAT adopted a pending insert");
        }
        release.set_value();
        require(blocked.get(),"PAT waited on the plug-in thread while gathering metadata");
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(app.patternWarmupPending() && std::chrono::steady_clock::now()<deadline){
            app.pollPatternWarmups();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.patternWarmupPending(),"PAT metadata did not drain");
        if(!cancelAfterLoad){
            require(app.preparedRollPlugins_ && app.preparedRollPlugins_->plugins.size()==1,
                    "Completed PAT insert was not parked");
            auto &entry=app.preparedRollPlugins_->plugins.front();
            require(entry.source.get()==receiver && entry.controls.valid() && entry.controls.get().receiver==receiver,
                    "PAT adopted controls for a different insert");
            // Replacing an already published warmup must also be non-blocking.
            // Use an empty project (no PAT receivers) to evict this insert.
            std::promise<void> evictStarted,allowEviction;
            auto busy=evictStarted.get_future();
            auto evict=owner.submit([signal=std::move(evictStarted),gate=allowEviction.get_future()]() mutable {
                signal.set_value();
                return gate.wait_for(2s)==std::future_status::ready;
            });
            busy.get();
            app.startPatternWarmup(AppShell::ProjectAudioLoad{});
            allowEviction.set_value();
            require(evict.get() && !app.preparedRollPlugins_,"Evicting a ready PAT insert blocked the GUI");
        }
        // A parked instance keeps its owner in use until it is released.
        while(!owner.idle() && std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(1ms);
        require(owner.idle(),"PAT retirement did not drain");
    }

    // A graph edit owns its retirement progress. Don't resume a paused
    // transport until an unused PAT copy has also left its SDK thread.
    {
        using Stage=AppShell::AudioGraphEdit::Stage;
        auto &cache=app.preparedRollPlugins_.emplace();
        cache.plugins.push_back({"unused",prepare().native});
        auto &edit=app.audioGraphEdit_.emplace();
        edit.presented=true;
        edit.stage=Stage::Load;
        app.startPatternWarmup(AppShell::ProjectAudioLoad{});
        require(!app.preparedRollPlugins_ && edit.retiring.size()==1,
                "Evicted PAT receiver escaped graph retirement");
        app.pollAudioGraphEdit();
        require(app.audioGraphEdit_ && edit.stage==Stage::Retire && edit.retireCount==1,
                "PAT retirement missing from graph progress");
        const auto until=std::chrono::steady_clock::now()+3s;
        while(app.audioGraphEdit_ && std::chrono::steady_clock::now()<until){
            app.pollAudioGraphEdit();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.audioGraphEdit_ && owner.idle(),"Unused PAT instance survived graph resume");
    }

    // A preloaded effect still needs its parameter snapshot and tail. A
    // busy native editor must not block the graph commit poll on the GUI.
    {
        app.document_=Document{};
        const auto id=newId();
        app.document_.mixer[0].effects.push_back({id,pathToUtf8(fixture),{},0,true});
        auto &load=app.projectAudioLoad_.emplace();
        load.project=std::make_shared<const Document>(app.document_);
        load.rate=48000;load.bridge=512;load.addition=load.presented=true;
        load.sources.push_back({&load.project->channels[0],nullptr});
        load.sources.push_back({nullptr,&load.project->mixer[0].effects[0]});
        load.loaded.push_back({load.project->channels[0].id,{}});
        load.loaded.push_back({id,prepare().native});
        auto *receiver=load.loaded.back().source.get();
        std::promise<void> busy,unblock;
        auto running=busy.get_future();
        auto waiting=owner.submit([signal=std::move(busy),release=unblock.get_future()]() mutable {
            signal.set_value();
            return release.wait_for(3s)==std::future_status::ready;
        });
        running.get();
        for(int i=0;i<6;++i)app.tick();
        require(app.projectAudioLoad_ && app.projectAudioLoad_->stage==AppShell::ProjectAudioLoad::Stage::Graph &&
                !app.projectAudioLoad_->loaded.back().controlsReady(),
                "UI waited inside graph binding or skipped the native metadata stage");
        unblock.set_value();
        require(waiting.get(),"Graph preparation waited for the native editor on the UI thread");
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(app.projectAudioLoad_ && app.projectAudioLoad_->stage==AppShell::ProjectAudioLoad::Stage::Graph &&
              std::chrono::steady_clock::now()<deadline){
            app.tick();
            std::this_thread::sleep_for(1ms);
        }
        require(app.projectAudioLoad_ && app.projectAudioLoad_->stage==AppShell::ProjectAudioLoad::Stage::Origins &&
                app.engine_.effect(0,0)==receiver,"Preloaded effect was lost while preparing native metadata");
        app.projectAudioLoad_.reset();
        app.preparedDocument_.reset();
        app.engine_.releasePrepared();
    }

    // With a MIDI port, the monitoring clone also belongs off the GUI.
    // Hold this receiver's native owner across the origin -> MIDI transition.
    {
        app.document_=Document{};
        auto &channel=app.document_.channels.front();
        channel.kind="clap";channel.asset=pathToUtf8(fixture);
        auto instance=prepare();
        auto origin=capturePluginState(*instance.native);
        app.prepareMainAudio(48000,512,{channel.id,std::move(instance.native),origin});
        app.engine_.prepareInputOrigins();
        app.midiInput_=MidiInputPort::createLoopback();
        app.midiMonitor_=AppShell::MidiMonitor::Explicit;
        auto &load=app.projectAudioLoad_.emplace();
        load.presented=true;load.stage=AppShell::ProjectAudioLoad::Stage::Origins;
        load.rate=48000;load.bridge=512;
        load.project=std::make_shared<const Document>(app.document_);
        std::promise<void> busy,unblock;
        auto running=busy.get_future();
        auto wait=owner.submit([signal=std::move(busy),release=unblock.get_future()]() mutable {
            signal.set_value();
            return release.wait_for(3s)==std::future_status::ready;
        });
        running.get();
        app.pollProjectAudioLoad();
        const bool queued=app.projectAudioLoad_ && load.sourceTask.valid();
        if(queued)app.pollProjectAudioLoad();
        unblock.set_value();
        require(queued && wait.get() && app.projectAudioLoad_ && load.stage==AppShell::ProjectAudioLoad::Stage::Midi,
                "The native MIDI seed bypassed the asynchronous load");
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(app.projectAudioLoad_ && std::chrono::steady_clock::now()<deadline){
            app.pollProjectAudioLoad();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.projectAudioLoad_ && app.engine_.pluginInputPrimed(0) &&
                app.engine_.capturePluginInputContinuation(0).origin==origin,
                "Monitoring did not start on the same prepared direct origin");
        app.midiInput_.reset();
        app.preparedDocument_.reset();app.engine_.releasePrepared();
    }

    // Auto pitch replaces one receiver at frame zero. Both unrelated CLAP
    // editors still own unsaved edits, including a temporary FX value.
    {
        auto &song=app.document_;
        auto &engine=app.engine_;
        song=Document{};
        app.history_.reset();
        const bool unsaved=app.pluginStateUnsaved_;
        const auto asset=pathToUtf8(fixture),sourceId=newId(),fxId=newId();
        auto target=prepare(),source=prepare(),insert=prepare();
        const auto origin=capturePluginState(*target.native);
        song.channels.front().kind="clap";
        song.channels.front().asset=asset;
        song.channels.front().pluginState=origin;
        song.channels.front().autoPluginPitch=true;
        song.channels.push_back({sourceId,"Sibling","clap",asset});
        song.patterns.front().notes.push_back({newId(),Beat{},Beat(1),{},.75,sourceId});
        song.mixer[0].effects.push_back({fxId,asset,{},0,true});
        song.automation={{newId(),song.channels.front().id,"plugin:0",true,true,{{newId(),Beat{},.5}}},
                         {newId(),sourceId,"plugin:0",true,true,{{newId(),Beat{},.25}}},
                         {newId(),fxId,"plugin:0",true,true,{{newId(),Beat{},.75}}}};
        const auto prior=song;
        auto *instrument=source.native.get(),*effect=insert.native.get();
        std::vector<InitialGraphPlugin> siblings;
        siblings.push_back({sourceId,std::move(source.native)});
        siblings.push_back({fxId,std::move(insert.native)});
        app.prepareMainAudio(48000,512,{song.channels[0].id,std::move(target.native),origin},siblings);
        require(!app.device_ && !app.playing_ && !engine.position() && app.preparedDocument_ &&
                *app.preparedDocument_==prior && engine.instrument(1)==instrument && engine.effect(0,0)==effect &&
                !engine.retainedInsertSource(song,sourceId,base,{}) && !engine.retainedInsertSource(song,fxId,base,{}),
                "Expected stopped automated siblings excluded from ordinary insert loans");
        const auto read=[&](bool enabled){
            return engine.setParameterAutomationRead(1,0,enabled) &&
                   engine.setEffectParameterAutomationRead(0,0,0,enabled);
        };
        require(read(false) && instrument->applyProjectParameter(0,.375)==.375 &&
                effect->applyProjectParameter(0,.625)==.625,"Cannot edit stopped CLAP siblings");
        engine.rememberEffectManualParameter(0,0,0,.625);
        require(effect->applyProjectParameter(0,.875)==.875,"Cannot stage temporary FX gain");
        app.pendingPatternSync_.insert(instrument);
        app.pendingPatternSync_.insert(effect);
        app.pluginStateUnsaved_=true;
        // Reject a replacement before and after automation validation. Retry
        // on the same graph so losing Read or an FX baseline also fails below.
        struct RejectedPitchTarget final : IInstrument {
            std::uint32_t latency=0;
            std::uint32_t latencyFrames() const override {return latency;}
            bool supportsParameterAutomation(std::uint32_t id) const override {return latency && id==0;}
            bool noteOn(std::uint64_t,double,double) override {return false;}
            void noteOff(std::uint64_t) override {}
            void releaseAllNotes(std::uint64_t) override {}
            void silence() override {}
            void render(float *,int) override {}
            std::size_t logicalVoices() const override {return 0;}
        };
        auto *original=engine.instrument(0);
        const auto reject=[&](std::uint32_t latency,std::string_view reason){
            auto invalid=std::make_unique<RejectedPitchTarget>();
            invalid->latency=latency;
            bool rejected=false;
            try{app.installPitchRoute(0,{},std::move(invalid),nullptr);}
            catch(const std::runtime_error &e){rejected=reason==e.what();}
            require(rejected,"Pitch fixture did not reach the intended rejection");
            require(engine.instrument(0)==original && engine.instrument(1)==instrument &&
                    engine.effect(0,0)==effect && engine.sourceMatches(0,prior.channels.front()) &&
                    directPluginOwner(*original)==&owner && directPluginOwner(*instrument)==&owner &&
                    directPluginOwner(*effect)==&owner,"Rejected pitch change replaced a stopped receiver");
            require(song==prior && app.preparedDocument_ && *app.preparedDocument_==prior &&
                    app.history_.undoSnapshots().empty() && app.pluginStateUnsaved_ &&
                    app.pendingPatternSync_.dirty.contains(instrument) && app.pendingPatternSync_.dirty.contains(effect),
                    "Rejected pitch change lost a pending PAT edit or changed the project");
        };
        reject(0,"Plugin automation parameter unavailable or not automatable");
        reject(480001,"Plugin latency exceeds supported 480000 samples");
        const auto state=pluginStateWithHostPitch(origin,HostPitchConfig{HostPitchMode::Resample,1,5.});
        auto replacement=owner.invoke([&]{return makePlaybackPlugin(fixture,48000,0,state,512);});
        auto *tuned=replacement.get();
        app.installPitchRoute(0,state,std::move(replacement),&origin);
        auto expected=prior;
        expected.channels[0].pluginState=state;
        require(engine.instrument(0)==tuned && engine.instrument(1)==instrument && engine.effect(0,0)==effect &&
                directPluginOwner(*instrument)==&owner && directPluginOwner(*effect)==&owner &&
                app.pendingPatternSync_.dirty.contains(instrument) && app.pendingPatternSync_.dirty.contains(effect),
                "Pitch install replaced an automated sibling or dropped its pending editor sync");
        require(!engine.position() && song==expected && app.preparedDocument_ && *app.preparedDocument_==expected &&
                app.pluginStateUnsaved_ && app.history_.undoSnapshots().size()==1 &&
                app.history_.undoSnapshots().back()==prior,"Pitch install captured unrelated edits or corrupted Undo");
        const auto block=[&](double gain,double fxGain){
            std::array<float,512> pcm{};
            engine.process(pcm.data(),256);
            engine.stopProcessing();
            const auto matches=[](IInstrument *plugin,double value){
                return std::ranges::any_of(plugin->parameters(),[&](const auto &p){return p.id==0 && p.value==value;});
            };
            return !engine.takePluginProcessingError() && matches(instrument,gain) && matches(effect,fxGain);
        };
        require(block(.375,.875),"Pitch install reset Read or lost queued manual edits");
        require(read(true) && block(.25,.75),"Retained siblings did not resume automation");
        require(read(false) && engine.restoreEffectManualLive(0,0,0,true) && block(.25,.625),
                "Pitch install replaced the manual FX baseline with the temporary value");
        app.pendingPatternSync_={};
        app.pluginStateUnsaved_=unsaved;
        app.preparedDocument_.reset();
        engine.releasePrepared();
    }

    // Inject the completed load but hold the *existing* insert in CLAP save.
    // No audio endpoint or wall-clock frame-rate assertion is needed.
    SharedLibrary control(fixture);
    using StateGate=unsigned (*)(unsigned);
    const auto stateGate=reinterpret_cast<StateGate>(control.symbol("cw_test_state_gate"));
    require(stateGate,"Missing CLAP save gate");
    double time=0.;
    const auto frame=[&](gui::Key key=gui::Key::None){
        gui::Input input;
        if(key!=gui::Key::None)input.keys.push_back({key,gui::ModNone,false});
        gui.beginFrame(input,1280,800,time+=.008);
        app.draw(gui);
        gui.endFrame();
    };
    // A user can type the full filename without visiting the preset shortcut.
    // Check the same save path without an SDK or a dependency on disk timing.
    {
        using Action=AppShell::PresetAction;
        const AppShell::PresetTarget target{AppShell::PresetTarget::Kind::BuiltinEffect,{},0,0};
        auto &root=app.storagePaths_[std::size_t(AppShell::StorageLocation::Presets)];
        const auto previous=root;
        root=std::filesystem::absolute(output/newId()).lexically_normal();
        const auto folder=root/"presets"/"effect-eq";
        const auto save=[&](Action action,const std::filesystem::path &file){
            app.fileChooser_=[file](FileDialogKind){return std::optional<std::filesystem::path>(file);};
            app.runPresetAction(target,action);
        };
        save(Action::Save,folder/"typed.cwpreset");
        require(std::filesystem::is_regular_file(folder/"typed.cwpreset"),"Typed preset shortcut did not work");
        save(Action::Favorite,folder/"outside.cwpreset");
        require(!std::filesystem::exists(folder/"outside.cwpreset") && !std::filesystem::exists(folder/"favorites"),
                "Saving outside favorites wrote a file or created an unused shortcut");
        // A typed Windows path can use different casing than the shortcut
        // even before the favorites child exists. Preserve case-sensitive volumes.
        const auto alternate=root/"PRESETS"/"effect-eq";
        const auto favorite=(std::filesystem::is_directory(alternate)?alternate:folder)/"favorites"/"favorite.cwpreset";
        save(Action::Favorite,favorite);
        require(std::filesystem::is_regular_file(favorite),"First favorite was not saved");
        app.fileChooser_={};
        root=std::filesystem::absolute(output/newId()).lexically_normal();
        app.runPresetAction(target,Action::Save);
        require(app.fileRequest_ && app.fileDirectory_==favorite.parent_path() &&
                app.fileRequest_->shortcutDirectory==root/"presets"/"effect-eq" && !std::filesystem::exists(root),
                "Opening a preset dialog ignored folder history or eagerly created the shortcut");
        app.fileRequest_.reset();
        app.presetNames_.erase(target);
        root=previous;
    }
    // Open the actual preset menu paths with a blocked SDK state write/read.
    // Validate both kinds of receiver, including rollback before graph rebuild.
    for(const bool insert:{false,true}){
        using Kind=AppShell::PresetTarget::Kind;
        using Action=AppShell::PresetAction;
        using Clock=std::chrono::steady_clock;
        app.document_=Document{};
        app.channelIndex_=0;
        app.history_.reset();
        const auto id=newId();
        if(insert){
            app.document_.mixer[0].effects.push_back({id,pathToUtf8(fixture),{},0,true});
            app.document_.automation={{newId(),id,"plugin:0",true,true,{{newId(),Beat{},.65}}}};
        }else{
            auto &source=app.document_.channels.front();
            source.id=id;
            source.kind="clap";
            source.asset=pathToUtf8(fixture);
            source.autoPluginPitch=false;
            source.gain=.375;
        }
        const AppShell::PresetTarget target{insert?Kind::PluginEffect:Kind::Channel,id};
        app.prepareMainAudio(48000,512,{id,prepare().native});
        // Cancelling any chooser must leave both the graph and the disk alone.
        auto &root=app.storagePaths_[std::size_t(AppShell::StorageLocation::Presets)];
        const auto previousRoot=root;
        root=std::filesystem::absolute(output/newId());
        unsigned dismissed=0;
        app.fileChooser_=[&](FileDialogKind kind){
            require(kind==FileDialogKind::PresetSave || kind==FileDialogKind::PresetOpen,"Unexpected cancel dialog");
            ++dismissed;
            return std::optional<std::filesystem::path>(std::filesystem::path{});
        };
        const auto beforeCancel=app.document_;
        for(auto action:{Action::Save,Action::Browse,Action::Favorite,Action::BrowseFavorites})
            app.runPresetAction(target,action);
        require(!app.audioGraphEdit_ && app.document_==beforeCancel,"Cancelled save captured or stopped a receiver");
        require(dismissed==4 && !std::filesystem::exists(root),"Cancelled preset chooser touched the preset root");
        // An unavailable shortcut must not block an explicit save or load elsewhere.
        std::ofstream(root)<<"not a folder";
        require(std::filesystem::is_regular_file(root),"Failed to prepare an inaccessible preset root");
        const auto location=output/(newId()+".cwpreset");
        app.fileChooser_=[location](FileDialogKind kind){
            require(kind==FileDialogKind::PresetSave || kind==FileDialogKind::PresetOpen,"Wrong plugin preset chooser");
            return std::optional<std::filesystem::path>(location);
        };
        const auto exercise=[&](Action action,bool reject){
            const auto original=app.document_;
            const unsigned armed=action==Action::Save?1u:6u;
            struct Release {StateGate gate;~Release(){gate(3);}} release{stateGate};
            stateGate(armed);
            app.runPresetAction(target,action);
            const auto until=Clock::now()+2s;
            while(stateGate(0)==armed && app.audioGraphEdit_ && Clock::now()<until){
                frame();
                std::this_thread::sleep_for(1ms);
            }
            for(int pass=0;pass<3;++pass)frame();
            if(stateGate(0)!=2 || !app.audioGraphEdit_ || app.document_!=original || app.history_.canUndo()){
                std::cerr<<"preset insert="<<insert<<" reject="<<reject<<" gate="<<stateGate(0)
                         <<" graph="<<bool(app.audioGraphEdit_)<<" changed="<<(app.document_!=original)
                         <<" undo="<<app.history_.canUndo()<<" status="<<app.status_<<std::endl;
                throw std::runtime_error(action==Action::Save?"Plugin preset save blocked the GUI":"Plugin preset load blocked the GUI");
            }
            stateGate(reject?4:3);
            const auto done=Clock::now()+3s;
            while(app.audioGraphEdit_ && Clock::now()<done){
                frame();
                std::this_thread::sleep_for(1ms);
            }
            require(!app.audioGraphEdit_,"Plugin preset validation did not finish");
            if(reject)require(app.document_==original && !app.history_.canUndo(),"Invalid preset changed the live graph");
        };
        exercise(Action::Save,false);
        require(std::filesystem::is_regular_file(location) && !app.history_.canUndo(),"Plugin preset save failed");
        const auto saved=app.document_;
        require(!(insert?saved.mixer[0].effects[0].state:saved.channels[0].pluginState).empty(),
                "Plugin preset lost its captured state");
        // A regular file cannot be a parent directory. An asynchronous write
        // failure must not rename the current tone or change the live graph.
        const auto badLocation=location/"unwritable.cwpreset";
        app.fileChooser_=[badLocation](FileDialogKind){
            return std::optional<std::filesystem::path>(badLocation);
        };
        const auto previousName=app.presetNames_.at(target);
        exercise(Action::Save,false);
        std::error_code ignoredPathError;
        require(app.document_==saved && !app.history_.canUndo() && app.presetNames_.at(target)==previousName &&
                !std::filesystem::exists(badLocation,ignoredPathError) && app.status_.find("Cannot save")!=std::string::npos,
                "Failed preset write changed the patch or was reported as successful");
        app.fileChooser_=[location](FileDialogKind kind){
            require(kind==FileDialogKind::PresetOpen,"Unexpected open dialog");
            return std::optional<std::filesystem::path>(location);
        };
        app.preparedDocument_.reset();
        app.engine_.releasePrepared();
        if(insert){
            auto &slot=app.document_.mixer[0].effects[0];
            slot.enabled=false;
            slot.state.clear();
        }else{
            app.document_.channels.front().gain=.125;
            app.document_.channels.front().pluginState.clear();
        }
        const auto prior=app.document_;
        exercise(Action::Browse,true);
        exercise(Action::Browse,false);
        require(app.document_==saved && app.history_.undoSnapshots().size()==1 &&
                app.history_.undo(app.document_) && app.document_==prior,"Preset did not restore the exact patch and undo state");
        root=previousRoot;
        app.fileChooser_={};
        app.presetNames_.clear();
        app.history_.reset();
    }
    // With no live receiver, only the private MPE validation instance can
    // reach this save gate. Polling and drawing must continue while it waits.
    for(bool reject:{true,false}){
        using Clock=std::chrono::steady_clock;
        app.document_=Document{};
        app.history_.reset();
        app.channelIndex_=0;
        auto &channel=app.document_.channels.front();
        channel.kind="clap";channel.asset=pathToUtf8(fixture);
        const auto original=app.document_;
        const MpeOutputConfig requested{true,7,24,false};
        struct ReleaseSave {StateGate gate;~ReleaseSave(){gate(3);}} release{stateGate};
        stateGate(1);
        app.applyClapOutput(requested);
        const auto limit=Clock::now()+2s;
        while(stateGate(0)==1 && app.audioGraphEdit_ && Clock::now()<limit){
            frame();
            std::this_thread::sleep_for(1ms);
        }
        for(int pass=0;pass<3;++pass)frame();
        require(stateGate(0)==2 && app.audioGraphEdit_ && app.audioGraphEdit_->pollValidation &&
                app.document_==original && !app.history_.canUndo(),
                "MPE validation blocked the GUI or changed the live document early");
        stateGate(reject?4:3);
        const auto until=Clock::now()+2s;
        while(app.audioGraphEdit_ && Clock::now()<until){
            frame();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.audioGraphEdit_,"MPE validation did not finish");
        if(reject)require(app.document_==original && !app.history_.canUndo(),
                          "A failed MPE validation committed the change");
        else require(app.history_.canUndo() && pluginMpeOutputState(app.document_.channels.front().pluginState)==requested,
                     "MPE validation lost the selected zone");
    }
    // Esc must reach the graph overlay while the SDK is still inside save.
    // Keep the receiver alive until the in-flight capture actually retires.
    for(const auto command:{gui::Key::Escape,gui::Key::Space}){
        using Clock=std::chrono::steady_clock;
        app.document_=Document{};
        app.history_.reset();
        auto &channel=app.document_.channels.front();
        channel.kind="clap";channel.asset=pathToUtf8(fixture);
        app.prepareMainAudio(48000,512,{channel.id,prepare().native});
        auto *receiver=app.engine_.instrument(0);
        const auto original=app.document_;
        require(receiver && directPluginOwner(*receiver)==&owner && app.pitchTestReady(0),
                "Manual snapshot needs a stopped direct instrument");
        bool applied=false;
        {
            struct ReleaseSave {StateGate gate;~ReleaseSave(){gate(3);}} release{stateGate};
            stateGate(1);
            app.withPitchSnapshot(0,[&]{applied=true;});
            const auto limit=Clock::now()+2s;
            while(stateGate(0)==1 && app.audioGraphEdit_ && Clock::now()<limit){
                frame();
                std::this_thread::sleep_for(1ms);
            }
            require(stateGate(0)==2 && app.audioGraphEdit_ && !applied,
                    "GUI blocked or bypassed direct manual pitch capture");
            const auto until=Clock::now()+300ms;
            frame(command);
            do{
                frame();
                require(stateGate(0)==2 && app.audioGraphEdit_ && !applied && !app.playing_ &&
                        app.engine_.instrument(0)==receiver,"A key blocked or released an active pitch capture");
                std::this_thread::sleep_for(8ms);
            }while(Clock::now()<until);
        }
        const auto deadline=Clock::now()+2s;
        while(app.audioGraphEdit_ && Clock::now()<deadline){
            frame();
            std::this_thread::sleep_for(1ms);
        }
        require(!app.audioGraphEdit_ && !applied && !app.manualPitchPending() &&
                app.playing_==(command==gui::Key::Space) &&
                app.document_==original && !app.history_.canUndo() && app.engine_.instrument(0)==receiver,
                "Key did not cancel manual pitch capture cleanly");
        if(app.playing_)app.stop();
        require(app.pitchTestReady(0),"Manual test did not recover after a cancelled read");
        app.preparedDocument_.reset();
        app.engine_.releasePrepared();
    }
    // Queue Space or Esc on the first poll that can start the final patch read.
    // A third attempt without a key must actually restore the native receiver.
    {
        using Clock=std::chrono::steady_clock;
        const bool unsaved=app.pluginStateUnsaved_;
        app.document_=Document{};
        app.history_.reset();
        auto &channel=app.document_.channels.front();
        channel.kind="clap";channel.asset=pathToUtf8(fixture);
        const auto tuned=pluginStateWithHostPitch({},HostPitchConfig{HostPitchMode::Resample,1,5.});
        auto live=owner.invoke([&]{return makePlaybackPlugin(fixture,48000,0,tuned,512);});
        auto *receiver=live.get();
        channel.pluginState=capturePluginState(*receiver);
        const auto original=app.document_;
        const auto native=pluginStateWithHostPitch(channel.pluginState,{});
        app.prepareMainAudio(48000,512,{channel.id,std::move(live),channel.pluginState});
        // The live receiver keeps its own loop occupied. Fence the next idle
        // loop's FIFO after each load, without ticking the GUI in between.
        auto &loader=app.replacementThreads_.forLoad(fixture);
        for(const auto command:{gui::Key::Space,gui::Key::Escape,gui::Key::None}){
            const auto retiredBy=Clock::now()+2s;
            while(!loader.idle() && Clock::now()<retiredBy)std::this_thread::sleep_for(1ms);
            require(loader.idle() && app.pitchTestReady(0) && app.engine_.instrument(0)==receiver &&
                    directPluginOwner(*receiver)==&owner,"Manual restore fixture not ready");
            app.requestManualPitchRoute(0,native,AppShell::ManualPitch::Restore);
            require(loader.submit([]{}).wait_for(2s)==std::future_status::ready && !loader.idle() &&
                    app.manualPitchPending() && !app.audioGraphEdit_,"Manual replacement did not load before input");
            frame(command);
            if(command==gui::Key::None)
                require(app.audioGraphEdit_ && app.audioGraphEdit_->pitchRead &&
                        app.audioGraphEdit_->pitchRead->single==receiver,"Restore skipped the final patch read");
            const auto until=Clock::now()+2s;
            while((app.manualPitchPending() || app.audioGraphEdit_) && Clock::now()<until){
                frame();
                std::this_thread::sleep_for(1ms);
            }
            require(!app.manualPitchPending() && !app.audioGraphEdit_,"Manual restore did not settle");
            if(command==gui::Key::None){
                auto *restored=app.engine_.instrument(0);
                require(restored && directPluginOwner(*restored)==&loader && !activeHostPitch(*restored) &&
                        app.history_.canUndo() && !app.playing_,"Uninterrupted restore failed");
            }else{
                require(app.playing_==(command==gui::Key::Space) && app.document_==original &&
                        !app.history_.canUndo() && app.engine_.instrument(0)==receiver,
                        command==gui::Key::Space?"Space lost on the first ready frame":"Esc lost on the first ready frame");
                if(app.playing_)app.stop();
            }
        }
        app.pluginStateUnsaved_=unsaved;
        app.preparedDocument_.reset();
        app.engine_.releasePrepared();
    }
    using Destination=AppShell::PluginDestination;
    for(const auto destination:{Destination::Effect,Destination::Replacement}){
        app.document_=Document{};
        app.history_.reset();
        app.autoPluginPitch_=false;
        const auto id=newId();
        app.document_.mixer[0].effects.push_back({id,pathToUtf8(fixture),{},0,true});
        app.document_.automation={{newId(),id,"plugin:0",true,true,{{newId(),Beat{},.65}}}};
        app.prepareMainAudio(48000,512,{id,prepare().native});
        const auto original=app.document_;
        auto *effect=app.engine_.effect(0,0);
        require(effect && directPluginOwner(*effect)==&owner &&
                !app.engine_.retainedInsertSource(original,id,base,{}),"Expected a non-transferable automated insert");
        const auto expected=capturePluginState(*effect);
        for(bool fail:{true,false}){
            app.g_=&gui;
            app.pendingPluginEditorId_.clear();
            std::promise<std::unique_ptr<Slot>> ready;
            app.pluginImports_.push_back({fixture,destination,original.channels[0].id});
            app.pluginImportTask_=ready.get_future();
            ready.set_value(std::make_unique<Slot>(prepare()));
            app.pluginImportRate_=48000;
            app.pluginImportCancel_=std::make_shared<std::atomic<bool>>(false);
            stateGate(1);
            if(destination==Destination::Effect)
                require(app.beginAudioGraphEdit("Add insert",{}),"Cannot stage automated insert append");
            else app.pollPluginImports();
            require(app.audioGraphEdit_.has_value(),"Direct replacement bypassed the capture transaction");
            app.audioGraphEdit_->presented=true;
            const auto deadline=std::chrono::steady_clock::now()+2s;
            while(stateGate(0)==1 && app.audioGraphEdit_ && std::chrono::steady_clock::now()<deadline){
                app.tick();
                std::this_thread::sleep_for(1ms);
            }
            require(stateGate(0)==2 && app.audioGraphEdit_ && app.audioGraphEdit_->incoming,
                    "GUI waited for CLAP state save or missed the incoming plugin");
            for(int i=0;i<8;++i)app.tick();
            require(stateGate(0)==2 && app.document_==original && !app.history_.canUndo() &&
                    app.engine_.effect(0,0)==effect,"Pending save blocked polling or committed the edit early");
            app.g_=nullptr; // Suppress opening an editor in this headless case.
            stateGate(fail?4:3);
            const auto released=std::chrono::steady_clock::now()+2s;
            while(app.audioGraphEdit_ && std::chrono::steady_clock::now()<released){
                app.tick();
                std::this_thread::sleep_for(1ms);
            }
            require(!app.audioGraphEdit_ && app.pluginImports_.empty(),"Direct capture did not retire");
            if(fail){
                require(app.status_=="CLAP state save failed" && app.document_==original &&
                        app.engine_.effect(0,0)==effect && !app.history_.canUndo() &&
                        app.pendingPluginEditorId_.empty(),"Failed save changed the graph or history");
            }else{
                auto prior=original;
                prior.mixer[0].effects[0].state=expected;
                require(app.history_.undoSnapshots().size()==1 && app.history_.undoSnapshots().back()==prior &&
                        app.document_.mixer[0].effects[0].state==expected && app.document_.automation==prior.automation &&
                        (destination==Destination::Effect?app.document_.mixer[0].effects.size()==2:
                            app.document_.channels[0].kind=="clap"),"Retry lost the insert state, automation or Undo");
            }
        }
    }
    return 0;
}
