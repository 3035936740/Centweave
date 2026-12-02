// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included inside UiTests::run, sharing real panel events and the file chooser.
        if(test=="midi-sysex"){
            const auto original=app.document_;
            app.midiInput_=MidiInputPort::createLoopback();
            app.midiConnectedName_="SysEx loopback";
            const std::array<std::uint8_t,6> raw{0xf0,0x7d,1,2,3,0xf7};
            app.midiInput_->injectSysEx(std::span(raw).first(3),1,1000000);
            app.midiTick();require(app.midiSysExInbox_.messages().empty(),"Partial SysEx reached inbox");
            app.midiInput_->injectSysEx(std::span(raw).subspan(3),2,2000000);
            app.midiTick();require(app.midiSysExInbox_.messages().size()==1,"Completed SysEx did not reach real panel");
            require(app.midiSysExInbox_.messages()[0].timestampNs==1000000,"Panel lost SysEx start timestamp");
            app.midiPanelOpen_=true;shot("midi-sysex-received");
            const auto target=output/"received.syx";
            app.fileChooser_=[&](FileDialogKind kind){require(kind==FileDialogKind::SysExSave,"Wrong SysEx file kind");return std::optional(target);};
            click(textPoint(localized("Save received SysEx",language)));
            std::ifstream saved(target,std::ios::binary);std::vector<unsigned char> content((std::istreambuf_iterator<char>(saved)),{});
            require(content.size()==raw.size() && std::equal(raw.begin(),raw.end(),content.begin()),"Panel export changed raw SysEx");
            app.fileChooser_=[](FileDialogKind){return std::optional(std::filesystem::path{});};
            click(textPoint(localized("Save received SysEx",language)));
            require(app.midiSysExInbox_.messages().size()==1,"Cancelled save cleared inbox");
            app.midiInput_->injectSysEx(std::span(raw).subspan(3),3,3000000);app.midiTick();
            require(app.midiInput_ && app.midiSysExInputErrors_==SysExMalformed && app.midiSysExInbox_.messages().size()==1,
                    "Orphan SysEx was silently ignored by the panel");
            app.midiInput_->injectSysEx({},0,0,true);app.midiTick();
            app.midiInput_->injectSysEx(raw,0,0);app.midiTick();
            require(app.midiInput_ && app.midiSysExInputErrors_==(SysExMalformed|SysExDriverError|SysExInvalidTimestamp) &&
                    app.midiSysExInbox_.messages().size()==1,"SysEx error detail or accepted capture was lost");
            shot("midi-sysex-error");
            app.midiSysExInputErrors_=0;
            require(app.midiInput_->injectSysEx(raw,4,4000000) &&
                    app.midiInput_->injectSysEx(std::span(raw).first(3),5,5000000),"Disconnect fixture could not queue input");
            click(textPoint(localized("Disconnect MIDI",language)));
            require(!app.midiInput_ && app.midiSysExInbox_.messages().size()==2 &&
                    app.midiSysExInbox_.messages().back().timestampNs==4000000 &&
                    app.midiSysExInputErrors_==SysExDriverError,
                    "Disconnect lost accepted input or hid a partial SysEx");
            click(textPoint(localized("Clear received SysEx",language)));
            require(app.midiSysExInbox_.messages().empty() && app.midiSysExError_.empty() && !app.midiSysExInputErrors_,
                    "Clear SysEx did not clear inbox and diagnostics");
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Old SysEx source");
            app.midiInput_->injectSysEx(raw,0,0);
            frame();frame();
            require(app.midiSysExInputErrors_==SysExInvalidTimestamp && app.midiSysExInbox_.messages().empty(),
                    "Rejected SysEx entered an empty inbox");
            click(textPoint(localized("Clear received SysEx",language)));
            require(!app.midiSysExInputErrors_,"Cannot clear a diagnostic when the SysEx inbox is empty");
            require(app.midiInput_->injectSysEx(raw,6,6000000) &&
                    app.midiInput_->injectSysEx(std::span(raw).first(3),7,7000000),"Replacement fixture could not queue input");
            app.replaceMidiInput(MidiInputPort::createLoopback(),"New SysEx source");
            require(app.midiInput_ && app.midiConnectedName_=="New SysEx source" &&
                    app.midiSysExInbox_.messages().size()==1 && app.midiSysExInputErrors_==SysExDriverError,
                    "Device switch lost the old complete SysEx or its partial diagnostic");
            require(app.midiInput_->injectSysEx(raw,8,8000000),"New device refused SysEx");
            app.midiTick();
            const auto &received=app.midiSysExInbox_.messages();
            require(received.size()==2 && received[0].timestampNs==6000000 && received[1].timestampNs==8000000,
                    "Device switch duplicated or reordered raw SysEx");
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Faulted SysEx source");
            app.midiInput_->setAudioSink(nullptr,nullptr); // Exercise the panel drain, without live MIDI dispatch.
            require(app.midiInput_->inject({0x00643c90,0,0}) &&
                    app.midiInput_->injectSysEx(raw,9,9000000) &&
                    app.midiInput_->injectSysEx(raw,10,10000000) &&
                    app.midiInput_->injectSysEx(raw,11,11000000) &&
                    app.midiInput_->injectSysEx(std::span(raw).first(3),12,12000000),
                    "Faulted input fixture could not queue MIDI");
            app.midiTick();
            const auto &faulted=app.midiSysExInbox_.messages();
            std::cout<<"SYSEX_FAULT_RECOVERY connected="<<bool(app.midiInput_)<<" packets="<<faulted.size()
                     <<" flags="<<app.midiSysExInputErrors_<<" midiError="<<app.midiError_;
            for(const auto &message:faulted)std::cout<<" timestamp="<<message.timestampNs;
            std::cout<<std::endl;
            require(!app.midiInput_ && faulted.size()==5 &&
                    faulted[0].timestampNs==6000000 && faulted[1].timestampNs==8000000 &&
                    faulted[2].timestampNs==9000000 && faulted[3].timestampNs==10000000 &&
                    faulted[4].timestampNs==11000000 && app.midiSysExInputErrors_==SysExDriverError,
                    "A failed short-message drain lost complete SysEx or hid an unfinished tail");
            for(const auto &message:faulted)
                require(message.size==raw.size() && std::equal(raw.begin(),raw.end(),message.bytes.begin()),
                        "Fault recovery changed received SysEx");
            frame();frame();
            click(textPoint(localized("Clear received SysEx",language)));
            require(app.midiSysExInbox_.messages().empty() && !app.midiSysExInputErrors_,
                    "Fault recovery diagnostics could not be cleared");
            require(app.document_==original,"Raw SysEx capture silently modified musical project");
            const auto spec=fileDialogSpec(FileDialogKind::SysExSave);
            require(spec.save && spec.defaultExtension==".syx" && spec.extensions==std::vector<std::string>{".syx"},"SysEx fallback file filter wrong");
            shot("midi-sysex-cleared");
            std::cout<<"PASS SysEx actual MIDI panel receive/save/cancel/error/disconnect/clear; raw bytes preserved; document unchanged\n";
            return 0;
        }
