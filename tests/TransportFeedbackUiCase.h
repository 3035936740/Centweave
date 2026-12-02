// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Production keyboard routing, transport buttons and rendered status feedback.
if(test=="transport-feedback"){
    constexpr const char *stopped="Stopped. Space plays from the selected position.";
    auto visible=[&](const char *message){
        const auto expected=std::string(localized(message,language));
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())
            if(c.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(c.offset,c.count)==expected)return true;
        return false;
    };
    auto stopPoint=[&]{
        for(float y:{50.f,96.f})for(float x=8;x<width-8;x+=8){
            gui::Input input;input.mouse={x,y};frame(input);
            if(gui.hintText()==localized("Stop",language))return gui::Vec2{x,y};
        }
        throw std::runtime_error("Stop control is unreachable");
    };
    unsigned cases=0;app.loop_=false;
    const auto original=app.document_;
    for(const auto size:{gui::Vec2{800,500},gui::Vec2{1280,720}}){
        width=size.x;height=size.y;frame();frame();const auto stopButton=stopPoint();
        for(const char *panel:{"playlist","rack","roll","mixer"}){
            app.playlistWin_.open=app.rackWin_.open=app.rollWin_.open=app.mixerWin_.open=true;
            gui.bringToFront(panel);frame();frame();
            if(std::string_view(panel)=="roll"){
                const auto area=app.rollDropRect_;
                click({area.x+100,area.y+8});
            }else if(std::string_view(panel)=="playlist"){
                const auto grid=app.playlistDropRect_;
                click({grid.x+100,grid.y-8});
            }else app.setPlaybackCursor(.5);
            require(app.playbackAnchor_ && *app.playbackAnchor_>0,"Ruler did not set an anchor");
            const auto selected=*app.playbackAnchor_;
            const auto start=std::uint64_t(TempoMap(app.document_).secondsAt(selected)*48000);
            key(gui::Key::Space);require(app.playing_ && !app.paused_,"Space failed from a main panel");
            std::array<float,1024> samples{};app.engine_.process(samples.data(),512);frame();
            require(app.engine_.position()>start && app.playbackAnchor_==selected,"Playback moved the selected start");
            key(gui::Key::Space);require(!app.playing_ && !app.paused_ && visible(stopped) &&
                app.playbackBeat()==selected,"Space stop did not return to the selected start");
            key(gui::Key::Space);require(app.playing_ && !app.paused_ && app.engine_.position()==start,"Space did not restart at the selected sample");
            click(stopButton);require(!app.playing_ && !app.paused_ && app.status_==stopped && visible(stopped),"Stop retained Playing/Paused feedback");
            const auto seek=app.seekBeat_;key(gui::Key::Space);
            require(app.playing_ && std::abs(double(app.engine_.position())-TempoMap(app.document_).secondsAt(seek)*48000)<2,"Restart ignored the selected position");
            app.status_="Plugin state capture failed. Edits retained; retry Save.";const auto error=app.status_;app.stop();frame();
            require(app.status_==error,"Stop erased an existing failure message");
            app.status_="Project saved.";app.stop();frame();require(app.status_=="Project saved.","Idle stop erased the last project action");
            require(app.document_==original,"Transport feedback changed musical data");++cases;
        }
        // Numeric editing owns Space; cancel must restore global transport routing.
        click(textPoint("440.00"),2);require(gui.keyboardCaptured(),"Reference editor did not capture keys");
        key(gui::Key::Space);require(!app.playing_,"Space escaped a focused numeric editor");
        key(gui::Key::Escape);require(!gui.keyboardCaptured(),"Escape did not release numeric focus");
        key(gui::Key::Space);require(app.playing_,"Transport shortcuts did not recover after text editing");
        click(stopButton);require(visible(stopped),"Stopped feedback missing after focus recovery");
        shot(width<1000?"transport-feedback-small":"transport-feedback-wide");
    }
    // Natural completion must clear Playing too; process the actual engine to its end.
    app.setPlaybackCursor(0);key(gui::Key::Space);std::array<float,1024> samples{};
    for(unsigned n=0;n<6000 && !app.engine_.finished();++n)app.engine_.process(samples.data(),512);
    require(app.engine_.finished(),"Transport completion fixture did not finish");frame();frame();
    require(!app.playing_ && !app.paused_ && visible(stopped),"Natural completion retained Playing feedback");
    require(app.document_==original,"Focus/transport interaction modified notes or tuning");
    std::cout<<"PASS transport feedback: "<<cases<<" panel/size flows, ruler anchors, stop/restart, retained errors, numeric focus and natural completion\n";return 0;
}
