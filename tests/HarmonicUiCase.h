// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included in UiTests::run; uses real analysis controls and document commands.
        if(test=="harmonics"){
            const auto audio=std::filesystem::absolute(output/"missing-fundamental.wav");
            SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(audio.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(audio.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot create harmonic GUI audio");std::vector<float> raw(96000);
            for(unsigned at=0;at<48000;++at){double value=0;for(unsigned n=2;n<=8;++n)value+=.12/n*std::sin(2*3.14159265358979323846*431.25*n*at/48000);raw[at*2]=raw[at*2+1]=float(value);}
            const auto written=sf_writef_float(file,raw.data(),48000);const auto closed=sf_close(file);require(written==48000 && !closed,"Harmonic GUI source incomplete");
            app.spectrumPath_=audio;app.spectrumOpen_=true;app.dialogRects_["spectrum"]={370,60,700,780};frame();frame();gui.bringToFront("spectrum");frame();
            auto scrollTo=[&](const char *label){
                const auto text=localized(label,language);
                for(unsigned at=0;at<40;++at){app.dialogScroll_["spectrum"]=float(at*80);frame();frame();const auto rect=app.dialogRects_["spectrum"];
                    for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==text && cmd.rect.cy()>rect.y+48 && cmd.rect.cy()<rect.bottom()-48)return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};
                }throw std::runtime_error(std::string("Harmonic UI action unreachable: ")+label);
            };
            auto finish=[&]{const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);while(app.spectrumFuture_.valid() && std::chrono::steady_clock::now()<until){frame();std::this_thread::sleep_for(std::chrono::milliseconds(1));}require(app.spectrumResult_ && app.spectrumError_.empty() && !app.spectrumFuture_.valid(),"Harmonic background analysis failed");};
            click(scrollTo("Analyze spectrum"));finish();const auto &groups=app.spectrumResult_->harmonics.groups;
            require(groups.size()==1 && groups[0].confirmed && !groups[0].observedFundamental && std::abs(1200*std::log2(groups[0].hz/431.25))<2,"GUI analysis did not infer missing fundamental");
            scrollTo("Import detected fundamentals");shot("harmonic-groups");
            const auto label=scrollTo("Harmonic match / cents");click({app.dialogRects_["spectrum"].x+230,label.y},2);gui::Input input;input.text="12";frame(input);key(gui::Key::Enter);
            require(app.spectrumSettings_.harmonics.toleranceCents==12,"Actual harmonic tolerance typing failed");
            click(scrollTo("Correct opening octave"));require(!app.spectrumSettings_.tracking.correctInitialOctave,"Octave correction checkbox did not disable correction");click(scrollTo("Correct opening octave"));require(app.spectrumSettings_.tracking.correctInitialOctave,"Octave correction checkbox did not enable correction");
            scrollTo("Apply harmonic settings and analyze");unsigned octaveLabels=0;for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==localized("Correct opening octave",language))++octaveLabels;require(octaveLabels==1,"Octave correction checkbox is duplicated or missing");shot("harmonic-settings");
            click(scrollTo("Apply harmonic settings and analyze"));finish();require(app.spectrumResult_->harmonics.groups.size()==1,"Applying harmonic settings lost the family");
            app.spectrumFrame_=0;frame();require(!app.spectrumResult_->frameHarmonics.front().groups.empty(),"Selected frame harmonic analysis absent");app.spectrumFrame_=-1;frame();
            const auto before=app.document_;const auto root=app.spectrumResult_->harmonics.groups[0].hz;click(scrollTo("Import detected fundamentals"));
            require(app.document_.patterns.size()==before.patterns.size()+1 && app.document_.patterns.back().notes.size()==1 && app.document_.patterns.back().notes[0].pitch.value==root,"Actual fundamental import quantized pitch or lost notes");
            const auto after=app.document_;app.spectrumOpen_=false;frame();key(gui::Key::Z,gui::ModCtrl);require(app.document_==before,"Fundamental import undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==after,"Fundamental import redo failed");
            app.saveTo(output/"fundamental-import.cwv");require(loadProject(output/"fundamental-import.cwv")==after,"GUI fundamental save/reopen changed exact pitch");
            app.spectrumOpen_=true;frame();click(scrollTo("Import fundamental tracks"));
            require(app.document_.patterns.back().notes.size()==1 && app.document_.patterns.back().notes.front().duration.value()>1.8 && app.document_.patterns.back().notes.front().pitchCurve.size()>=2,"Actual fundamental track import lost timing or curves");
            const auto trajectory=app.document_;app.spectrumOpen_=false;app.showPianoRoll();frame();frame();
            gui::Input transpose;transpose.mouse={app.rollDropRect_.x+140,app.rollDropRect_.y+90};transpose.mods=gui::ModCtrl;transpose.keys.push_back({gui::Key::Up,gui::ModCtrl,false});frame(transpose);frame();const auto edited=app.document_;
            require(edited!=trajectory && edited.patterns.back().notes[0].pitchCurve==trajectory.patterns.back().notes[0].pitchCurve,"Imported voice could not be edited independently of its curve");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==trajectory,"Voice edit undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"Voice edit redo failed");
            key(gui::Key::Z,gui::ModCtrl);key(gui::Key::Z,gui::ModCtrl);require(app.document_==after,"Voice import undo did not restore prior composition");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==trajectory,"Voice import redo lost curve");
            app.saveTo(output/"fundamental-tracks.cwv");require(loadProject(output/"fundamental-tracks.cwv")==trajectory,"Voice GUI project roundtrip failed");
            std::cout<<"PASS voice GUI: actual track import, duration and curves, piano-roll edit, edit/import undo-redo and project roundtrip\n";
            std::cout<<"PASS harmonic GUI: background FFT, missing root, per-frame groups, actual tolerance typing, reanalysis, import, undo/redo and exact-Hz project roundtrip\n";return 0;
        }
