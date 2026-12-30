// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
static int checkScorePiano(const std::filesystem::path &base,const std::filesystem::path &output,bool movie) {
    std::filesystem::create_directories(output);
    Document doc;
    doc.masterGain=.25; // Leave headroom for ten simultaneous notes in the export fixture.
    for(int key:{40,47,52,56,59,64,68,71,76,83}) {
        Note n;
        n.id=newId();
        n.channelId=doc.channels.front().id;
        n.velocity=.4+.12*(key%5);
        n.noteColor=unsigned(key%12+1);
        n.pitch=Pitch::relative((key-69)*100.);
        n.duration=Beat{3,2};
        n.start=Beat{(key%3==0 || key%3==2)?0:1,4};
        doc.patterns.front().notes.push_back(n);
        n.id=newId();
        n.start=Beat{8+key%7,4};
        n.duration=Beat{1+key%3,4};
        doc.patterns.front().notes.push_back(n);
    }
    ScorePreviewSettings look;
    look.intro=0;look.outroFade=false;
    look.style=0;look.keyboard=true;look.spanSeconds=2.;
    look.width=1280;look.height=720;look.fps=30;
    look.range={0.,2.};
    require(!look.rounded,"Piano starts with square notes");
    look.colors=3;look.accent="#9184FF";
    look.piano.color=4;look.keyboardHeight=15;
    auto scene=makeScorePreview(std::move(doc),{},look);
    auto layers=prepareScorePreviewLayers(*scene,look);
    gui::Font font;
    font.load(base/"resources/fonts/CentweaveSansSC-Regular.ttf");
    gui::Surface surface;
    surface.resize(look.width,look.height);
    gui::ParallelRenderer painter;
    const auto frame=[&](double t,const char *file=nullptr,gui::Vec2 pan={}){
        gui::DrawList list;
        drawScorePreview(list,font,{0,0,float(surface.width),float(surface.height)},*scene,layers,look,t,nullptr,pan);
        if(!look.rounded && look.line!=7) { // The capsule style explicitly requests round ends.
            for(const auto &cmd:list.commands()) {
                if(cmd.type==gui::DrawCmd::RoundFill || cmd.type==gui::DrawCmd::RoundStroke ||
                   cmd.type==gui::DrawCmd::RoundGradient)
                    require(cmd.p0==0,"Unexpected rounding in the square piano layout");
            }
        }
        // Shared coverage data should not grow by one mask per note or hit.
        require(list.bytes().size()<128*1024,"Repeated piano glow masks in the same frame");
        painter.render(surface,std::array<const gui::DrawList*,1>{&list},1,0xff000000u);
        if(file)gui::writePng(surface,output/file);
        return surface.pixels;
    };
    const auto on=frame(.4,"piano.png");
    const auto checkFaces=[&](bool up){
        // A#0 is the boundary between the first two white keys. Its tip
        // must leave the player's end free in both vertical layouts.
        const auto brightness=[&](int depth){
            const int y=up?108-depth:look.height-108+depth;
            // Sample inside the black key but away from the gap between
            // adjacent white keys visible at the player's end.
            int total=0;
            for(int x=27;x<=29;++x) {
                const auto pixel=surface.pixels[y*look.width+x];
                total+=gui::red(pixel)+gui::green(pixel)+gui::blue(pixel);
            }
            return total/3;
        };
        require(brightness(85)>brightness(33)+100,"Piano black key faces away from strike line");
    };
    checkFaces(false);
    const double relief=look.piano.relief;
    require(relief==100 && look.noteRelief==100,"Expected full key and note relief by default");
    const auto rest=frame(-.25,"piano-rest.png");
    look.piano.relief=0;
    const auto flat=frame(.4,"piano-flat.png");
    require(rest!=frame(-.25),"Idle piano has no relief");
    require(on!=flat && std::equal(flat.begin(),flat.begin()+look.width*(look.height-108),on.begin()),
            "Key relief must change the keyboard alone");
    look.piano.relief=75;
    const auto intermediate=frame(.4);
    require(intermediate!=flat && intermediate!=on,"Key relief cannot be adjusted");
    look.piano.relief=relief;
    look.noteRelief=0;
    const auto flatNotes=frame(.4,"notes-flat.png");
    require(on!=flatNotes && std::equal(flatNotes.begin()+look.width*(look.height-108),flatNotes.end(),
                                      on.begin()+look.width*(look.height-108)),
            "Note relief must only affect the note area");
    look.noteRelief=50;
    const auto halfNotes=frame(.4,"notes-half.png");
    require(halfNotes!=flatNotes && halfNotes!=on,"Note relief ignored intermediate strength");
    look.noteRelief=100;
    require(frame(.4,nullptr,{0,-.08f})==on,"Vertical scrolling detached the keys from the strike line");
    surface.resize(366,274);
    frame(.4,"piano-small.png");
    surface.resize(look.width,look.height);
    look.bloom=true;
    require(frame(.4)!=on,"Post-processing bloom was masked by piano highlights");
    look.bloom=false;
    look.piano.highlights=false;
    require(frame(.4)!=on,"Note highlight switch did not change the image");
    look.piano.highlights=true;
    look.piano.sparks=false;
    const auto dry=frame(.4);
    require(dry!=on,"No particles at a sustained piano strike");
    const auto release=frame(.94);
    const auto idle=frame(-.25);
    look.piano.sparks=true;
    require(frame(-.25)==idle && frame(.94)!=release,"Particle lifetime or onset is wrong");
    require(frame(.4)==on,"Seeking changed particle paths");
    look.piano.travel=0;
    require(frame(.4)!=on,"No visible key pressure");
    look.piano.travel=75;
    look.piano.enabled=false;
    require(frame(.4,"plain.png")!=dry,"Piano master switch did not bypass the lights");
    look.piano.enabled=true;
    look.style=2;
    const auto rising=frame(.4,"rising.png");
    checkFaces(true);
    look.noteRelief=0;
    require(frame(.4)!=rising,"Rising notes lost their relief");
    look.noteRelief=100;
    look.piano.relief=0;
    require(frame(.4,"rising-flat.png")!=rising,"Rising keyboard lost its relief");
    look.piano.relief=relief;
    require(frame(.4,nullptr,{0,.08f})==rising,"Vertical scrolling detached the rising keyboard");
    look.piano.sparks=false;
    require(frame(.4)!=rising,"No rising-layout particles");
    look.style=1;
    const auto trackDry=frame(.4);
    look.piano.sparks=true;
    const auto track=frame(.4,"horizontal.png");
    require(track!=trackDry,"Horizontal keyboard lost strike particles");
    look.noteRelief=0;
    require(frame(.4,"horizontal-notes-flat.png")!=track,"Horizontal notes lost their relief");
    look.noteRelief=100;
    look.piano.relief=0;
    require(frame(.4,"horizontal-flat.png")!=track,"Horizontal keyboard lost its relief");
    look.piano.relief=relief;
    look.piano.enabled=false;
    require(frame(.4,"horizontal-plain.png")!=trackDry,"Horizontal keys ignore the master switch");
    look.piano.enabled=true;
    look.keyboard=false;
    const auto noKeys=frame(.4);
    look.piano.enabled=false;
    require(frame(.4)==noKeys,"Keyboard effects leaked into a keyboard-free layout");
    // Notes have their own control, including in a keyboard-free view.
    // Open parts of a pattern must remain transparent after lighting it.
    {
        const auto original=look;
        surface.resize(480,270);
        look.noteWidth=350;
        const auto groups=layers.groups;
        for(auto &group:layers.groups)group.color=0;
        const auto background=frame(.4);
        layers.groups=groups;
        for(int style=0;style<16;++style) {
            look.line=style;
            look.noteRelief=0;
            const auto plain=frame(.4);
            look.noteRelief=100;
            const auto shaded=frame(.4,("note-style-"+std::to_string(style)+".png").c_str());
            if(shaded==plain)throw std::runtime_error("Missing relief on note style "+std::to_string(style));
            if(style==1) {
                // The interior of a horizontal gradient must never flicker
                // dark at an antialiased join between two tint samples.
                const auto redAt=[&](int x){return gui::red(shaded[18*surface.width+x]);};
                require(redAt(140)>redAt(195),"Missing horizontal note gradient");
                for(int x=141;x<=195;++x)
                    require(redAt(x)<=redAt(x-1)+1,"Dark seam across a gradient note");
            }
            if(style==2 || style==4 || style==6)
                for(std::size_t i=0;i<plain.size();++i)
                    if(plain[i]==background[i] && shaded[i]!=background[i])
                        throw std::runtime_error("Filled a gap in note style "+std::to_string(style));
        }
        look.line=0;
        look.rounded=true;
        const auto rounded=frame(.4,"note-rounded.png");
        look.noteRelief=0;
        require(frame(.4)!=rounded,"Rounded notes lost their relief");
        look=original;
        surface.resize(look.width,look.height);
    }
    look.piano.enabled=true;
    look.keyboard=true;
    look.showKeyNames=true;
    frame(.4,"horizontal-names.png");
    look.showKeyNames=false;
    look.style=0;
    look.customKeyboardEdo=true;
    look.keyboardEdo=31;
    frame(.4,"piano-31.png");
    look.keyboardEdo=17;
    frame(.4,"piano-17.png");
    // Match a compact embedded 4:3 preview. The front edge of the idle
    // key bed stays level under the short keys in every equal division.
    const auto saved=look;
    surface.resize(414,310);
    look.keyboardHeight=11;
    look.piano.color=0;
    look.colors=4;
    for(int edo:{12,17,19,24,31,53}) {
        look.keyboardEdo=edo;
        look.style=0;
        const auto tag="compact-"+std::to_string(edo);
        auto compact=frame(.4,(tag+".png").c_str());
        require(frame(.4,nullptr,{0,-.08f})==compact,"EDO keybed separated after scrolling");
        auto resting=frame(-.25,(tag+"-idle.png").c_str());
        int bright=0;
        for(int x=1;x<surface.width-1;++x) {
            const auto pixel=resting[(surface.height-5)*surface.width+x];
            if(std::min({gui::red(pixel),gui::green(pixel),gui::blue(pixel)})>=222)++bright;
        }
        require(bright>surface.width*.76,"Idle EDO key bed became grey or stepped");
        if(edo==17 || edo==31) {
            // Roughly two octaves across, like a zoomed-in embedded preview.
            look.pitchZoom=3.45;
            const auto close=frame(.4,(tag+"-zoom.png").c_str());
            require(close==frame(.4,nullptr,{0,-.08f}),"Zoomed keybed detached from the playhead");
            look.piano.relief=0;
            require(frame(.4,(tag+"-zoom-flat.png").c_str())!=close,"Zoomed EDO lost its relief");
            look.piano.relief=relief;
            look.style=2;
            frame(.4,(tag+"-rising.png").c_str());
            look.pitchZoom=1.;
        }
        look.style=1;
        frame(.4,(tag+"-horizontal.png").c_str());
    }
    look.pitchZoom=.5;
    for(int edo:{12,17,31})for(int layout:{0,1,2}) {
        look.style=layout;
        look.keyboardEdo=edo;
        const bool track=layout==1;
        const auto length=track?surface.height:surface.width;
        for(float shift:{0.f,-2.375f,3.125f}) {
            const auto tag="extended-"+std::to_string(edo)+"-"+std::to_string(layout)+".png";
            const auto wide=frame(-.25,shift<0?tag.c_str():nullptr,track?gui::Vec2{0,shift}:gui::Vec2{shift,0});
            for(int start:{3,length/2-24,length-51}) {
                int white=0,dark=0;
                for(int i=start;i<start+48;++i) {
                    const int front=track?i*surface.width+4:(layout==2?4:surface.height-5)*surface.width+i;
                    const int back=track?i*surface.width+int(surface.width*.085):
                        (layout==2?int(surface.height*.085):int(surface.height*.915))*surface.width+i;
                    white+=gui::red(wide[front])>105;
                    dark+=gui::red(wide[back])<125;
                }
                require(white>=18 && dark>=2,"Panned piano must show both key faces across the viewport");
            }
        }
    }
    look.keyboardEdo=maxTuningDegrees;
    look.pitchZoom=.275;
    for(float shift:{0.f,-128.f,128.f}) {
        gui::DrawList denseKeys;
        drawScorePreview(denseKeys,font,{0,0,float(surface.width),float(surface.height)},*scene,layers,look,-.25,nullptr,{shift,0});
        require(denseKeys.commands().size()<std::size_t(surface.width)*32,"Key drawing exceeded the visible pixel budget");
    }
    look=saved;
    surface.resize(look.width,look.height);
    look.customKeyboardEdo=false;
    look.showKeyNames=true;
    frame(.4,"piano-names.png");
    look.showKeyNames=false;
    // Dense input must still fit the per-frame particle budget. Exercise the
    // visual path only. The MP4 below uses the original small test project.
    {
        Document dense;
        for(int i=0;i<528;++i) {
            Note n;
            n.id=newId();n.channelId=dense.channels.front().id;
            n.velocity=.9;n.start=Beat{i/88,64};n.duration=Beat{4};
            n.pitch=Pitch::relative((21+i%88-69)*100.);
            dense.patterns.front().notes.push_back(n);
        }
        auto stress=look;
        stress.piano.density=120;stress.piano.lifetime=2;
        auto score=makeScorePreview(std::move(dense),{},stress);
        auto paint=prepareScorePreviewLayers(*score,stress);
        const auto commands=[&](bool enable) {
            stress.piano.sparks=enable;
            gui::DrawList list;
            drawScorePreview(list,font,{0,0,1280,720},*score,paint,stress,1.);
            require(list.bytes().size()<128*1024,"Dense piano frame copied redundant glow data");
            return list.commands().size();
        };
        const auto without=commands(false),with=commands(true);
        require(with>without && with-without<=2*4096,"Strike particles exceeded the frame budget");
    }
    if(movie) {
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0.f};
        ScorePreviewExportPlayback playback;
        exportScorePreview(*scene,look,base,output/"piano.mp4",cancel,progress,playback,ExportOptions{});
        look.style=1;
        progress=0.f;
        exportScorePreview(*scene,look,base,output/"horizontal.mp4",cancel,progress,playback,ExportOptions{});
    }
    return 0;
}
