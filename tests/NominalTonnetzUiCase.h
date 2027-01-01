// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included in the preview export case to exercise the real scene and renderer.
{
    Document chord;
    auto &p=chord.patterns.front();
    for(auto id:{"root","third","pythagorean"}) {
        Note note;
        note.id=id;
        note.duration=Beat(2);
        note.pitch=Pitch::relative(-900.);
        note.velocity=.2;note.noteColor=unsigned(p.notes.size()+1);
        p.notes.push_back(note);
    }
    auto scheme=edoMapping(12);scheme.id="ref12";
    chord.intervalMappings.push_back(scheme);
    auto &marker=chord.markers.emplace_back();
    marker.id="grid";marker.type="scale";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=12};
    marker.scaleGrid->scale.rootCents=-900.;
    marker.scaleRoot=0;
    MarkerMapping s{.use=MappingUse::Links,.scheme=scheme.id};
    reconcileSpellings(s,*marker.scaleGrid);marker.mapping.set(s);
    setNominalLink(chord,p,"root","third",*parseLinkInput("5/4"),{});
    setNominalLink(chord,p,"root","pythagorean",*parseLinkInput("81/64"),{});
    look.tonnetz=TonnetzView{.enabled=true,.spelling=true};
    chord.tonnetz=look.tonnetz;
    saveProject(chord,output/"spelling.cwv");
    const auto written=makeScorePreview(loadProject(output/"spelling.cwv"),{},look);
    const auto cache=prepareScorePreviewLayers(*written,look);
    const auto frame=[&](double t) {
        list.clear();
        drawScorePreview(list,font,{0,0,960,540},*written,cache,look,t);
        return std::string(list.textData());
    };
    const auto first=frame(0.);
    require(first.find("3 / 3")!=std::string::npos && std::ranges::count(first,'=')>=3,"A11 lost unison identities");
    const auto hover=[&](float i,float j) {
        const auto step=float(480.*look.pitchZoom/(1.732051*TonnetzGrid::pitchSearchRadius+1.4));
        return inspectTonnetz(*written,cache,look,0.,{0,0,960,540},{480+(i+.5f*j)*step,270-.8660254f*j*step});
    };
    for(double zoom:{1.,.7,1.25}) {
        look.pitchZoom=zoom;
        frame(0.);
        const auto a=hover(0,1),b=hover(4,0);
        require(a && b && a->detail.find("~5/4")!=std::string::npos &&
                b->detail.find("~81/64")!=std::string::npos && std::abs(a->cents-b->cents)<1.e-6,
                "A11 annotation, zoom or hit geometry mismatch");
    }
    look.pitchZoom=1.;
    {
        auto pure=chord;
        pure.intervalMappings.front()=regularMapping("quarter-comma");
        pure.intervalMappings.front().id=scheme.id;
        refreshNominalLinks(pure,&chord);
        const auto scene=makeScorePreview(pure,{},look);
        const auto layers=prepareScorePreviewLayers(*scene,look);
        list.clear();drawScorePreview(list,font,{0,0,960,540},*scene,layers,look,0.);
        const auto step=float(480./(1.732051*TonnetzGrid::pitchSearchRadius+1.4));
        const auto a=inspectTonnetz(*scene,layers,look,0.,{0,0,960,540},{480+.5f*step,270-.8660254f*step});
        require(a && a->detail.find("5/4")!=std::string::npos && a->detail.find("~5/4")==std::string::npos &&
                a->detail.find("-0.000c")==std::string::npos,"An exact mapped third looked tempered on the Tonnetz");
    }
    frame(-.1);frame(.85);
    require(first==frame(0.),"A11 spelling depends on seek order");
    renderer.render(image,std::array<const gui::DrawList *,1>{&list},1,0xff000000u);
    gui::writePng(image,output/"spelling.png");
    progress=0;
    exportScorePreview(*written,look,base,output/"spelling.mp4",cancel,progress,playback,ExportOptions{});
    look.tonnetz.spelling=false;
    frame(0.);
    require(cache.tonnetzGrid && cache.tonnetzGrid->edo==12,"A11 stale spelling geometry");
    const auto pt=cache.tonnetzGrid->nodes[4].p;
    const auto hit=inspectTonnetz(*written,cache,look,0.,{0,0,960,540},
                    {480+(pt.i+.5f*pt.j)*22.5f,270-.8660254f*pt.j*22.5f});
    require(hit && hit->detail.find("~5/4")!=std::string::npos && hit->detail.find("~81/64")!=std::string::npos,
            "A11 sounding mode dropped one voice");
    look.tonnetz.valMode=TonnetzValMode::Custom;
    look.tonnetz.valText="12 18 28";
    frame(0.);
    require(cache.tonnetzGrid && cache.tonnetzGrid->layers==2 && cache.tonnetzGrid->cycle(6)==2,
            "Custom Val did not rebuild layers");
    look.tonnetz.valMode=TonnetzValMode::Patent;
    look.tonnetz.valText.clear();
    frame(0.);
    require(cache.tonnetzGrid && cache.tonnetzGrid->layers==1 && cache.tonnetzGrid->a==7,
            "Patent Val kept custom layers");
    look.tonnetz.valMode=TonnetzValMode::Wart;
    look.tonnetz.valText="17c";
    frame(0.);
    require(!cache.tonnetzGrid,"Incompatible Wart returned a stale lattice");
    look.tonnetz.valMode=TonnetzValMode::Marker;
    look.tonnetz.valText.clear();
    auto edited=chord;
    edited.intervalMappings.front()=edoMapping(12,{2,3,5,7},"",{12,18,28,34});
    edited.intervalMappings.front().id=scheme.id;
    refreshNominalLinks(edited,&chord);
    const auto mappedScene=makeScorePreview(edited,{},look);
    const auto mappedLayers=prepareScorePreviewLayers(*mappedScene,look);
    for(double t:{0.,1.2,-.1}){
        list.clear();
        drawScorePreview(list,font,{0,0,960,540},*mappedScene,mappedLayers,look,t);
        require(mappedLayers.tonnetzGrid && mappedLayers.tonnetzGrid->layers==2,
                "Marker Val dropped on playback or rest");
    }
}
