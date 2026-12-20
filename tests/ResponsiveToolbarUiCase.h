// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Exercises production toolbar hit testing, actions and document persistence.
if(test=="responsive-toolbar"){
    unsigned cases=0;
    for(const auto size:{gui::Vec2{800,500},gui::Vec2{960,640},gui::Vec2{1279,720},gui::Vec2{1280,720},gui::Vec2{1440,900},gui::Vec2{1920,1080},gui::Vec2{800,500}}){
        width=size.x;height=size.y;app.stop();frame();frame();
        for(const auto *panel:{&app.playlistWin_,&app.rackWin_,&app.mixerWin_,&app.rollWin_})require(panel->rect.x>=app.workspace_.x && panel->rect.y>=app.workspace_.y && panel->rect.right()<=app.workspace_.right() && panel->rect.bottom()<=app.workspace_.bottom(),"Reflowed main panel overlaps browser, toolbar or status bar");
        app.projectPath_=pathToUtf8(output/"toolbar-long-project-name-that-must-not-cover-menu-actions.cwv");
        app.savedDocument_=std::make_shared<const Document>(app.document_);frame();
        float menuRight=0;std::optional<gui::Rect> projectLabel;
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && c.rect.y<24){
            const auto text=std::string_view(list->textData()).substr(c.offset,c.count);
            if(text.starts_with("toolbar-long"))projectLabel=c.rect;else menuRight=std::max(menuRight,c.rect.right());
        }
        require(projectLabel && projectLabel->x>=menuRight,"Long project title covers the menu bar");
        const std::array<const char *,14> hints{"Play","Stop","Record audio","Loop","Metronome","Master gain","Undo","Redo","Save .cwv","Playlist (F5)","Channel rack (F6)","Piano roll (F7)","Browser (F8)","Mixer (F9)"};
        std::map<std::string,gui::Vec2> points;
        // Search the actual hover feedback rather than mirroring layout math.
        for(float y:{50.f,96.f})for(float x=6;x<width-6;x+=8){
            if(y>=app.workspace_.y)continue;
            gui::Input input;input.mouse={x,y};frame(input);
            for(const auto *hint:hints){const auto label=std::string(localized(hint,language));
                if(gui.hintText()==label || (std::string_view(hint)=="Master gain" && gui.hintText().starts_with(label+": ")))points.try_emplace(hint,gui::Vec2{x,y});
            }
        }
        bool reachable=true;
        for(const auto *hint:hints)if(!points.contains(hint)){reachable=false;std::cerr<<"Unreachable toolbar: "<<hint<<" at "<<width<<'x'<<height<<'\n';}
        if(!reachable)shot("responsive-toolbar-unreachable");
        require(reachable,"A toolbar control is overlapped or unreachable");
        const auto original=app.document_;
        const auto path=output/("toolbar-"+std::to_string(cases)+".cwv");unsigned calls=0;
        app.projectPath_.clear();app.savedDocument_.reset();
        app.fileChooser_=[&](FileDialogKind kind)->std::optional<std::filesystem::path>{require(kind==FileDialogKind::ProjectSave,"Save toolbar opened wrong chooser");++calls;return path;};
        click(points.at("Save .cwv"));require(calls==1 && loadProject(path)==original,"Responsive save did not select and persist the project");
        app.playlistWin_.open=false;frame();click(points.at("Playlist (F5)"));require(app.playlistWin_.open,"Responsive Playlist toggle failed");
        app.rackWin_.open=false;frame();click(points.at("Channel rack (F6)"));require(app.rackWin_.open,"Responsive rack toggle failed");
        app.rollWin_.open=false;frame();click(points.at("Piano roll (F7)"));require(app.rollWin_.open,"Responsive roll toggle failed");
        app.mixerWin_.open=false;frame();click(points.at("Mixer (F9)"));require(app.mixerWin_.open,"Responsive mixer toggle failed");
        app.browserVisible_=false;frame();click(points.at("Browser (F8)"));require(app.browserVisible_,"Responsive Browser toggle failed");
        require(app.document_==original,"Window toolbar changed the musical document");
        click(points.at("Play"));require(app.playing_,"Responsive Play button failed");
        click(points.at("Stop"));require(!app.playing_,"Responsive Stop button failed");
        require(app.workspace_.y>=78 && app.workspace_.bottom()<=height-21,"Workspace overlaps toolbar or status bar");
        if(cases==0 || cases==3 || cases==5)shot(("responsive-toolbar-"+std::to_string(cases)).c_str());
        ++cases;
    }
    std::cout<<"PASS responsive toolbar: "<<cases<<" sizes/resize transitions, 14 reachable controls, actual save/5 window toggles/play/stop, musical document retained\n";return 0;
}
