// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
if(test=="responsive-workspace"){
    auto second=app.document_.channels[0];second.id=newId();second.name="Flute";app.document_.channels[0].name="Piano";app.document_.channels.push_back(second);
    auto findHint=[&](std::string_view label,gui::Rect area){for(float y=area.y+6;y<area.bottom();y+=8)for(float x=area.x+6;x<area.right();x+=8){gui::Input in;in.mouse={x,y};frame(in);if(gui.hintText()==label)return gui::Vec2{x,y};}throw std::runtime_error("Workspace control unreachable: "+std::string(label));};
    unsigned cases=0;
    for(const auto size:{gui::Vec2{800,500},gui::Vec2{1280,720},gui::Vec2{1920,1080}}){
        width=size.x;height=size.y;app.stop();app.rollWin_.open=app.mixerWin_.open=app.playlistWin_.open=false;app.rackWin_.open=true;app.browserVisible_=true;app.browserWidth_=cases==0?170:cases==1?240:320;app.autoPreview_=false;
        frame();frame();app.rackWin_.rect={app.workspace_.x+4,app.workspace_.y+4,cases==0?230.f:cases==1?340.f:600.f,280};gui.bringToFront("rack");frame();frame();
        const auto original=app.document_;
        auto button=app.trackDropRects_.at(1);require(button.w>70 && button.x>=app.rackWin_.rect.x && button.right()<=app.rackWin_.rect.right(),"Cubes track button overflows narrow rack");click({button.cx(),button.cy()});require(app.channelIndex_==1 && app.document_==original,"Cubes track selection changed music");
        const gui::Rect controls{app.rackWin_.rect.x,button.y,app.rackWin_.rect.w,62};
        const auto route=findHint(localized("Mixer insert (0 = master)",language),controls);click(route,2);gui::Input typed;typed.text="2";frame(typed);key(gui::Key::Enter);require(app.document_.channels[1].mixer==2,"Narrow rack routing input failed");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Rack routing undo changed other state");
        shot(("responsive-rack-"+std::to_string(cases)).c_str());
        app.browserDirectory_=base/"resources/soundfonts";app.browserSearch_.clear();app.selectedAsset_.clear();app.refreshBrowser();frame();frame();
        const auto asset=app.browserDirectory_/"UprightPianoKW-small.sf2";
        click(findHint(pathToUtf8(asset),{0,app.workspace_.y,app.browserWidth_,height-app.workspace_.y-22}));
        for(const auto *label:{"Preview","Replace channel","Add channel"}){
            bool full=false;for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(c.offset,c.count)==localized(label,language) && !c.rect.intersect(c.clip).empty())full=true;
            require(full,"Browser action label was truncated or hidden");
        }
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && c.rect.x<app.browserWidth_ && c.rect.y>=app.workspace_.y && c.rect.y<height-22 && !c.rect.intersect(c.clip).empty())require(c.rect.intersect(c.clip).bottom()<=height-21,"Browser text overlaps the status bar");
        const auto beforeReplace=app.document_;click(textPoint(localized("Replace channel",language)));require(app.document_.channels.size()==beforeReplace.channels.size() && app.document_.patterns[0].notes==beforeReplace.patterns[0].notes,"Browser replacement lost notes or added a track");
        if(app.document_!=beforeReplace){key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeReplace,"Browser replacement undo failed");}
        click(textPoint(localized("Add channel",language)));require(app.document_.channels.size()==beforeReplace.channels.size()+1 && app.document_.patterns[0].notes==beforeReplace.patterns[0].notes,"Browser add lost note data");key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeReplace,"Browser add undo failed");
        shot(("responsive-browser-"+std::to_string(cases)).c_str());
        app.rackWin_.open=false;app.playlistWin_.open=true;app.playlistWin_.rect={app.workspace_.x+4,app.workspace_.y+4,cases==0?260.f:cases==1?380.f:800.f,300};app.clipSelection_=app.document_.clips[0].id;gui.bringToFront("playlist");frame();frame();
        const gui::Rect tools{app.playlistWin_.rect.x,app.playlistWin_.rect.y+22,app.playlistWin_.rect.w,64};
        const auto snap=findHint(localized("Time snap (Alt bypasses)",language),tools);const bool oldSnap=app.document_.timeSnap;click(snap);require(app.document_.timeSnap!=oldSnap,"Narrow Playlist snap inaccessible");click(snap);require(app.document_.timeSnap==oldSnap,"Playlist snap toggle did not restore");
        const auto properties=findHint(localized("Part properties",language),tools);const float oldZoom=app.playlistBeatWidth_;click(properties);require(app.partPropertiesOpen_ && app.playlistBeatWidth_==oldZoom,"Narrow Playlist part properties inaccessible or overlapped zoom");shot(("responsive-form-"+std::to_string(cases)).c_str());app.partPropertiesOpen_=false;frame();frame();
        const auto tempo=findHint(localized("Tempo map",language),tools);click(tempo);require(app.tempoOpen_,"Narrow Playlist tempo tool inaccessible");app.tempoOpen_=false;frame();frame();
        findHint(localized("Import audio clip",language),tools);const auto automation=findHint(localized("Automation",language),tools);const bool beforeAutomation=app.automationVisible_;click(automation);require(app.automationVisible_!=beforeAutomation && app.document_.timeSnap==oldSnap,"Narrow Playlist automation inaccessible or overlaps snap");click(automation);require(app.automationVisible_==beforeAutomation,"Playlist automation toggle did not restore");
        const auto save=output/("responsive-workspace-"+std::to_string(cases)+".cwv");app.saveTo(save);require(loadProject(save)==app.document_,"Responsive workspace project roundtrip failed");shot(("responsive-playlist-"+std::to_string(cases)).c_str());
        ++cases;
    }
    std::cout<<"PASS responsive workspace: "<<cases<<" sizes, Cubes selection/routing undo, full Browser labels and replace/add undo, Playlist controls/forms and project roundtrip\n";return 0;
}
