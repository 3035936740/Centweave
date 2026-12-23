// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Production pointer, keyboard, file browser and history interactions.
if(test=="workflow-interactions"){
    const auto folder=std::filesystem::absolute(output/"workflow-assets"),tone=folder/"tone.wav";
    std::filesystem::create_directories(folder/"subfolder");
    {SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *f=sf_open(tone.string().c_str(),SFM_WRITE,&info);require(f,"Cannot write interaction sample");
        std::vector<float> source(48000);for(unsigned i=0;i<source.size();++i)source[i]=float(.2*std::sin(2*3.141592653589793*431*i/48000));
        const auto written=sf_writef_float(f,source.data(),48000);const auto closed=sf_close(f);require(written==48000 && !closed,"Interaction sample write failed");}
    std::ofstream(folder/"broken.wav")<<"broken";
    auto hitText=[&](std::string_view text,gui::Rect region,
                     const std::source_location where=std::source_location::current()){
        std::optional<gui::Rect> found;
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(c.offset,c.count)==text){const auto visible=c.rect.intersect(c.clip).intersect(region);if(!visible.empty())found=visible;}
        if(!found)throw std::runtime_error("Missing interaction text: "+std::string(text)+
            " at line "+std::to_string(where.line())+" ("+std::to_string(int(width))+"x"+std::to_string(int(height))+")");
        return *found;
    };
    auto point=[](gui::Rect r){return gui::Vec2{r.cx(),r.cy()};};
    auto hintPoint=[&](std::string_view hint,gui::Rect region){
        for(float y=region.y+6;y<region.bottom();y+=8)for(float x=region.x+6;x<region.right();x+=8){gui::Input in;in.mouse={x,y};frame(in);if(gui.hintText()==hint || gui.hintText().starts_with(std::string(hint)+": "))return gui::Vec2{x,y};}
        throw std::runtime_error("Missing interaction hint: "+std::string(hint));
    };
    auto gesture=[&](gui::Vec2 from,gui::Vec2 to,unsigned mods=0,int button=0){
        gui::Input in;in.mouse=from;in.mods=mods;frame(in);frame(in);in.buttons[button]=true;in.presses[button]=1;in.clickCount[button]=1;frame(in);
        in.presses[button]=in.clickCount[button]=0;
        for(unsigned n=1;n<=4;++n){in.mouse={from.x+(to.x-from.x)*n/4,from.y+(to.y-from.y)*n/4};frame(in);}
        in.buttons[button]=false;in.releases[button]=1;frame(in);frame();frame();
    };
    auto keyAt=[&](gui::Key k,gui::Vec2 at,unsigned mods=0){gui::Input in;in.mouse=at;in.mods=mods;in.keys.push_back({k,mods,false});frame(in);frame();};
    auto historyRoundTrip=[&](const Document &before,Document after){
        require(before!=after,"Interaction did not edit the document");key(gui::Key::Z,gui::ModCtrl);require(app.document_==before,"Interaction undo was not one exact transaction");
        key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==after,"Interaction redo lost data");key(gui::Key::Z,gui::ModCtrl);require(app.document_==before,"Interaction restore failed");
    };
    unsigned cases=0;
    for(const auto size:{gui::Vec2{800,500},gui::Vec2{1280,720}}){
        width=size.x;height=size.y;app.stop();app.history_=History{};app.document_=demoDocument();
        app.document_.channels.resize(1);auto other=app.document_.channels[0];other.id=newId();other.name="Voice B";other.mixer=1;app.document_.channels[0].name="Voice A";app.document_.channels.push_back(other);
        app.document_.patterns.resize(1);auto &phrase=app.document_.patterns[0];phrase.name="Interaction phrase";phrase.notes.clear();phrase.midiControls.clear();
        phrase.notes.push_back({newId(),Beat(1),Beat(2),Pitch{PitchBinding::AbsoluteHz,431,{}},.7,app.document_.channels[0].id});
        app.document_.clips.resize(1);auto &part=app.document_.clips[0];part.patternId=phrase.id;part.channelId=app.document_.channels[0].id;part.start=Beat(1);part.length=Beat(4);part.row=0;part.repeat=false;
        app.document_.pitchSnap=false;app.document_.timeSnap=true;app.channelIndex_=app.patternIndex_=0;app.loop_=false;app.browserVisible_=true;app.browserWidth_=220;app.autoPreview_=false;app.browserDirectory_=folder;app.browserSearch_.clear();app.selectedAsset_.clear();app.refreshBrowser();
        const auto original=app.document_;const auto all=gui::Rect{0,0,width,height};
        auto show=[&](std::string_view name){
            app.stop();app.rollWin_.open=name=="roll";app.rackWin_.open=name=="rack";app.playlistWin_.open=name=="playlist";app.mixerWin_.open=name=="mixer";frame();frame();
            const gui::Rect r{app.workspace_.x+4,app.workspace_.y+4,app.workspace_.w-8,app.workspace_.h-8};
            if(name=="roll")app.rollWin_.rect=r;if(name=="rack")app.rackWin_.rect=r;if(name=="playlist")app.playlistWin_.rect=r;if(name=="mixer")app.mixerWin_.rect=r;
            gui.bringToFront(name);frame();frame();
        };
        show("rack");
        const auto focusGain=hintPoint(localized("Channel gain",language),{app.rackWin_.rect.x,app.trackDropRects_[1].y-4,app.rackWin_.rect.w,64});
        gesture(focusGain,{focusGain.x,focusGain.y-24});const auto beforeFiltering=app.document_;require(beforeFiltering!=original,"Browser focus fixture has no real undo entry");
        // A directory/filter transition must not leave actions targeting a hidden old file.
        click(point(hitText("tone.wav",all)));require(app.selectedAsset_==tone,"Browser selection failed");
        click(point(hitText("subfolder",all)),2);require(app.browserDirectory_==folder/"subfolder" && app.selectedAsset_.empty(),"Folder navigation kept a stale selected asset");
        const auto localTitle=hitText(localized("Local files",language),all);
        click(hintPoint(localized("Up",language),{0,localTitle.bottom(),app.browserWidth_,32}));frame();
        click(point(hitText("tone.wav",all)));click(point(hitText(localized("Search files and folders",language),all)),2);
        gui::Input query;query.text="no-match";frame(query);require(gui.keyboardCaptured() && app.selectedAsset_.empty(),"Browser filtering kept a hidden selected asset");
        key(gui::Key::Space);key(gui::Key::Z,gui::ModCtrl);require(!app.playing_ && app.document_==beforeFiltering,"Browser text editing leaked transport/undo shortcuts");key(gui::Key::Escape);frame();frame();
        key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Undo did not recover after Browser text focus");key(gui::Key::Y,gui::ModCtrl);require(app.document_==beforeFiltering,"Redo did not recover after Browser text focus");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Browser focus fixture restore failed");
        click(point(hitText(pathToUtf8(folder),all)),2);key(gui::Key::A,gui::ModCtrl);gui::Input badPath;badPath.text=pathToUtf8(folder/"not-present");frame(badPath);key(gui::Key::Enter);
        require(app.browserEntries_.empty() && app.selectedAsset_.empty() && app.document_==original,"Failed folder navigation exposed stale entries or changed music");
        require(app.status_.find(pathToUtf8(folder/"not-present"))!=std::string::npos,"Folder failure omitted the requested path");
        shot(("workflow-browser-error-"+std::to_string(cases)).c_str());
        click(point(hitText(pathToUtf8(folder/"not-present"),all)),2);key(gui::Key::A,gui::ModCtrl);gui::Input goodPath;goodPath.text=pathToUtf8(folder);frame(goodPath);key(gui::Key::Enter);frame();frame();
        // Exercise every production asset-drop entry point, including adding a channel.
        Document lastDrop;
        for(unsigned target=0;target<6;++target){
            show(target==3?"playlist":target==1 || target==2?"roll":"rack");app.channelIndex_=target==0 || target==3 || target==5?1:0;app.firstBeat_=0;app.lowMidi_=63;app.highMidi_=75;app.beatWidth_=72;
            if(target==5){app.openChannelSettings();frame();gui.bringToFront(app.channelSettingsKey());}
            frame();frame();
            gui::Vec2 destination;
            if(target==0)destination=point(app.trackDropRects_.at(1));
            else if(target==3)destination=point(app.playlistTrackDropRects_.at(0));
            else if(target==1)destination={app.rollGridRect_.x+50,app.rollGridRect_.y+20};
            else if(target==2)destination=hintPoint(localized("Instrument track",language),{app.rollWin_.rect.x,app.rollWin_.rect.y+22,app.rollWin_.rect.w,70});
            else if(target==4)destination=point(hitText(localized("Add instrument  |  drop audio, SF2 or MIDI",language),app.rackWin_.rect));
            else {
                require(!app.channelSettingsState().drop.empty(),"Channel settings drop target is clipped");
                destination=point(app.channelSettingsState().drop);
            }
            const auto before=app.document_;gesture(point(hitText("tone.wav",all)),destination);
            const auto affected=target==4?before.channels.size():target==0 || target==5?1u:0u;
            const auto expectedScore=[&]{
                const auto &after=app.document_;
                if(target!=4)return after.patterns==before.patterns && after.clips==before.clips;
                if(after.patterns.size()!=before.patterns.size()+1 || after.clips.size()!=before.clips.size()+1 ||
                   !std::equal(before.patterns.begin(),before.patterns.end(),after.patterns.begin()) ||
                   !std::equal(before.clips.begin(),before.clips.end(),after.clips.begin()))return false;
                const auto &clip=after.clips.back();
                return clip.audioSource && clip.channelId==after.channels.back().id && clip.start==Beat{} &&
                    clip.patternId==after.patterns.back().id && after.patterns.back().arrangementOnly;
            };
            require(app.document_.channels[affected].kind=="sampler" && app.document_.channels[affected].asset==pathToUtf8(tone),("Actual file drop missed its channel/roll target "+std::to_string(target)).c_str());
            require(expectedScore() && app.document_.channels.size()==before.channels.size()+(target==4),"Asset drop changed the wrong track or arrangement content");
            historyRoundTrip(before,app.document_);
            if(target==4){
                show("rack");
                destination=point(hitText(localized("Add instrument  |  drop audio, SF2 or MIDI",language),app.rackWin_.rect));
            }
            // The SF2 and sampler forms have different heights, so auto-sizing
            // can move the floating window after an undo/redo.
            if (target==5) destination=point(app.channelSettingsState().drop);
            gui::Input nativeDrop;
            nativeDrop.drops.push_back({pathToUtf8(tone), destination});
            frame(nativeDrop);frame();
            require(app.document_.channels.size()==before.channels.size()+(target==4) &&
                    app.document_.channels.at(affected).asset==pathToUtf8(tone) &&
                    expectedScore(),
                    ("OS drop dispatch diverged from Browser drag at target "+std::to_string(target)).c_str());
            lastDrop=app.document_;
            historyRoundTrip(before,lastDrop);
            if (target==5) {
                require(lastDrop.channels[0]==before.channels[0] &&
                        lastDrop.channels[1].id==before.channels[1].id &&
                        lastDrop.channels[1].mixer==before.channels[1].mixer,
                        "Settings drop modified the other instrument, track identity or mixer routing");
                destination=point(app.channelSettingsState().drop);
                gui::Input batch;
                batch.drops={{pathToUtf8(tone),destination,1},{pathToUtf8(tone),destination,1}};
                frame(batch);frame();
                require(app.document_==before && app.status_==app.L("Drop one instrument file at a time."),
                        "Settings source slot partly accepted a multi-file drop");
                const auto panel=app.dialogRects_.at(app.channelSettingsKey());
                gui::Input outside;
                outside.drops.push_back({pathToUtf8(tone),{panel.x+24,panel.y+12}});
                frame(outside);frame();
                require(app.document_==before,"Drop on settings title leaked into a workspace edit");
                const auto otherProject=folder/"other.cwv", scale=folder/"other.scl";
                saveProject(demoDocument(),otherProject);
                std::ofstream(scale)<<"Other scale\n2\n700.0\n2/1\n";
                std::filesystem::create_directories(folder/"folder.wav");
                for(const auto &file:{otherProject,scale,folder/"subfolder",folder/"folder.wav"}){
                    for(const auto at:{point(app.channelSettingsState().drop),gui::Vec2{panel.x+24,panel.y+12}}){
                        gui::Input unsupported;
                        unsupported.drops.push_back({pathToUtf8(file),at});
                        frame(unsupported);frame();
                        require(app.document_==before && app.browserDirectory_==folder &&
                                !app.pendingProjectPopup_ && app.pendingProjectPath_.empty(),
                                "Settings drop opened a project, imported tuning or changed the Browser folder");
                    }
                }
                app.closeChannelSettings();
                frame();
            }
        }
        // Piano roll: move without quantizing frequency, resize, clipboard and focused delete.
        show("roll");app.channelIndex_=0;app.firstBeat_=0;app.lowMidi_=63;app.highMidi_=75;app.beatWidth_=72;frame();frame();
        // A file removed after enumeration must fail atomically, preserving redo.
        const auto backup=folder/"tone-backup.bin";std::filesystem::copy_file(tone,backup,std::filesystem::copy_options::overwrite_existing);std::filesystem::remove(tone);
        gesture(point(hitText("tone.wav",all)),{app.rollDropRect_.x+130,app.rollDropRect_.y+65});
        require(app.document_==original && app.status_==app.L("Select an existing audio or SF2 file"),"Missing dropped file changed project or omitted feedback");
        std::filesystem::copy_file(backup,tone,std::filesystem::copy_options::overwrite_existing);
        key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==lastDrop,"Failed drop erased the last valid redo");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Failed drop changed the undo boundary");
        const auto pitch=describePitch(431,app.document_.referenceHz,app.flatNames_).name;
        auto n=hitText(pitch,app.rollDropRect_);auto from=point(n);gesture(from,{from.x+app.beatWidth_,from.y});
        require(app.document_.patterns[0].notes[0].start==Beat(2) && app.document_.patterns[0].notes[0].pitch==original.patterns[0].notes[0].pitch,"Note drag lost timing or continuous pitch");historyRoundTrip(original,app.document_);
        n=hitText(pitch,app.rollDropRect_);from={n.x-3+2*app.beatWidth_-3,n.cy()};gesture(from,{from.x+app.beatWidth_,from.y});
        require(app.document_.patterns[0].notes[0].duration==Beat(3),"Note edge drag did not resize");historyRoundTrip(original,app.document_);
        from=point(hitText(pitch,app.rollDropRect_));click(from);keyAt(gui::Key::A,from,gui::ModCtrl);keyAt(gui::Key::C,from,gui::ModCtrl);keyAt(gui::Key::X,from,gui::ModCtrl);require(app.document_.patterns[0].notes.empty(),"Roll cut missed its selection");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Cut undo lost the note");
        keyAt(gui::Key::V,{app.rollDropRect_.x+70+4*app.beatWidth_,from.y},gui::ModCtrl);require(app.document_.patterns[0].notes.size()==2 && app.document_.patterns[0].notes.back().pitch==original.patterns[0].notes[0].pitch,"Roll paste quantized or lost the note");historyRoundTrip(original,app.document_);
        from=point(hitText(pitch,app.rollDropRect_));click(from);keyAt(gui::Key::Delete,from);require(app.document_.patterns[0].notes.empty(),"Roll delete missed selected note");historyRoundTrip(original,app.document_);
        from=point(hitText(pitch,app.rollDropRect_));click(from);
        for(const auto deleteKey:{gui::Key::Delete,gui::Key::Backspace}){
            keyAt(deleteKey,{80,app.workspace_.y+100});
            require(app.document_==original,"Browser pointer routed a delete key to the roll");
        }
        app.mixerWin_.open=true;app.mixerWin_.rect=app.rollWin_.rect;gui.bringToFront("mixer");frame();frame();
        keyAt(gui::Key::Delete,{app.mixerWin_.rect.x+140,app.mixerWin_.rect.y+140});require(app.document_==original,"Foreground Mixer routed Delete to the covered roll");
        app.mixerWin_.open=false;gui.bringToFront("roll");frame();frame();
        gui::Input held;held.mouse={app.rollDropRect_.x+20,app.rollDropRect_.y+80};frame(held);held.buttons[0]=true;held.presses[0]=1;frame(held);require(app.keyboardId_!=0,"Keyboard audition did not start");
        held.buttons[0]=false;held.presses[0]=0;held.releases[0]=1;frame(held);frame();require(!app.keyboardId_ && app.status_=="Keyboard key released.","Key release retained active audition feedback");
        shot(("workflow-roll-"+std::to_string(cases)).c_str());
        if(!cases){
            app.stop();app.lowMidi_=57;app.highMidi_=69;
            auto &notes=app.document_.patterns[0].notes;
            auto second=notes.front();second.id=newId();second.start=Beat(4);
            const double baseHz=standardHz(61);
            const double low=baseHz*std::exp2(-20.34/1200),high=baseHz*std::exp2(25.81/1200);
            notes.front().pitch.value=low;notes.push_back(second);notes.back().pitch.value=high;
            app.document_.channels[0].asset="resources/soundfonts/UprightPianoKW-small.sf2";
            require(std::filesystem::is_regular_file(base/app.document_.channels[0].asset),"Missing default piano audition fixture");
            auto measure=[&](double hz){
                app.stop();frame();frame();
                gui::Input press;press.mouse=point(hitText(describePitch(hz,app.document_.referenceHz,app.flatNames_).name,app.rollDropRect_));
                frame(press);press.buttons[0]=true;press.presses[0]=1;frame(press);
                require(app.keyboardId_ && app.keyboardHz_==hz,"Roll audition rounded a stored pitch");
                press.presses[0]=0;
                const auto readyBy=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(!app.keyboardSf2PendingChannel_.empty() && std::chrono::steady_clock::now()<readyBy){
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    frame(press);
                }
                require(app.keyboardId_ && app.auditioning_,"SoundFont did not start the queued roll audition");
                std::vector<float> samples(24000*2);
                app.auditionEngine_.process(samples.data(),24000);
                int best=0;double bestScore=-2;
                for(int lag=155;lag<=195;++lag){
                    double xy=0,xx=0,yy=0;
                    for(int i=4000;i<20000;++i){
                        const double x=samples[2*i],y=samples[2*(i+lag)];
                        xy+=x*y;xx+=x*x;yy+=y*y;
                    }
                    const double score=xx>0 && yy>0?xy/std::sqrt(xx*yy):-2;
                    if(score>bestScore){bestScore=score;best=lag;}
                }
                require(best && bestScore>.8,"Default piano audition has no measurable pitch");
                press.buttons[0]=false;press.presses[0]=0;press.releases[0]=1;frame(press);frame();
                return 48000./best;
            };
            const double lowPlayed=measure(low),highPlayed=measure(high);
            require(std::abs(1200*std::log2(highPlayed/lowPlayed)-46.15)<12,
                    "Default piano did not sound both same-key microtones");
            std::cout<<"Default piano roll audition: "<<lowPlayed<<" Hz, "<<highPlayed<<" Hz\n";
            app.stop();app.document_=original;app.history_=History{};app.selected_.clear();app.noteSelection_.clear();
            app.lowMidi_=63;app.highMidi_=75;frame();frame();
        }
        // Playlist: selecting/seeking is non-destructive; moving/resizing/deleting each undo once.
        app.browserVisible_=false;show("playlist");app.trackOffset_=0;app.playlistFirstBeat_=0;app.playlistBeatWidth_=40;frame();frame();
        from=point(hitText("Interaction phrase",app.playlistDropRect_));click(from);require(app.clipSelection_==original.clips[0].id && app.document_==original,"Clip selection changed music");
        gesture(from,{from.x+app.playlistBeatWidth_,from.y});require(app.document_.clips[0].start==Beat(2),"Clip drag failed");historyRoundTrip(original,app.document_);
        from={app.playlistDropRect_.x+5*app.playlistBeatWidth_-3,from.y};gesture(from,{from.x+app.playlistBeatWidth_,from.y});require(app.document_.clips[0].length==Beat(5),"Clip edge resize failed");historyRoundTrip(original,app.document_);
        from=point(hitText("Interaction phrase",app.playlistDropRect_));gesture(from,from,0,1);require(app.document_.clips.empty(),"Clip right delete failed");historyRoundTrip(original,app.document_);
        click({app.playlistDropRect_.x+6*app.playlistBeatWidth_, app.playlistDropRect_.y+app.playlistRowHeight_*1.5f});
        require(app.document_.patterns==original.patterns && app.document_.clips.size()==2 &&
                app.document_.clips.back().patternId==original.patterns.front().id && app.document_.clips.back().row==1 &&
                !app.document_.clips.back().channelScoped && app.document_.clips.back().channelId.empty(),
                "Playlist placement changed the Pattern or missed the arrangement row");
        auto shared=app.document_;
        // Playlist rows hold the complete pattern by default. Exercise the
        // channel-scoped playback contract with two explicit bindings.
        for(std::size_t channel=0;channel<2;++channel){
            shared.clips[channel].channelScoped=true;
            shared.clips[channel].channelId=shared.channels[channel].id;
        }
        auto noteB=shared.patterns.front().notes.front();noteB.id=newId();noteB.channelId=shared.channels[1].id;
        shared.patterns.front().notes.push_back(noteB);
        shared.patterns.front().midiControls={{newId(),Beat{},shared.channels[0].id,0,7,70,false},
                                             {newId(),Beat{},shared.channels[1].id,0,7,80,false}};
        const auto plan=compilePlayback(shared,48000);
        for(std::size_t channel=0;channel<2;++channel) {
            require(std::ranges::count_if(plan.events,[&](const auto &event){return event.on && event.channel==channel;})==1,
                    "A shared Pattern played the other track's note");
            require(std::ranges::count_if(plan.midiEvents,[&](const auto &event){return event.kind==0 && event.channel==channel && event.controller==7;})==1 &&
                    std::ranges::any_of(plan.midiEvents,[&](const auto &event){return event.kind==0 && event.channel==channel && event.controller==7 && event.value==70+10*channel;}),
                    "A shared Pattern replayed the other track's MIDI controller");
        }
        historyRoundTrip(original,app.document_);
        app.importAudioClip(tone,8,0);
        require(app.document_.patterns.size()==2 && app.document_.patterns.front()==original.patterns.front() &&
                app.document_.patterns.back().arrangementOnly && app.document_.clips.back().audioSource,
                "Audio import did not keep its source out of the reusable Pattern list");
        const auto sources=output/("workflow-pattern-sources-"+std::to_string(cases)+".cwv");
        saveProject(app.document_,sources);require(loadProject(sources)==app.document_,"Audio source metadata did not roundtrip");
        historyRoundTrip(original,app.document_);
        shot(("workflow-playlist-"+std::to_string(cases)).c_str());
        if(!cases){
            app.history_=History{};app.document_.bpm=120;app.document_.tempo.clear();
            auto &source=app.document_.channels[0];source.kind="sampler";source.asset=pathToUtf8(tone);
            app.document_.patterns[0].midiControls={{newId(),Beat{},source.id,0,7,70,false}};
            app.engine_.prepare(app.document_,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(app.document_);
            app.playing_=app.enginePreviewing_=true;
            std::array<float,512> pcm{};app.engine_.process(pcm.data(),256);
            auto generation=app.engine_.playbackGeneration();
            auto settle=[&]{
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(app.playing_ && (!app.preparedDocument_ || *app.preparedDocument_!=app.document_ || app.engine_.playbackUpdatePending())){
                    app.engine_.process(pcm.data(),256);app.engine_.mainThreadTick();frame();
                    require(std::chrono::steady_clock::now()<deadline,"Playlist edit did not adopt");
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                require(app.playing_ && app.engine_.playbackGeneration()==generation &&
                    !app.engine_.takePlanRejection(),"Playlist edit interrupted playback");
            };
            frame();from=point(hitText("Interaction phrase",app.playlistDropRect_));
            gesture(from,{from.x+app.playlistBeatWidth_,from.y});settle();
            require(app.document_.clips[0].start==Beat(2),"Live CC clip drag failed");
            from=point(hitText("Interaction phrase",app.playlistDropRect_));
            gesture(from,from,0,1);settle();
            require(app.document_.clips.empty(),"Live CC clip delete failed");
            app.stop();
            // The following half-beat gestures require an eighth-note grid.
            app.snapDivision_=8;
            auto loopBaseline=original;
            loopBaseline.bpm=120;loopBaseline.tempo.clear();loopBaseline.loopRange=true;loopBaseline.loopEnd=Beat(2);
            loopBaseline.channels[0].kind="sampler";loopBaseline.channels[0].asset=pathToUtf8(tone);
            loopBaseline.patterns[0].midiControls={{newId(),Beat{},loopBaseline.channels[0].id,0,7,70,false}};
            app.document_=loopBaseline;app.loop_=true;app.engine_.setLoop(true);app.engine_.prepare(app.document_,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(loopBaseline);app.playing_=app.enginePreviewing_=true;
            app.engine_.process(pcm.data(),256);generation=app.engine_.playbackGeneration();
            frame();from=point(hitText("Interaction phrase",app.playlistDropRect_));
            gesture(from,{from.x-app.playlistBeatWidth_/2,from.y});
            require(app.playlistLoopPreview_ && *app.preparedDocument_==loopBaseline,"Playlist loop changed before the boundary");
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!app.engine_.playbackUpdatePending()){
                frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));
                require(app.playlistLoopPreview_ && std::chrono::steady_clock::now()<deadline,"Playlist loop did not queue");
            }
            require(app.engine_.position()==256 && *app.preparedDocument_==loopBaseline,"Loop compiler advanced the audio cursor or baseline");
            const auto moved=app.document_;
            keyAt(gui::Key::Z,from,gui::ModCtrl);
            require(app.document_==loopBaseline,"Playlist undo did not restore the document");
            settle();
            require(!app.playlistLoopPreview_ && app.engine_.position()<48000 &&
                *app.preparedDocument_==loopBaseline,"Playlist undo did not cancel the candidate before the wrap");
            keyAt(gui::Key::Z,from,gui::ModCtrl|gui::ModShift);
            require(app.document_==moved && app.playlistLoopPreview_,"Playlist redo did not queue the restored edit");
            // Live edits can be claimed in the next audio block. Exercise the
            // actual wrap as well, even when the edit settled before it.
            const auto throughWrap=[&]{
                settle();
                for(int n=0;n<189 && app.engine_.capturePosition()<=48000;++n)
                    app.engine_.process(pcm.data(),256);
                app.engine_.mainThreadTick();frame();
                require(app.engine_.playbackGeneration()==generation && !app.engine_.takePlanRejection() &&
                    app.playing_ && app.preparedDocument_ && *app.preparedDocument_==app.document_ &&
                    !app.engine_.playbackUpdatePending(),"Playlist edit was lost at the loop boundary");
            };
            throughWrap();
            require(app.document_.clips[0].start==Beat(1,2) && app.engine_.capturePosition()>48000 &&
                !app.playlistLoopPreview_,"Playlist loop edit did not adopt after wrapping");
            app.stop();
            app.document_=loopBaseline;app.engine_.setLoop(true);app.engine_.prepare(loopBaseline,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(loopBaseline);app.playing_=app.enginePreviewing_=true;
            app.engine_.process(pcm.data(),256);generation=app.engine_.playbackGeneration();
            frame();from=point(hitText("Interaction phrase",app.playlistDropRect_));
            gesture(from,{from.x+app.playlistBeatWidth_/2,from.y});
            const auto queueDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(!app.engine_.playbackUpdatePending()){
                frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));
                require(app.playlistLoopPreview_ && std::chrono::steady_clock::now()<queueDeadline,"Loop-off fixture did not queue");
            }
            app.loop_=false;app.engine_.setLoop(false);settle();
            require(app.document_.clips[0].start==Beat(3,2) && app.engine_.position()<24000 &&
                !app.playlistLoopPreview_,"Closing the loop did not apply the clip edit during linear playback");
            app.stop();
            loopBaseline.channels[1].kind="sampler";loopBaseline.channels[1].asset=pathToUtf8(tone);
            auto shared=loopBaseline.clips[0];shared.id=newId();shared.start=Beat(100);
            loopBaseline.clips.push_back(shared);
            app.document_=loopBaseline;app.loop_=true;app.engine_.setLoop(true);app.engine_.prepare(loopBaseline,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(loopBaseline);app.playing_=app.enginePreviewing_=true;
            app.engine_.process(pcm.data(),256);generation=app.engine_.playbackGeneration();
            frame();from=point(hitText("Interaction phrase",app.playlistDropRect_));
            gesture(from,{from.x,from.y+app.playlistRowHeight_});
            require(app.document_.clips[0].row==1 && app.document_.clips[0].patternId==shared.patternId &&
                app.document_.patterns==loopBaseline.patterns,"Moving an arrangement row changed the shared pattern");
            settle();
            // Row moves leave the instrument alone. Stage an explicit private
            // reroute to check independent CC playback at the next boundary.
            const auto beforeRoute=app.document_;
            auto routed=app.document_.patterns[0];
            renewPatternIds(routed);
            retargetPattern(routed,loopBaseline.channels[1].id);
            app.document_.clips[0].patternId=routed.id;
            app.document_.clips[0].channelId=loopBaseline.channels[1].id;
            app.document_.patterns.push_back(std::move(routed));
            app.changed(beforeRoute);
            require(app.playlistLoopPreview_ && *app.preparedDocument_==beforeRoute,
                "Private pattern reroute was not staged at the boundary");
            throughWrap();
            const auto &movedPattern=app.document_.patterns.back();
            require(movedPattern.midiControls[0].channelId==loopBaseline.channels[1].id &&
                app.document_.patterns[0]==loopBaseline.patterns[0] && app.engine_.capturePosition()>48000,
                "Playlist private pattern did not adopt its independent CC route at wrap");
            app.stop();
            auto sf2Loop=loopBaseline;
            sf2Loop.clips.resize(1);
            sf2Loop.clips[0].start=Beat{};
            sf2Loop.clips[0].loopLength=Beat(1);
            sf2Loop.patterns[0].notes[0].start=Beat(1,4);
            sf2Loop.patterns[0].notes[0].duration=Beat(1,2);
            sf2Loop.channels[0].kind="sf2";
            sf2Loop.channels[0].asset="resources/soundfonts/UprightPianoKW-small.sf2";
            app.document_=sf2Loop;app.history_=History{};app.engine_.setLoop(true);
            app.engine_.prepare(sf2Loop,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(sf2Loop);
            app.playing_=app.enginePreviewing_=true;
            app.engine_.process(pcm.data(),256);generation=app.engine_.playbackGeneration();
            frame();from=point(hitText("Interaction phrase",app.playlistDropRect_));click(from);
            click(hintPoint(localized("Part properties",language),app.playlistWin_.rect));
            require(app.partPropertiesOpen_,"SF2 part properties did not open");
            click(point(hitText(localized("Repeat part",language),all)));
            require(app.document_.clips[0].repeat && app.playlistLoopPreview_ &&
                *app.preparedDocument_==sf2Loop,"SF2 repeat checkbox did not stage a boundary edit");
            app.partPropertiesOpen_=false;frame();frame();
            const auto repeated=app.document_;
            throughWrap();
            require(app.engine_.capturePosition()>48000 && *app.preparedDocument_==repeated,
                "SF2 repeat checkbox did not adopt at a wrap");
            keyAt(gui::Key::Z,from,gui::ModCtrl);settle();
            require(app.document_==sf2Loop && *app.preparedDocument_==sf2Loop,"SF2 repeat undo did not restore playback");
            keyAt(gui::Key::Z,from,gui::ModCtrl|gui::ModShift);settle();
            require(app.document_==repeated && *app.preparedDocument_==repeated,"SF2 repeat redo did not restore playback");
            app.resetTimeGrid();app.stop();app.loop_=false;app.engine_.setLoop(false);app.document_=original;app.history_=History{};
        }
        // Cubes rack selection/controls/context deletion retain all note data.
        app.browserVisible_=true;show("rack");click(point(app.trackDropRects_.at(1)));require(app.channelIndex_==1 && app.document_==original,"Track selection changed music");
        const auto gain=hintPoint(localized("Channel gain",language),{app.rackWin_.rect.x,app.trackDropRects_[1].y-4,app.rackWin_.rect.w,64});gesture(gain,{gain.x,gain.y-24});require(app.document_.channels[1].gain!=original.channels[1].gain && app.document_.patterns==original.patterns,"Rack gain drag changed notes or did nothing");historyRoundTrip(original,app.document_);
        gesture(point(app.trackDropRects_.at(1)),point(app.trackDropRects_.at(1)),0,1);click(point(hitText(localized("Delete instrument track",language),all)));require(app.document_.channels.size()==1 && app.document_.patterns==original.patterns,"Track menu deletion changed unrelated notes");historyRoundTrip(original,app.document_);
        shot(("workflow-rack-"+std::to_string(cases)).c_str());
        // Pattern management now lives in the arrangement picker.
        show("playlist");
        const auto picker=app.playlistWin_.rect.takeLeft(136);
        auto openPatternOptions=[&]{
            const auto row=point(hitText(app.document_.patterns.back().name,picker));
            gesture(row,row,0,1);
        };
        click(hintPoint(localized("New pattern...",language),picker.takeBottom(44)));
        click(point(hitText(localized("Create",language),all)));
        require(app.document_.patterns.size()==2 && !app.document_.patterns.back().arrangementOnly,"New pattern did not create a reusable Pattern");
        const auto created=app.document_;
        require(created.clips==original.clips,"Creating a pattern inserted an arrangement clip");
        historyRoundTrip(original,created);key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
        app.patternIndex_=1;frame();
        openPatternOptions();click(point(hitText(localized("Rename pattern...",language),all)));
        key(gui::Key::A,gui::ModCtrl);gui::Input rename;rename.text="Second phrase";frame(rename);
        click(point(hitText(localized("Rename",language),all)));
        require(app.document_.patterns.back().name=="Second phrase" && app.document_.patterns.back().id==created.patterns.back().id,
                "Rename lost Pattern identity or ignored the new name");
        const auto renamed=app.document_;
        historyRoundTrip(created,renamed);key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
        openPatternOptions();click(point(hitText(localized("Delete selected pattern...",language),all)));
        click(point(hitText(localized("Delete pattern",language),all)));
        require(app.document_==original,"Deleting the selected Pattern changed unrelated music");
        historyRoundTrip(renamed,original);key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
        shot(("workflow-patterns-"+std::to_string(cases)).c_str());
        // Mixer strip selection, pan gesture and dB typing share global undo.
        show("mixer");app.mixerDetails_=false;app.mixerScroll_=0;app.dialogScroll_["mixer-strips"]=0;frame();frame();
        char insert[48];std::snprintf(insert,sizeof(insert),localized("Insert %d",language),1);click(point(hitText(insert,app.mixerWin_.rect)));require(app.mixerSelection_==1,"Mixer strip selection failed");
        const auto pan=hintPoint(localized("Pan",language),{app.mixerWin_.rect.x,app.mixerWin_.rect.y+45,95,65});gesture(pan,{pan.x,pan.y-24});require(app.document_.mixer[0].pan!=original.mixer[0].pan,"Mixer pan drag did nothing");historyRoundTrip(original,app.document_);
        char db[32];std::snprintf(db,sizeof(db),"%.1f",20*std::log10(original.masterGain));click(point(hitText(db,{app.mixerWin_.rect.x,app.mixerWin_.rect.y,95,app.mixerWin_.rect.h})),2);
        key(gui::Key::Space);key(gui::Key::Y,gui::ModCtrl);require(!app.playing_ && app.document_==original,"Mixer numeric focus leaked transport/redo");gui::Input level;level.text="-9";frame(level);key(gui::Key::Enter);require(std::abs(app.document_.masterGain-std::pow(10.,-9./20))<1e-6,"Mixer numeric gain failed");historyRoundTrip(original,app.document_);
        // Sample preview audio and completion/error feedback do not edit the project.
        click(point(hitText("tone.wav",all)));click(point(hitText(localized("Preview",language),all)));require(app.assetPreview_ && app.document_==original,"Browser preview altered the project or did not start");
        std::array<float,1024> audio{};app.assetPreview_->engine.process(audio.data(),512);require(std::any_of(audio.begin(),audio.end(),[](float x){return std::abs(x)>1e-5f;}),"Browser preview produced silence");
        for(unsigned i=0;i<1500 && !app.assetPreview_->engine.finished();++i)app.assetPreview_->engine.process(audio.data(),512);frame();frame();require(!app.assetPreview_ && app.status_=="Preview finished. Project notes unchanged.","Preview completion retained active feedback");
        click(point(hitText(localized("Preview",language),all)));click(hintPoint(localized("Stop",language),{0,24,width,104}));require(!app.assetPreview_ && app.status_=="Stopped. Space plays from the selected position.","Stop retained active Browser preview feedback");
        click(point(hitText(localized("Preview",language),all)));click(point(hitText("broken.wav",all)));click(point(hitText(localized("Preview",language),all)));
        require(!app.assetPreview_ && app.document_==original && app.status_=="Cannot open sample source audio",
                ("Bad preview retained active state or reported the wrong error: "+app.status_).c_str());
        hitText(localized("Cannot open sample source audio",language),all);
        app.saveTo(output/("workflow-"+std::to_string(cases)+".cwv"));require(loadProject(output/("workflow-"+std::to_string(cases)+".cwv"))==original,"Workflow project roundtrip changed data");shot(("workflow-final-"+std::to_string(cases)).c_str());++cases;
    }
    // A file preview must agree with the imported clip through the last quarter,
    // even when a different transport owns the roll audition engine.
    app.stop();
    app.document_=Document{};
    assignAsset(app.document_,tone,0);
    app.document_.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{},.5,"piano"}};
    app.patternIndex_=app.channelIndex_=0;
    app.seekBeat_=0;app.patternPlaybackCursor_.reset();app.loop_=false;
    const auto previewBaseline=app.document_;
    app.playCurrentPattern();
    require(app.auditioning_ && app.rollPreview_ && app.auditionGraph_,"PAT did not start");
    const auto generation=app.auditionEngine_.playbackGeneration();
    std::array<float,1024> pat{};
    app.auditionEngine_.process(pat.data(),512);
    const auto cursor=app.auditionEngine_.position();
    app.previewAsset(tone);
    require(app.assetPreview_ && app.auditioning_ && app.rollPreview_ && app.auditionGraph_ &&
            app.auditionEngine_.playbackGeneration()==generation && app.auditionEngine_.position()==cursor,
            "File preview replaced the PAT transport");
    std::vector<float> previewPcm(48000*2);
    app.assetPreview_->engine.process(previewPcm.data(),48000);
    require(std::ranges::any_of(std::span(previewPcm).last(12000),[](float x){return std::abs(x)>.01f;}),
            "Browser truncated the sample after one beat");
    app.previewAsset(folder/"broken.wav");
    require(!app.assetPreview_ && app.auditioning_ && app.rollPreview_ && app.document_==previewBaseline,
            "Bad file interrupted PAT or edited the project");
    app.auditionEngine_.process(pat.data(),512);
    require(app.auditionEngine_.position()>cursor,"PAT froze during browser preview");
    app.stop();
    app.document_.patterns[0].notes.clear();
    app.document_.clips.clear();
    app.previewAsset(tone);
    require(bool(app.assetPreview_),"File preview could not recover");
    app.importAudioClip(tone,0,0);
    require(!app.assetPreview_ && app.document_.clips.size()==1 && app.document_.clips.back().audioSource,
            "Import left the file playing twice");
    app.play();
    require(app.playing_,"Imported audio did not start");
    std::vector<float> importedPcm(previewPcm.size());
    app.engine_.process(importedPcm.data(),48000);
    require(std::ranges::equal(previewPcm,importedPcm,[](float a,float b){return std::abs(a-b)<1.e-6f;}),
            "File preview differs from imported clip gain, pitch or timing");
    const auto songCursor=app.engine_.position();
    const auto stereoFile=std::filesystem::absolute(output/"stereo-44100.wav");
    {
        SF_INFO info{};info.samplerate=44100;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(stereoFile.string().c_str(),SFM_WRITE,&info);
        require(file,"Cannot create stereo preview fixture");
        std::vector<float> stereo(44100*2);
        for(unsigned i=0;i<44100;++i)stereo[i*2+1]=float(.25*std::sin(2*3.141592653589793*220*i/44100));
        const auto written=sf_writef_float(file,stereo.data(),44100);
        const auto closed=sf_close(file);
        require(written==44100 && !closed,"Cannot write stereo preview fixture");
    }
    app.previewAsset(tone);
    app.previewAsset(stereoFile);
    require(bool(app.assetPreview_),"Switching to a 44.1 kHz file failed");
    app.assetPreview_->engine.process(previewPcm.data(),48000);
    double leftPeak=0,rightPeak=0;
    for(unsigned i=45000;i<47000;++i) {
        leftPeak=std::max(leftPeak,std::abs(double(previewPcm[2*i])));
        rightPeak=std::max(rightPeak,std::abs(double(previewPcm[2*i+1])));
    }
    require(leftPeak<1.e-6 && rightPeak>.01,"Stereo preview retained the old file or lost its tail");
    app.previewAsset(tone);
    require(app.playing_ && app.assetPreview_ && app.engine_.position()==songCursor,
            "Retriggering preview interrupted SONG");
    app.stopAssetPreview();
    require(!app.assetPreview_ && app.playing_,"Preview stop interrupted SONG");
    app.stop();
    std::cout<<"PASS workflow interactions: "<<cases<<" sizes, Browser navigation/filter/error/preview, 6 asset-drop targets, missing file atomicity, roll/clip edits, Cubes track controls/deletion, Pattern creation/rename/deletion, Mixer gestures/numeric focus and exact undo/redo/save\n";return 0;
}
