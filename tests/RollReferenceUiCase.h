// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included by the headless piano-roll test, with its real input and renderer.
{
    const auto navigate=[&](const Document &doc,const Clip &from,const Clip &to,const Note &note,
                            double shown,bool capture=false,bool interrupt=false,AppShell::PlaybackScroll follow=AppShell::PlaybackScroll::Off) {
        app.document_=doc;
        app.patternIndex_=std::size_t(std::ranges::find(doc.patterns,from.patternId,&Pattern::id)-doc.patterns.begin());
        const auto &sourceId=from.channelId.empty()?doc.patterns.at(app.patternIndex_).notes.at(0).channelId:from.channelId;
        const auto source=std::ranges::find(doc.channels,sourceId,&Channel::id);
        require(source!=doc.channels.end(),"Missing reference track");
        app.selectChannel(std::size_t(source-doc.channels.begin()),false);
        app.rackPatternId_=from.patternId;
        app.clipSelection_=from.id;app.playlistClipSelection_={from.id};
        app.rollCrossTrackNotes_=true;app.rollTool_=AppShell::RollTool::Draw;
        const float midi=float(69+12*std::log2(note.pitch.hz(doc.referenceHz)/doc.referenceHz));
        app.lowMidi_=midi-8.5f;app.highMidi_=midi+8.5f;
        app.beatWidth_=100;app.firstBeat_=float(shown-3);
        if(follow!=AppShell::PlaybackScroll::Off){
            app.headlessAudio_=true;app.loop_=false;app.patternTransport_=false;
            app.playlistWin_.open=true;app.playlistFirstBeat_=0;app.playlistScrollAnchor_=0;
            app.playbackScroll_=follow;app.rollScrollAnchor_=0;
            app.seekBeat_=from.start.value()-from.sourceOffset.value()+app.firstBeat_;
            app.play();
            require(app.playing_,"Reference test did not start transport");
        }
        frame();frame();
        const auto grid=app.rollGridRect_;
        gui::Input pointer;
        pointer.mouse={grid.x+float(3+note.duration.value()*.5)*app.beatWidth_,grid.cy()};
        const auto rightClick=[&](int count){
            frame(pointer);
            pointer.buttons[1]=true;pointer.presses[1]=1;pointer.clickCount[1]=count;
            frame(pointer);
            pointer.buttons[1]=false;pointer.presses[1]=0;pointer.clickCount[1]=0;pointer.releases[1]=1;
            frame(pointer);
            pointer.releases[1]=0;frame(pointer);
        };
        if(capture)shot("roll-reference-before");
        rightClick(1);
        require(doc.channels[app.channelIndex_].id==sourceId && app.clipSelection_==from.id &&
                app.firstBeat_==float(shown-3),
                "Single right click navigated away from the current clip");
        rightClick(2);
        require(doc.channels[app.channelIndex_].id==note.channelId && doc.patterns[app.patternIndex_].id==to.patternId &&
                app.clipSelection_==to.id && app.selected_==note.id &&
                app.noteSelection_.size()==1 && app.noteSelection_.contains(note.id),
                "Double-right-click did not select the reference note and its source");
        const double start=shown-3;
        const double target=std::max(0.,note.start.value()-3);
        if(std::abs(target-start)>.01){
            // The two frames following the press are a release and an idle frame.
            const auto progress=[&]{return (app.firstBeat_-start)/(target-start);};
            const double early=progress();
            require(early>0 && early<1,"Reference pan snapped to its destination");
            if(interrupt){
                auto zoom=pointer;zoom.mods=gui::ModCtrl;zoom.wheel.y=1;
                frame(zoom);
                const auto manual=app.firstBeat_;
                for(int i=0;i<10;++i)frame(pointer);
                require(app.beatWidth_>100 && app.firstBeat_==manual && app.document_==doc,
                        "Reference pan overrode a manual zoom");
                if(follow!=AppShell::PlaybackScroll::Off){
                    app.setPlaybackCursor(to.start.value()+1.);
                    frame();frame();
                    require(app.playing_ && std::abs(app.firstBeat_-1.f)<.05f,
                            "A manual seek did not resume cursor follow");
                    app.stop();app.playbackScroll_=AppShell::PlaybackScroll::Off;
                }
                return;
            }
            frame(pointer);frame(pointer);
            const double middle=progress();
            require(middle>early && middle-early<early,"Reference pan did not slow down");
            for(int i=0;i<6;++i){
                const double old=progress();
                frame(pointer);
                require(progress()>=old-1e-5 && progress()<=1.00001,"Reference pan reversed or overshot");
            }
        }
        if(capture)shot("roll-reference-after");
        const double left=app.rollGridRect_.x+(note.start.value()-app.firstBeat_)*app.beatWidth_;
        const double expected=grid.x+std::min(3.,note.start.value())*100.;
        require(std::abs(left-expected)<1 && app.beatWidth_==100 && app.firstBeat_>=0,
                "Reference jump left the source note offscreen or lost its horizontal position");
        bool visible=false;
        for(const auto *layer:gui.drawOrder())for(const auto &cmd:layer->commands())
            if(cmd.type==gui::DrawCmd::RoundStroke && cmd.c0==gui.theme().textBright && cmd.p1==2.f &&
               std::abs(cmd.rect.x-left)<1.5 && app.rollGridRect_.contains(cmd.rect.cx(),cmd.rect.cy()) &&
               cmd.clip.contains(cmd.rect.cx(),cmd.rect.cy()))visible=true;
        require(visible,"The selected source note is not visible in the destination roll");
        if(follow!=AppShell::PlaybackScroll::Off){
            // Four beats put the playing cursor just inside the next repetition.
            // Continuous and page scrolling would both leave the selected note.
            const auto first=app.firstBeat_;
            const auto startFrame=app.engine_.position();
            app.playlistFirstBeat_=0;
            std::array<float,512> pcm{};
            for(int i=0;i<60;++i){
                for(int j=0;j<6;++j)app.engine_.process(pcm.data(),256);
                app.engine_.process(pcm.data(),64);
                frame(pointer);
                require(std::abs(app.firstBeat_-first)*app.beatWidth_<.5f,
                        follow==AppShell::PlaybackScroll::Continuous?"Continuous follow pulled back after the pan":
                                                                    "Page follow pulled back after the pan");
            }
            require(app.playing_ && app.engine_.position()==startFrame+96000 &&
                    app.playbackScroll_==follow && app.selected_==note.id,
                    "Reference focus changed playback, follow mode or selection");
            require(app.playlistFirstBeat_>300,"Focusing a note suspended playlist follow");
            if(!fixture.empty() && follow==AppShell::PlaybackScroll::Continuous)shot("roll-reference-follow");
            gui::Input clear;clear.mouse=pointer.mouse;
            clear.keys.push_back({gui::Key::Escape,gui::ModNone,false});
            frame(clear);frame();frame();
            require(app.selected_.empty() && app.firstBeat_<1 && app.playing_,
                    "Clearing reference selection did not resume cursor follow");
            app.stop();
            app.playbackScroll_=AppShell::PlaybackScroll::Off;
        }
        require(app.document_==doc,"Reference jump changed the arrangement");
    };
    const auto jump=[&](double sourceStart,double trim,double phase,int cycle,double noteBeat,double anchorTrim,bool interrupt=false,
                        AppShell::PlaybackScroll follow=AppShell::PlaybackScroll::Off) {
        Document doc;
        auto second=doc.channels.front();
        second.id=newId();second.name="Source instrument";
        doc.channels.push_back(second);
        auto &anchor=doc.clips.front();
        anchor.channelId=doc.channels.front().id;
        anchor.start=Beat(240);anchor.length=Beat(160);anchor.sourceOffset=Beat::fromDouble(anchorTrim);
        Pattern part;
        part.id=newId();part.name="Source pattern";
        part.notes.push_back(Note{.id=newId(),.start=Beat::fromDouble(noteBeat),.channelId=second.id});
        doc.patterns.push_back(part);
        Clip clip;
        clip.id=newId();clip.patternId=part.id;clip.row=1;
        clip.start=Beat::fromDouble(sourceStart);clip.length=Beat(128);
        clip.sourceOffset=Beat::fromDouble(trim);clip.repeat=cycle>0;
        clip.loopLength=Beat(8);clip.repeatPhase=Beat::fromDouble(phase);
        clip.channelScoped=true;clip.channelId=second.id;
        doc.clips.push_back(clip);
        const auto shown=sourceStart+8*cycle-phase+noteBeat-trim-240+anchorTrim;
        navigate(doc,doc.clips.front(),doc.clips.back(),part.notes.front(),shown,false,interrupt,follow);
    };
    jump(304,0,0,0,7.25,0);           // later pattern
    jump(304,0,0,0,7.25,0,true);      // manual zoom interrupts the glide
    jump(240.5,0,0,0,4,0);            // short move within this viewport
    jump(196,5.5,0,0,68.25,3.5);     // both clips trimmed
    jump(252,5.5,0,0,5.25,0);         // only the tail of the note survives the trim
    jump(252,6.5,1.25,3,8.25,3.5);   // partial first cycle, hit in a later repeat
    jump(304,0,0,0,.25,0);            // clamp at the beginning of the pattern
    {
        Document doc;
        auto other=doc.channels.front();other.id=newId();doc.channels.push_back(other);
        doc.clips.front().channelId=doc.channels.front().id;
        doc.patterns.front().notes.push_back(Note{.id=newId(),.start=Beat(4),.channelId=other.id});
        navigate(doc,doc.clips.front(),doc.clips.front(),doc.patterns.front().notes.front(),4);
    }
    jump(304,0,0,3,7.25,0,false,AppShell::PlaybackScroll::Continuous);
    jump(304,0,0,3,7.25,0,false,AppShell::PlaybackScroll::Page);
    jump(304,0,0,3,7.25,0,true,AppShell::PlaybackScroll::Continuous);
    // Optionally replay the reported pair against the supplied example without
    // baking a particular user's instrument or note IDs into the interaction.
    if(fixture.filename()=="Overclocked-Reason.cwv"){
        const auto doc=loadProject(fixture);
        const auto pulse=[&](std::string_view name)->const Pattern &{
            const auto part=std::ranges::find(doc.patterns,name,&Pattern::name);
            require(part!=doc.patterns.end(),"Missing example pattern");
            return *part;
        };
        const auto placement=[&](const Pattern &part)->const Clip &{
            const auto clip=std::ranges::find(doc.clips,part.id,&Clip::patternId);
            require(clip!=doc.clips.end(),"Missing example clip");
            return *clip;
        };
        const auto &a=pulse("125 Pulse 61"),&b=pulse("125 Pulse #2 77");
        const auto exampleJump=[&](const Pattern &from,const Pattern &to,double songBeat,bool capture){
            const auto &src=placement(from),&dst=placement(to);
            const auto note=std::ranges::find_if(to.notes,[&](const Note &n){
                const auto start=dst.start.value()+n.start.value();
                return start<=songBeat && songBeat<start+n.duration.value();
            });
            require(note!=to.notes.end(),"No note at the example click position");
            navigate(doc,src,dst,*note,note->start.value()+dst.start.value()-src.start.value(),capture);
        };
        exampleJump(a,b,339.375,true);
        exampleJump(b,a,400.23,false);
    }
}
