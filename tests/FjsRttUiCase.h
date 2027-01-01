// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Simulated mouse/key input through AppShell and the production renderer.
if(fjsCase) {
    const auto &pattern=[&]() -> Pattern & {return doc.patterns.front();};
    const auto nearHz=[](double got,double expected){return std::abs(got-expected)<1.e-8;};
    {
        const auto saved=pattern();
        auto &p=pattern();
        p.fjs.enabled=true;
        p.notes.clear();
        for(const auto *id:{"origin","from","to","next"})
            p.notes.push_back(Note{.id=id,.start=Beat(1+int(p.notes.size())),.pitch={PitchBinding::AbsoluteHz,329.62755691287015,{}}});
        const std::string origin="origin",from="from",to="to",next="next";
        setFjsOrigin(p,origin,{2,0,4});
        setFjsOrigin(p,to,{2,0,4});
        setPitchLink(p,origin,from,{{{16,9}}},doc.referenceHz);
        setPitchLink(p,to,next,{{{81,64}}},doc.referenceHz);
        const auto hz=p.notes[2].pitch.hz(doc.referenceHz);
        const auto neighbour=p.notes[3].pitch.hz(doc.referenceHz);
        setPitchLink(p,from,to,{{{9,16}}},doc.referenceHz);
        app.rollPitchLinkLabelArrows_=false;
        app.refreshSaveState();frame();frame();
        locate("1/1",true);shot("return-to-origin");
        const auto before=p;
        movePitchLinkedNote(p,before,to,Beat{},std::exp2(-61.5959/1200.),doc.referenceHz);
        reconcilePitchLinks(p,before,doc.referenceHz);
        validatePitchLinks(p,doc.referenceHz);validateFjs(p);
        const auto copy=output/"moved-return.cwv";
        saveProject(doc,copy);
        pattern()=loadProject(copy).patterns.front();
        const FjsIndex index(pattern());
        require(index.find(to)->origin==origin && index.find(next)->origin==origin &&
                nearHz(pattern().notes[2].pitch.hz(doc.referenceHz),hz*std::exp2(-61.5959/1200.)) &&
                nearHz(pattern().notes[3].pitch.hz(doc.referenceHz),neighbour),
                "Moving a return note split the FJS chain or moved its neighbour");
        app.refreshSaveState();frame();frame();
        locate("1/1 -61.5959",false);locate("81/64",true);shot("moved-return");
        const auto moved=pattern();
        removePitchLink(pattern(),from,to);
        reconcilePitchLinks(pattern(),moved,doc.referenceHz);
        require(FjsIndex(pattern()).find(next)->origin==to,"Disconnect did not rebase the FJS fragment");
        pattern()=saved;
        app.rollPitchLinkLabelArrows_=true;
        app.refreshSaveState();frame();frame();
    }
    const auto begin=[&](const Note &a,const Note &b) {
        const auto source=noteBody(a),target=noteBody(b);
        click({source.x+8,source.cy()});
        click({target.right()-8,target.cy()});
        frame();frame();
        require(bool(app.fjsDraft_),"Drop must open the FJS editor");
    };
    notes[1].pitch.value=320.;
    frame();
    const auto off=doc;
    const auto gear=[&] {
        const auto title=L("Pitch Linking");
        auto at=locate(title,true);
        at.x+=std::max(90.f,font.measure(title,gui.theme().fontSize)+30.f)*.5f+8.f;
        click(at);frame();
        require(gui.popupOpen(),"Missing pitch link settings");
    };
    const auto setSpelling=[&](const char *mode){gear();select(mode);select("Apply");frame();};
    for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
        if(cmd.type==gui::DrawCmd::Text)
            require(std::string_view(list->textData()).substr(cmd.offset,cmd.count)!="FJS","FJS leaked onto the toolbar");
    app.selected_="a";frame();gear();
    for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
        if(cmd.type==gui::DrawCmd::Text) {
            const auto text=std::string_view(list->textData()).substr(cmd.offset,cmd.count);
            require(text!=L("Edit FJS origin") && text!=L("Expand expressions"),
                    "Standard spelling exposed FJS settings");
        }
    select("FJS");frame();shot("00-settings");
    const auto expandAt=locate(L("Expand expressions"),true);
    pointer(expandAt,false,0,0);time+=.6;pointer(expandAt,false,0,0);
    locate("40/27");shot("00-expression-tip");
    select("Edit FJS origin");frame();
    require(app.fjsDraft_ && app.fjsDraft_->fromLinkSettings,"FJS settings did not open");
    select("Apply");frame();frame();
    require(gui.popupOpen() && app.linkFjsPending_ && doc==off,"FJS settings were not staged");
    select("Cancel");
    require(doc==off,"Cancelling pitch link settings changed the pattern");
    setSpelling("FJS");
    require(pattern().fjs.enabled && fjsMetadataOnly(off,doc),"FJS switch must only change view data");
    app.selected_="a";
    for(int i=0;i<8;++i) {
        frame();
        require(gui.hintText().find(L("Set an FJS origin"))!=std::string::npos,"Selected FJS hint flickered");
    }
    shot("00-stable-hint");
    app.selected_.clear();frame();
    gear();select("Interval space");frame();frame();
    select("Prime limit");app.linkDraft_.prime="7";frame();frame();shot("00-prime-limit");
    select("Apply");frame();
    require(linkCorrectionPrimes(app.linkSnap_)==std::vector<int>{5,7},
            "Common ratios bypassed the interval space 7-limit");
    {
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,440.,{}}};
        app.beginFjsLink(pattern(),"a",cell,true,{});frame();frame();
        require(app.fjsDraft_ && app.fjsDraft_->primes==std::vector<int>{5,7} &&
                app.fjsDraft_->options.size()==5*app.fjsDraft_->spellings.size(),
                "The FJS picker did not inherit the 7-limit");
        key(gui::Key::Escape);frame();
    }
    {
        const auto before=doc;
        const FjsName target{4,-1,4,"7","5"};
        const auto openManual=[&] {
            Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,392.,{}}};
            app.beginFjsLink(pattern(),"a",cell,true,{});frame();frame();
            click(locate("\uE260",true));frame();
            require(app.fjsDraft_ && app.fjsDraft_->selected==FjsName{4,-1,4},
                    "The manual flat did not select G flat");
        };
        const auto typeModifier=[&](std::string text) {
            gui::Input in;in.text=std::move(text);in.textOwner=gui.focused();frame(in);frame();
        };
        openManual();
        click(locate(L("Upper"),true));typeModifier("7");
        key(gui::Key::Left);
        require(app.fjsDraft_->selected==FjsName{4,-1,4,"7"},"Editing moved to a suggested spelling");
        click(locate(L("Lower"),true));typeModifier("5");
        const auto &draft=*app.fjsDraft_;
        require(draft.result && draft.selected==target && draft.candidate &&
                draft.candidate->edge==fjsInterval(*draft.sourceIdentity,fjsIdentity(target)) && doc==before,
                "Manual upper and lower modifiers did not preview the exact spelling");
        shot("manual-compact");
        key(gui::Key::Enter);frame();
        require(!app.fjsDraft_ && pattern().notes.size()==4 &&
                FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==target,
                "Manual spelling did not survive compact entry");
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==before,"Manual spelling did not undo in one step");
        openManual();
        click(locate(L("Upper"),true));typeModifier("7");
        select("Advanced");frame();frame();
        require(app.fjsDraft_ && !app.fjsDraft_->compact && app.fjsDraft_->selected==FjsName{4,-1,4,"7"},
                "Advanced lost the manual entry");
        auto lowerAt=locate(L("Lower"),true);lowerAt.x+=49;
        click(lowerAt);typeModifier("2");
        require(!app.fjsDraft_->result && !app.fjsDraft_->error.empty(),"Invalid modifier retained a stale link");
        key(gui::Key::A,gui::ModCtrl);typeModifier("5");
        require(app.fjsDraft_->result && app.fjsDraft_->selected==target,"Cannot correct a manual modifier");
        shot("manual-advanced");
        key(gui::Key::Enter);frame();
        require(!app.fjsDraft_ && FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==target,
                "Advanced manual spelling did not commit");
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==before,"Undo did not restore the original pattern");
        for(const int accidental:{-2,2}) {
            const bool flat=accidental<0;
            Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,flat?523.25113:329.62756,{}}};
            app.beginFjsLink(pattern(),"a",cell,true,{});frame();frame();
            const FjsName doubleName{1,accidental,flat?5:4};
            click(locate(displayFjsName(font,doubleName),true));frame();
            const auto symbol=flat?"\uE264":"\uE263";
            locate(symbol,true);
            shot(flat?"double-flat":"double-sharp");
            click(locate("\uE261",true));frame();
            require(app.fjsDraft_->selected && app.fjsDraft_->selected->accidental==0,"Cannot select natural");
            click(locate(symbol,true));frame();
            click(locate(L("Upper"),true));typeModifier("7");
            require(app.fjsDraft_->result && app.fjsDraft_->selected==FjsName{1,accidental,doubleName.octave,"7"},
                    "Manual entry lost the double sign from the spelling tab");
            select("Cancel");frame();
            require(!app.fjsDraft_ && doc==before,"Cancelling double accidental changed the pattern");
        }
        // The 7-limit controls suggestions, not explicit target modifiers.
        const FjsName outside{4,-1,4,"11","5"};
        for(bool compound:{false,true}) {
            openManual();
            click(locate(L("Lower"),true));typeModifier("5");
            if(compound) {
                select("Advanced");frame();frame();
                select("Compound");frame();frame();
                click(locate("5, 13",true));
            } else click(locate(L("Upper"),true));
            typeModifier("11");
            const auto &manual=*app.fjsDraft_;
            require(manual.compound==compound && manual.selected==outside && manual.result &&
                    manual.candidate && manual.candidate->edge==fjsInterval(*manual.sourceIdentity,fjsIdentity(outside)),
                    "The suggestion palette blocked a manually entered 11");
            shot(compound?"compound-11":"manual-11");
            select("Write link");frame();
            require(!app.fjsDraft_ && pattern().notes.size()==4 &&
                    FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==outside,
                    "An explicit 11 did not survive commit");
            key(gui::Key::Z,gui::ModCtrl);frame();
            require(doc==before && linkCorrectionPrimes(app.linkSnap_)==std::vector<int>{5,7},
                    "Manual entry altered the suggestion palette or undo state");
        }
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,392.,{}}};
        for(int i=0;i<=5;++i) {
            app.cycleFjs(pattern(),pattern().notes.front(),cell,1);
            const auto &cycle=app.rollPitchLinkGesture_.tabDraft;
            require(cycle && cycle->selected && cycle->primes==std::vector<int>{5,7} &&
                    cycle->selected->upper!="11" && cycle->selected->lower!="11",
                    "Tab picked up an explicit 11");
        }
        app.rollPitchLinkGesture_={};
    }
    gear();select("Interval space");frame();frame();
    select("Prime limit");select("Subgroup");app.linkDraft_.subgroup="2.3.7.11";frame();frame();
    select("Apply");frame();
    require(linkCorrectionPrimes(app.linkSnap_)==std::vector<int>{7,11},"Excluded 5 returned via Common ratios");
    gear();select("Interval space");frame();frame();
    app.linkDraft_.subgroup="2,3,5,11";frame();frame();shot("00-primes");
    select("Apply");frame();
    require(linkCorrectionPrimes(app.linkSnap_)==std::vector<int>{5,11} &&
            pattern().fjs.primes==off.patterns.front().fjs.primes,"Shared subgroup was not applied or rewrote old project metadata");
    const auto noOrigin=doc;
    // Exercise every landing key, including enharmonics across C/B and
    // double accidentals on white and black keys.
    for(int k=60;k<72;++k) {
        const auto hz=440.*std::exp2((k-69+.2)/12.);
        require(fjsKey(hz,440.)==k && fjsLetter(fjsKeyName(k,false))==pitchClassName(k,false) &&
                fjsLetter(fjsKeyName(k,true))==pitchClassName(k,true),"Wrong chromatic FJS landing key");
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,hz,{}}};
        app.beginFjsLink(pattern(),"a",cell,true,{});
        require(app.fjsDraft_ && app.fjsDraft_->allSpellings,"Missing combined FJS picker");
        const auto &names=app.fjsDraft_->spellings;
        constexpr int offsets[]{0,2,4,5,7,9,11};
        int expected=0;
        for(int l=0;l<7;++l)for(int oct=3;oct<=5;++oct) {
            const int alt=k-12*(oct+1)-offsets[l];
            if(std::abs(alt)>2)continue;
            ++expected;
            require(std::ranges::count(names,FjsName{l,alt,oct})==1,"Missing or duplicate enharmonic spelling");
        }
        require(names.size()==std::size_t(expected),"Spelling from another key entered the list");
        app.fjsDraft_.reset();
    }
    const auto repeatWithShift=[&](int beat,const FjsName &expected) {
        const auto before=doc;
        const auto &src=pattern().notes.back();
        const auto id=src.id;
        const double hz=src.pitch.hz(doc.referenceHz);
        const auto from=noteBody(src);
        click({from.x+8,from.cy()});
        gui::Input in;
        in.mouse=position(Note{.start=Beat(beat),.pitch={PitchBinding::AbsoluteHz,480.,{}}},2);
        frame(in); // establish a previous hover well away from the source
        in.mods=gui::ModShift;frame(in);frame(in);
        locate(displayFjsName(font,expected),true);shot("01-shift");
        in.presses[0]=1;in.buttons[0]=true;frame(in);
        in.presses[0]=0;in.buttons[0]=false;in.releases[0]=1;frame(in);frame();frame();
        const auto &copy=pattern().notes.back();
        require(!app.fjsDraft_ && pattern().notes.size()==before.patterns.front().notes.size()+1 &&
                copy.pitchLinks.size()==1 && copy.pitchLinks.front().source==id &&
                copy.pitchLinks.front().interval==PitchLinkInterval{{{1,1}}} &&
                nearHz(copy.pitch.hz(doc.referenceHz),hz) &&
                FjsIndex(pattern()).find(copy.id)->spelling==expected,
                "Shift must repeat the exact source with its spelling and a 1/1 edge");
        key(gui::Key::Z,gui::ModCtrl);require(doc==before,"Undo of an FJS repeat changed its source");
    };
    {
        // C# -> white F key. E# upper 5 is a 5/4, distinct from F.
        pattern().notes.front().pitch.value=440.*std::exp2(-8./12.);
        setFjsOrigin(pattern(),"a",{0,1,4});
        app.refreshSaveState();frame();frame();
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,349.,{}}};
        click({from.x+8,from.cy()});click(position(cell,2));frame();frame();
        const FjsName third{2,1,4,"5"};
        require(app.fjsDraft_ && app.fjsDraft_->compact && app.fjsDraft_->allSpellings &&
                app.fjsDraft_->options.size()==15,"Missing F, E# or Gbb choices");
        const auto &opts=app.fjsDraft_->options;
        const auto natural=std::ranges::find(opts,FjsName{3,0,4},&FjsChoice::name);
        require(opts.front().name==third && opts.front().edge==PitchLinkInterval{{{5,4}}} &&
                std::abs(opts.front().offset-1200.*std::log2(80./81.))<1.e-7 &&
                natural!=opts.end() && natural->edge==PitchLinkInterval{{{8192,6561}}} &&
                !nearHz(natural->targetHz,opts.front().targetHz),"Common ratios mixed up E# upper 5 and F");
        locate("5/4",true);locate("G\uE264 [4]",true);shot("01-enharmonic");
        click(locate(">",true));frame();
        require(app.fjsDraft_->page==1 && !app.fjsDraft_->result,"Paging retained an invisible candidate");
        key(gui::Key::Down);
        require(app.fjsDraft_->selected==opts[7].name,"Down after manual paging jumped to the first page");
        click(locate("<",true));frame();
        for(int i=0;i<8;++i)key(gui::Key::Down);
        require(app.fjsDraft_->page==1 && app.fjsDraft_->selected==opts[7].name && !app.intervalAuditionUntil_,
                "Keyboard selection failed to follow the candidate page");
        click(locate("F [4]",true));frame();
        require(!app.fjsDraft_->allSpellings && !app.fjsDraft_->selected && app.fjsDraft_->options.size()==5 &&
                std::ranges::all_of(opts,[](const FjsChoice &c){return c.name.letter==3 && !c.name.accidental;}),
                "Explicit spelling filter left another spelling active");
        select("All spellings");key(gui::Key::Down);key(gui::Key::Enter);frame();
        const auto saved=parseProjectData(projectData(doc,false));
        const auto &part=saved.patterns.front();
        require(part.notes.size()==4 && FjsIndex(part).find(part.notes.back().id)->spelling==third &&
                part.notes.back().pitchLinks.front().interval==PitchLinkInterval{{{5,4}}},
                "White-key spelling did not survive reload");
        repeatWithShift(7,third);
        key(gui::Key::Z,gui::ModCtrl);
        doc=noOrigin;app.refreshSaveState();frame();frame();
    }
    {
        // Tab follows each written spelling even when the combined picker
        // sorts by ratio. The first Tab must be visible without a name change.
        const auto saved=app.linkSnap_.settings;
        auto settings=saved;
        settings.subgroup="2.3.5.7.11";
        app.linkSnap_=buildLinkSnap(settings);
        const auto from=noteBody(pattern().notes.front());
        const gui::Vec2 grip{from.x+8,from.cy()};
        const auto to=position(Note{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,311.12698,{}}},2);
        const auto tab=[&](bool held) {
            gui::Input in;in.mouse=to;in.buttons[0]=held;
            in.keys.push_back({gui::Key::Tab,0,false});frame(in);
            in.keys.clear();frame(in);
        };
        app.headlessAudio_=true;
        click(grip);pointer(to,false,0,0);pointer(to,false,0,0);
        locate(L("Tab to cycle"),true);
        auto previewId=checkLinkInstrument(to,app.rollPitchLinkGesture_.previewHz,0);
        require(app.rollPitchLinkGesture_.previewHz>0. && !app.rollPitchLinkGesture_.direct,
                "Hover did not preview the FJS base spelling before direct placement");
        for(int i=0;i<=21;++i) {
            tab(false);
            const int group=i%21/7,row=i%7;
            FjsName expected{1+group,group==0?1:-group,4};
            if(row)(row%2?expected.upper:expected.lower)=row<=2?"5":row<=4?"7":"11";
            locate(displayFjsName(font,expected),true);
            locate(std::to_string(i%21+1)+"/21",true);
            const auto &gesture=app.rollPitchLinkGesture_;
            require(!app.fjsDraft_ && doc==noOrigin && gesture.direct && gesture.tabDraft->candidate &&
                    nearHz(gesture.previewHz,gesture.tabDraft->candidate->targetHz),
                    "Tab preview differs from the candidate or edited the document");
            previewId=checkLinkInstrument(to,gesture.tabDraft->candidate->targetHz,previewId);
            if(!i)shot("tab-first");
            if(i==20)shot("tab-last");
        }
        // Only an actual key-down starts the delay. Ignore early OS repeats
        // and never catch up several steps after a slow frame.
        gui::Input hold;
        hold.mouse=to;
        hold.heldKeys[std::size_t(gui::Key::Tab)]=true;
        hold.keys.push_back({gui::Key::Tab,0,false});
        frame(hold);locate("2/21",true);
        hold.keys.front().repeat=true;
        time+=.3;frame(hold);locate("2/21",true);
        hold.keys.clear();
        time+=.2;frame(hold);locate("3/21",true);shot("tab-held");
        time+=.08;frame(hold);locate("3/21",true);
        time+=.06;frame(hold);locate("4/21",true);
        time+=.7;frame(hold);locate("5/21",true);
        time+=.10;frame(hold);locate("6/21",true);
        time+=.9;frame(hold);locate("7/21",true);
        time+=.05;frame(hold);locate("8/21",true);
        time+=2.;frame(hold);locate("9/21",true);
        time+=.03;frame(hold);locate("9/21",true);
        time+=.01;frame(hold);locate("10/21",true);
        hold.heldKeys={};frame(hold);
        time+=.6;frame(hold);locate("10/21",true);
        hold.heldKeys[std::size_t(gui::Key::Tab)]=true;
        hold.keys.push_back({gui::Key::Tab,0,false});
        frame(hold);hold.keys.clear();
        time+=.3;frame(hold);locate("11/21",true);
        time+=.2;frame(hold);locate("12/21",true);
        time+=.08;frame(hold);locate("12/21",true);
        hold.heldKeys={};frame(hold);
        require(!app.fjsDraft_ && doc==noOrigin && app.rollPitchLinkGesture_.previewHz>0.,
                "Held Tab lost the preview or edited the document");
        key(gui::Key::Escape);
        require(doc==noOrigin && app.rollPitchLinkGesture_.source.empty(),"Escape retained Tab state");
        require(!app.keyboardId_ && !app.linkPreviewId_,"Escape kept the FJS preview playing");
        app.headlessAudio_=false;
        pointer(grip,false,0,0);pointer(grip,true,1,0);pointer(to,true,0,0);
        tab(true);tab(true);
        const FjsName expected{1,1,4,"5"};
        locate(displayFjsName(font,expected),true);shot("tab-drag");
        pointer(to,false,0,1);frame();frame();
        require(!app.fjsDraft_ && pattern().notes.size()==4 &&
                FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==expected,
                "Tab drag did not commit the selected spelling directly");
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==noOrigin,"Undo did not remove the provisional Tab origin");
        click(grip);pointer(to,false,0,0);tab(false);
        click(to);frame();frame();
        require(!app.fjsDraft_ && pattern().notes.size()==4 &&
                FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==FjsName{1,1,4},
                "Click placement did not start a new cycle on D sharp");
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==noOrigin,"Undo did not restore click placement");
        app.linkSnap_=buildLinkSnap(saved);
    }
    {
        // Prime 13 used to be in a second group, excluding 13/8 from the
        // first comparison and repeating the unmodified name on both pages.
        auto settings=app.linkSnap_.settings;
        settings.subgroup="2.3.5.7.11.13";
        app.linkSnap_=buildLinkSnap(settings);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,415.,{}}};
        app.beginFjsLink(pattern(),"a",cell,true,{});
        frame();frame();
        const auto &draft=*app.fjsDraft_;
        require(draft.options.size()==9*draft.spellings.size() &&
                std::ranges::count(draft.options,FjsName{4,1,4},&FjsChoice::name)==1 &&
                std::ranges::any_of(draft.options,[](const FjsChoice &c){return c.edge==PitchLinkInterval{{{13,8}}};}),
                "Fourth prime was missing from the comparison or repeated the base name");
        key(gui::Key::Escape);frame();
        settings.subgroup="2.3.25.7.13/11";
        app.linkSnap_=buildLinkSnap(settings);
        app.beginFjsLink(pattern(),"a",cell,true,{});
        frame();frame();
        const auto &mixed=app.fjsDraft_->options;
        require(std::ranges::any_of(mixed,[](const auto &o){return o.name.upper=="25";}) &&
                std::ranges::any_of(mixed,[](const auto &o){return o.name.upper=="13" && o.name.lower=="11";}) &&
                std::ranges::none_of(mixed,[](const auto &o){return o.name.upper=="5" || o.name.lower=="5";}),
                "FJS split a rational correction");
        key(gui::Key::Escape);frame();
        settings.subgroup="2.3.5.11";
        app.linkSnap_=buildLinkSnap(settings);
    }
    // Without Common ratios, keep the original key and modifier order.
    gear();select("Snap to scale markers");select("Common ratios");select("Apply");frame();
    require(!app.linkSnap_.settings.ratios,"Common ratios was not disabled");
    // Use the rendered modifier's position relative to the letter, including
    // when two otherwise identical rows differ only by the vertical placement.
    const auto choiceAt=[&](std::string_view letter,std::string_view prime,bool upper) {
        for(const auto *list:gui.drawOrder() | std::views::reverse) {
            const gui::DrawCmd *base=nullptr;
            for(const auto &cmd:list->commands()) {
                if(cmd.type!=gui::DrawCmd::Text)continue;
                const auto text=std::string_view(list->textData()).substr(cmd.offset,cmd.count);
                if(base && text==prime && cmd.fontSize<base->fontSize &&
                   (upper?cmd.rect.cy()<base->rect.cy():cmd.rect.cy()>base->rect.cy()))
                    return gui::Vec2{base->rect.cx(),base->rect.cy()};
                base=text==letter?&cmd:nullptr;
            }
        }
        shot("missing-modifier");
        throw std::runtime_error("Missing FJS superscript or subscript");
    };
    const auto startOnA=[&] {
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,444.,{}}};
        const auto to=position(cell,2);
        click({from.x+8,from.cy()});
        pointer(to,false,0,0);pointer(to,false,0,0);
        locate("A [4]",true);shot("01-drag");
        click(to);frame();frame();
        require(app.fjsDraft_ && app.fjsDraft_->compact && app.fjsDraft_->needOrigin &&
                app.fjsDraft_->name==FjsName{} && nearHz(app.fjsDraft_->dropHz,440.) &&
                app.fjsDraft_->options.size()==5,"A key did not snap or ignored the prime subset");
        for(const auto *prime:{"5","11"})for(bool upper:{true,false})choiceAt("A",prime,upper);
        shot("01-picker");
    };
    startOnA();
    {
        const auto handle=locate("→",true);
        const auto before=choiceAt("A","5",true);
        const gui::Vec2 to{handle.x-115,handle.y-53};
        pointer(handle,false,0,0);pointer(handle,true,1,0);
        pointer(to,true,0,0);pointer(to,false,0,1);frame();
        const auto after=choiceAt("A","5",true);
        require(std::abs(after.x-before.x+115)<1 && std::abs(after.y-before.y+53)<1 &&
                app.fjsDraft_ && !app.fjsDraft_->selected && doc==noOrigin,
                "Dragging the picker did not move the rows or changed the draft");
        shot("01-picker-moved");
    }
    key(gui::Key::Down);key(gui::Key::Down);
    require(app.fjsDraft_ && app.fjsDraft_->result && app.fjsDraft_->selected==FjsName{5,0,4,"5"} &&
            nearHz(app.fjsDraft_->candidate->targetHz,256.*5/3) && doc==noOrigin && !app.intervalAuditionUntil_,
            "Silent selection of A upper 5 did not preserve the exact source");
    key(gui::Key::Escape);frame();
    require(!app.fjsDraft_ && doc==noOrigin,"Escape left a provisional source");
    // The source of the next edge is A^5, but the spelling origin is still C.
    // In particular the second ^5 must cancel the first one on that edge.
    {
        startOnA();
        click(choiceAt("A","5",true));frame();frame();
        require(!app.fjsDraft_ && pattern().notes.size()==4,"Could not start the FJS chain");
        const auto firstLink=doc;
        const auto rootId=pattern().notes.front().id;
        const auto aId=pattern().notes.back().id;
        const auto from=noteBody(pattern().notes.back());
        Note cell{.start=Beat(7),.pitch={PitchBinding::AbsoluteHz,330.,{}}};
        click({from.x+8,from.cy()});click(position(cell,2));frame();frame();
        require(app.fjsDraft_ && !app.fjsDraft_->needOrigin && app.fjsDraft_->origin==rootId &&
                app.fjsDraft_->source==aId && app.fjsDraft_->options.size()==5,
                "Continuing from A upper 5 replaced the C origin or lost its palette");
        for(const auto &choice:app.fjsDraft_->options) {
            const auto direct=fjsInterval(fjsIdentity(FjsName{}),fjsIdentity(choice.name));
            require(choice.error.empty() && nearHz(choice.targetHz,pitchLinkedFrequency(256.,direct)),
                    "A chained candidate differs from a direct link from C");
        }
        shot("01-chain-choices");
        choiceAt("E","5",true);
        key(gui::Key::Down);key(gui::Key::Down);key(gui::Key::Enter);frame();
        require(!app.fjsDraft_ && pattern().notes.size()==5,"Could not commit the second FJS link");
        const auto path=output/"fjs-chain.cwv";
        saveProject(doc,path);
        const auto reopened=loadProject(path);
        const auto &chain=reopened.patterns.front();
        const auto &a=chain.notes[3],&e=chain.notes[4];
        const FjsIndex index(chain);
        require(reopened==doc && chain.notes[0].fjsOrigin && !a.fjsOrigin && !e.fjsOrigin &&
                index.find(a.id)->origin==rootId && index.find(e.id)->origin==rootId &&
                index.find(e.id)->spelling==FjsName{2,0,4,"5"} &&
                nearHz(a.pitch.hz(reopened.referenceHz),256.*5/3) && nearHz(e.pitch.hz(reopened.referenceHz),320.) &&
                e.pitchLinks.size()==1 && e.pitchLinks[0].source==aId &&
                e.pitchLinks[0].interval==PitchLinkInterval{{{3,4}}},
                "Saved C -> A upper 5 -> E upper 5 lost its root, spelling or directed ratio");
        app.rollPitchLinkLabelArrows_=false;frame();
        locate("5/4",true);shot("01-chain");
        repeatWithShift(9,{2,0,4,"5"});
        key(gui::Key::Z,gui::ModCtrl);
        require(doc==firstLink,"Undoing the second link changed the root or the first link");
        key(gui::Key::Z,gui::ModCtrl);
        require(doc==noOrigin,"Undoing the chain left a provisional origin");
    }
    {
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,392.,{}}};
        click({from.x+8,from.cy()});click(position(cell,2));frame();frame();
        click(choiceAt("G","5",true));frame();frame();
        require(!app.fjsDraft_ && !pattern().fjs.expandExpressions &&
                linkInput(pattern().notes.back().pitchLinks.at(0).interval)=="40/27",
                "Expanded FJS labels changed the authored ratio");
        const auto reduced=doc;
        locate("40/27",true);shot("01-reduced");
        gear();select("Expand expressions");select("Cancel");frame();
        require(doc==reduced,"Cancelling toggled FJS expressions");
        locate("40/27",true);
        gear();select("Expand expressions");select("Apply");frame();frame();
        require(pattern().fjs.expandExpressions && fjsMetadataOnly(reduced,doc),
                "Expression switch must only affect this pattern's labels");
        app.rollPitchLinkLabelArrows_=true;frame();
        locate("↑ 3/2 × ↓ 81/80",true);
        app.rollPitchLinkLabelArrows_=false;frame();
        locate("3/2*80/81",true);shot("01-expanded");
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==reduced,"Undo did not restore the reduced FJS ratio");
        locate("40/27",true);
        key(gui::Key::Z,gui::ModCtrl);frame();
        require(doc==noOrigin,"Undoing the expanded link left a provisional origin");
    }
    {
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,370.,{}}};
        click({from.x+8,from.cy()});click(position(cell,2));frame();frame();
        require(font.hasPitchSymbols() && displayFjsName(font,FjsName{1,2,4,"5"})=="D\uE263⁵ [4]" &&
                displayFjsName(font,FjsName{4,-2,4,"","11"})=="G\uE264₁₁ [4]" &&
                font.glyph(0x2075,16).y0<font.glyph(0x2085,16).y0,
                "FJS accidentals did not preserve double signs and correction primes");
        locate("F\uE262 [4]",true);click(locate("G\uE260 [4]",true));frame();frame();
        require(app.fjsDraft_ && app.fjsDraft_->compact && app.fjsDraft_->base==FjsName{4,-1,4},
                "Compact picker did not distinguish F# and Gb");
        shot("01-black-key");
        select("Advanced");frame();frame();
        require(app.fjsDraft_ && !app.fjsDraft_->compact && app.fjsDraft_->base==FjsName{4,-1,4},
                "Advanced picker lost the selected spelling");
        key(gui::Key::Escape);frame();
        require(!app.fjsDraft_ && doc==noOrigin,"Cancelling advanced picker changed the project");
    }
    if(std::ranges::find(app.themePacks_,"skeuomorphism",&ThemePack::id)!=app.themePacks_.end()) {
        const auto theme=app.uiThemeChoice_;
        app.setUiTheme("skeuomorphism",false);frame();frame();
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(5),.pitch={PitchBinding::AbsoluteHz,349.,{}}};
        click({from.x+8,from.cy()});click(position(cell,2));frame();frame();
        shot("01-picker-wood");
        select("Advanced");frame();frame();
        locate("E\uE262 [4]",true);locate("G\uE264 [4]",true);
        shot("01-advanced-wood");
        select("Edit FJS origin");frame();frame();shot("01-origin-wood");
        key(gui::Key::Escape);frame();
        require(!app.fjsDraft_ && doc==noOrigin,"Origin editing changed the cancelled chain");
        app.setUiTheme(theme,false);frame();frame();
    }
    startOnA();
    click(choiceAt("A","11",false));frame();frame();
    require(!app.fjsDraft_ && pattern().notes.size()==4 && pattern().notes[0].fjsOrigin &&
            FjsIndex(pattern()).find(pattern().notes.back().id)->spelling==FjsName{5,0,4,"","11"},
            "Quick pick did not commit the chosen FJS identity");
    shot("01-picked");
    key(gui::Key::Z,gui::ModCtrl);
    require(doc==noOrigin,"Undo did not remove both the new origin and note");
    gear();select("Interval space");frame();frame();
    app.linkDraft_.subgroup="2.3.5.7.13";frame();select("Apply");frame();
    const auto start=doc;
    begin(pattern().notes[0],pattern().notes[1]);
    require(app.fjsDraft_->needOrigin && app.fjsDraft_->name==FjsName{},"Offer C4 for the first source");
    require(app.fjsDraft_->confirmOrigin,"First link required a separate origin step");
    select("Edit FJS origin");frame();
    shot("01-origin");
    select("Next");frame();frame();shot("02-choices");
    require(app.fjsDraft_->options.size()==7 && app.fjsDraft_->base.letter==2,"Expected 7 E candidates");
    key(gui::Key::Down);key(gui::Key::Down);key(gui::Key::Up);key(gui::Key::Right);
    const auto &draft=*app.fjsDraft_;
    shot("03-compare");
    if(!draft.result)throw std::runtime_error("FJS could not connect the two notes. "+draft.error);
    require(doc==start && !app.intervalAuditionUntil_ && draft.candidate && draft.candidate->name.upper=="5" &&
            nearHz(draft.candidate->targetHz,320.) && draft.result->notes[1].pitchLinks.size()==1,
            "Arrow keys must select 5/4 without auditioning or editing the project");
    select("Compound");frame();shot("04-compound");
    key(gui::Key::Escape);
    require(!app.fjsDraft_ && doc==start,"Cancelling left a provisional origin, link or note");
    begin(pattern().notes[0],pattern().notes[1]);
    click(locate("5/4",true));frame();
    require(app.fjsDraft_->result.has_value(),"Clicking a candidate must select it");
    key(gui::Key::Enter);frame();
    require(!app.fjsDraft_ && pattern().notes.size()==3 && pattern().notes[0].fjsOrigin &&
            FjsIndex(pattern()).find("b")->spelling==FjsName{2,0,4,"5"},"FJS link did not commit");
    shot("05-linked");
    const auto linked=doc;
    key(gui::Key::Z,gui::ModCtrl);
    require(doc==start,"Undo did not revert both link and provisional origin");
    key(gui::Key::Y,gui::ModCtrl);
    require(doc==linked,"Redo did not restore FJS identities");
    // A new target in empty space must remain temporary until explicitly confirmed.
    const auto body=noteBody(pattern().notes[0]);
    auto blank=position(pattern().notes[1],0);blank.x+=app.beatWidth_*2.5f;
    click({body.x+8,body.cy()});click(blank);frame();frame();
    require(app.fjsDraft_ && app.fjsDraft_->create && !app.fjsDraft_->needOrigin,"FJS blank drop lost the source");
    key(gui::Key::Escape);frame();
    require(doc==linked,"Esc left an extra note");
    setSpelling("Standard names");
    require(!pattern().fjs.enabled && pattern().notes==linked.patterns[0].notes,"Hiding FJS changed notes");
    setSpelling("FJS");

    Marker marker{.id="test-tuning",.type="scale",.label="12 EDO",.scaleId="tuning",.scaleRoot=0,
                  .scaleGrid=PatternPitchGrid{.edo=12},.scaleRootOctave=4};
    doc.markers={marker};
    const auto untouched=doc;
    {
        frame();frame();
        const auto noteText=[&](const Note &note) {
            const auto box=noteBody(note);
            std::string text;
            for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
                if(cmd.type==gui::DrawCmd::Text && box.contains(cmd.rect.x+1,cmd.rect.cy()))
                    text+=std::string_view(list->textData()).substr(cmd.offset,cmd.count);
            return text;
        };
        std::vector<std::string> spellings;
        for(const auto &note:pattern().notes)spellings.push_back(noteText(note));
        require(!spellings[0].empty() && !spellings[1].empty() && spellings[2].ends_with("Hz"),
                "Expected linked spellings and an unnamed frequency while linking");
        select("Pitch Linking");
        require(!app.rollPitchLinkMode_ && doc==untouched,"Leaving linking changed the pattern");
        shot("05-marker-names");
        auto &rows=app.keyboardRowsFor(nullptr,&doc.markers.front());
        for(const auto &note:pattern().notes)
            require(noteText(note)==displayPitch(font,rows,note.pitch.hz(doc.referenceHz)),
                    "Leaving FJS linking did not restore the marker's note labels");
        select("Pitch Linking");
        require(app.manualLinkMode() && doc==untouched,"Resuming linking changed the pattern");
        for(std::size_t i=0;i<spellings.size();++i)
            require(noteText(pattern().notes[i])==spellings[i],"Resuming linking lost an FJS spelling");
    }
    app.markerDraft_=AppShell::MarkerDraft{marker,{}, {},true};
    frame();frame();frame();
    click(locate(std::string(L("Off"))+"   …"));frame();frame();
    const auto openRtt=[&](bool capture=false) {
        auto at=locate(L("Common mappings"),true);
        at.x+=195.f;
        click(at);frame();frame();
        require(gui.popupOpen(),"RTT launcher must be in the mapping menu");
        gui::Input wheel;wheel.mouse={at.x,at.y+56};wheel.wheel.y=-20;
        frame(wheel);frame();
        if(capture)shot("06-mapping-menu");
        select("Build from constraints...");frame();frame();
        require(bool(app.markerDraft_->mappingPage->rtt),"Mapping menu did not open RTT");
    };
    const auto checkCancel=[&] {
        const auto &before=*app.markerDraft_->mappingPage;
        const auto method=before.method;
        const auto settings=before.settings;
        const auto saved=doc;
        openRtt();
        select("Cancel");frame();frame();
        const auto &after=*app.markerDraft_->mappingPage;
        require(!after.rtt && after.method==method && after.settings==settings && doc==saved,
                "Cancelling the constraint editor changed the chosen mapping");
    };
    select("Labels only");frame();frame();
    const auto previousTheme=app.uiThemeChoice_;
    if(std::ranges::find(app.themePacks_,"skeuomorphism",&ThemePack::id)!=app.themePacks_.end()) {
        app.setUiTheme("skeuomorphism",false);frame();frame();
    }
    shot("06-mapping");
    openRtt(true);shot("06-ji-wood");
    select("Show integer matrix");frame();frame();
    require(app.markerDraft_->mappingPage->rtt->showMatrix,"RTT matrix switch did not open");
    select("Cancel");frame();frame();
    app.setUiTheme(previousTheme,false);frame();frame();
    checkCancel();
    {
        auto &work=*app.markerDraft_->mappingPage;
        const auto saved=work.basis;
        work.basis="2.3.5^2.7.13/11";
        openRtt();
        select("Copy current RTT");frame();frame();
        auto &editor=*work.rtt;
        require(editor.basis=="2.3.25.7.13/11" && editor.draft.matrix.front().size()==5 &&
                editor.original && nearHz(editor.current("25/16"),mapInterval(*editor.original,{{2,-4},{5,2}}).cents),
                "RTT copy changed the rational basis or its tuning");
        locate("25/16",true);locate("13/11",true);shot("06-subgroup-copy");
        select("Reset tuning to JI");frame();frame();
        require(editor.basis=="2.3.25.7.13/11" && nearHz(editor.current("25/16"),1200.*std::log2(25./16)),
                "Reset replaced the subgroup");
        editor.basis="2.3.5.25";select("Update basis");frame();frame();
        require(!editor.error.empty() && editor.draft.subgroup=="2.3.25.7.13/11","Dependent basis committed");
        editor.basis="3.5.7";select("Update basis");frame();frame();
        require(editor.draft.subgroup=="3.5.7" && rtt::inspect(editor.draft).rank==3,"Octaveless subgroup");
        select("Cancel");frame();frame();
        work.basis=saved;
    }
    select("Use for nominal links");frame();frame();
    openRtt();
    auto &page=*app.markerDraft_->mappingPage;
    require(page.rtt && rtt::inspect(page.rtt->draft).rank==3,"New JI constraint editor");
    shot("06-ji");
    select("Lock octave");frame();frame();
    require(rtt::inspect(page.rtt->draft).free==2,"Octave lock");
    select("Temper");frame();frame();
    require(rtt::inspect(page.rtt->draft).rank==2 && rtt::inspect(page.rtt->draft).free==1,"Temper 81/80");
    select("700¢");frame();frame();
    require(nearHz(page.rtt->current("5/4"),400.),"700 cents must map 5/4 to 400");
    select("Quarter-comma");frame();frame();
    require(nearHz(page.rtt->current("5/4"),1200.*std::log2(1.25)),"Quarter-comma rounded an exact third");
    shot("07-meantone");
    select("Undo");frame();frame();
    require(nearHz(page.rtt->current("5/4"),400.) && doc==untouched,"Local undo escaped RTT draft");
    select("Use tuning");frame();frame();
    require(!page.rtt && page.constrained && doc==untouched,"RTT draft must wait for Apply");
    shot("08-staged");
    select("Use mapping");frame();frame();
    select("Apply");frame();frame();
    if(app.markerDraft_ && app.markerDraft_->review){select("Apply");frame();frame();}
    require(!app.markerDraft_ && !doc.intervalMappings.empty() && doc.intervalMappings.front().constraints &&
            nearHz(pattern().notes[1].pitch.hz(doc.referenceHz),320.),"RTT changed an exact link");
    pattern().notes[2].pitch.value=322.;
    frame();frame();
    begin(pattern().notes[0],pattern().notes[2]);
    require(app.fjsDraft_->follow,"Target-onset mapping was ignored by FJS");
    key(gui::Key::Right);key(gui::Key::Right);frame();shot("09-follow");
    locate(L("Same pitch"),true);
    key(gui::Key::Right);key(gui::Key::Right);frame();
    require(app.fjsDraft_->selected==FjsName{2,0,4},"Arrow navigation must skip unavailable correction primes");
    key(gui::Key::Right);frame();
    if(!app.fjsDraft_->result)throw std::runtime_error("Follow FJS. "+app.fjsDraft_->error);
    require(nearHz(app.fjsDraft_->candidate->targetHz,256.*std::exp2(1./3.)),"Wrong mapped audition pitch");
    select("Write link");frame();frame();
    const auto &last=pattern().notes.at(2);
    require(last.pitchLinks.size()==1 && last.pitchLinks.front().nominal &&
            nearHz(last.pitch.hz(doc.referenceHz),256.*std::exp2(1./3.)) &&
            FjsIndex(pattern()).find("c")->spelling==FjsName{2,0,4,"5"},"Nominal identity was replaced by actual frequency");
    shot("10-exact-and-nominal");
    require(parseProjectData(projectData(doc,false))==doc,"Combined FJS and RTT project did not round trip");

    // Select different spellings on the same black key through real blank
    // drops. They sound alike now but must split when the fifth changes.
    gear();select("Common ratios");select("Apply");frame();
    const auto black=[&](int beat,const char *name) {
        const auto from=noteBody(pattern().notes[0]);
        Note cell{.start=Beat(beat),.pitch={PitchBinding::AbsoluteHz,256.*std::sqrt(2.),{}}};
        click({from.x+8,from.cy()});click(position(cell,2.f));frame();frame();
        require(app.fjsDraft_ && app.fjsDraft_->create && app.fjsDraft_->follow,"Black key must use the marker");
        const auto &rows=app.fjsDraft_->options;
        const auto sharp=std::ranges::find(rows,FjsName{3,1,4},&FjsChoice::name);
        const auto flat=std::ranges::find(rows,FjsName{4,-1,4},&FjsChoice::name);
        require(app.fjsDraft_->allSpellings && sharp!=rows.end() && flat!=rows.end() &&
                sharp->error.empty() && flat->error.empty() && nearHz(sharp->targetHz,flat->targetHz) &&
                sharp->edge!=flat->edge,"RTT collapsed enharmonic rows at the same frequency");
        shot("11-enharmonic-rtt");
        locate("F\uE262 [4]",true);locate("G\uE260 [4]",true);
        click(locate(std::string_view(name)=="F# [4]"?"F\uE262 [4]":"G\uE260 [4]",true));frame();
        for(std::size_t i=0;i<rows.size();++i) {
            key(gui::Key::Right);
            if(app.fjsDraft_->selected && fjsText(*app.fjsDraft_->selected)==name)break;
        }
        frame();
        require(app.fjsDraft_->result && nearHz(app.fjsDraft_->candidate->targetHz,256.*std::sqrt(2.)),
                "The two black-key spellings should currently coincide");
        select("Write link");frame();frame();
        require(!app.fjsDraft_ && fjsText(*FjsIndex(pattern()).find(pattern().notes.back().id)->spelling)==name,
                "The chosen black-key spelling was lost");
    };
    black(5,"F# [4]");black(6,"Gb [4]");
    repeatWithShift(7,{4,-1,4});
    const auto pair=doc;
    require(pattern().notes.size()==5 && parseProjectData(projectData(pair,false))==pair,"Equal-Hz spellings failed to save");
    const auto &activeMarker=doc.markers.front();
    app.markerDraft_=AppShell::MarkerDraft{activeMarker,{}, {},true};
    frame();frame();frame();
    click(locate(L("Use for nominal links")));frame();frame();
    checkCancel();
    openRtt();
    auto &retune=*app.markerDraft_->mappingPage;
    require(retune.rtt && retune.rtt->draft.constraints &&
            retune.rtt->draft.constraints->commas.size()==1,"Opening constraints lost the original kernel");
    select("18\\31");frame();frame();
    select("Review affected links");frame();frame();frame();
    require(retune.rtt->impact && !retune.rtt->impact->conflicts &&
            retune.rtt->impact->pitches.size()==3 && doc==pair,"The draft must list only three retuned targets");
    const auto &rows=retune.rtt->impact->pitches;
    require(rows[1].description.find("F# [4]")!=std::string::npos &&
            rows[2].description.find("Gb [4]")!=std::string::npos && rows[1].id!=rows[2].id,
            "Retune review merged or mislabelled two equal input frequencies");
    shot("11-retune");
    select("Use tuning");frame();frame();select("Use mapping");frame();frame();
    select("Apply");frame();frame();
    require(app.markerDraft_ && app.markerDraft_->review && doc==pair,"Retune bypassed review");
    select("Apply");frame();frame();
    require(!app.markerDraft_ && pattern().notes.size()==5,"Retune failed");
    const auto &after=pattern().notes;
    const FjsIndex spellings(pattern());
    require(nearHz(after[3].pitch.hz(doc.referenceHz),256.*std::exp2(15./31.)) &&
            nearHz(after[4].pitch.hz(doc.referenceHz),256.*std::exp2(16./31.)) &&
            spellings.find(after[3].id)->spelling==FjsName{3,1,4} &&
            spellings.find(after[4].id)->spelling==FjsName{4,-1,4} &&
            nearHz(after[1].pitch.hz(doc.referenceHz),320.),"31-EDO failed to separate F# and Gb, or changed exact 5/4");
    shot("12-separated");
    const auto separated=doc;
    key(gui::Key::Z,gui::ModCtrl);
    require(doc==pair,"One undo must restore both unisons and their identities");
    key(gui::Key::Y,gui::ModCtrl);
    require(doc==separated && parseProjectData(projectData(doc,false))==doc,"Retuned spellings did not survive redo and reload");
    // With the same 12-key grid, drops on the two separated pitches should
    // rank differently. Both names must remain explicitly selectable.
    for(int i:{3,4}) {
        auto cell=pattern().notes[i];
        cell.start=Beat(7);
        app.beginFjsLink(pattern(),"a",cell,true,{});
        frame();frame();
        require(app.fjsDraft_ && app.fjsDraft_->base==(i==3?FjsName{3,1,4}:FjsName{4,-1,4}),
                "RTT spelling suggestions ignored the new fifth");
        locate("F\uE262 [4]",true);locate("G\uE260 [4]",true);
        key(gui::Key::Escape);frame();
        require(doc==separated,"Inspecting a drop changed the retuned pitches");
    }
    // Force the asynchronous path. A second edit keeps the same pattern
    // ID and note storage; only the revision may decide which result wins.
    for(int i=0;i<2400;++i)
        pattern().notes.push_back(Note{.id="unrelated-"+std::to_string(i),.start=Beat(20+i)});
    app.refreshSaveState();frame();
    require(app.fjsJob_ || (app.fjsUi_ && app.fjsUi_->index),"A large FJS graph was not scheduled");
    setFjsOrigin(pattern(),"a",{4,0,4});
    app.refreshSaveState();frame();
    for(int i=0;i<3 && app.fjsJob_;++i) {
        require(app.fjsJob_->result.wait_for(std::chrono::seconds(4))==std::future_status::ready,
                "Background FJS calculation stalled");
        frame();
    }
    require(app.fjsUi_ && app.fjsUi_->index && app.fjsUi_->index->find("a")->spelling==FjsName{4,0,4},
            "A stale spelling pass overwrote the latest root");
    return 0;
}
