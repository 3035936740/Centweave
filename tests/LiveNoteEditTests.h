// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
inline void liveNoteEditTests(const std::filesystem::path &out,const std::filesystem::path &sf2,const std::filesystem::path &plugin){
    const auto sample=std::filesystem::absolute(out/"live-note-sine.wav");
    {SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(sample.string().c_str(),SFM_WRITE,&info);check(file!=nullptr,"Live source create failed");
        std::vector<float> data(96000);for(std::size_t i=0;i<data.size();++i)data[i]=float(.2*std::sin(i*2*std::numbers::pi*440/48000));
        sf_writef_float(file,data.data(),data.size());sf_close(file);}
    auto base=[&]{auto d=demoDocument();d.channels.resize(1);auto &c=d.channels[0];c.kind="sampler";c.asset=pathToUtf8(sample);c.sampler.rootHz=440;c.sampler.loop=true;c.sampler.attack=.5;c.sampler.decay=.2;c.sampler.sustain=.7;c.sampler.release=0;
        d.patterns.resize(1);d.patterns[0].notes={{"held-a",Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,440},.5},{"held-b",Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,660},.5}};
        d.clips.resize(1);d.clips[0].length=Beat(12);d.loopRange=false;return d;};
    auto render=[](AudioEngine &e,unsigned frames){std::vector<float> audio(frames*2);e.process(audio.data(),frames);return audio;};
    auto compare=[&](AudioEngine &a,AudioEngine &b,unsigned frames){const auto x=render(a,frames),y=render(b,frames);double difference=0;for(std::size_t i=0;i<x.size();++i)difference=std::max(difference,std::abs(double(x[i])-y[i]));near(difference,0,1e-6,"Live edit differs from direct voice update");};
    auto idAt=[](const Document &d,double hz){const auto p=compilePlayback(d,48000);const auto at=std::find_if(p.events.begin(),p.events.end(),[&](const auto &e){return e.on && !e.pitch && !e.expression && e.hz==hz;});check(at!=p.events.end(),"Test note not compiled");return at->id;};
    test("Stable scheduled IDs survive insertion, deletion, clip reordering and repetitions",[&]{
        auto d=base();const auto a=idAt(d,440),b=idAt(d,660);check(a && b && a!=b && a<(1ull<<62) && b<(1ull<<62),"Runtime IDs outside reserved range");
        auto n=d.patterns[0].notes[0];n.id="inserted";n.pitch.value=880;d.patterns[0].notes.insert(d.patterns[0].notes.begin(),n);check(idAt(d,440)==a && idAt(d,660)==b,"Insertion changed held voice identity");
        d.patterns[0].notes.erase(d.patterns[0].notes.begin()+1);check(idAt(d,660)==b,"Deletion changed another voice ID");
        auto clip=d.clips[0];clip.id="other-clip";d.clips.insert(d.clips.begin(),clip);auto p=compilePlayback(d,48000);std::vector<std::uint64_t> ids;for(const auto &e:p.events)if(e.on)ids.push_back(e.id);std::sort(ids.begin(),ids.end());check(std::adjacent_find(ids.begin(),ids.end())==ids.end(),"Overlapping clips share voice IDs");
        std::reverse(d.clips.begin(),d.clips.end());auto reordered=compilePlayback(d,48000);std::vector<std::uint64_t> order;for(const auto &e:reordered.events)if(e.on)order.push_back(e.id);std::sort(order.begin(),order.end());check(ids==order,"Clip order changed IDs");
        d.clips.resize(1);d.clips[0].repeat=true;d.clips[0].loopLength=Beat(4);p=compilePlayback(d,48000);ids.clear();for(const auto &e:p.events)if(e.on)ids.push_back(e.id);std::sort(ids.begin(),ids.end());check(ids.size()==6 && std::adjacent_find(ids.begin(),ids.end())==ids.end(),"Repeated occurrences share IDs");
    });
    test("Held pitch, velocity policy, deletion and note length preserve the running sampler",[&]{
        auto before=base();auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(before,out,48000);b->prepare(before,out,48000);compare(*a,*b,12000);
        const auto aid=idAt(before,440);auto pitch=before;pitch.patterns[0].notes[0].pitch.value=564.707394928;pitch.patterns[0].notes[0].velocity=.1;
        check(a->queuePlaybackUpdate(before,pitch),"Held pitch rejected");b->instrument(0)->setPitch(aid,pitch.patterns[0].notes[0].pitch.value);compare(*a,*b,1024);check(a->position()==13024 && a->instrument(0)->logicalVoices()==2 && !a->takePlanRejection(),"Held update restarted transport or lost another voice");
        auto deleted=pitch;deleted.patterns[0].notes.erase(deleted.patterns[0].notes.begin());check(a->queuePlaybackUpdate(pitch,deleted),"Held deletion rejected");b->instrument(0)->noteOff(aid);compare(*a,*b,512);check(a->instrument(0)->logicalVoices()==1,"Deletion released unrelated voice");
        auto extended=deleted;extended.patterns[0].notes[0].duration=Beat(8);check(a->queuePlaybackUpdate(deleted,extended),"Held lengthening rejected");render(*a,96000-unsigned(a->position())+1);check(a->instrument(0)->logicalVoices()==1 && !a->takePlanRejection(),"Old Note Off survived lengthening");
        auto shortened=extended;shortened.patterns[0].notes[0].duration=Beat(1);const auto position=a->position();check(a->queuePlaybackUpdate(extended,shortened),"Past Note Off rejected");render(*a,256);check(a->position()==position+256 && a->instrument(0)->logicalVoices()==0,"Shortening did not release only the held voice");
    });
    test("Cursor-boundary events are delivered once, including after seek and late note insertion",[&]{
        for(bool seek:{false,true}){
            auto d=base();d.patterns[0].notes[1].start=Beat(1);auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(d,out,48000);b->prepare(d,out,48000);
            if(seek){a->seek(24000);b->seek(24000);}else compare(*a,*b,24000);
            auto changed=d;changed.patterns[0].notes[0].pitch.value=443;b->instrument(0)->setPitch(idAt(d,440),443);check(a->queuePlaybackUpdate(d,changed),"Boundary update rejected");compare(*a,*b,512);check(a->instrument(0)->logicalVoices()==2,"Boundary Note On duplicated or omitted");
        }
        auto before=base();before.patterns[0].notes.clear();auto after=before;after.patterns[0].notes=base().patterns[0].notes;
        auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(before,out,48000);b->prepare(after,out,48000);a->seek(12000);b->seek(12000);check(a->queuePlaybackUpdate(before,after),"Past insertion rejected");compare(*a,*b,1024);check(a->instrument(0)->logicalVoices()==2,"Inserted held notes did not start at elapsed phase");
        auto future=after;future.patterns[0].notes[0].start=Beat(6);check(a->queuePlaybackUpdate(after,future),"Moving held note to future rejected");render(*a,256);check(a->instrument(0)->logicalVoices()==1,"Move did not release original held voice");
        auto expired=future;expired.patterns[0].notes[1].start=Beat(0);expired.patterns[0].notes[1].duration=Beat(1,8);check(a->queuePlaybackUpdate(future,expired),"Expired note edit rejected");render(*a,256);check(a->instrument(0)->logicalVoices()==0,"Entirely past replacement stayed held");
    });
    test("Live expression curves resolve at actual adoption time and removed lanes reset",[&]{
        auto before=base();before.channels[0].kind="clap";before.channels[0].asset=pathToUtf8(plugin);before.patterns[0].notes.resize(1);
        for(bool isolated:{false,true}){
            auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();const auto worker=isolated?std::filesystem::path(CW_APP_PATH):std::filesystem::path{};
            a->prepare(before,out,48000,true,worker);b->prepare(before,out,48000,true,worker);compare(*a,*b,12000);check(a->instrument(0)->supportsLivePitch(),"Live pitch metadata missing");
            auto after=before;auto &n=after.patterns[0].notes[0];n.pitchCurve={{Beat(0),0},{Beat(2),80}};n.pressureCurve={{Beat(0),.2},{Beat(2),.8}};n.brightnessCurve={{Beat(0),.1},{Beat(2),.9}};
            // Compilation starts here, but publication deliberately arrives later.
            auto update=compilePlaybackChange(before,after,a->playbackCompileContext());compare(*a,*b,113);const auto cursor=a->position();const auto &v=update->deltas[0].after;const auto id=idAt(before,440);
            b->instrument(0)->setPitch(id,v.valueAt(0,cursor,440));b->instrument(0)->setPressure(id,v.valueAt(1,cursor,0));b->instrument(0)->setBrightness(id,v.valueAt(2,cursor,64./127));
            // Compare until just before the next generated expression event, then remove all lanes.
            check(a->queueCompiledPlayback(update,a->playbackGeneration())==PlaybackQueueResult::Queued,"Expression edit rejected");compare(*a,*b,15);
            auto removed=after;removed.patterns[0].notes[0].pitchCurve.clear();removed.patterns[0].notes[0].pressureCurve.clear();removed.patterns[0].notes[0].brightnessCurve.clear();
            check(a->queuePlaybackUpdate(after,removed),"Expression removal rejected");b->instrument(0)->setPitch(id,440);b->instrument(0)->setPressure(id,0);b->instrument(0)->setBrightness(id,64./127);compare(*a,*b,512);check(a->instrument(0)->logicalVoices()==1 && !a->takePluginProcessingError(),"Expression update lost native/remote voice");
        }
    });
    test("Calibrated SF2 changes a held pitch without restarting or affecting its partner",[&]{
        auto d=base();d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(sf2);auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(d,out,48000);b->prepare(d,out,48000);compare(*a,*b,12000);
        auto after=d;after.patterns[0].notes[0].pitch.value=431;b->instrument(0)->setPitch(idAt(d,440),431);check(a->queuePlaybackUpdate(d,after),"SF2 held pitch rejected");compare(*a,*b,12000);check(a->instrument(0)->logicalVoices()==2,"SF2 partner voice lost");
    });
    test("Moving a held note between existing channels and muting it preserves its partner",[&]{
        auto d=base();auto other=d.channels[0];other.id="second";d.channels.push_back(other);d.clips[0].channelId.clear();
        auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(d,out,48000);b->prepare(d,out,48000);compare(*a,*b,12000);
        auto moved=d;moved.patterns[0].notes[0].channelId=other.id;const auto id=idAt(d,440);b->instrument(0)->noteOff(id);b->instrument(1)->seekNote(id,440,.5,.25);b->instrument(1)->setNoteVolume(id,Note::velocityPlaybackGain);
        check(a->queuePlaybackUpdate(d,moved),"Existing channel move rejected");compare(*a,*b,512);check(a->instrument(0)->logicalVoices()==1 && a->instrument(1)->logicalVoices()==1,"Moved note affected partner or old channel remained held");
        auto muted=moved;muted.clips[0].muted=true;check(a->queuePlaybackUpdate(moved,muted),"Clip mute rejected");render(*a,256);check(!a->instrument(0)->logicalVoices() && !a->instrument(1)->logicalVoices(),"Clip mute left held notes");
        auto restored=moved;check(a->queuePlaybackUpdate(muted,restored),"Clip restore rejected");render(*a,256);check(a->instrument(0)->logicalVoices()==1 && a->instrument(1)->logicalVoices()==1,"Clip restore did not seek both voices");
        auto outOfBand=restored;outOfBand.patterns[0].notes[0].pitch.value=28160;check(a->queuePlaybackUpdate(restored,outOfBand),"Out-of-band model rejected");render(*a,256);check(a->instrument(1)->logicalVoices()==0 && a->instrument(0)->logicalVoices()==1,"Out-of-band pitch silently clamped or affected partner");
    });
    test("Shared MIDI CLAP live edits preserve the voice and retain playable pitch",[&]{
        const auto fixture=std::filesystem::path(CW_EXPRESSION_STATE_TEST_PATH);
        for(bool isolated:{false,true}){
            auto d=base();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(fixture);d.patterns[0].notes.resize(1);
            const auto worker=isolated?std::filesystem::path(CW_APP_PATH):std::filesystem::path{};
            auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();
            a->prepare(d,out,48000,true,worker);b->prepare(d,out,48000,true,worker);
            check(a->instrument(0)->usesSharedMidiPitchBend() && a->instrument(0)->supportsLivePitch(),"Shared MIDI live pitch missing");
            compare(*a,*b,12000);
            auto after=d;after.patterns[0].notes[0].pitch.value=440*std::exp2(50./1200);
            b->instrument(0)->setPitch(idAt(d,440),after.patterns[0].notes[0].pitch.value);
            check(a->queuePlaybackUpdate(d,after),"Playable live MIDI bend rejected");compare(*a,*b,512);
            auto outside=after;outside.patterns[0].notes[0].pitch.value=880;
            check(a->queuePlaybackUpdate(after,outside),"Out-of-range pitch edit did not reach playback");compare(*a,*b,512);
            check(a->position()==13024 && a->instrument(0)->logicalVoices()==1 && !a->takePluginProcessingError(),"Shared MIDI edit stopped playback or lost the voice");
        }
    });
    test("128 expressed CLAP voices can all move at once without exhausting event storage",[&]{
        for(bool isolated:{false,true}){
            auto d=base();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(plugin);d.patterns[0].notes.clear();
            for(unsigned i=0;i<128;++i){Note n;n.id="burst-"+std::to_string(i);n.duration=Beat(4);n.pitch.value=440+i;n.velocity=.005;n.pressureCurve={{Beat(0),.4}};n.brightnessCurve={{Beat(0),.6}};d.patterns[0].notes.push_back(n);}
            auto a=std::make_unique<AudioEngine>();a->prepare(d,out,48000,true,isolated?std::filesystem::path(CW_APP_PATH):std::filesystem::path{});render(*a,12000);check(a->instrument(0)->logicalVoices()==128 && !a->takePluginProcessingError(),"Initial expressed burst failed");
            auto after=d;for(auto &n:after.patterns[0].notes)n.start=Beat(1,8);check(a->queuePlaybackUpdate(d,after),"128-voice active move rejected");const auto audio=render(*a,1024);check(a->instrument(0)->logicalVoices()==128 && !a->takePluginProcessingError() && !a->takePlanRejection(),"Live burst overflowed adapter/bridge storage");check(std::any_of(audio.begin(),audio.end(),[](float x){return std::abs(x)>1e-6;}),"Live burst silent");
        }
    });
    test("An initially rejected SF2 pitch can become audible without moving transport",[&]{
        for(double rejected:{18000.,28160.}){
            auto d=base();d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(sf2);d.patterns[0].notes.resize(1);d.patterns[0].notes[0].pitch.value=rejected;
            auto a=std::make_unique<AudioEngine>();a->prepare(d,out,48000);render(*a,12000);check(!a->instrument(0)->logicalVoices(),"Out-of-map fixture unexpectedly audible");
            auto after=d;after.patterns[0].notes[0].pitch.value=431;check(a->queuePlaybackUpdate(d,after),"Rejected pitch correction not queued");const auto audio=render(*a,24000);check(a->position()==36000 && a->instrument(0)->logicalVoices()==1,"Corrected note did not start");check(std::abs(hzToCents(frequency(audio,4000,20000),431))<.1,"Corrected SF2 frequency differs from target");
        }
    });
    test("Count-in defers live adoption until musical time starts",[&]{
        auto before=base(),after=before;after.patterns[0].notes[0].pitch.value=443;
        auto a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();a->prepare(before,out,48000);b->prepare(after,out,48000);a->beginCountIn(1,1,64);b->beginCountIn(1,1,64);const auto remaining=unsigned(a->countInRemaining());check(remaining>1,"Count-in fixture too short");
        check(a->queuePlaybackUpdate(before,after),"Count-in update not queued");compare(*a,*b,remaining-1);check(a->position()==0 && !a->instrument(0)->logicalVoices(),"Count-in consumed a musical Note On early");compare(*a,*b,17);check(a->position()==16 && a->instrument(0)->logicalVoices()==2 && !a->takePlanRejection(),"Count-in boundary failed to adopt new notes");
    });
    test("Oversized active reconciliation rejects the whole batch before sending events",[&]{
        auto d=base();auto a=std::make_unique<AudioEngine>();a->prepare(d,out,48000);render(*a,512);auto after=d;after.patterns[0].notes[0].pitch.value=442;
        for(unsigned i=0;i<5000;++i)after.patterns[0].notes.push_back({"active-limit-"+std::to_string(i),Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,443},.5});
        check(a->queuePlaybackUpdate(d,after),"Batch was not compiled");render(*a,256);check(a->takePlanRejection() && a->position()==768 && a->instrument(0)->logicalVoices()==2,"Oversized batch partly applied or reset cursor");
        // Precise old/new intervals must not treat the gap between them as active.
        auto past=base();past.patterns[0].notes.clear();for(unsigned i=0;i<5000;++i)past.patterns[0].notes.push_back({"gap-"+std::to_string(i),Beat(0),Beat(1,8),Pitch{PitchBinding::AbsoluteHz,440},.5});
        auto future=past;for(auto &n:future.patterns[0].notes)n.start=Beat(6);a->prepare(past,out,48000);a->seek(12000);check(a->queuePlaybackUpdate(past,future),"Inactive gap edit rejected");render(*a,256);check(!a->takePlanRejection() && !a->instrument(0)->logicalVoices() && a->position()==12256,"Interval union falsely overflowed a wholly inactive gap");
    });
}
