// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
        if(test=="midi-sysex-recording"){
            app.stop();app.document_=demoDocument();app.document_.channels.resize(1);app.document_.patterns.resize(1);app.document_.clips.resize(1);app.document_.patterns[0].notes.clear();app.document_.bpm=120;app.document_.tempo.clear();app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
#ifdef _WIN32
            const auto *identityInput=std::getenv("CENTWEAVE_TEST_WINMM_IDENTITY_INPUT");
            const auto *identityOutput=std::getenv("CENTWEAVE_TEST_WINMM_IDENTITY_OUTPUT");
            if(identityInput || identityOutput){
                require(identityInput && *identityInput && identityOutput && *identityOutput,
                        "Physical SysEx recording requires both WinMM endpoint names");
                require(app.headlessAudio_ && !app.device_ && !app.auditionDevice_,
                        "Physical SysEx recording requires silent headless rendering");
                const auto midiFile=output/"physical-identity.mid";
                require(!std::filesystem::exists(midiFile) && !std::filesystem::exists(output/"physical-identity.mid.tmp"),
                        "Physical SysEx MIDI destination already exists; use a fresh output directory");
                const auto select=[](const std::vector<MidiDevice> &ports,std::string_view name){
                    const auto match=[&](const MidiDevice &port){return port.name==name;};
                    require(std::count_if(ports.begin(),ports.end(),match)==1,
                            "Requested WinMM endpoint is absent or its name is ambiguous");
                    return *std::find_if(ports.begin(),ports.end(),match);
                };
                const auto source=select(MidiInputPort::devices(),identityInput);
                const auto destination=select(midiLoopbackOutputs(),identityOutput);
                app.replaceMidiInput(std::make_unique<MidiInputPort>(source,true),source.name,source.deviceInterface);
                app.midiRecordingAdvances_.clear();
                int advanceMs=0;
                if(const auto *setting=std::getenv("CENTWEAVE_TEST_WINMM_RECORD_ADVANCE_MS")){
                    const std::string_view value(setting);
                    const auto end=value.data()+value.size();
                    const auto parsed=std::from_chars(value.data(),end,advanceMs);
                    require(parsed.ec==std::errc{} && parsed.ptr==end &&
                            std::abs(static_cast<long long>(advanceMs))<=app.midiRecordingAdvanceLimitMs_,
                            "Invalid physical MIDI recording advance");
                    app.saveMidiRecordingAdvance(source.name,advanceMs,source.deviceInterface);
                    app.midiRecordingAdvances_.clear();
                    app.loadAudioSettings();
                    require(app.midiRecordingAdvance(source.name,source.deviceInterface)==advanceMs,
                            "Physical port recording advance did not survive settings reload");
                }
                app.midiRecordSysEx_=true;
                app.startMidiRecording();
                app.refreshMidiAudio();
                require(app.midiTake_ && app.midiControlTake_ && app.midiTakeSysEx_ && app.midiTakeAdvanceMs_==advanceMs,
                        "Physical SysEx take did not start with the requested port advance");

                using Clock=std::chrono::steady_clock;
                using namespace std::chrono_literals;
                const auto toNs=[](Clock::time_point time){
                    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
                };
                DevicePreviewClock previewClock;
                std::array<float,512> audio{};
                const auto advance=[&]{
                    const auto now=toNs(Clock::now());
                    const auto block=previewClock.next(now,256,48000,50000000);
                    app.engine_.processInputAt(nullptr,0,audio.data(),256,now,block);
                };
                advance();
                auto next=Clock::now();
                // Leave enough recorded audio before the inquiry to exercise positive advances without clamping.
                if(advanceMs){
                    const auto warmThrough=next+std::chrono::milliseconds(std::max(0,advanceMs)+16);
                    while(next<warmThrough){
                        std::this_thread::sleep_until(next+=5333333ns);
                        advance();
                        app.midiTick();
                    }
                }
                const auto sentAfter=toNs(Clock::now());
                auto query=std::async(std::launch::async,sendMidiIdentityRequest,destination);
                const auto deadline=Clock::now()+2s;
                while(Clock::now()<deadline && app.midiControlTake_->sysExEvents().empty()){
                    if(query.valid() && query.wait_for(0ms)==std::future_status::ready)query.get();
                    std::this_thread::sleep_until(next+=5333333ns);
                    advance();
                    app.midiTick();
                    require(app.midiInput_ && app.midiControlTake_ && app.midiError_.empty() &&
                            !app.midiTakeSysExLoss_ && !app.midiTakeTimingLoss_,
                            "Physical WinMM SysEx capture reported input or timing loss");
                }
                if(query.valid())query.get();
                const auto &inbox=app.midiSysExInbox_.messages();
                require(inbox.size()==1 && app.midiControlTake_->sysExEvents().size()==1,
                        "Expected one timestamped device identity reply in the SysEx take");
                const auto &reply=inbox.front();
                const std::span bytes(reply.bytes.data(),reply.size);
                require(bytes.size()>=6 && validMidiSysExData(bytes) && bytes[1]==0x7e &&
                        bytes[3]==0x06 && bytes[4]==0x02 && reply.timestampNs &&
                        reply.completedAtNs>=sentAfter && reply.completedAtNs>=reply.timestampNs && reply.inputOrder,
                        "Received packet is not a complete device identity reply to this inquiry");
                const std::vector<std::uint8_t> expected(bytes.begin(),bytes.end());
                const auto sample=app.engine_.midiEventFrameAt(reply.completedAtNs);
                const auto takeSample=sample-48*advanceMs;
                const auto captured=app.midiControlTake_->sysExEvents().front();
                require(sample>0 && takeSample>0 && captured.at==Beat::fromDouble(double(takeSample)/24000.) &&
                        captured.bytes==expected && app.midiTake_->size()==0 && app.midiControlTake_->events().empty(),
                        "Physical reply bytes or completion time changed during recording");
                app.midiSysExInbox_.save(output/"physical-identity.syx");
                app.finishMidiRecording(true);
                require(!app.midiTake_ && !app.midiTakeTimingLoss_ && !app.midiTakeSysExLoss_ &&
                        app.document_.patterns.size()==2 && app.document_.patterns.back().notes.empty() &&
                        app.document_.patterns.back().midiControls.empty() &&
                        app.document_.patterns.back().midiSysEx==std::vector{captured},
                        "Keep changed or lost the physical SysEx take");
                app.replaceMidiInput(nullptr);

                const auto projectFile=output/"physical-identity.cwv";
                app.saveTo(projectFile);
                const auto reopened=loadProject(projectFile);
                require(reopened==app.document_,"Reopened project changed the physical SysEx take");
                MidiExportReport report;
                exportMidi(reopened,midiFile,&report);
                require(report.completed && !report.notes,"Physical SysEx MIDI export did not complete");
                std::ifstream midi(midiFile,std::ios::binary);
                const std::vector<std::uint8_t> wire{std::istreambuf_iterator<char>(midi),{}};
                std::size_t cursor=0;
                const auto read=[&](unsigned size,std::size_t end){
                    require(size<=end-cursor,"Truncated physical SysEx SMF");
                    std::uint32_t value=0;
                    while(size--)value=(value<<8)|wire[cursor++];
                    return value;
                };
                const auto vlq=[&](std::size_t end){
                    std::uint32_t value=0;
                    for(unsigned i=0;i<4;++i){
                        const auto byte=read(1,end);
                        value=(value<<7)|(byte&127);
                        if(byte<128)return value;
                    }
                    throw std::runtime_error("Invalid SMF variable-length field");
                };
                require(read(4,wire.size())==0x4d546864 && read(4,wire.size())==6 &&
                        read(2,wire.size())==1,"Invalid physical SysEx SMF header");
                const auto tracks=read(2,wire.size());
                require(read(2,wire.size())==960,"Unexpected physical SysEx SMF time division");
                unsigned messages=0;
                for(unsigned track=0;track<tracks;++track){
                    require(read(4,wire.size())==0x4d54726b,"Missing physical SysEx SMF track");
                    const auto length=read(4,wire.size());
                    require(length<=wire.size()-cursor,"Physical SysEx SMF track overruns file");
                    const auto end=cursor+length;
                    std::uint64_t tick=0;
                    while(cursor<end){
                        tick+=vlq(end);
                        const auto status=read(1,end);
                        if(status==0xff){
                            (void)read(1,end);
                            const auto size=vlq(end);
                            require(size<=end-cursor,"Truncated SMF meta event");
                            cursor+=size;
                        }else if(status==0xf0){
                            const auto size=vlq(end);
                            require(size<=end-cursor && size+1==expected.size() &&
                                    std::equal(expected.begin()+1,expected.end(),wire.begin()+cursor) &&
                                    tick==std::uint64_t(std::llround(captured.at.value()*960)),
                                    "Exported SMF changed the physical SysEx payload or tick");
                            cursor+=size;
                            ++messages;
                        }else{
                            require(status>=0x80 && status<0xf0,"Invalid event in physical SysEx SMF");
                            const auto type=status&0xf0;
                            (void)read(type==0xc0 || type==0xd0?1:2,end);
                        }
                    }
                }
                require(cursor==wire.size() && messages==1,"Physical SysEx SMF did not contain exactly one reply");
                std::cout<<"PASS physical WinMM SysEx take input="<<source.name<<" output="<<destination.name
                         <<" bytes="<<expected.size()<<" frame="<<sample<<" advanceMs="<<advanceMs
                         <<" recordedFrame="<<takeSample<<" beat="<<captured.at.value()
                         <<" raw/project/SMF match"<<std::endl;
                return 0;
            }
#endif
            // These takes deliberately contain CC11, which is opt-in for live input.
            app.midiExpressionInput_=true;
            app.engine_.setMidiExpressionInput(true);
            app.auditionEngine_.setMidiExpressionInput(true);
            app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="SysEx recording loopback";app.midiPanelOpen_=true;
            shot("sysex-record-before");click(textPoint(localized("Include SysEx in MIDI take",language)));require(app.midiRecordSysEx_,"Actual SysEx capture checkbox did not enable");shot("sysex-record-enabled");
            const auto original=app.document_;
            click(textPoint(localized("Record MIDI take",language)));require(bool(app.midiTake_) && app.midiTakeSysEx_,"SysEx take did not start");
            app.refreshMidiAudio();
            constexpr std::uint64_t epoch=10000000000ULL,stamp=epoch+2000000;
            std::array<float,1024> audio{};app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
            const std::array<std::uint8_t,5> a{0xf0,0x7d,1,2,0xf7},b{0xf0,0x7d,3,4,0xf7};
            auto send=[&](unsigned status,unsigned key,unsigned value,std::uint64_t ns){require(app.midiInput_->inject({status|(key<<8)|(value<<16),0,ns}),"Loopback note/CC injection failed");};
            send(176,7,80,stamp);require(app.midiInput_->injectSysEx(a,2,stamp),"First SysEx injection failed");
            send(144,69,100,stamp);require(app.midiInput_->injectSysEx(b,2,stamp),"Second SysEx injection failed");send(176,11,90,stamp);
            app.midiTick();require(app.midiInput_ && app.midiError_.empty(),"Mixed input sequence failed");
            require(app.midiControlTake_->sysExEvents().size()==2 && app.midiControlTake_->events().size()==2,"Mixed take lost SysEx or CC");
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch+10666667);
            send(128,69,0,epoch+12000000);app.midiTick();shot("sysex-recording");
            click(textPoint(localized("Stop and keep MIDI take",language)));require(!app.midiTake_,"Actual Keep did not end take");
            const auto saved=app.document_;const auto &p=saved.patterns.back();
            require(p.midiSysEx.size()==2 && p.notes.size()==1 && p.midiControls.size()==2,"Keep lost mixed SysEx/notes/CC");
            require(p.midiControls[0].order==1 && p.midiSysEx[0].order==2 && p.notes[0].midiOrder==3 && p.midiSysEx[1].order==4 && p.midiControls[1].order==5,"Same-time recording order was changed");
            require(p.midiSysEx[0].at==p.notes[0].start && p.midiSysEx[0].at==p.midiControls[0].at,"Same-time input shifted musical position");
            require(p.midiSysEx[0].bytes==std::vector<std::uint8_t>(a.begin(),a.end()) && p.midiSysEx[1].bytes==std::vector<std::uint8_t>(b.begin(),b.end()),"Recorded SysEx bytes changed");
            app.saveTo(output/"recorded-sysex.cwv");require(loadProject(output/"recorded-sysex.cwv")==saved,"SysEx take save/reopen changed project");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"SysEx take Undo was not atomic");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"SysEx take Redo lost events");
            bool blocked=false;try{compilePlayback(saved,48000);}catch(const std::exception &e){blocked=std::string(e.what()).find("SysEx")!=std::string::npos;}
            require(blocked && app.document_==saved,"Unsupported playback silently discarded SysEx");
            // System-only takes must survive Keep; disabling capture must still
            // retain raw input in the session inbox without adding project data.
            key(gui::Key::Z,gui::ModCtrl);app.releaseMidiNotes(true);app.midiControlInput_.reset();app.seekBeat_=0;app.startMidiRecording();app.refreshMidiAudio();
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
            app.midiInput_->injectSysEx(std::span(a).first(3),0,epoch-5000000000ULL);
            app.midiInput_->injectSysEx(std::span(a).subspan(3),0,epoch-1000000000ULL,false,stamp);app.midiTick();
            require(app.midiInput_ && app.midiControlTake_->sysExEvents().size()==1,"Long SysEx start outside clock history was lost");
            const auto completedBeat=app.midiControlTake_->sysExEvents()[0].at.value();
            const auto nextBeat=app.midiCaptureBeat(epoch+1000000);
            require(completedBeat>0 && nextBeat && *nextBeat==completedBeat,"Later short packet was placed before completed SysEx");
            app.finishMidiRecording(true);
            require(app.document_.patterns.back().notes.empty() && app.document_.patterns.back().midiControls.empty() && app.document_.patterns.back().midiSysEx.size()==1,"SysEx-only take was discarded as empty or gained phantom CCs");
            key(gui::Key::Z,gui::ModCtrl);app.midiRecordSysEx_=false;app.seekBeat_=0;app.startMidiRecording();app.refreshMidiAudio();
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);app.midiInput_->injectSysEx(a,2,stamp);app.midiTick();
            require(app.midiControlTake_->sysExEvents().empty() && !app.midiSysExInbox_.messages().empty(),"Disabled SysEx capture discarded raw input or recorded it");
            // A regressing driver timestamp must also keep the take alive with SysEx capture disabled.
            const auto beatAtStamp=app.midiCaptureBeat(stamp);
            const auto releaseBeat=app.midiCaptureBeat(epoch+4000000);
            require(beatAtStamp && releaseBeat && *beatAtStamp>0 && *releaseBeat>*beatAtStamp,"Short MIDI capture clock not established");
            send(176,7,80,stamp);send(176,11,90,epoch+1000000);send(144,69,100,epoch+1000000);
            send(128,69,0,epoch+4000000);app.midiTick();
            require(app.midiInput_ && app.midiTake_ && app.midiError_.empty(),"Regressing short MIDI timestamp ended the take");
            const auto &controls=app.midiControlTake_->events();
            require(controls.size()==2 && controls[0].at==Beat::fromDouble(*beatAtStamp) && controls[1].at==controls[0].at &&
                    controls[0].controller==7 && controls[1].controller==11 && controls[0].order<controls[1].order,
                    "Regressing CC lost its receipt order or shifted the earlier capture");
            const auto notes=app.midiTake_->snapshot(app.midiTake_->latestBeat());
            require(notes.size()==1 && notes[0].start==controls[0].at && notes[0].midiOrder>controls[1].order &&
                    Beat::fromDouble(notes[0].start.value()+notes[0].duration.value())==Beat::fromDouble(*releaseBeat),
                    "Regressing Note On reordered events or shifted the forward Note Off");
            app.finishMidiRecording(false);require(app.document_==original,"Discard changed original document");shot("sysex-record-discarded");
            app.midiRecordSysEx_=true;app.seekBeat_=0;app.startMidiRecording();app.refreshMidiAudio();
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
            // Overflow before Keep, with no intervening GUI tick to read the driver error.
            for(unsigned i=0;i<17;++i)require(app.midiInput_->injectSysEx(a,2,stamp),"SysEx burst injection failed");
            app.finishMidiRecording(true);
            require(app.midiInput_ && app.document_.patterns.back().midiSysEx.size()==16 &&
                    (app.midiSysExInputErrors_&SysExOverflow) &&
                    app.status_=="MIDI take kept with missing SysEx messages.","Keep hid SysEx queue overflow or lost accepted packets");
            app.restoreHistory(false);require(app.document_==original,"Undo did not restore the pre-take project");
            app.releaseMidiNotes(true);app.midiControlInput_.reset();app.seekBeat_=0;
            app.startMidiRecording();app.refreshMidiAudio();
            require(!app.midiTakeSysExLoss_,"New take inherited the previous overflow");
            app.midiControlTake_=std::make_unique<MidiControlTake>(app.midiTake_->channel(),app.midiTake_->origin(),a.size());
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
            require(app.midiInput_->injectSysEx(a,2,stamp) && app.midiInput_->injectSysEx(b,2,stamp),"Budget fixture injection failed");
            send(176,11,90,stamp);app.midiTick();
            require(app.midiInput_ && app.midiTakeSysExLoss_ && app.midiControlTake_->sysExEvents().size()==1 &&
                    app.midiControlTake_->events().size()==1,"Take budget failure interrupted later MIDI input");
            shot("sysex-record-loss");
            require(app.midiTakeSysExLoss_ && app.midiSysExError_=="SysEx take limit reached",
                    "Take budget rejection was not reported");
            app.finishMidiRecording(true);
            require(app.document_.patterns.back().midiSysEx.size()==1 && app.document_.patterns.back().midiControls.size()==1 &&
                    app.status_=="MIDI take kept with missing SysEx messages.","Keep lost accepted events after the take budget filled");
            app.restoreHistory(false);require(app.document_==original,"Undo did not restore the pre-take project");
            for(bool keepDirectly:{false,true}){
                app.releaseMidiNotes(true);app.midiControlInput_.reset();app.seekBeat_=0;
                app.startMidiRecording();app.refreshMidiAudio();
                const auto inboxStart=app.midiSysExInbox_.messages().size();
                constexpr unsigned smallBlock=32;
                constexpr unsigned endOfHistory=512+MidiRecordingClock::historyBlocks*smallBlock;
                const auto at=[&](unsigned offset){return epoch+std::uint64_t(std::llround(offset*1e9/48000.));};
                app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
                require(app.engine_.midiEventFrameAt(stamp,false,true)>=0 &&
                        app.midiInput_->injectSysEx(a,2,stamp),"Could not queue a SysEx before clock eviction");
                for(unsigned offset=512;offset<endOfHistory;offset+=smallBlock)
                    app.engine_.processInputAt(nullptr,0,audio.data(),smallBlock,at(offset));
                const auto recent=at(endOfHistory-smallBlock/2);
                require(app.engine_.midiEventFirstTimestamp()==epoch &&
                        app.engine_.midiEventFrameAt(stamp,false,true)==-1 &&
                        app.engine_.midiEventFrameAt(recent,false,true)>=0,
                        "Audio clock fixture did not evict the older message");
                require(app.midiInput_->injectSysEx(b,std::uint32_t((recent-epoch)/1000000),recent),"Could not queue a later SysEx");
                send(176,11,90,recent);
                if(!keepDirectly){
                    app.midiTick();
                    require(app.midiInput_ && app.midiTake_ && app.midiTakeTimingLoss_ &&
                            app.midiError_.empty() && app.midiControlTake_->sysExEvents().size()==1,
                            "An expired SysEx stopped capture or was recorded at a guessed position");
                }
                app.finishMidiRecording(true);
                const auto &inbox=app.midiSysExInbox_.messages();
                require(app.midiInput_ && inbox.size()==inboxStart+2 &&
                        std::equal(a.begin(),a.end(),inbox[inboxStart].bytes.begin()) &&
                        std::equal(b.begin(),b.end(),inbox[inboxStart+1].bytes.begin()),
                        "Clock expiry lost complete raw SysEx or disconnected the input");
                const auto &kept=app.document_.patterns.back();
                require(kept.midiSysEx.size()==1 && kept.midiControls.size()==1 &&
                        kept.midiSysEx[0].bytes==std::vector<std::uint8_t>(b.begin(),b.end()) &&
                        kept.midiSysEx[0].at==kept.midiControls[0].at &&
                        kept.midiSysEx[0].order<kept.midiControls[0].order &&
                        app.status_=="MIDI take kept. Some events lacked an audio clock position.",
                        "Keep hid the timing loss or lost later timed events");
                app.restoreHistory(false);
                require(app.document_==original,"Undo did not restore the project after clock expiry");
            }
            for(bool keepDirectly:{false,true}){
                app.releaseMidiNotes(true);app.midiControlInput_.reset();app.seekBeat_=0;
                app.startMidiRecording();app.refreshMidiAudio();
                app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
                const auto inboxStart=app.midiSysExInbox_.messages().size();
                // Route acknowledges driver copies so the UI sees the bad timestamp
                // itself and does not synthesize extra audition while recovering.
                app.midiInput_->setAudioSink([](void *,const MidiStampedMessage &)noexcept{return true;},
                                            nullptr,app.midiAudioEpoch_);
                require(app.midiInput_->injectSysEx(a,2,stamp),"Could not enqueue SysEx before bad timestamp");
                send(144,69,100,0);
                send(176,7,80,stamp);
                send(128,69,0,0);
                const std::array<std::uint8_t,5> rawOnly{0xf0,0x7d,5,6,0xf7};
                require(app.midiInput_->injectSysEx(rawOnly,9000,0,false,stamp),
                        "Could not enqueue a complete SysEx with no driver timestamp");
                require(app.midiInput_->injectSysEx(b,2,stamp),"Could not enqueue SysEx after bad timestamp");
                send(176,11,90,stamp);
                if(keepDirectly)app.finishMidiRecording(true);else app.midiTick();
                require(!app.midiTake_ && app.midiTakeTimingLoss_ &&
                        (keepDirectly?bool(app.midiInput_):!app.midiInput_ &&
                         app.midiError_=="Invalid MIDI driver timestamp"),
                        "Invalid MIDI timestamp did not recover or report the take correctly");
                const auto &kept=app.document_.patterns.back();
                const auto &inbox=app.midiSysExInbox_.messages();
                require(inbox.size()==inboxStart+3 && (app.midiSysExInputErrors_&SysExInvalidTimestamp) &&
                        std::equal(a.begin(),a.end(),inbox[inboxStart].bytes.begin()) &&
                        !inbox[inboxStart+1].timestampNs &&
                        std::equal(rawOnly.begin(),rawOnly.end(),inbox[inboxStart+1].bytes.begin()) &&
                        std::equal(b.begin(),b.end(),inbox[inboxStart+2].bytes.begin()),
                        "Timestamp fault lost or reordered complete raw SysEx");
                require(kept.notes.empty() && kept.midiSysEx.size()==2 && kept.midiControls.size()==2 &&
                        kept.midiSysEx[0].bytes==std::vector<std::uint8_t>(a.begin(),a.end()) &&
                        kept.midiSysEx[1].bytes==std::vector<std::uint8_t>(b.begin(),b.end()) &&
                        kept.midiSysEx[0].at==kept.midiSysEx[1].at &&
                        kept.midiSysEx[0].at==kept.midiControls[0].at &&
                        kept.midiControls[0].at==kept.midiControls[1].at &&
                        kept.midiSysEx[0].order==1 && kept.midiControls[0].order==2 &&
                        kept.midiSysEx[1].order==3 && kept.midiControls[1].order==4,
                        "Timestamp fault dropped later valid SysEx or controller events from the take");
                const auto file=output/(keepDirectly?"sysex-invalid-timestamp-keep.cwv":"sysex-invalid-timestamp-recovery.cwv");
                app.saveTo(file);
                require(loadProject(file)==app.document_,"Recovered MIDI take changed on reopen");
                app.restoreHistory(false);
                require(app.document_==original,"Undo did not restore the project after MIDI fault recovery");
                if(!app.midiInput_)app.replaceMidiInput(MidiInputPort::createLoopback(),"SysEx recording loopback");
            }
            std::cout<<"PASS invalid MIDI timestamp recovery and Keep preserve raw-only SysEx, later timed SysEx and CC without phantom notes"<<std::endl;
            app.releaseMidiNotes(true);app.midiControlInput_.reset();
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);
            app.loop_=true;app.seekBeat_=0;app.midiRecordSysEx_=true;
            app.startMidiRecording();app.refreshMidiAudio();
            auto obsolete=app.document_;
            Note ghost;
            ghost.id=newId();ghost.channelId=obsolete.channels[0].id;
            ghost.pitch.value=440;ghost.duration=Beat(1);
            obsolete.patterns[0].notes.push_back(ghost);
            require(app.engine_.queuePlaybackUpdate(app.document_,obsolete,true),"Could not queue SysEx loop fixture");
            app.engine_.processInputAt(nullptr,0,audio.data(),512,epoch);
            require(app.midiInput_->injectSysEx(a,2,stamp),"Loop SysEx injection failed");
            app.drainMidiInput();
            require(app.midiControlTake_->sysExEvents().size()==1 && app.engine_.hasUnappliedPlaybackUpdate(),
                    "SysEx was not captured before the queued loop boundary");
            std::vector<float> acrossBoundary(48000);
            app.engine_.process(acrossBoundary.data(),24000);
            require(!app.engine_.hasUnappliedPlaybackUpdate() && app.engine_.instrument(0)->logicalVoices()==0,
                    "Queued note-only loop played after SysEx capture");
            app.finishMidiRecording(false);
            app.stop();app.loop_=false;app.midiPanelOpen_=false;
            app.document_=saved;
            auto target=app.document_.channels[0];
            target.id=newId();target.name="SysEx target";
            app.document_.channels.push_back(target);
            app.patternIndex_=app.document_.patterns.size()-1;
            const auto beforeEdit=app.document_;
            frame();click(textPoint(localized("EDIT",language)));
            click(textPoint(localized("MIDI event editor",language)));
            click(textPoint(localized("CC / Program",language)));
            click(textPoint("SysEx"));
            require(app.midiEventSysExView_,"SysEx editor list was not selected");
            const auto findRow=[&](std::string_view bytes){
                std::optional<gui::Vec2> point;
                for(const auto *list:gui.drawOrder())for(const auto &c:list->commands()){
                    if(c.type!=gui::DrawCmd::Text)continue;
                    const auto text=std::string_view(list->textData()).substr(c.offset,c.count);
                    if(text.find("| SysEx |")!=std::string_view::npos && text.find(bytes)!=std::string_view::npos)
                        point=gui::Vec2{c.rect.cx(),c.rect.cy()};
                }
                require(point.has_value(),"Recorded SysEx packet row was missing");
                return *point;
            };
            click(findRow("F0 7D 01 02 F7"));
            require(app.midiEventSelected_==p.midiSysEx[0].id,"SysEx editor changed the stable selection");
            textPoint(localized("SysEx message length",language));
            textPoint("5 B");
            char beatText[32];std::snprintf(beatText,sizeof(beatText),"%.6f",p.midiSysEx[0].at.value());
            click(textPoint(beatText),2);
            gui::Input typed;typed.text="0.5";frame(typed);key(gui::Key::Enter);
            auto moved=beforeEdit;
            auto &movedPackets=moved.patterns.back().midiSysEx;
            movedPackets[0].at=Beat(1,2);movedPackets[0].order=0;movedPackets[0].orderAt={};
            std::swap(movedPackets[0],movedPackets[1]);
            require(app.document_==moved,"Moving SysEx changed its bytes, peers or capture order");
            auto trackField=textPoint(localized("Event track",language));trackField.x+=158;
            click(trackField);click(textPoint(target.name));
            auto rerouted=moved;rerouted.patterns.back().midiSysEx[1].channelId=target.id;
            require(app.document_==rerouted,"SysEx retarget changed the payload or timing");
            click(textPoint(localized("Delete MIDI event",language)));
            auto deleted=rerouted;deleted.patterns.back().midiSysEx.pop_back();
            require(app.document_==deleted,"Deleting SysEx changed another recorded event");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==rerouted,"SysEx deletion did not undo");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==moved,"SysEx reroute did not undo");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeEdit,"SysEx move did not restore original capture order");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
            require(app.document_==rerouted,"SysEx edit redo lost timing or routing");
            app.saveTo(output/"edited-sysex.cwv");
            require(loadProject(output/"edited-sysex.cwv")==rerouted,"Edited SysEx failed to round-trip");
            std::cout<<"PASS SysEx mixed same-time capture, clock eviction, safe editor retime/retarget/delete, save/reopen and Undo/Redo\n";return 0;
        }
