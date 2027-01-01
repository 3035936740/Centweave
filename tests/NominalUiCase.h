// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Uses the same real piano-roll events and software renderer as pitch-linking.
if(nominalCase || fjsCase) {
    auto L=[&](const char *s){return localized(s,language);};
    const auto shot=[&](const char *name) {
        renderer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
        gui::writePng(surface,output/(std::string(name)+".png"));
    };
    const auto locate=[&](std::string_view part,bool exact=false) {
        for(const auto *list:gui.drawOrder() | std::views::reverse)for(const auto &cmd:list->commands()) {
            if(cmd.type!=gui::DrawCmd::Text)continue;
            const auto content=std::string_view(list->textData()).substr(cmd.offset,cmd.count);
            if(exact?content==part:content.find(part)!=std::string_view::npos)
                return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};
        }
        shot("missing-control");
        throw std::runtime_error("Missing control: "+std::string(part));
    };
    const auto select=[&](const char *name){click(locate(L(name),true));frame();};
    auto &doc=app.document_;
#include "FjsRttUiCase.h"
    notes.resize(1);notes[0].pitch.value=440.;
    app.lowMidi_=65;app.highMidi_=82;app.rollPitchLinkLabelArrows_=false;
    Marker marker{.id="test-tuning",.type="scale",.label="31 EDO",.scaleId="tuning",.scaleRoot=9,
                  .scaleGrid=PatternPitchGrid{.edo=31},.scaleRootOctave=4};
    marker.scaleGrid->scale.rootCents=0.;
    doc.markers={marker};
    app.markerDraft_=AppShell::MarkerDraft{marker,{}, {},true};
    frame();frame();frame();shot("marker");
    click(locate(std::string(L("Off"))+"   …"));frame();frame();
    require(app.markerDraft_ && app.markerDraft_->mappingPage,"Interval mapping page did not open");
    select("Use for nominal links");
    select("Snap only to this marker grid");
    shot("rule");
    select("About");frame();frame();
    locate("386.314");locate("Odd limit",true);shot("mapping-about");
    select("Back");frame();frame();
    select("Automatic");frame();shot("methods");
    select("RTT  ·  Sensi");frame();frame();
    locate("2.3.5.7.13");locate("91/90");shot("rtt");
    auto &draft=*app.markerDraft_->mappingPage;
    require(draft.settings.snap.primeLimit==13,"The Sensi basis was clipped to 7-limit");
    const auto typeNumber=[&](const char *shown,const char *newValue) {
        const auto field=locate(shown,true);
        doublePort(field);
        key(gui::Key::A,gui::ModCtrl);
        gui::Input typed;typed.text=newValue;frame(typed);frame();
        key(gui::Key::Enter);frame();frame();
    };
    select("RTT  ·  Sensi");select("RTT  ·  Marvel");frame();frame();
    typeNumber("700.622200 ¢","698.123456");
    typeNumber("383.854000 ¢","387.234567");
    require(draft.settings.snap.primeLimit==7,"Marvel did not pick its own prime basis");
    require(draft.generators==std::vector<double>{1200.,698.123456,387.234567},
            "The two RTT fields were not independent");
    shot("marvel");
    select("Reset generators");frame();
    require(draft.generators.empty(),"Reset did not clear overrides");
    locate("700.622200");locate("383.854000");
    select("RTT  ·  Marvel");select("JI subgroup · tolerance");frame();frame();
    require(draft.basis=="2.3.5.7.11" && draft.settings.snap.primeLimit==11 &&
            draft.settings.snap.oddLimit==15 && draft.settings.snap.recognitionCents==16.,"JI defaults");
    shot("subgroup");
    typeNumber("16.000 ¢","9.75");
    select("JI subgroup · tolerance");select("Odd limit · tolerance");frame();frame();
    require(draft.settings.snap.oddLimit==11 && draft.settings.snap.primeLimit>=511 &&
            draft.settings.snap.recognitionCents==16.,"Odd limit inherited the subgroup filter");
    locate(L("Reset matching defaults"));shot("odd");
    select("Odd limit · tolerance");select("JI subgroup · tolerance");
    require(draft.settings.snap.recognitionCents==9.75,"Lost manual tolerance within the dialog");
    select("Reset matching defaults");
    require(draft.settings.snap.recognitionCents==16.,"Matching reset failed");
    select("JI subgroup · tolerance");select("Automatic");
    require(draft.settings.snap.recognitionCents==2.5,"EDO should keep its separate tolerance");
    select("Candidate limits");
    draft.primeSubset="2.3.7.11";frame();frame();
    locate(L("Subgroup filter"));shot("limits");
    select("Preview candidates");frame();frame();
    require(draft.preview && std::ranges::any_of(draft.rows,[](const auto &row){
        return std::ranges::any_of(row.choices,[](const auto &c){return c.ratio==TuningRatio{11,8};});
    }),"Missing 11/8 after extending the default mapping");
    select("Candidate limits");frame();frame();
    select("31 EDO example · 7-limit");
    frame();frame();
    auto &page=*app.markerDraft_->mappingPage;
    require(page.preview && page.rows.size()==31 && page.rows[5].choices.size()==3 &&
            std::ranges::count_if(page.rows,[](const auto &hit){return !hit.choices.empty();})==23,
            "31 EDO preview lost candidates");
    shot("table");
    select("Use mapping");select("Apply");
    require(!app.markerDraft_ && doc.markers[0].mapping.get().snap.gridOnly,"Marker settings were not committed");
    frame();frame();shot("roll");
    const auto fromHead=[&](int index) {
        const auto r=noteBody(doc.patterns[0].notes[index]);
        click({r.x+9,r.cy()});
        require(!app.rollPitchLinkGesture_.source.empty(),"No pitch link drag at source");
    };
    const auto aim=[&](int beat,int degree,int divisions) {
        Note goal{.start=Beat(beat),.pitch={PitchBinding::AbsoluteHz,440.*std::exp2(double(degree)/divisions),{}}};
        const auto dest=position(goal,1.f);
        pointer(dest,false,0,0);pointer(dest,false,0,0);
        return dest;
    };
    // Cross a marker in a single gesture. The old snap target must not
    // stick to the pointer, even on the way back to the original marker.
    {
        auto second=doc.markers.front();
        second.id="other";second.at=Beat(4);second.label="34 EDO";second.scaleGrid->edo=34;
        auto map=edoMapping(34);map.id="next";
        auto local=second.mapping.get();local.scheme=map.id;
        reconcileSpellings(local,*second.scaleGrid);second.mapping.set(local);
        doc.markers.push_back(second);doc.intervalMappings.push_back(map);frame();frame();
        fromHead(0);
        aim(3,18,31);locate("18/31");
        aim(5,20,34);locate("20/34");shot("cross-marker");
        aim(3,18,31);locate("18/31");
        key(gui::Key::Escape);
        require(app.rollPitchLinkGesture_.source.empty() && doc.patterns.front().notes.size()==1,
                "Cancelled cross-marker preview changed the pattern");
        doc.markers.pop_back();doc.intervalMappings.pop_back();frame();frame();
    }
    fromHead(0);
    auto place=aim(3,18,31);
    shot("fifth");
    locate("≈3/2");
    click(place);frame();
    const auto &p=doc.patterns.front();
    require(p.notes.size()==2 && p.notes.back().pitchLinks.size()==1 && p.notes.back().pitchLinks[0].nominal &&
        nominalLabel(p.notes.back().pitchLinks[0],false)=="~3/2","Dropping the fifth did not bind its unique spelling");
    fromHead(0);click(aim(4,5,31));frame();frame();
    shot("choices");
    require(gui.popupOpen() && app.rollPitchLinkEditor_.nominal && app.rollPitchLinkEditor_.nominal->choosing,
        "An ambiguous note was silently assigned");
    click(locate("~9/8"));frame();
    select("Remember this choice for this marker");
    select("Apply");frame();frame();
    require(!gui.popupOpen() && doc.patterns[0].notes.size()==3 &&
        doc.markers[0].mapping.get().snap.preferredByStep.at(5)==TuningRatio{9,8},"Remembering a spelling failed");
    fromHead(2);place=aim(5,23,31);shot("directed");locate("≈3/2");click(place);frame();
    require(doc.patterns[0].notes.size()==4 && nominalLabel(doc.patterns[0].notes.back().pitchLinks.at(0),false)=="~3/2",
            "Step five to step 23 used a root-relative interval");
    const auto before=doc;
    app.markerDraft_=AppShell::MarkerDraft{doc.markers[0],{}, {},true};
    app.openMappingPage(*app.markerDraft_,intervalPitchGrid(doc.markers[0]));
    frame();frame();frame();
    select("Patent Val");select("RTT  ·  Sensi");
    require(app.markerDraft_->mappingPage->settings.snap.primeLimit==7,"Overrode the marker's saved prime limit");
    select("Preview candidates");frame();
    require(app.markerDraft_->mappingPage->preview &&
            app.markerDraft_->mappingPage->settings.snap.preferredByStep.at(5)==TuningRatio{9,8},
            "Preview discarded the original spelling preference");
    select("Cancel");select("Cancel");frame();
    require(!app.markerDraft_ && doc==before,"Cancelled preview changed the marker");
    app.markerDraft_=AppShell::MarkerDraft{doc.markers[0],{}, {},true};
    app.markerDraft_->value.scaleGrid->edo=34;
    frame();frame();frame();
    select("Apply");frame();frame();shot("impact");
    require(doc==before && app.markerDraft_ && app.markerDraft_->review &&
        app.markerDraft_->review->impact.changes.size()==3 && !app.markerDraft_->review->impact.conflicts,
        "Mapping edit changed the live document before review");
    select("Apply");frame();
    require(!app.markerDraft_ && std::abs(hzToCents(doc.patterns[0].notes[2].pitch.hz(440.),440.)-7200./34.)<1.e-6,
        "Accepted mapping did not project the old spelling");
    app.restoreHistory(false);frame();
    require(doc==before,"Mapping edit was not a single undo");
    app.restoreHistory(true);frame();
    require(doc.markers[0].scaleGrid->edo==34,"Mapping redo failed");
    validateResolvedLinks(doc);
    shot("changed");

    // Exercise structured input through the same editable field as an ordinary ratio.
    const auto &target=doc.patterns.front().notes[1];
    const auto body=noteBody(target);
    doublePort({target.pitchLinks.front().endpoints.targetTail?body.right()-8:body.x+9,body.cy()});
    const auto &editor=app.rollPitchLinkEditor_;
    require(gui.popupOpen() && editor.nominal && editor.nominal->enabled && editor.value=="3/2",
            "Double-click did not restore the nominal spelling");
    const auto replaceInterval=[&](const char *value){
        click(locate(editor.value,true));key(gui::Key::A,gui::ModCtrl);
        gui::Input typed;typed.text=value;frame(typed);frame();frame();
    };
    const auto unmoved=doc;
    replaceInterval("~400c");
    select("Apply");
    require(gui.popupOpen() && doc==unmoved,"A cents-only value created a nominal link");
    replaceInterval("~11/8");
    select("Apply");
    require(gui.popupOpen() && doc==unmoved,"An unavailable prime was silently remapped");
    replaceInterval("~5/4");
    const auto verifyThird=[&](int kind) {
        require(editor.kind==kind && editor.nominal->enabled && editor.nominal->displayedCents &&
                std::abs(*editor.nominal->displayedCents-13200./34.)<1.e-6,"Typed nominal third lost its mapping");
    };
    verifyThird(0);
    replaceInterval("~[-2 0 1⟩");
    verifyThird(2);shot("monzo");
    select("Apply");
    require(!gui.popupOpen() && nominalLabel(doc.patterns.front().notes[1].pitchLinks.front(),false)=="~5/4",
            "Monzo did not commit as a nominal interval");
    app.saveTo(output/"follow.cwv");
    const auto openDocument=doc;
    const auto saved=app.savedDocument_;
    const auto projectPath=app.projectPath_;
    bool guard=false;
    try {app.saveTo(output/"follow.cwv",true);}catch(const std::invalid_argument &){guard=true;}
    require(guard,"A fixed copy could overwrite the active project");
    app.saveTo(output/"fixed-copy.cwv",true);
    const auto follow=loadProject(output/"follow.cwv");
    const auto fixed=loadProject(output/"fixed-copy.cwv");
    require(doc==openDocument && saved==app.savedDocument_ && projectPath==app.projectPath_ &&
            hasNominalLinks(follow.patterns.front()) && !hasIntervalMappings(fixed) &&
            !hasNominalLinks(fixed.patterns.front()),"Saving a fixed copy changed the active mapping");
    for(const auto &note:follow.patterns.front().notes) {
        const auto &copy=fixed.patterns.front().notes;
        const auto it=std::ranges::find(copy,note.id,&Note::id);
        require(it!=copy.end() && std::abs(it->pitch.hz(440.)-note.pitch.hz(440.))<1.e-8,
                "Saving a fixed copy retuned a note");
    }
    // A rank recipe defines a finite set of pitches, not a prime mapping.
    // Exercise automatic tolerance matching, then choose a specific RTT.
    doc.patterns.front().notes.resize(1);
    doc.intervalMappings.clear();
    const auto specs=scaleBuilderSpecs();
    const auto index=std::ranges::find(specs,rankScale::name,&ScaleBuilderSpec::name)-specs.begin();
    const auto setGenerator=[&](Marker &mark,const char *generator) {
        mark.scaleBuildSource=ScaleBuildSource{.method=std::string(rankScale::name),
                                              .inputs={generator,"5","1","2/1","1"}};
        mark.scaleGrid=buildScale(index,mark.scaleBuildSource->inputs);
        mark.scaleGrid->scale.rootCents=0.;mark.label="Rank-2";
    };
    setGenerator(marker,"697.5c");
    doc.markers={marker};
    const auto openMapping=[&] {
        app.markerDraft_=AppShell::MarkerDraft{doc.markers.front(),{}, {},true};
        app.openMappingPage(*app.markerDraft_,intervalPitchGrid(app.markerDraft_->value));
        frame();frame();frame();
    };
    openMapping();select("Use for nominal links");frame();frame();
    const auto &rank=*app.markerDraft_->mappingPage;
    require(rank.rank && rank.rank->rank==2 && rank.settings.snap.gridOnly &&
            rank.basis=="2.3.5.7.11" && rank.settings.snap.recognitionCents==16.,"Rank-2 automatic defaults");
    locate("697.50000");shot("rank-auto");
    select("Preview candidates");frame();frame();
    require(rank.preview && rank.preview->mapping().kind==MappingKind::Subgroup &&
            rank.rows.size()==7,"Rank-2 auto picked a guessed temperament");
    shot("rank-degrees");
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.markers.front().mapping.get().automatic,"Rank marker not committed");
    fromHead(0);const auto third=aim(3,390,1200);
    locate("≈5/4");click(third);frame();frame();
    require(gui.popupOpen() && editor.nominal && editor.nominal->choosing,
        "Unconfirmed JI suggestion was assigned silently");
    click(locate("~5/4"));frame();frame();shot("rank-confirm");
    select("Apply");frame();frame();
    require(!gui.popupOpen() && doc.patterns.front().notes.size()==2 &&
            doc.patterns.front().notes.back().pitchLinks.at(0).nominal &&
            doc.patterns.front().notes.back().pitchLinks.at(0).nominal->table &&
            std::abs(hzToCents(doc.patterns.front().notes.back().pitch.hz(440.),440.)-390.)<1.e-6,
            "Accepting a JI suggestion pulled a Rank-2 note off-grid");
    app.saveTo(output/"rank-subgroup.cwv");
    doc.patterns.front().notes.resize(1);frame();frame();
    openMapping();select("Automatic");
    click(locate(std::string("RTT  ·  ")+L("1/4-comma Meantone"),true));frame();frame();
    click(locate(L("Follow the Rank-2 generator")));frame();frame();
    require(app.markerDraft_->mappingPage->settings.followRankGenerator,"Generator follow not enabled");
    locate("697.500000");shot("rank-follow");
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.intervalMappings.front().generators.at(1)==697.5,
            "Rank-2 mapping did not use the builder's generator");
    fromHead(0);click(aim(3,390,1200));frame();frame();
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen(),"Unique Rank-2 RTT spelling was not saved");
    app.markerDraft_=AppShell::MarkerDraft{doc.markers.front(),{}, {},true};
    setGenerator(app.markerDraft_->value,"695c");frame();frame();frame();
    select("Apply");frame();frame();
    require(app.markerDraft_ && app.markerDraft_->review,"Rank-2 retune skipped impact review");
    select("Apply");frame();frame();
    require(!app.markerDraft_ && std::abs(hzToCents(doc.patterns.front().notes.back().pitch.hz(440.),440.)-380.)<1.e-6,
            "Followed generator did not retune the mapped third");
    app.saveTo(output/"rank-rtt.cwv");
    require(loadProject(output/"rank-rtt.cwv").markers.front().mapping.get().followRankGenerator,
            "Generator follow not persisted");
    // Normal interval-space marker snapping must retain the same identity
    // that was shown under the pointer, even without strict grid mode.
    const auto resetMarker=[&](std::string method,std::vector<std::string> values,std::string label) {
        doc.patterns.front().notes.resize(1);
        auto &root=doc.patterns.front().notes.front();
        root.pitch={PitchBinding::AbsoluteHz,440.,{}};root.pitchLinks.clear();root.pitchLinkAnchor=false;
        app.selected_=root.id;
        app.lowMidi_=65;app.highMidi_=82;app.firstBeat_=0;
        doc.intervalMappings.clear();
        const auto which=std::ranges::find(specs,method,&ScaleBuilderSpec::name)-specs.begin();
        Marker fresh{.id="nominal-marker",.type="scale",.label=std::move(label),.scaleId="tuning",.scaleRoot=9,
                     .scaleGrid=buildScale(which,values),.scaleRootOctave=4};
        fresh.scaleGrid->scale.rootCents=0.;
        fresh.scaleBuildSource=ScaleBuildSource{.method=std::move(method),.inputs=std::move(values)};
        doc.markers={fresh};
        frame();frame();
    };
    app.linkSnap_=buildLinkSnap({.ratios=false,.markers=true});
    resetMarker("Regular temperament",regular::defaultInputs(*regular::findPreset("quarter-comma")),"1/4-comma Meantone");
    auto &meantone=doc.markers.front();
    meantone.scaleRoot=0;meantone.scaleGrid->scale.rootCents=-900.;
    doc.patterns.front().notes[0].pitch.value=440.*std::exp2(-9./12.);
    app.lowMidi_=55;app.highMidi_=72;
    openMapping();select("Use for nominal links");frame();frame();
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && !doc.markers.front().mapping.get().snap.gridOnly &&
            doc.intervalMappings.front().preset=="quarter-comma","Regular marker source was not enabled");
    const auto hasText=[&](std::string_view token) {
        for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
            if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count).find(token)!=std::string_view::npos)
                return true;
        return false;
    };
    fromHead(0);
    const auto exactThird=aim(3,-514,1200);
    shot("meantone-hover");
    require(hasText("5/4") && !hasText("≈5/4") && !hasText("~5/4") && !hasText("-0.000¢"),
            "Exact meantone third shown as an approximation or negative zero");
    click(exactThird);frame();frame();shot("meantone-committed");
    const auto &thirdNote=doc.patterns.front().notes.back();
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen() && thirdNote.pitchLinks.size()==1 &&
            thirdNote.pitchLinks.front().nominal && !thirdNote.pitchLinks.front().nominal->gridBound &&
            nominalLabel(thirdNote.pitchLinks.front(),false)=="5/4" && hasText("5/4"),
            "Non-strict marker drop lost exact 5/4");
    app.saveTo(output/"quarter-comma.cwv");
    const auto stored=loadProject(output/"quarter-comma.cwv");
    require(stored.patterns.front().notes.back().pitchLinks.front().nominal.has_value(),"Marker identity lost on reopen");
    app.selected_=doc.patterns.front().notes.front().id;frame();frame();
    const auto settings=L("Pitch Linking");
    auto location=textAt(settings);
    location.x+=std::max(90.f,font.measure(settings,gui.theme().fontSize)+30.f)*.5f+8.f;
    click(location);frame();select("Advanced");frame();frame();shot("meantone-space");
    require(app.linkAdvanced_ && std::ranges::any_of(app.linkPreview_.spellings,[](const auto &item){
        return item.second.label=="5/4";
    }),"Missing exact third in interval space");
    key(gui::Key::Escape);frame();frame();
    doc.intervalMappings.front().generators[1]=700.;
    refreshNominalLinks(doc,&stored);frame();frame();
    require(nominalLabel(doc.patterns.front().notes.back().pitchLinks.front(),false)=="~5/4" &&
            std::abs(hzToCents(doc.patterns.front().notes.back().pitch.hz(440.),440.)+500.)<1.e-6,
            "An exact nominal third no longer followed the matrix after retuning");
    doc.patterns.front().notes.resize(1);
    doc.intervalMappings.front().generators[1]=300.*std::log2(5.);
    frame();frame();
    fromHead(0);const auto normalFifth=aim(3,-203,1200);
    locate("≈3/2");click(normalFifth);frame();frame();
    require(gui.popupOpen() && hasText("~3/2") && hasText("~40/27"),"Tempered aliases should be offered together");
    click(locate("~3/2"));frame();select("Apply");frame();frame();shot("meantone-fifth");
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen() &&
            nominalLabel(doc.patterns.front().notes.back().pitchLinks.at(0),false)=="~3/2",
            "Ordinary marker snap fell back to fixed cents on a tempered fifth");
    app.saveTo(output/"meantone-fifth.cwv");
    const auto savedFifth=loadProject(output/"meantone-fifth.cwv");
    const auto &fifthLink=savedFifth.patterns.front().notes.back().pitchLinks.at(0);
    require(fifthLink.nominal && !fifthLink.nominal->gridBound && nominalLabel(fifthLink,false)=="~3/2",
            "Confirmed nominal fifth lost its identity or became grid-only after reopen");
    auto unique=doc.markers.front().mapping.get();
    unique.snap.oddLimit=15;doc.markers.front().mapping.set(unique);
    doc.patterns.front().notes.resize(1);frame();frame();
    fromHead(0);click(aim(3,-203,1200));frame();frame();
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen() && hasText("~3/2") &&
            nominalLabel(doc.patterns.front().notes.back().pitchLinks.at(0),false)=="~3/2",
            "Unique ordinary marker drop was not linked automatically");
    for(bool labelsOnly:{false,true}) {
        auto opts=doc.markers.front().mapping.get();
        opts.use=labelsOnly?MappingUse::Labels:MappingUse::Links;
        opts.snap.autoLabel=labelsOnly;
        doc.markers.front().mapping.set(opts);
        doc.patterns.front().notes.resize(1);frame();frame();
        fromHead(0);click(aim(3,-203,1200));frame();frame();
        require(doc.patterns.front().notes.size()==2 && !doc.patterns.front().notes.back().pitchLinks.at(0).nominal,
                "Display-only or disabled auto-labelling silently enabled a dynamic link");
    }
    // The historical preset uses a raw decimal Scala table with no RTT
    // builder metadata. Test the exact Eb-G# preset and ordinary marker option.
    const auto historyPreset=std::ranges::find(tuningPresets(),"Quarter-comma meantone (Eb-G#)",&TuningPreset::name);
    require(historyPreset!=tuningPresets().end(),"Historical meantone preset missing");
    doc.patterns.front().notes.resize(1);doc.patterns.front().notes[0].pitchLinkAnchor=false;
    doc.intervalMappings.clear();
    doc.markers={Marker{.id="historical-meantone",.type="scale",.label=historyPreset->name,.scaleId="tuning",
                        .scaleRoot=0,.scaleGrid=PatternPitchGrid{historyPreset->scale,12},.scaleRootOctave=4}};
    doc.markers.front().scaleGrid->scale.rootCents=-900.;
    app.selected_=doc.patterns.front().notes[0].id;
    frame();frame();openMapping();select("Use for nominal links");frame();frame();
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.intervalMappings.front().table() && !doc.markers.front().mapping.get().snap.gridOnly,
            "Historical tuning preset should exercise ordinary table snapping");
    fromHead(0);const auto histThird=aim(3,-514,1200);shot("historical-hover");
    require(hasText("5/4") && hasText("≈28/15") && !hasText("≈5/4") && !hasText("~5/4") && !hasText("-0.000¢"),
            "Eb-G# preset exact and approximate rows were not distinguished");
    click(histThird);frame();frame();shot("historical-drop");
    require(!gui.popupOpen() && doc.patterns.front().notes.size()==2 && hasText("5/4"),
            "The exact third on a decimal table required manual confirmation");
    app.saveTo(output/"historical-meantone.cwv");
    const auto historicalSaved=loadProject(output/"historical-meantone.cwv");
    const auto &histLink=historicalSaved.patterns.front().notes[1].pitchLinks.at(0);
    require(histLink.nominal && histLink.nominal->table && nominalLabel(histLink,false)=="5/4",
            "Eb-G# historical preset did not retain the exact ratio and its grid binding");
    // "Labels only" annotates fixed links too. Match the Eb-G# C0 table,
    // two right-handle drops and the 25-cent window from the reported project.
    {
        auto &fixedPattern=doc.patterns.front();
        fixedPattern.notes.resize(1);fixedPattern.notes.front().pitchLinkAnchor=false;
        fixedPattern.notes.front().start=Beat(0);
        app.selected_=fixedPattern.notes.front().id;
        auto &mark=doc.markers.front();
        mark.scaleRootOctave=0;mark.scaleGrid->scale.rootCents=-5700.;
        mark.channelId=fixedPattern.notes.front().channelId;mark.patternId=fixedPattern.id;
        auto labelSettings=mark.mapping.get();
        labelSettings.use=MappingUse::Labels;labelSettings.snap.recognitionCents=25.;
        labelSettings.snap.primeLimit=7;
        labelSettings.fingerprint=mappingFingerprint(intervalPitchGrid(mark));
        mark.mapping.set(labelSettings);
        frame();frame();
        const auto tail=noteBody(fixedPattern.notes.front());
        const auto fromTail=[&]{
            click({tail.right()-9,tail.cy()});
            require(app.rollPitchLinkGesture_.source==fixedPattern.notes[0].id,"Missing source tail");
        };
        const auto arrowText=[&](std::string_view token){
            for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
                if(cmd.type==gui::DrawCmd::Text && cmd.rect.x>tail.cx() &&
                   app.rollGridRect_.contains({cmd.rect.cx(),cmd.rect.cy()}) &&
                   std::string_view(list->textData()).substr(cmd.offset,cmd.count)==token)return true;
            return false;
        };
        fromTail();auto thirdPoint=aim(0,-514,1200);
        require(hasText("5/4") && hasText("386.314¢"),"Missing display-only third preview");
        click(thirdPoint);frame();frame();
        fromTail();auto fourthPoint=aim(1,-321,1200);
        click(fourthPoint);frame();frame();shot("labels-only");
        require(fixedPattern.notes.size()==3 && !gui.popupOpen(),"Labels-only marker opened an editor or lost a note");
        const auto checkLabels=[&]{
            require(arrowText("5/4") && arrowText("≈7/5") && !hasText("+386.314¢") && !hasText("+579.471¢"),
                    "Labels-only marker lost its displayed ratios on the arrows");
            for(int i:{1,2}){
                const auto &link=doc.patterns.front().notes[i].pitchLinks.at(0);
                require(!link.nominal && link.interval.factors.empty() &&
                        std::abs(link.interval.cents-(i==1?386.313713864834:579.470570797253))<1.e-7,
                        "A display-only label changed the underlying fixed interval");
            }
        };
        checkLabels();
        // The reported project uses a shared tail on both links. Changing
        // an endpoint changes routing only, not the musical interval.
        fixedPattern.notes[2].pitchLinks.at(0).endpoints.targetTail=true;
        app.saveTo(output/"labels-only.cwv");
        doc=loadProject(output/"labels-only.cwv");frame();frame();shot("labels-reopened");
        checkLabels();
        app.rollPitchLinkLabelArrows_=true;frame();
        require(arrowText("↑ 5/4") && arrowText("≈↑ 7/5"),"Arrow notation broke display-only labels");
        app.rollPitchLinkLabelArrows_=false;frame();
        openMapping();shot("labels-options");select("Label approximate ratios automatically");
        select("Use mapping");select("Apply");frame();frame();
        require(arrowText("+386.314¢") && arrowText("+579.471¢"),"Disabled auto labels retained the annotations");
        // Unequal neighbours put the visual center of G#4 above its
        // frequency line. Linking either end must not move the note.
        const auto beforeAlignment=doc;
        doc.markers.front().mapping.set(labelSettings);
        auto &rowNotes=doc.patterns.front().notes;
        rowNotes={
            Note{.id="a",.start=Beat(0),.pitch={PitchBinding::AbsoluteHz,327.0319566257482,{}}},
            Note{.id="left",.start=Beat(1,2),.pitch={PitchBinding::AbsoluteHz,408.7899457821856,{}}},
            Note{.id="middle",.start=Beat(3,2),.pitch={PitchBinding::AbsoluteHz,408.7899457821856,{}}},
            Note{.id="right",.start=Beat(11,4),.pitch={PitchBinding::AbsoluteHz,408.7899457821856,{}}}
        };
        for(const auto i:{1,3})
            rowNotes[i].pitchLinks.push_back({"a",{{},386.31371386483636},{true,i==1}});
        app.selected_="middle";
        const auto viewLow=app.lowMidi_,viewHigh=app.highMidi_;
        const auto oldWidth=app.beatWidth_;
        app.beatWidth_=140;
        const auto checkRow=[&](const char *image){
            frame();frame();
            if(image)shot(image);
            const auto ordinary=noteBody(rowNotes[2]);
            for(const auto i:{1,2,3}){
                const auto body=noteBody(rowNotes[i]);
                require(body.cy()==ordinary.cy() && body.h==ordinary.h,
                        "Linking changed a note's center or height on an uneven grid");
                bool leftGrip=false,rightGrip=false;
                for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands()){
                    if(cmd.type!=gui::DrawCmd::Ring || cmd.c0!=gui.theme().textBright || cmd.p1!=ordinary.cy())continue;
                    leftGrip|=cmd.p0>body.x && cmd.p0<body.cx();
                    rightGrip|=cmd.p0>body.cx() && cmd.p0<body.right();
                }
                require(leftGrip && rightGrip,"Handle slipped off the common pitch row");
            }
        };
        checkRow("meantone-aligned");
        require(arrowText("5/4") && !hasText("+386.314¢"),"Aligned links lost the exact third label");
        app.lowMidi_=58;app.highMidi_=70;checkRow(nullptr);
        doc.markers.front().equalRows=true;checkRow(nullptr);
        // A display fold must not depend on EDO recognition, keyboard
        // mode, pitch snapping or whether a note participates in a link.
        app.lowMidi_=66;app.highMidi_=72;
        doc.intervalMappings.clear();
        auto &foldMark=doc.markers.front();
        foldMark.mapping.set({});
        foldMark.equalRows=false;
        for(int divisions:{31,0}) {
            foldMark.scaleGrid=divisions?PatternPitchGrid{.edo=divisions}:PatternPitchGrid{historyPreset->scale,12};
            foldMark.scaleGrid->scale.rootCents=-5700.;
            foldMark.label=divisions?"31 EDO":"Quarter-comma meantone";
            const auto centerHz=TuningSnapGrid(doc,&*foldMark.scaleGrid).nearest(440.);
            rowNotes.clear();
            for(double offset:{0.,5.72,-8.36,5.72}) {
                const auto index=int(rowNotes.size());
                rowNotes.push_back(Note{.id="fold-"+std::to_string(index),.start=Beat(index),
                    .pitch={PitchBinding::AbsoluteHz,centerHz*std::exp2(offset/1200.),{}}});
            }
            rowNotes[3].pitchLinks.push_back({"fold-0",{{},5.72}});
            app.selected_="fold-1";
            const auto originalNotes=rowNotes;
            for(bool equal:{false,true})for(bool snap:{true,false}) {
                foldMark.equalRows=equal;
                doc.pitchSnap=snap;
                std::array<float,3> openCenters{};
                for(int pass=0;pass<4;++pass) {
                    foldMark.scaleFold=pass%2!=0;
                    frame();frame();
                    if(!equal && snap && pass<2)
                        shot(divisions?(pass?"31-folded":"31-open"):(pass?"meantone-folded":"meantone-open"));
                    const auto rootBox=noteBody(rowNotes[0]),upBox=noteBody(rowNotes[1]);
                    const auto downBox=noteBody(rowNotes[2]),linkedBox=noteBody(rowNotes[3]);
                    require(rowNotes==originalNotes,"Folding changed note data");
                    require(linkedBox.cy()==upBox.cy() && linkedBox.h==upBox.h,"Fold shifted a linked copy");
                    const std::array centers{rootBox.cy(),upBox.cy(),downBox.cy()};
                    if(foldMark.scaleFold) {
                        require(centers[0]==centers[1] && centers[0]==centers[2] &&
                                rootBox.h==upBox.h && rootBox.h==downBox.h,
                                "A folded marker left detuned notes between rows");
                    } else {
                        require(centers[1]<centers[0] && centers[0]<centers[2],
                                "An unfolded marker hid real pitch offsets");
                        if(pass==0)openCenters=centers;
                        else require(openCenters==centers,"Unfolding did not restore the original positions");
                    }
                }
            }
        }
        doc=beforeAlignment;
        app.lowMidi_=viewLow;app.highMidi_=viewHigh;app.beatWidth_=oldWidth;
        app.selected_=doc.patterns.front().notes.front().id;
        doc.patterns.front().notes.front().start=Beat(1);
    }
    resetMarker("Rank-N",{"[-1 1 0⟩","5","1","2/1","1","5/4","1","0","7/4","1","0","11/8","1","0"},"Rank-5");
    openMapping();select("Use for nominal links");frame();frame();
    select("Preview candidates");frame();frame();
    const auto &fifthPage=*app.markerDraft_->mappingPage;
    require(fifthPage.rows.size()==56 && std::ranges::any_of(fifthPage.rows,[](const auto &entry) {
        return entry.automatic() && entry.choices[*entry.automatic()].ratio==TuningRatio{1155,1024};
    }),"Rank-5 auto mapping replaced a generated product with a low-limit guess");
    shot("rank5-degrees");
    select("Mapping");frame();frame();select("Automatic");select("Rank-N · generator ratios");frame();frame();
    shot("rank5-axes");
    select("Rank-N · generator ratios");select("Rank-N · RTT matrix");frame();frame();
    require(fifthPage.matrix.size()==5 && !fifthPage.matrix.front().empty(),"Unable to derive a full-rank basis");
    shot("rank5-rtt");
    select("Rank-N · RTT matrix");select("Automatic");frame();frame();
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.intervalMappings.front().rankRatios.size()==5,"Lost Rank-5 recipe on Apply");
    fromHead(0);click(aim(3,408,1200));frame();frame();
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen() &&
            nominalLabel(doc.patterns.front().notes.back().pitchLinks.at(0),false)=="81/64",
            "Rank-5 exact fourth fifth was respelled");
    app.saveTo(output/"rank5-generator.cwv");
    require(loadProject(output/"rank5-generator.cwv").patterns.front().notes.back().pitchLinks.at(0).nominal->table->rankSteps.size()==5,
            "Rank-5 path was not written");
    resetMarker("Rank-N",{"700c","2","1","2/1","1","384c","2","1"},"Rank-3");
    openMapping();select("Use for nominal links");frame();frame();
    select("Automatic");select("RTT  ·  Marvel");frame();frame();
    click(locate(L("Follow Rank-N generators")));frame();frame();
    require(app.markerDraft_->mappingPage->settings.followRankGenerator,"Rank-3 follow did not enable");
    select("Edit as Rank-N matrix");frame();frame();shot("rank3-marvel");
    select("Use mapping");select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.intervalMappings.front().matrix==regularMapping("marvel").matrix &&
            doc.intervalMappings.front().generators==std::vector<double>{1200.,700.,384.},
            "Rank-3 matrix was not applied to both tuned generators");
    fromHead(0);click(aim(3,384,1200));frame();frame();
    require(doc.patterns.front().notes.size()==2 && !gui.popupOpen() &&
            nominalLabel(doc.patterns.front().notes.back().pitchLinks.at(0),false)=="~5/4",
            "Rank-3 second generator was not used on drop");
    app.saveTo(output/"rank3-marvel.cwv");
    require(loadProject(output/"rank3-marvel.cwv").markers.front().mapping.get().followRankGenerator,
            "Rank-3 follow not persisted");
    app.markerDraft_=AppShell::MarkerDraft{doc.markers.front(),{}, {},true};
    auto &rankMarker=app.markerDraft_->value;
    rankMarker.scaleBuildSource->inputs[0]="699c";
    rankMarker.scaleBuildSource->inputs[5]="387c";
    rankMarker.scaleGrid=buildScale(index,rankMarker.scaleBuildSource->inputs);
    rankMarker.scaleGrid->scale.rootCents=0.;
    frame();frame();frame();select("Apply");frame();frame();
    require(app.markerDraft_ && app.markerDraft_->review,"Custom RTT skipped tuning impact review");
    select("Apply");frame();frame();
    require(!app.markerDraft_ && doc.intervalMappings.front().generators==std::vector<double>{1200.,699.,387.} &&
            std::abs(hzToCents(doc.patterns.front().notes.back().pitch.hz(440.),440.)-387.)<1.e-6,
            "Rank-3 generator edit did not retune the saved spelling");
    return 0;
}
