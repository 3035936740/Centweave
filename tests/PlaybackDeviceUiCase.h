// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included by GuideWalkthrough. Opt in with --ui-test playback-editing-device.
// Real playback only. Never open an input device, route to a null backend,
// or manually advance an engine that is owned by an audio callback.
using DeviceClock=std::chrono::steady_clock;
struct DeviceProbe final : AudioCallbackObserver {
    struct Block {
        double startUs=0,endUs=0;
        std::uint64_t frame=0;
        unsigned count=0;
        bool active=false;
        float peak=0;
    };
    DeviceClock::time_point origin;
    const AudioEngine &engine;
    std::vector<Block> blocks;
    std::vector<float> samples;
    std::size_t used=0,filled=0;
    double entered=0;
    bool active=false,overflow=false,mute=false;
    DeviceProbe(DeviceClock::time_point start,const AudioEngine &e,unsigned rate):
        origin(start),engine(e),blocks(40000),samples(2ULL*rate*90){}
    double now() const noexcept {
        return std::chrono::duration<double,std::micro>(DeviceClock::now()-origin).count();
    }
    void enter() noexcept override {entered=now();active=false;}
    void previewClock(const PreviewClockBlock &,std::uint64_t) noexcept override {active=true;}
    void leave(float *stereo,std::uint32_t frames) noexcept override {
        const auto n=std::size_t(frames)*2;
        if(used==blocks.size() || n+filled>samples.size()){overflow=true;return;}
        float maximum=0;
        for(std::size_t i=0;i<n;++i){
            if(!std::isfinite(stereo[i]))overflow=true;
            maximum=std::max(maximum,std::abs(stereo[i]));
        }
        std::copy_n(stereo,n,samples.data()+filled);
        if(mute)std::fill_n(stereo,n,0.f);
        filled+=n;
        blocks[used++]={entered,now(),engine.position(),frames,active,maximum};
    }
    // Only read after joining the device. Keep raw stereo for sample-by-sample
    // comparisons against a clean start, without recording any other process.
    void write(const fs::path &dir,const char *name){
        std::ofstream file(dir/(std::string(name)+".tsv"));
        file.precision(14);
        file<<"startUs\tendUs\tengineFrame\tframes\tactive\tpeak\n";
        for(std::size_t i=0;i<used;++i){
            const auto &b=blocks[i];
            file<<b.startUs<<'\t'<<b.endUs<<'\t'<<b.frame<<'\t'<<b.count<<'\t'<<b.active<<'\t'<<b.peak<<'\n';
        }
        std::ofstream raw(dir/(std::string(name)+".f32"),std::ios::binary);
        raw.write(reinterpret_cast<const char *>(samples.data()),std::streamsize(filled*sizeof(float)));
        if(overflow || !file || !raw)throw std::runtime_error("Invalid or incomplete device capture");
    }
};
// The observer must outlive AppShell and its output backend even on failure.
std::unique_ptr<DeviceProbe> deviceProbe,previewProbe;
DeviceClock::time_point deviceStart=DeviceClock::now();
std::ofstream frameTrace;
double deviceUs() const {return std::chrono::duration<double,std::micro>(DeviceClock::now()-deviceStart).count();}
void deviceFrame(const gui::Input &in){
    const auto begin=DeviceClock::now();
    const auto start=deviceUs();
    app.tick();
    const auto tick=deviceUs();
    ui.beginFrame(in,float(surface.width),float(surface.height),time=start/1e6);
    app.draw(ui);
    ui.endFrame();
    const auto draw=deviceUs();
    renderer.render(surface,ui.drawOrder(),1,ui.theme().desktop);
    const auto end=deviceUs();
    if(frameTrace)frameTrace<<id<<'\t'<<start<<'\t'<<tick-start<<'\t'<<draw-tick<<'\t'<<end-draw
        <<'\t'<<end-start<<'\t'<<app.playing_<<'\t'<<app.paused_<<'\t'<<app.engine_.position()<<'\n';
    const auto remaining=std::chrono::duration_cast<std::chrono::nanoseconds>(begin+16667us-DeviceClock::now()).count();
    if(remaining>0)SDL_DelayNS(std::uint64_t(remaining));
}

int devicePlaybackEditing(){
    if(app.headlessAudio_ || !app.device_ || app.device_->duplex())
        throw std::runtime_error("Playback device required: "+app.status_);
    const auto dir=out;
    std::ofstream events(dir/"transport.tsv");
    events.precision(14);
    events<<"action\tatUs\tframe\tplaying\tpaused\tgeneration\tcount\n";
    frameTrace.open(dir/"frames.tsv");
    frameTrace.precision(14);
    frameTrace<<"action\tstartUs\ttickUs\tdrawUs\trasterUs\ttotalUs\tplaying\tpaused\tframe\n";
    auto &doc=app.document_;
    auto &engine=app.engine_;
    const auto mark=[&](std::string action){
        id=std::move(action);
        events<<id<<'\t'<<deviceUs()<<'\t'<<engine.position()<<'\t'<<app.playing_<<'\t'<<app.paused_
              <<'\t'<<engine.playbackGeneration()<<'\t'<<doc.patterns.front().notes.size()<<std::endl;
    };
    std::ofstream stats(dir/"device.tsv");
    auto &device=*app.device_;
    const auto rate=unsigned(device.sampleRate());
    stats<<"device\t"<<device.name()<<"\nsampleRate\t"<<rate<<"\nnativeRate\t"<<device.nativeSampleRate()
         <<"\nperiod\t"<<device.period()<<"\nserviceFrames\t"<<device.playbackServiceFrames()<<std::endl;
    mark("initialize");cleanPrompt();
    mark("open-example");
    named("FILE");hover(center(label("Example songs")));idle(3);named(examples::demo);cleanPrompt();
    check(app.device_.get()==&device && !device.running() && doc.channels.size()==7 && app.preparedDocument_,
          "example did not finish preparing on the requested device");
    deviceProbe=std::make_unique<DeviceProbe>(deviceStart,engine,rate);
    device.enableTiming(true);
    device.attachObserver(deviceProbe.get());
    check(app.auditionDevice_ && !app.auditionDevice_->running(),"missing dormant preview device");
    previewProbe=std::make_unique<DeviceProbe>(deviceStart,app.auditionEngine_,rate);
    app.auditionDevice_->attachObserver(previewProbe.get());
    const auto original=doc;
    auto count=doc.patterns.front().notes.size();
    app.playbackScroll_=AppShell::PlaybackScroll::Off;
    app.setPlaybackCursor(18);
    app.showPianoRoll();
    app.rollTool_=AppShell::RollTool::Draw;
    app.rollPitchLinkMode_=app.rollSlideMode_=false;
    app.beatWidth_=100;
    app.firstBeat_=16;
    idle(4);
    const auto piano=app.rollGridRect_;
    const auto start=Vec{piano.x+225,piano.y+70};
    const auto dest=Vec{start.x+100,start.y+52};
    picture("device-roll");
    const auto playFor=[&](int ms){
        const auto end=DeviceClock::now()+std::chrono::milliseconds(ms);
        do{idle(1);}while(DeviceClock::now()<end);
        check(app.device_.get()==&device && device.running() && app.playing_ && !engine.finished(),"unexpected stop");
    };
    std::vector<std::pair<std::string,double>> takes;
    const auto play=[&](const std::string &name,int ms){
        if(app.playing_ || (app.paused_ && app.toolbarPaused_)){
            mark("stop-"+name);key(Key::Space);
        }
        check(!app.playing_,"Space did not stop");
        mark("play-"+name);
        takes.emplace_back(name,deviceUs());
        key(Key::Space);
        check(app.playing_ && device.running() && app.preparedDocument_ &&
              app.preparedDocument_->patterns==doc.patterns,"Space did not play the edited notes");
        mark("running-"+name);playFor(ms);
    };
    std::vector<std::pair<double,double>> pausedPreviews;
    const auto edit=[&](const std::string &prefix,int change){
        const auto notes=[&]()->const auto &{return doc.patterns.front().notes;};
        if(change==0){
            mark("add-"+prefix);
            const bool wasPaused=app.paused_;
            const auto t=deviceUs();
            click(start);
            if(wasPaused)pausedPreviews.emplace_back(t,deviceUs());
            check(notes().size()==count+1,"click did not add a note");
        }else if(change==1){
            mark("move-"+prefix);
            const auto before=notes().back();
            drag(start,dest);
            check(notes().size()==count+1 && before.start!=notes().back().start,"drag did not move the note");
        }else{
            mark("delete-"+prefix);
            click({dest.x+32,dest.y},1);
            check(notes().size()==count,"right click did not remove the note");
        }
    };
    play("original",1100);
    const auto generation=engine.playbackGeneration();
    std::vector<Document> variants{original};
    for(const bool paused:{false,true}){
        const std::string mode=paused?"paused":"playing";
        for(int change=0;change<3;++change){
            if(paused){
                mark("pause-"+std::to_string(change));app.toggleToolbarPlayback();mark("paused-"+std::to_string(change));idle();
                check(app.paused_,"toolbar pause failed");
            }
            edit(mode,change);
            if(!paused)variants.push_back(doc);
            play(mode+std::to_string(change),1100);
        }
        if(paused){
            mark("pause-burst");app.toggleToolbarPlayback();mark("paused-burst");idle();
        }
        for(int pass=0;pass<4;++pass)
            for(int change=0;change<3;++change)edit(mode+"-burst"+std::to_string(pass),change);
        edit(mode+"-last",0);
        play(mode+"-burst",1050);
        edit(mode+"-restore",1);edit(mode+"-restore",2);
        play(mode+"-restore",1050);
    }
    // Two Space presses on consecutive frames, with no intervening idle.
    const auto immediateSpace=[&] {
        gui::Input in;in.mouse=mouse;in.keys.push_back({Key::Space,0,false});frame(in);
    };
    for(int pass=0;pass<2;++pass){
        const auto name="rapid-"+std::to_string(pass);
        mark("stop-"+name);immediateSpace();
        check(!app.playing_ && !device.running(),"rapid stop did not release renderer");
        mark("play-"+name);takes.emplace_back(name,deviceUs());immediateSpace();
        playFor(300);
    }
    // No idle frames between releasing an edit, stopping, and restarting.
    // Validate the first second against the earlier, unhurried gesture.
    for(int change=0;change<3;++change){
        const auto name="quick-"+std::to_string(change);
        mark("edit-"+name);
        const int button=change==2?1:0;
        gui::Input in;
        in.mouse=button?Vec{dest.x+32,dest.y}:start;
        frame(in);
        in.clickCount[button]=1;in.buttons[button]=true;in.presses[button]=1;
        frame(in);in.presses[button]=0;
        if(change==1){in.mouse=dest;frame(in);}
        in.buttons[button]=false;in.releases[button]=1;frame(in);
        const auto &notes=doc.patterns.front().notes;
        check(notes.size()==count+(change!=2) && (change==2 ||
              notes.back().start==variants[change+1].patterns.front().notes.back().start),
              "rapid gesture missed the intended beat");
        mark("stop-"+name);immediateSpace();
        check(!app.playing_ && !device.running(),"rapid edit did not stop");
        mark("play-"+name);takes.emplace_back(name,deviceUs());immediateSpace();
        check(app.playing_ && app.preparedDocument_ && app.preparedDocument_->patterns==doc.patterns,
              "stale score on rapid restart");
        playFor(1100);
    }
    mark("end-edits");key(Key::Space);
    check(!device.running(),"device did not stop");
    stats<<"initialGeneration\t"<<generation<<"\nfinalGeneration\t"<<engine.playbackGeneration()<<std::endl;
    // Exercise the same edit path with no backing parts. A stale graph,
    // stuck audition voice or missing note is impossible to hide in this run.
    mark("isolate");
    auto before=doc;
    for(auto &pattern:doc.patterns)pattern.notes.clear();
    count=0;
    app.changed(std::move(before),false);
    app.setPlaybackCursor(17.5);
    idle(4);
    play("only-empty",70);
    mark("pause-isolated");app.toggleToolbarPlayback();mark("paused-isolated");idle();
    check(app.paused_,"isolated pause failed");
    edit("only",0);
    play("only-add",1050);
    edit("only",1);
    play("only-move",1100);
    edit("only",2);
    play("only-delete",1100);
    mark("stop-only");key(Key::Space);
    check(!device.running(),"isolated device did not stop");
    // Publish edits ahead of the playhead. Check the scheduled onset later
    // in the callback, separately from the short mouse-down audition.
    app.setPlaybackCursor(16);
    play("live-add",60);edit("live",0);playFor(1220);
    play("live-move",60);edit("live",1);playFor(1480);
    play("live-delete",60);edit("live",2);playFor(1630);
    mark("stop-live");key(Key::Space);

    check(app.auditionDevice_ && app.auditionDevice_->stop(),"preview device unavailable");
    app.auditionDevice_->attachObserver(nullptr);
    previewProbe->write(dir,"preview");
    check(!pausedPreviews.empty(),"missing paused auditions");
    for(const auto &[startUs,endUs]:pausedPreviews){
        check(std::ranges::any_of(previewProbe->blocks,[&](const auto &b){
            return b.startUs>=startUs && b.startUs<endUs && b.peak>1e-4f;
        }),"silent SoundFont audition during paused edit");
    }
    // A SONG loop must survive both the name and preview hit areas on each
    // rack row, including when the preview opens a roll over the playlist.
    const auto open=[&](const char *file){
        named("FILE");hover(center(label("Example songs")));idle(3);named(file);cleanPrompt();
        app.showPlaylist();idle(3);
        check(app.device_.get()==&device && !device.running() && app.preparedDocument_,
              "example changed device or was not ready");
    };
    mark("reload-example");open(examples::demo);
    check(doc.patterns==original.patterns,"reopened example differs");
    mark("pattern-open");
    auto *audition=app.auditionDevice_.get();
    check(audition && !audition->running(),"PAT device not ready");
    previewProbe=std::make_unique<DeviceProbe>(deviceStart,app.auditionEngine_,rate);
    audition->attachObserver(previewProbe.get());
    app.setPatternTransport(true);
    std::array<double,2> patternStart{};
    for(int pass=0;pass<2;++pass){
        mark("pat-start-"+std::to_string(pass));patternStart[pass]=deviceUs();
        key(Key::Space);
        waitFor([&]{return app.rollPreview_ && app.auditioning_;},"PAT did not start",5);
        idle(32);
        mark("pat-stop-"+std::to_string(pass));key(Key::Space);
        check(app.auditionDevice_.get()==audition && !app.rollPreview_ && !app.auditioning_ &&
              !audition->running(),"PAT stop failed");
    }
    check(audition->stop(),"PAT output drain failed");
    audition->attachObserver(nullptr);previewProbe->write(dir,"pattern");
    for(int pass=0;pass<2;++pass){
        check(std::ranges::any_of(previewProbe->blocks,[&](const auto &b){
            return b.startUs>=patternStart[pass] && (pass==1 || b.startUs<patternStart[1]) && b.peak>1e-4f;
        }),"silent PAT restart");
    }
    app.setPatternTransport(false);
    app.commitPlaylistLoopRange({Beat(16),Beat(20)});
    app.setPlaybackCursor(18);
    app.rackWin_.open=true;
    app.rackWin_.rect={width-330,106,320,690};
    app.rollWin_.rect={190,110,850,540};
    app.rackStepView_=false;
    ui.bringToFront("rack");idle(3);
    play("loop-rack",70);
    for(int pass=0;pass<2;++pass)for(std::size_t i=0;i<doc.channels.size();++i){
        mark(std::string(pass?"rack-preview-":"rack-name-")+std::to_string(i));
        const auto row=app.rackMidiRows_.at(i);
        click({pass?row.right()-32:row.cx(),pass?row.bottom()-15:row.y+14});
        check(app.playing_ && app.loop_ && engine.loopEnabled() && app.channelIndex_==i &&
              (!pass || app.rollWin_.open),"rack click failed or interrupted loop");
    }
    playFor(960);
    check(app.playbackBeat()>=16 && app.playbackBeat()<20,"loop escaped");
    mark("stop-loop");key(Key::Space);
    app.toggleLoop();app.setPlaybackCursor(18);
    play("mix-tempo",200);
    const auto parameter=[&](const char *action,auto change){
        auto previous=doc;
        change();
        mark(action);app.changed(std::move(previous),false);
        mark(std::string(action)+"-changed");
        check(app.playing_,"parameter change stopped transport");
        waitFor([&]{return !app.playbackCompileTicket_ && !engine.playbackUpdatePending() &&
            !app.playbackReady_ && !app.pendingSourceReplay_ && !app.timedPlayback_ &&
            app.preparedDocument_ && *app.preparedDocument_==doc;},"live parameter did not settle",5);
        mark(std::string(action)+"-settled");
        playFor(180);
    };
    parameter("mix-gain",[&]{doc.mixer.at(1).gain*=.82;});
    parameter("mix-pan",[&]{doc.mixer.at(1).pan=.24;});
    parameter("tempo-reference",[&]{doc.automation.at(0).points.at(1).value+=2;});
    parameter("tempo-bpm",[&]{doc.bpm+=4;});
    play("mix-restart",450);
    // An edit can still be compiling when the user taps Space twice.
    // The graph used by Play must include both the score and the parameter.
    const auto immediateEdit=[&](const std::string &name,auto change){
        auto previous=doc;
        change();
        mark("pending-"+name);app.changed(std::move(previous),false);
        mark("stop-"+name);immediateSpace();
        check(!app.playing_ && !device.running(),"did not stop during parameter edit");
        mark("play-"+name);takes.emplace_back(name,deviceUs());immediateSpace();
        waitFor([&]{return app.playing_ && device.running();},"pending edit restart failed",5);
        check(app.preparedDocument_ && *app.preparedDocument_==doc,"stale graph after immediate restart");
        mark("running-"+name);playFor(260);
    };
    immediateEdit("a4-now",[&]{doc.automation.at(0).points.at(1).value-=2;});
    immediateEdit("bpm-now",[&]{doc.bpm-=4;});
    // A third press cancels the requested start, even if the exact score
    // becomes ready a few ticks later. It is fine to keep the warm cache.
    {
        auto previous=doc;
        doc.bpm+=2;
        mark("cancel-edit");app.changed(std::move(previous),false);
        mark("cancel-stop");immediateSpace();
        mark("cancel-start");immediateSpace();
        check(app.stoppedSong_ && app.stoppedSong_->playWhenReady,"heavy restart was synchronous");
        mark("cancel-pending");immediateSpace();
        waitFor([&]{return !app.stoppedSong_;},"pending warmup timed out",5);
        idle(4);
        check(!app.playing_ && !device.running(),"cancelled playback started later");
        // Ask for a new tempo, then add a note before the first job can
        // publish. The result must match the original added-note take.
        previous=doc;
        doc.bpm=original.bpm;
        doc.mixer=original.mixer;
        mark("revise-tempo");app.changed(std::move(previous),false);
        mark("play-revised-note");takes.emplace_back("revised-note",deviceUs());immediateSpace();
        check(app.stoppedSong_ && app.stoppedSong_->playWhenReady,"missing staged replay");
        previous=doc;
        doc.patterns=variants[1].patterns;
        mark("revise-note");app.changed(std::move(previous),false);
        waitFor([&]{return app.playing_ && device.running();},"revised note never started",5);
        check(app.preparedDocument_ && *app.preparedDocument_==doc,"stale score after second edit");
        mark("running-revised-note");playFor(1100);
    }
    mark("stop-mix");key(Key::Space);
    mark("open-clips");open(examples::audio);
    check(doc.channels.front().kind=="sampler","missing audio example");
    app.setPlaybackCursor(0);
    play("clip-parameters",240);
    parameter("clip-pitch",[&]{doc.channels.front().sampler.fineCents+=13.5;});
    parameter("clip-rate",[&]{doc.channels.front().sampler.playbackRate=1.08;});
    parameter("clip-reverse",[&]{doc.channels.front().sampler.reverse=true;});
    play("clip-restart",420);
    immediateEdit("clip-now",[&]{doc.channels.front().sampler.reverse=false;});
    mark("stop-clips");key(Key::Space);
    check(device.stop(),"final device drain failed");
    device.attachObserver(nullptr);
    deviceProbe->write(dir,"callback");
    const auto timing=device.callbackTiming();
    const auto notices=device.deviceEvents();
    stats<<"callbacks\t"<<timing.callbacks<<"\ncallbackMaxUs\t"<<timing.maxNs/1000.
         <<"\noverBudget\t"<<timing.overBudget<<"\nstarts\t"<<notices.started<<"\nstops\t"<<notices.stopped
         <<"\nunexpectedStops\t"<<notices.unexpectedStops<<"\nrerouted\t"<<notices.rerouted<<std::endl;
    check(timing.coherent && timing.callbacks && !notices.streamDisrupted() && !notices.unexpectedStops,
          "device stopped or changed unexpectedly");
    // All PCM comes from the real backend. Never use another track's peak
    // as proof that the edited note was audible. Match scheduled frames,
    // not a wall-clock guess about how long a UI operation might take.
    std::ofstream report(dir/"playback.tsv");
    report<<"action\tfirstBufferMs\tfirstSignalMs\tpeak\twraps\taddPeak\tmovePeak\n";
    std::size_t block=0;
    std::vector<std::size_t> offsets{0};
    for(std::size_t i=0;i<deviceProbe->used;++i)
        offsets.push_back(offsets.back()+2*deviceProbe->blocks[i].count);
    std::array<std::optional<std::size_t>,3> unhurried{};
    for(std::size_t n=0;n<takes.size();++n){
        const auto &[tag,begin]=takes[n];
        const auto end=n+1<takes.size()?takes[n+1].second:deviceUs();
        std::size_t firstBlock=deviceProbe->used;
        double first=-1,sound=-1;
        float maximum=0,add=0,move=0,preceding=0;
        std::uint64_t last=0;
        unsigned wraps=0;
        const auto at=[&](double beat){return std::uint64_t(beat*60.*rate/original.bpm);};
        while(block<deviceProbe->used && deviceProbe->blocks[block].startUs<end){
            const auto &b=deviceProbe->blocks[block++];
            if(!b.active || b.startUs<begin)continue;
            if(first<0){firstBlock=block-1;first=(b.endUs-begin)/1000.;}
            if(sound<0 && b.peak>1e-5f)sound=(b.endUs-begin)/1000.;
            if(b.frame<last)++wraps;
            last=b.frame;
            maximum=std::max(maximum,b.peak);
            if(b.frame>at(18.0) && b.frame<at(18.25))preceding=std::max(preceding,b.peak);
            if(b.frame>at(18.25) && b.frame<at(18.60))add=std::max(add,b.peak);
            if(b.frame>at(19.25) && b.frame<at(19.60))move=std::max(move,b.peak);
        }
        report<<tag<<'\t'<<first<<'\t'<<sound<<'\t'<<maximum<<'\t'<<wraps<<'\t'<<add<<'\t'<<move<<std::endl;
        id="verify-"+tag;
        check(first>=0,"no output callback");
        for(unsigned change=0;change<unhurried.size();++change){
            const auto take=std::to_string(change);
            if(tag=="playing"+take || tag=="quick-"+take){
                const auto from=offsets[firstBlock];
                check(offsets[block]-from>=2*rate,"restarted take too short");
                if(tag=="playing"+take)unhurried[change]=from;
                else {
                    const auto *audio=deviceProbe->samples.data();
                    check(unhurried[change] && std::equal(audio+from,audio+from+2*rate,audio+*unhurried[change]),
                          "rapid restart differs from normal playback");
                }
            }
        }
        if(tag=="only-empty" || tag=="only-delete" || tag=="live-delete")
            check(maximum<1e-6f,"unexpected audio after deletion");
        else check(maximum>1e-4f,"silent playback");
        if(tag=="only-add" || tag=="live-add")check(add>1e-4f,"added note did not sound");
        if(tag=="only-move")check(add<1e-6f && move>1e-4f,"moved note played in wrong position");
        // During a live drag we also hear the key audition. Its release
        // must keep decaying at the old beat, with no second attack there.
        if(tag=="live-move")check(move>1e-4f && add<move*.03f && add<preceding*1.2f+1e-6f,
                                  "live move missed or retriggered the old beat");
        if(tag=="loop-rack")check(wraps>0,"no loop wrap after rack clicks");
    }
    // Export after stopping the device. No disk I/O in the callback.
    mark("export");
    for(std::size_t i=0;i<variants.size();++i){
        ExportOptions opts;opts.sampleRate=rate;opts.fromBeat=18;opts.toBeat=20.5;opts.tailSeconds=0;
        const auto path=dir/("range-"+std::to_string(i)+".wav");
        exportProject(variants[i],base,path,nullptr,opts);
        check(fs::file_size(path)>64,"empty audio range export");
    }
    ExportOptions full;full.sampleRate=rate;
    exportProject(original,base,dir/"example.wav",nullptr,full);
    exportMidi(original,dir/"example.mid");
    // The same example used to exceed the pitch sweep limit on export
    // above 88.2 kHz. Use complete songs to exercise every edit boundary.
    for(unsigned hz:{96000u,176400u,192000u}){
        full.sampleRate=hz;
        const auto high=dir/("example-"+std::to_string(hz)+".wav");
        exportProject(original,base,high,nullptr,full);
        check(fs::file_size(high)>hz*4,"empty high-rate export");
    }
    mark("done");
    return 0;
}
