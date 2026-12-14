// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included in UiTests::run; manipulates production widgets and project history.
        if(test=="spectral-mask"){
            const auto source=std::filesystem::absolute(output/"mask-ui-source.wav");
            SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(source.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(source.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot create mask UI source");std::vector<float> raw(96000);
            for(unsigned i=0;i<48000;++i){const auto value=float(.12*std::sin(2*3.14159265358979323846*431.25*i/48000)+.08*std::sin(2*3.14159265358979323846*1300*i/48000));raw[i*2]=value;raw[i*2+1]=-.6f*value;}
            const auto written=sf_writef_float(file,raw.data(),48000);const auto closed=sf_close(file);require(written==48000 && !closed,"Mask UI source incomplete");
            app.spectrumPath_=source;app.spectrumSettings_.fftSize=4096;app.spectrumSettings_.hop=1024;app.spectrumOpen_=true;app.dialogRects_["spectrum"]={320,40,740,800};frame();frame();gui.bringToFront("spectrum");frame();
            auto scrollTo=[&](const char *window,const std::string &label){
                for(unsigned at=0;at<60;++at){app.dialogScroll_[window]=float(at*70);frame();frame();const auto rect=app.dialogRects_[window];for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==label && cmd.rect.cy()>rect.y+32 && cmd.rect.cy()<rect.bottom()-16)return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};}
                throw std::runtime_error("Mask UI action unreachable: "+label);
            };
            auto action=[&](const char *window,const char *label){click(scrollTo(window,localized(label,language)));};
            auto finish=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);while((app.spectrumFuture_.valid() || app.spectralRenderFuture_.valid()) && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(1));}require(!app.spectrumFuture_.valid() && !app.spectralRenderFuture_.valid() && app.spectrumError_.empty(),"Mask UI background job failed");frame();};
            for(auto item:{std::pair{"Analysis low / Hz","100"},std::pair{"Analysis high / Hz","5000"}}){const auto pos=scrollTo("spectrum",localized(item.first,language));click({app.dialogRects_["spectrum"].x+230,pos.y},2);gui::Input input;input.text=item.second;frame(input);key(gui::Key::Enter);}
            action("spectrum","Analyze spectrum");finish();require(app.spectrumResult_.has_value() && app.spectrumResult_->minimumHz==100 && app.spectrumResult_->maximumHz==5000,"Mask UI FFT frequency range did not follow controls");
            action("spectrum","Free spectral mask...");app.dialogRects_["spectral-mask"]={280,40,860,800};frame();frame();gui.bringToFront("spectral-mask");frame();require(app.spectralMaskOpen_ && app.spectralMaskWork_,"Mask editor did not open");
            auto canvas=[&]{app.dialogScroll_["spectral-mask"]=0;frame();frame();gui::Rect result{};for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Image && std::abs(cmd.rect.h-250)<.1f && cmd.rect.w>700 && app.dialogRects_["spectral-mask"].contains({cmd.rect.cx(),cmd.rect.cy()}))result=cmd.rect;require(result.w>700,"Mask image canvas missing");return result;};
            auto point=[&](gui::Rect box,double time,double hz){const auto &grid=app.spectralMaskWork_->grid;return gui::Vec2{box.x+float(time/grid.durationSeconds)*box.w,box.bottom()-float(std::log(hz/grid.minimumHz)/std::log(grid.maximumHz/grid.minimumHz))*box.h};};
            auto stroke=[&](const std::vector<gui::Vec2> &points){gui::Input input;input.mouse=points.front();frame(input);input.buttons[0]=true;input.presses[0]=1;frame(input);input.presses[0]=0;for(auto p:points){input.mouse=p;frame(input);}input.buttons[0]=false;input.releases[0]=1;frame(input);frame();require(app.spectrumError_.empty(),"Mask mouse gesture failed");};
            auto tool=[&](const char *name){const auto label=scrollTo("spectral-mask",localized("Mask tool",language));click({app.dialogRects_["spectral-mask"].x+240,label.y});click(textPoint(localized(name,language)));};
            auto number=[&](const char *label,const char *value){const auto pos=scrollTo("spectral-mask",localized(label,language));click({app.dialogRects_["spectral-mask"].x+230,pos.y},2);gui::Input input;input.text=value;frame(input);key(gui::Key::Enter);};
            const auto original=app.document_;app.play();require(app.playing_,"Mask continuity fixture did not play");std::array<float,512> song{};app.engine_.process(song.data(),256);const auto position=app.engine_.position();auto box=canvas();stroke({point(box,.1,431.25),point(box,.4,500),point(box,.8,600)});require(app.playing_ && app.engine_.position()==position,"Offline mask edit interrupted or sought song playback");app.engine_.process(song.data(),256);require(app.engine_.position()==position+256,"Song did not continue after mask commit");app.stop();
            require(app.document_.spectralMasks.size()==1,"Actual freehand painting did not enter project");const auto painted=app.document_;const auto count=[&]{return std::count_if(app.document_.spectralMasks[0].grid.gain.begin(),app.document_.spectralMasks[0].grid.gain.end(),[](auto value){return value!=0;});};const auto paintedCells=count();require(paintedCells>100,"Mouse stroke did not fill its path");shot("free-mask-painted");
            action("spectral-mask","Undo");require(app.document_==original,"A mask stroke was not one project undo step");action("spectral-mask","Redo");require(app.document_==painted,"Mask stroke redo changed grid or source");
            auto loseFocus = [&](gui::Input input) {
                input.mouse = {0, 0};
                input.buttons[0] = false;
                input.focusLost = true;
                frame(input);
                frame();
            };
            auto dragWithoutRelease = [&](gui::Vec2 start, gui::Vec2 end) {
                gui::Input input;
                input.mouse = start;
                frame(input);
                input.buttons[0] = true;
                input.presses[0] = 1;
                frame(input);
                input.presses[0] = 0;
                input.mouse = end;
                frame(input);
                return input;
            };
            box = canvas();
            auto held = dragWithoutRelease(point(box, .2, 1000), point(box, .45, 1400));
            require(app.spectralMaskDragging_ && app.document_ == painted,
                    "Brush must remain uncommitted while held");
            const auto partial = *app.spectralMaskWork_;
            require(partial != painted.spectralMasks.front(), "Focus brush fixture did not paint");
            loseFocus(held);
            require(!app.spectralMaskDragging_ && !app.spectralMaskGesture_ &&
                    app.document_.spectralMasks.front() == partial,
                    "Focus loss changed the last valid brush path");
            const auto interrupted = app.document_;
            action("spectral-mask", "Undo");
            require(app.document_ == painted, "Focus brush was not one undo step");
            action("spectral-mask", "Redo");
            require(app.document_ == interrupted, "Redo changed the interrupted brush path");
            action("spectral-mask", "Undo");
            require(app.document_ == painted, "Focus fixture did not restore the original painting");

            tool("Select");
            box = canvas();
            held = dragWithoutRelease(point(box, .2, 300), point(box, .7, 700));
            require(app.spectralMaskSelecting_, "Focus selection fixture did not start");
            const auto selection = app.spectralMaskSelection_;
            loseFocus(held);
            require(!app.spectralMaskSelecting_ && app.spectralMaskHasSelection_ &&
                    app.spectralMaskSelection_ == selection && app.document_ == painted,
                    "Focus loss moved selection away from the last valid pointer");

            app.spectralRegionDraft_ = {.25, .6, 300., 700., -12., 0., true};
            app.spectralRegionAnchor_ = {.25, 300.};
            app.spectralRegionDragging_ = true;
            const auto region = app.spectralRegionDraft_;
            loseFocus(held);
            require(!app.spectralRegionDragging_ && app.spectralRegionOpen_ &&
                    app.spectralRegionDraft_ == region && app.document_ == painted,
                    "Focus loss moved the spectrogram region draft");
            app.spectralRegionOpen_ = false;
            tool("Erase");box=canvas();stroke({point(box,.4,500),point(box,.4,500)});require(count()<paintedCells && count()>0,"Actual erase did not locally restore original spectrum");
            tool("Select");box=canvas();stroke({point(box,.2,300),point(box,.7,700)});require(app.spectralMaskHasSelection_,"Mask selection drag failed");
            number("Selection from / s","0.2");number("Selection to / s","0.7");number("Selection low / Hz","300");number("Selection high / Hz","700");number("Paint / selection dB","-18");action("spectral-mask","Fill selection");
            const auto filled=app.document_;action("spectral-mask","Erase selection");require(app.document_!=filled,"Selection erase did not clear its cells");action("spectral-mask","Undo");require(app.document_==filled,"Selection erase undo failed");number("Move time / s","0.1");number("Move pitch / cents","100");action("spectral-mask","Move mask selection");require(app.document_!=filled && app.spectralMaskSelection_[0]>.29,"Time/frequency selection move failed");const auto moved=app.document_;shot("free-mask-selection");
            action("spectral-mask","Preview mask");finish();require(app.assetPreview_ && !app.spectralRenderedPath_.empty() && !app.spectralRenderedStale_,"Actual mask preview did not play current render");
            const auto rendered=SampleAsset::load(app.spectralRenderedPath_);auto amplitude=[&](std::span<const float> samples,double hz){std::complex<double> sum{};for(unsigned i=19200;i<28800;++i)sum+=double(samples[i*2])*std::polar(1.,-2*3.14159265358979323846*hz*i/48000);return std::abs(sum);};
            const auto attenuation=amplitude(rendered.stereo,431.25)/amplitude(raw,431.25);require(std::abs(attenuation-std::pow(10.,-18./20))<.01,"Mask UI preview file did not apply selection dB");
            std::vector<float> preview(96000);for(unsigned at=0;at<48000;at+=256)app.assetPreview_->engine.process(preview.data()+at*2,std::min(256u,48000-at));require(amplitude(preview,1300)>1 && std::abs(amplitude(preview,431.25)/amplitude(preview,1300)-amplitude(rendered.stereo,431.25)/amplitude(rendered.stereo,1300))<.01,"Preview engine did not reproduce masked frequency balance");app.stop();
            // Start another real render, then mutate history before its result
            // can be consumed by draw(). It must remain visibly stale/muted.
            app.spectralMaskPreviewPending_=true;app.startSpectralRender(output/("stale-mask-"+newId()+".wav"));app.restoreHistory(false);finish();require(!app.assetPreview_ && app.spectralRenderedStale_,"A stale mask render was automatically previewed");app.restoreHistory(true);require(app.document_==moved,"Mask history changed while rendering");
            action("spectral-mask","Preview mask");finish();app.stop();
            const auto beforeImport=app.document_;const auto maskedAsset=app.spectralRenderedPath_;const auto close=app.dialogRects_["spectral-mask"];click({close.right()-12,close.y+11});require(!app.spectralMaskOpen_,"Mask close button failed");
            action("spectrum","Import resynthesized audio");require(app.document_.channels.size()==beforeImport.channels.size()+1 && pathFromUtf8(app.document_.channels.back().asset)==maskedAsset && app.document_.spectralMasks==beforeImport.spectralMasks,"Masked WAV import lost its audio path or mask recipe");key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeImport,"Masked audio import undo changed mask data");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_.channels.size()==beforeImport.channels.size()+1,"Masked audio import redo failed");key(gui::Key::Z,gui::ModCtrl);action("spectrum","Free spectral mask...");frame();
            const auto project=std::filesystem::absolute(output/"free-mask.cwv");app.fileChooser_=[&](FileDialogKind kind)->std::optional<std::filesystem::path>{return kind==FileDialogKind::ProjectSave?project:std::filesystem::path{};};action("spectral-mask","Save project...");frame();require(std::filesystem::is_regular_file(project) && loadProject(project)==app.document_,"Actual mask project save failed");
            const auto saved=app.document_;app.pendingProjectAction_=AppShell::ProjectAction::Open;app.pendingProjectPath_=project;app.completeProjectAction();require(app.document_==saved && !app.spectralMaskPreviewPending_,"Mask project reopen lost edits or retained automatic preview");
            app.spectrumOpen_=true;frame();frame();gui.bringToFront("spectrum");frame();const auto &entry=app.document_.spectralMasks[0];const auto label=pathToUtf8(pathFromUtf8(entry.asset).filename())+" / "+std::to_string(entry.startSeconds)+" s / "+std::to_string(entry.grid.minimumHz)+"-"+std::to_string(entry.grid.maximumHz)+" Hz";click(scrollTo("spectrum",label));finish();require(app.spectralMaskOpen_ && app.spectralMaskWork_ && *app.spectralMaskWork_==entry,"Saved mask source/analysis/grid did not reopen through its button");
            require(spectralSourceFingerprint(48000,SampleAsset::load(source).stereo)==entry.fingerprint,"Mask editing modified original source audio");shot("free-mask-reopened");
            std::cout<<"PASS free mask GUI: actual paint/erase/select, numeric time-Hz/dB, move, one-stroke undo-redo, rendered audition, stale-result guard, save/open and source identity; attenuation="<<attenuation<<'\n';return 0;
        }
