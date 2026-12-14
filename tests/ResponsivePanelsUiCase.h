// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
if(test=="responsive-panels"){
    auto alternate=app.document_.channels[0];alternate.id=newId();alternate.name="Responsive flute";app.document_.channels.push_back(alternate);
    auto visibleText=[&](std::string_view text,float nearX=-1)->std::optional<gui::Vec2>{
        std::optional<gui::Vec2> result;
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && !c.rect.intersect(c.clip).empty() && std::string_view(list->textData()).substr(c.offset,c.count)==text && (nearX<0 || std::abs(c.rect.cx()-nearX)<30))result=gui::Vec2{c.rect.cx(),c.rect.cy()};
        return result;
    };
    auto findHint=[&](std::string_view hint,gui::Rect area){
        for(float y=area.y+6;y<area.bottom();y+=10)for(float x=area.x+6;x<area.right();x+=8){gui::Input in;in.mouse={x,y};frame(in);if(gui.hintText()==hint)return gui::Vec2{x,y};}
        throw std::runtime_error("Responsive panel control is unreachable: "+std::string(hint));
    };
    unsigned cases=0;
    for(const auto viewport:{gui::Vec2{800,500},gui::Vec2{1280,720},gui::Vec2{1920,1080}}){
        width=viewport.x;height=viewport.y;app.stop();app.browserVisible_=false;app.playlistWin_.open=app.rackWin_.open=app.rollWin_.open=false;app.mixerWin_.open=true;frame();frame();
        app.mixerDetails_=false;app.mixerSelection_=0;app.mixerScroll_=0;app.dialogScroll_["mixer-strips"]=0;
        app.mixerWin_.rect={app.workspace_.x+4,app.workspace_.y+4,cases==0?300.f:cases==1?560.f:900.f,cases==0?190.f:cases==1?240.f:400.f};
        gui.bringToFront("mixer");frame();frame();
        char insert[64];std::snprintf(insert,sizeof(insert),localized("Insert %d",language),1);
        auto title=visibleText(insert);require(title.has_value(),"Mixer insert title is not visible");click(*title);require(app.mixerSelection_==1,"Mixer strip selection failed");
        const auto original=app.document_;
        if(cases<2){gui::Input scroll;scroll.mouse={title->x,app.mixerWin_.rect.y+85};scroll.wheel.y=-4;frame(scroll);frame();
            require(app.dialogScroll_["mixer-strips"]>0,"Short mixer has no vertical scroll for its controls");}
        const auto db=visibleText("0.0",title->x);require(db.has_value(),"Mixer dB input remains clipped after scrolling");
        click(*db,2);gui::Input typed;typed.text="-6.0";frame(typed);key(gui::Key::Enter);
        require(std::abs(app.document_.mixer[1].gain-std::pow(10.,-6./20))<1e-12 && app.document_.masterGain==original.masterGain,"Responsive mixer dB input changed the wrong gain");
        const auto edited=app.document_;key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Compact mixer Undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"Compact mixer Redo failed");
        if(cases<2){
            const gui::Rect bar{app.mixerWin_.rect.x,app.mixerWin_.rect.y+23,app.mixerWin_.rect.w,31};
            click(findHint(localized("Routing and effects",language),bar));require(app.mixerDetails_,"Compact mixer details toggle failed");
            require(visibleText(localized("Inputs",language)).has_value(),"Compact mixer routing is not reachable");
            shot(("responsive-mixer-details-"+std::to_string(cases)).c_str());
            click(findHint(localized("Mixer strips",language),bar));require(!app.mixerDetails_ && app.document_==edited,"Returning to strips lost controls or changed the project");
        }
        shot(("responsive-mixer-strips-"+std::to_string(cases)).c_str());
        const auto save=output/("responsive-mixer-"+std::to_string(cases)+".cwv");app.saveTo(save);require(loadProject(save)==edited,"Compact mixer save/reopen changed gain or routing");
        key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Mixer undo after save failed");
        app.mixerWin_.open=false;app.rollWin_.open=true;app.rollWin_.rect={4,app.workspace_.y+4,cases==0?380.f:cases==1?620.f:1100.f,300};gui.bringToFront("roll");frame();frame();
        const auto musical=app.document_;const auto name=app.document_.channels[0].name;
        auto channelBox=visibleText(name);require(channelBox.has_value(),"Narrow roll hid the instrument selector");click(*channelBox);click(textPoint("Responsive flute"));require(app.channelIndex_==1 && app.document_==musical,"Narrow roll instrument switch changed the notes");
        click(textPoint("Responsive flute"));click(textPoint(name));require(app.channelIndex_==0 && app.document_==musical,"Narrow roll could not return to original track");
        const gui::Rect tools{app.rollWin_.rect.x,app.rollWin_.rect.y+23,app.rollWin_.rect.w,32};
        const auto menu=findHint(localized("View and selection",language),tools);click(menu);click(textPoint(localized("Note operations",language)));frame();frame();
        for(const auto *label:{"Restore default view","Transpose selected","Adjust selected velocity","Transform selected time","Repeat selection","Note expression curves","MIDI event editor","Note properties","Tuning","Convert note tuning"})require(visibleText(localized(label,language)).has_value(),"Roll overflow menu omitted a note operation");
        require(!visibleText(localized("Frequency view",language)).has_value(),"Roll overflow menu still has a duplicate frequency action");
        shot(("responsive-roll-menu-"+std::to_string(cases)).c_str());
        click(textPoint(localized("Keyboard configuration...",language)));frame();frame();
        const auto field=textPoint(localized("Note notation",language));
        click({field.x+180,field.y});
        click(textPoint(localized("Frequency notation (Hz)",language)));require(app.frequencyView() && app.document_==musical,"Narrow roll notation menu changed note data");
        app.keyboardConfigOpen_=false;app.rollNotation_=AppShell::RollNotation::TwelveTone;frame();++cases;
    }
    std::cout<<"PASS responsive panels: "<<cases<<" viewport/mixer/roll sizes, scroll and actual dB entry, Undo/Redo/save, details/strips, instrument switching and 10 reachable note actions\n";return 0;
}
