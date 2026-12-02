// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "../tools/RealtimeAllocationTrace.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/MidiPlayback.h"
#include "Sf2ExpressionTestAccess.h"
inline void sourceSwapTests(const std::filesystem::path &out,const std::filesystem::path &sf2,const std::filesystem::path &plugin){
    const auto first=std::filesystem::absolute(out/"source-swap-a.wav"),second=std::filesystem::absolute(out/"source-swap-b.wav");
    auto wave=[](const auto &file,double level){SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *f=sf_open(file.string().c_str(),SFM_WRITE,&info);check(f,"Source swap WAV open");std::vector<float> samples(96000);for(unsigned i=0;i<samples.size();++i)samples[i]=float(level*std::sin(i*2*std::numbers::pi*440/48000));check(sf_writef_float(f,samples.data(),samples.size())==samples.size(),"Source swap WAV write");sf_close(f);};wave(first,.2);wave(second,.08);
    auto base=[&]{auto d=demoDocument();d.channels.resize(1);auto &c=d.channels[0];c.kind="sampler";c.asset=pathToUtf8(first);c.pan=-1;c.sampler.loop=true;c.sampler.rootHz=440;c.sampler.attack=.1;c.sampler.decay=.2;c.sampler.sustain=.7;c.sampler.release=0;
        auto other=c;other.id="partner";other.pan=1;d.channels.push_back(other);d.patterns.resize(1);d.patterns[0].notes={{"source-a",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,440},.5},{"source-b",Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,660},.5,"partner"}};d.clips.resize(1);d.clips[0].channelId.clear();d.clips[0].length=Beat(12);return d;};
    auto render=[](AudioEngine &e,unsigned frames){std::vector<float> data(frames*2);e.process(data.data(),frames);return data;};
    auto wait=[](PlaybackCompiler &worker,std::uint64_t ticket){const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(8);for(;;){if(auto r=worker.take()){check(r->ticket==ticket,"Stale source preparation published");return r;}check(std::chrono::steady_clock::now()<until,"Source preparation timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
    auto prepare=[&](AudioEngine &e,PlaybackCompiler &worker,const Document &before,const Document &after){auto r=wait(worker,worker.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),e.playbackCompileContext()));check(r->error.empty() && r->update && r->sourceChange && r->compilerThread!=std::this_thread::get_id(),"Source did not prepare on worker");return r;};
    auto replayControls=[&](bool samplerReplay,bool crossKind=false){
        const auto piano=std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2";
        std::uint64_t comparisons=0;
        for(unsigned rate:{44100u,48000u})for(bool toPiano:{false,true})for(bool sostenuto:{false,true})for(bool transportLoop:{false,true})for(unsigned controlEdit=0;controlEdit<4;++controlEdit){
            if(controlEdit && (rate!=48000 || sostenuto))continue;
            if(crossKind && (rate!=48000 || toPiano || controlEdit>1))continue;
            const auto beat=[&](unsigned frame){return Beat(std::int64_t(frame)*2,rate);};
            const unsigned prefix=2003,target=prefix+(transportLoop?7500u:unsigned(std::ceil(rate*.2)));
            auto before=base();before.masterGain=1;
            auto &source=before.channels[0];source.kind=samplerReplay?"sampler":"sf2";
            source.asset=pathToUtf8(samplerReplay?(toPiano?first:second):(toPiano?sf2:piano));
            source.pan=-1;source.gain=1;
            if(samplerReplay){source.sampler.resamplingQuality=toPiano;source.sampler.release=.075;}
            auto &pattern=before.patterns[0];auto &held=pattern.notes[0];
            held.channelId=source.id;held.midiChannel=2;held.start=Beat{};held.duration=beat(1800);
            pattern.notes[1].duration=Beat(4);
            Note later=held;later.id="source-after-adoption";later.start=beat(target+100);later.duration=beat(500);later.pitch.value=550;
            pattern.notes.push_back(later);
            auto control=[&](const char *id,unsigned at,unsigned cc,unsigned value){
                MidiControlEvent event;event.id=id;event.at=beat(at);event.channelId=source.id;event.midiChannel=2;
                event.controller=cc;event.value=value;pattern.midiControls.push_back(event);
            };
            control("source-volume",0,7,93);
            if(!samplerReplay && !crossKind){
                control("source-program",32,0,0);
                pattern.midiControls.back().kind=MidiControlKind::ProgramChange;
            }
            control("source-pedal",1000,sostenuto?66:64,127);
            control("fade-volume",target+17,7,57);
            control("fade-pan",target+33,10,91);
            control("source-pedal-up",target+64,sostenuto?66:64,0);
            pattern.masterExpression={{"source-pressure",beat(700),source.id,2,.6,false},
                {"source-brightness",beat(1100),source.id,2,.6,true},
                {"fade-pressure",beat(target+128),source.id,2,.8,false}};
            pattern.notes[0].pressureCurve={{beat(100),.2,false},{beat(1500),.7,false}};
            pattern.notes[0].brightnessCurve={{beat(100),.4,false},{beat(1500),.8,false}};
            if(transportLoop){before.loopRange=true;before.loopStart=Beat{};before.loopEnd=beat(30000);}
            auto after=before;
            const bool incomingSampler=samplerReplay!=crossKind;
            auto &incoming=after.channels[0];
            incoming.kind=incomingSampler?"sampler":"sf2";
            incoming.asset=pathToUtf8(incomingSampler?(toPiano?second:first):(toPiano?piano:sf2));
            if(incomingSampler)incoming.sampler.resamplingQuality=!toPiano;
            auto &nextPattern=after.patterns[0];
            if(controlEdit==1){
                nextPattern.midiControls[0].value=71;
                const auto volume=std::find_if(nextPattern.midiControls.begin(),nextPattern.midiControls.end(),
                    [](const auto &event){return event.id=="fade-volume";});
                volume->value=84;
                nextPattern.midiControls.back().at=beat(target+95);
            }else if(controlEdit==2){
                pattern.midiControls.clear();
                pattern.masterExpression.clear();
            }else if(controlEdit==3){
                nextPattern.midiControls.clear();
                nextPattern.masterExpression.clear();
            }
            if(controlEdit){
                for(auto *part:{&pattern,&nextPattern}){
                    part->midiControls.push_back({"partner-volume",beat(8),"partner",0,7,100,false});
                    part->midiControls.push_back({"partner-fade-volume",beat(target+75),"partner",0,7,68,false});
                    std::stable_sort(part->midiControls.begin(),part->midiControls.end(),
                        [](const auto &a,const auto &b){return a.at.value()<b.at.value();});
                }
            }
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),old.get()})engine->prepare(before,out,rate);
            fresh->prepare(after,out,rate);
            std::array<float,512> a{},b{},c{};
            auto advance=[&](unsigned count){
                actual->process(a.data(),count);old->process(b.data(),count);fresh->process(c.data(),count);
            };
            if(transportLoop)for(auto *engine:{actual.get(),old.get(),fresh.get()})engine->setLoop(true);
            const auto preRoll=prefix+(transportLoop?30000u:0u);
            for(unsigned done=0;done<preRoll;){const auto count=std::min(256u,preRoll-done);advance(count);done+=count;}
            const auto owner=actual->instrument(0),partner=actual->instrument(1);
            const auto generation=actual->playbackGeneration();
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            if(!result->error.empty())std::cerr<<result->error<<std::endl;
            check(result->error.empty() && result->update && result->update->replaySourceMask==1 &&
                  result->update->adoptionTime && result->update->adoptionTime->frame==target,
                  "Controlled source was not replayed to its exact future frame");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                  "Controlled source update was not queued");
            probe::Allocations allocations;
            for(unsigned at=prefix;at<target+6000;){
                const auto count=std::min(127u,target+6000-at);
                probe::enter(&allocations);actual->process(a.data(),count);probe::leave();
                old->process(b.data(),count);fresh->process(c.data(),count);
                for(unsigned frame=0;frame<count;++frame){
                    const auto when=at+frame;
                    const double mix=when<target?0.:std::min(1.,double(when-target+1)/256);
                    near(a[2*frame],b[2*frame]*(1-mix)+c[2*frame]*mix,3e-6,
                        "Source replay/crossfade changed controller or pedal history");
                    near(a[2*frame+1],b[2*frame+1],1e-6,"Source replacement changed the partner voice");
                    comparisons+=2;
                }
                at+=count;
            }
            actual->mainThreadTick();
            check(actual->instrument(0)!=owner && actual->instrument(1)==partner &&
                  actual->sourceMatches(0,after.channels[0]) && !actual->playbackUpdatePending() &&
                  actual->playbackGeneration()==generation && !actual->takePlanRejection() &&
                  !actual->takePluginProcessingError() && !allocations.allocations && !allocations.deallocations,
                  "Controlled adoption failed, reset playback or allocated on audio");
            auto again=compilePlaybackChange(after,before,actual->playbackCompileContext());
            check(bool(again),"Controlled adoption left a stale MIDI cache");
            std::cout<<"SOURCE_REPLAY sampler="<<samplerReplay<<" crossKind="<<crossKind<<" rate="<<rate<<" direction="<<toPiano<<" sostenuto="<<sostenuto<<" loop="<<transportLoop
                     <<" controlEdit="<<controlEdit<<" target="<<target<<" hotNew=0 hotDelete=0"<<std::endl;
        }
        std::cout<<"SOURCE_REPLAY comparisons="<<comparisons<<std::endl;
    };
    test("SF2 controlled source replacements replay pedals and expressions at an exact frame",[&]{replayControls(false);});
    test("Sampler controlled source replacements replay pedals and expressions at an exact frame",[&]{replayControls(true);});
    test("Sampler controlled source exchanges history with SF2",[&]{
        replayControls(true,true);
        replayControls(false,true);
    });
    test("Sampler controlled source tempo transitions retain prepared onsets and phase",[&]{
        constexpr unsigned rate=48000,loopEnd=10000;
        const auto beat=[](unsigned frame){return Beat(frame,rate/2);};
        for(unsigned scene=0;scene<16;++scene){
            const bool history=scene>=12;
            const bool cancelled=scene==15;
            const bool cross=scene>=4 && !history;
            const bool toSf2=cross && (scene&1);
            const bool looping=history?scene==13:cross?bool(scene&2):scene==1;
            const bool controls=cross?scene<8:scene!=3;
            const unsigned prefix=looping?6700:2003,target=prefix+(looping?loopEnd/4:9600);
            auto before=base();
            auto &source=before.channels[0];
            source.sampler.tempoSync=history || (cross?toSf2:scene==0 || scene==2);
            if(cross && !toSf2){
                source.kind="sf2";
                source.asset=pathToUtf8(sf2);
            }
            source.sampler.sourceBpm=94;
            source.sampler.tempoVoices=8;
            source.sampler.release=.035;
            auto &part=before.patterns[0];
            auto &held=part.notes[0];
            held.channelId=source.id;
            held.duration=beat(controls?1800:target+2000);
            held.pitch.value=431.25;
            Note later=held;
            later.id="tempo-handoff-onset";later.start=beat(target+97);later.duration=beat(610);
            part.notes.push_back(later);
            if(controls)part.midiControls={{"tempo-handoff-volume",Beat{},source.id,0,7,97,false},
                {"tempo-handoff-pedal",beat(1000),source.id,0,64,127,false},
                {"tempo-handoff-fade-volume",beat(target+22),source.id,0,7,62,false},
                {"tempo-handoff-release",beat(target+420),source.id,0,64,0,false}};
            if(looping){before.loopRange=true;before.loopStart=Beat{};before.loopEnd=beat(loopEnd);}
            auto after=before;
            auto &replacement=after.channels[0];
            if(history){
                auto &note=after.patterns[0].notes.front();
                if(scene!=14){note.start=beat(128);note.pitch.value=471;note.velocity=.4;}
                if(scene>=14)after.patterns[0].midiControls[1].value=0;
            }else{
                replacement.kind=toSf2?"sf2":"sampler";
                replacement.asset=pathToUtf8(toSf2?sf2:second);
                replacement.sampler.tempoSync=cross?!toSf2:scene!=2;
                replacement.sampler.sourceBpm=108;
            }
            if(controls)after.patterns[0].midiControls[2].value=79;
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            actual->prepare(before,out,rate);
            old->prepare(before,out,rate,true);
            fresh->prepare(after,out,rate,true);
            for(auto *engine:{actual.get(),old.get(),fresh.get()}){
                engine->setLoop(looping);
                for(unsigned at=0;at<prefix;){
                    const auto count=std::min(256u,prefix-at);
                    render(*engine,count);at+=count;
                }
            }
            const auto owner=actual->instrument(0);
            const auto generation=actual->playbackGeneration();
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            if(!result->error.empty())std::cerr<<result->error<<std::endl;
            check(result->error.empty() && result->update && result->update->adoptionTime &&
                result->update->adoptionTime->frame==target,"Tempo source transition did not prepare at its target");
            auto *incoming=result->update->sources[0].instrument.get();
            auto *sampler=dynamic_cast<SamplerInstrument *>(incoming);
            check(toSf2?sampler==nullptr:sampler && sampler->realtimeStreamingReady(),
                "Prepared tempo transition has the wrong receiver or lacks the realtime refill worker");
            auto publication=std::make_shared<LoopPlaybackPublication>();
            if(history){
                check(result->update->replaySourceMask==1 && replacement==source,
                    "Tempo edit did not stage a replay of the same instrument");
                result->update->loopPublication=publication;
            }
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Prepared tempo source could not queue");
            if(cancelled)check(publication->cancel(),"Queued tempo edit could not be cancelled");
            probe::Allocations trace;
            std::array<float,256> a{},b{},c{};
            double historyDifference=0;
            const auto end=looping?loopEnd+700:target+4600;
            for(unsigned at=prefix;at<end;){
                const auto count=std::min(127u,end-at);
                probe::enter(&trace);actual->process(a.data(),count);probe::leave();
                old->process(b.data(),count);fresh->process(c.data(),count);
                for(unsigned i=0;i<count;++i){
                    const auto when=at+i;
                    const auto mix=cancelled || when<target?0.:std::min(1.,double(when-target+1)/256);
                    near(a[2*i],b[2*i]*(1-mix)+c[2*i]*mix,3e-6,"Tempo source fade or playback phase differs from reference");
                    near(a[2*i+1],b[2*i+1],1e-6,"Tempo source transition changed the partner track");
                    if(when>=target && when<target+420)
                        historyDifference=std::max(historyDifference,std::abs(double(b[2*i])-c[2*i]));
                }
                at+=count;
            }
            actual->mainThreadTick();
            if(history)check(historyDifference>1e-4 && publication->phase()==(cancelled?
                LoopPlaybackPublication::Phase::Cancelled:LoopPlaybackPublication::Phase::Adopted),
                "Tempo history edit was inaudible or its publication was misreported");
            check(actual->instrument(0)==(cancelled?owner:incoming) &&
                actual->sourceMatches(0,replacement) && actual->playbackGeneration()==generation &&
                !actual->playbackUpdatePending() && !actual->takePlanRejection() &&
                !actual->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
                "Tempo source transition rejected or allocated on audio");
            if(!cancelled && replacement.sampler.tempoSync)
                check(!sampler->tempoPreparationMisses() && sampler->preparedTempoStarts()==(looping?2:1),
                    "Tempo source transition used a synchronous onset after adoption");
            std::cout<<"TEMPO_SOURCE_REPLAY cross="<<cross<<" toSf2="<<toSf2<<" loop="<<looping
                <<" controls="<<controls<<" history="<<history<<" cancelled="<<cancelled
                <<" target="<<target<<" hotNewDelete=0"<<std::endl;
        }
        for(unsigned scene=0;scene<57;++scene){
            const bool standaloneNative=scene>=41;
            const bool voiceEvents=scene>=49,curveEdit=scene==50 || scene==54;
            const bool controlsOnly=scene>=36 && !standaloneNative,ccDeadline=scene==40;
            const bool mixed=scene>=4 && !standaloneNative,jointHistory=scene>=12 && mixed;
            const bool noteEdit=scene>=16 && jointHistory && !controlsOnly;
            const bool noTempo=scene>=26,splitSf2=scene>=31 && !standaloneNative;
            const bool noteDeadline=scene==20 || scene==25 || scene==30 || scene==35;
            const bool noFutureEdit=scene==16 || scene==21 || scene==26 || scene==31 || scene==36 || voiceEvents;
            const bool looping=scene==1 || scene==6 || scene==9 || scene==14 || scene==18 || scene==23 || scene==28 || scene==33 || scene==38 || scene==42 || scene==46 || curveEdit;
            const bool cancelled=scene==2 || scene==7 || scene==11 || scene==15 || scene==19 || scene==24 || scene==29 || scene==34 || scene==39 || scene==43 || scene==47 || scene==51 || scene==55;
            const bool late=scene==3 || scene==44 || scene==48 || scene==52 || scene==56;
            const bool futureSf2=scene==8 || scene==9 || scene==11 || (scene>=13 && scene<=20) ||
                (noTempo && !standaloneNative) || (scene>=45 && scene<49) || scene>=53;
            constexpr unsigned prefix=2048,loopEnd=15400;
            const unsigned target=prefix+(looping?loopEnd/4:9600);
            const unsigned firstChange=mixed?target+96:3300;
            const unsigned futureChannel=scene==5 || scene==9 || scene==14 || scene==18 || scene==23 || scene==28 || scene==33 || scene==38?1:0,historyChannel=1-futureChannel;
            auto before=base();
            auto &source=before.channels[futureChannel];source.sampler.tempoSync=scene<8;source.sampler.sourceBpm=94;
            if(futureSf2){source.kind="sf2";source.asset=pathToUtf8(sf2);}
            if(scene==22 || scene==23 || scene==42)source.sampler.resamplingQuality=true;
            source.sampler.tempoVoices=8;source.sampler.release=.02;
            if(mixed){
                auto &history=before.channels[historyChannel].sampler;
                history.tempoSync=!noTempo;history.sourceBpm=94;history.tempoVoices=8;
                if(scene==27 || scene==28)history.resamplingQuality=true;
                if(splitSf2){
                    auto &channel=before.channels[historyChannel];channel.kind="sf2";channel.asset=pathToUtf8(sf2);
                }
            }
            auto &pattern=before.patterns[0];auto &held=pattern.notes[futureChannel];held.duration=beat(1800);
            if(voiceEvents)held.duration=beat(firstChange+(curveEdit?900:0));
            if(curveEdit){
                held.pressureCurve={{Beat{},0,true},{beat(firstChange),.2,false}};
                held.brightnessCurve={{Beat{},64./127,true},{beat(firstChange),.6,false}};
            }
            if(controlsOnly)pattern.notes[historyChannel].duration=beat(1800);
            Note later=held;later.id="tempo-future-control-next-note";later.start=beat(firstChange+1700);later.duration=beat(320);
            pattern.notes.push_back(later);
            pattern.midiControls={{"tempo-future-control-pedal",beat(1000),source.id,0,64,127,false},
                {"tempo-future-control-release",beat(firstChange),source.id,0,64,0,false},
                {"tempo-future-control-gain",beat(firstChange+1200),source.id,0,7,109,false}};
            if(looping){before.loopRange=true;before.loopEnd=beat(mixed?loopEnd:6400);}
            auto after=before;auto &controls=after.patterns[0].midiControls;
            if(voiceEvents){
                auto &edited=after.patterns[0].notes[futureChannel];
                if(curveEdit){edited.pressureCurve.back().value=.8;edited.brightnessCurve.back().value=.15;}
                else edited.duration=beat(firstChange+650);
            }
            if(noteEdit){
                auto &edited=after.patterns[0].notes[futureChannel];
                edited.start=beat(96);edited.duration=beat(1704);edited.pitch.value=487;edited.velocity=.68;
            }
            if(scene==27 || scene==32){
                auto &edited=after.patterns[0].notes[historyChannel];
                edited.start=beat(64);edited.pitch.value=515;edited.velocity=.51;
            }
            if(noteDeadline)after.patterns[0].notes.back().start=beat(target-64);
            if(jointHistory && (!noteEdit || scene==17 || scene==22))controls[0].value=0;
            if(!noFutureEdit){
                controls[1].at=beat(ccDeadline?target-64:firstChange+1050);controls[2].value=48;
                controls.insert(controls.begin()+1,{"tempo-future-control-expression",beat(firstChange+300),source.id,0,11,76,false});
                if(ccDeadline)std::stable_sort(controls.begin(),controls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            }
            if(controlsOnly){
                MidiControlEvent sostenuto{"sf2-other-pedal",beat(1100),before.channels[historyChannel].id,0,66,127,false};
                pattern.midiControls.insert(pattern.midiControls.begin()+1,sostenuto);
                sostenuto.value=0;controls.insert(controls.begin()+1,sostenuto);
                if(scene==37){pattern.midiControls.front().value=0;controls.front().value=127;}
            }else if(mixed){
                // This insertion changes the earlier, unchanged pedal's source
                // row index on the other track, but not its order or sound.
                controls.insert(controls.begin(),{"tempo-other-track-history",beat(128),
                    before.channels[historyChannel].id,0,7,43,false});
            }
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            actual->prepare(before,out,rate);old->prepare(before,out,rate,true);fresh->prepare(after,out,rate,true);
            for(auto *engine:{actual.get(),old.get(),fresh.get()}){
                engine->setLoop(looping);
                if(splitSf2){
                    std::array<float,34> silence{};
                    engine->instrument(1)->render(silence.data(),17);
                }
            }
            auto *owner=actual->instrument(futureChannel);
            const auto *historyOwner=actual->instrument(historyChannel);
            check(owner,"Future controller fixture has no instrument");
            const auto generation=actual->playbackGeneration();
            std::array<float,512> a{},b{},c{};probe::Allocations trace;double futureDifference=0;
            auto compare=[&](unsigned begin,unsigned end,bool revised){
                for(unsigned at=begin;at<end;){
                    const auto count=std::min(127u,end-at);
                    probe::enter(&trace);actual->process(a.data(),count);probe::leave();
                    old->process(b.data(),count);fresh->process(c.data(),count);
                    for(unsigned i=0;i<2*count;++i){
                        const auto when=at+i/2;
                        const double blend=!revised?0.:mixed && (jointHistory || i%2==historyChannel)?
                            (when<target?0.:std::min(1.,double(when-target+1)/256)):1.;
                        near(a[i],b[i]*(1-blend)+c[i]*blend,3e-6,"Future tempo CC changed an unedited sample or missed its scheduled frame");
                        if(i%2==futureChannel && when>=firstChange)
                            futureDifference=std::max(futureDifference,std::abs(double(b[i])-c[i]));
                    }
                    at+=count;
                }
            };
            compare(0,prefix,false);
            if(splitSf2){
                const auto clock=actual->playbackCursorSnapshot();
                check(clock && clock->cachedFrames[0]<64 && clock->cachedFrames[1]<64 &&
                    clock->cachedFrames[0]!=clock->cachedFrames[1],"Dual SF2 test did not establish distinct native phases");
            }
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            if(noteDeadline || ccDeadline){
                check(result->retryMidi && result->update && result->update->safeUntil==target-64 &&
                    !result->update->adoptionTime,"Joint replay bypassed the changed future event deadline");
                compare(prefix,firstChange+2300,false);
                check(actual->instrument(futureChannel)==owner && actual->instrument(historyChannel)==historyOwner &&
                    !actual->playbackUpdatePending() && !actual->takePluginProcessingError(),
                    "A missed note deadline changed original playback");
                std::cout<<"PASS joint history retains both original tracks when a future event precedes the handoff kind="<<source.kind
                    <<" noTempo="<<noTempo<<" splitSf2="<<splitSf2<<" controlsOnly="<<controlsOnly<<'\n';
                continue;
            }
            if(!result->error.empty())std::cerr<<result->error<<std::endl;
            check(result->error.empty() && result->update && result->update->futureNativeControlMask==((jointHistory || voiceEvents)?0u:1u<<futureChannel) &&
                result->update->futureNativeVoiceEvents==voiceEvents &&
                !result->update->midiControlMask && result->update->sources.size()==unsigned(mixed)+unsigned(jointHistory) &&
                result->update->replaySourceMask==(jointHistory?3u:mixed?1u<<historyChannel:0u) &&
                (!mixed || (result->update->adoptionTime && result->update->adoptionTime->frame==target)) &&
                result->update->tempoPreparationChanges==0 &&
                ((noFutureEdit && !voiceEvents)?result->update->safeUntil>=result->update->plan.length:result->update->safeUntil==firstChange),
                "Joint playback update selected the wrong replay tracks or deadline");
            auto publication=std::make_shared<LoopPlaybackPublication>();result->update->loopPublication=publication;
            auto at=mixed?prefix:late?firstChange:firstChange-1;
            compare(prefix,at,false);
            const auto outcome=actual->queueCompiledPlayback(result->update,result->generation);
            check(outcome==(late?PlaybackQueueResult::Unsafe:PlaybackQueueResult::Queued),"Future tempo CC deadline guard failed");
            if(cancelled)check(publication->cancel(),"Could not cancel future tempo controller edit");
            compare(at,looping?(mixed?loopEnd+firstChange+2200:11900u):firstChange+2300,!cancelled && !late);
            actual->mainThreadTick();
            check(futureDifference>1e-4 && ((actual->instrument(futureChannel)!=owner)==(jointHistory && !cancelled)) &&
                ((actual->instrument(historyChannel)!=historyOwner)==(mixed && !cancelled)) && actual->playbackGeneration()==generation &&
                !actual->playbackUpdatePending() && !actual->takePlanRejection() && !actual->takePluginProcessingError() &&
                (!source.sampler.tempoSync || !static_cast<SamplerInstrument *>(owner)->tempoPreparationMisses()) &&
                !trace.allocations && !trace.deallocations &&
                (late || publication->phase()==(cancelled?LoopPlaybackPublication::Phase::Cancelled:LoopPlaybackPublication::Phase::Adopted)),
                "Future tempo CC changed the sampler, lost an onset, or reported the wrong publication result");
            std::cout<<"TEMPO_FUTURE_CC loop="<<looping<<" cancelled="<<cancelled<<" late="<<late
                <<" mixed="<<mixed<<" jointHistory="<<jointHistory<<" noteEdit="<<noteEdit<<" noTempo="<<noTempo
                <<" splitSf2="<<splitSf2<<" controlsOnly="<<controlsOnly<<" futureTrack="<<futureChannel<<" futureKind="<<source.kind
                <<" standaloneNative="<<standaloneNative<<" voiceEvents="<<voiceEvents<<" curveEdit="<<curveEdit
                <<" sameReceiver="<<(actual->instrument(futureChannel)==owner)<<" hotNewDelete=0\n";
        }
    });
    test("Sampler controlled source streams replay from an uncached seek position",[&]{
        const auto longPath=std::filesystem::absolute(out/"controlled-stream.wav");
        SF_INFO info{};
        info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(longPath.string().c_str(),SFM_WRITE,&info);
        check(file,"Could not open controlled streaming fixture");
        std::array<float,4096> samples{};
        for(unsigned offset=0;offset<4000000;offset+=unsigned(samples.size())){
            const auto count=std::min(unsigned(samples.size()),4000000-offset);
            for(unsigned i=0;i<count;++i){
                const auto at=offset+i;
                samples[i]=float((.08+at/40000000.)*std::sin(at*.051)+.025*std::cos(at*.117));
            }
            check(sf_writef_float(file,samples.data(),count)==count,"Could not write controlled streaming fixture");
        }
        sf_close(file);
        constexpr unsigned rate=48000,seekFrame=1440000,prefix=seekFrame+2003,loopFrames=12000;
        const auto beat=[](unsigned frame){return Beat(frame,rate/2);};
        for(unsigned direction=0;direction<4;++direction){
            const bool looping=direction==3;
            const auto target=prefix+(looping?loopFrames/4:9600);
            auto before=base();
            auto &source=before.channels[0];
            source.asset=pathToUtf8(direction?longPath:first);
            source.sampler.resamplingQuality=direction!=0;
            source.sampler.release=.075;
            before.clips[0].length=Beat(128);
            if(looping){
                before.loopRange=true;
                before.loopStart=beat(seekFrame);
                before.loopEnd=beat(seekFrame+loopFrames);
            }
            auto &part=before.patterns[0];
            part.notes[0].channelId=source.id;
            part.notes[0].duration=beat(seekFrame-512);
            part.notes[1].duration=Beat(128);
            part.midiControls={{"stream-volume",Beat{},source.id,0,7,93,false},
                {"stream-sustain",Beat(1),source.id,0,64,127,false},
                {"stream-fade-volume",beat(target+17),source.id,0,7,65,false},
                {"stream-pedal-up",beat(target+400),source.id,0,64,0,false}};
            Note next=part.notes[0];
            next.id="stream-new-voice";next.start=beat(target+97);next.duration=beat(1200);
            part.notes.push_back(next);
            auto after=before;
            auto &replacement=after.channels[0];
            replacement.asset=pathToUtf8(direction==1?second:longPath);
            replacement.sampler.reverse=direction>=2;
            replacement.sampler.resamplingQuality=direction!=1;
            after.patterns[0].midiControls[2].value=82;
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            actual->prepare(before,out,rate);
            old->prepare(before,out,rate,true);
            fresh->prepare(after,out,rate,true);
            for(auto *engine:{actual.get(),old.get(),fresh.get()}){
                engine->seek(seekFrame);
                if(looping)engine->setLoop(true);
                const auto preRoll=prefix+(looping?loopFrames:0);
                for(unsigned at=seekFrame;at<preRoll;){
                    const auto count=std::min(256u,preRoll-at);
                    render(*engine,count);at+=count;
                }
                check(!engine->takePluginProcessingError(),"Controlled seek missed the streaming cache");
            }
            const auto owner=actual->instrument(0);
            const auto generation=actual->playbackGeneration();
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            if(!result->error.empty())std::cerr<<result->error<<std::endl;
            check(result->error.empty() && result->update && result->update->adoptionTime &&
                result->update->adoptionTime->frame==target,"Controlled streaming source did not prepare");
            auto *prepared=dynamic_cast<SamplerInstrument *>(result->update->sources[0].instrument.get());
            check(prepared && prepared->usesStreaming()==(direction!=1) && prepared->realtimeStreamingReady(),
                "Prepared sampler kept a synchronous disk reader");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Prepared streaming source could not queue");
            probe::Allocations allocations;
            std::array<float,256> a{},b{},c{};
            const auto end=looping?seekFrame+loopFrames+512:target+4600;
            for(unsigned at=prefix;at<end;){
                const auto count=std::min(127u,end-at);
                probe::enter(&allocations);actual->process(a.data(),count);probe::leave();
                old->process(b.data(),count);fresh->process(c.data(),count);
                for(unsigned i=0;i<count;++i){
                    const auto when=at+i;
                    const double mix=when<target?0.:std::min(1.,double(when-target+1)/256);
                    near(a[2*i],b[2*i]*(1-mix)+c[2*i]*mix,3e-6,"Controlled streaming transition differed from reference");
                    near(a[2*i+1],b[2*i+1],1e-6,"Controlled streaming changed another source");
                }
                at+=count;
            }
            actual->mainThreadTick();
            check(actual->instrument(0)!=owner && actual->sourceMatches(0,replacement) &&
                actual->playbackGeneration()==generation && !actual->playbackUpdatePending() &&
                !actual->takePlanRejection() && !actual->takePluginProcessingError() &&
                !allocations.allocations && !allocations.deallocations,
                "Controlled streaming transition rejected, underrun or allocated on audio");
        }
    });
    test("SF2 controlled source history joins an independent builtin source replacement",[&]{
        constexpr unsigned rate=48000,prefix=2003,block=512;
        const auto beat=[](unsigned frame){return Beat(frame,rate/2);};
        for(unsigned pedal:{64u,66u})for(unsigned revision=0;revision<3;++revision){
            const bool rewriteControls=revision==1,missesDeadline=revision==2;
            auto before=base();
            before.channels[1].kind="sf2";
            before.channels[1].asset=pathToUtf8(sf2);
            auto &pattern=before.patterns[0];
            auto &held=pattern.notes[1];
            held.midiChannel=2;held.pitch.value=449.25;held.duration=beat(missesDeadline?4100:1800);
            pattern.midiControls={{"partner-level",beat(0),"partner",2,7,100,false},
                {"partner-hold",beat(1300),"partner",2,pedal,127,false},
                {"partner-release",beat(14500),"partner",2,pedal,0,false}};
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            if(rewriteControls){
                after.patterns[0].midiControls[0].value=58;
                after.patterns[0].midiControls[1].value=0;
            }else{
                after.patterns[0].notes[1].start=beat(400);
                after.patterns[0].notes[1].duration=beat(missesDeadline?3700:1400);
                after.patterns[0].notes[1].velocity=.7;
            }
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),old.get(),reference.get()})
                engine->prepare(engine==reference.get()?after:before,out,rate);
            const auto source=actual->instrument(0),partner=actual->instrument(1);
            const auto generation=actual->playbackGeneration();
            auto advance=[&](unsigned from,unsigned through,std::optional<unsigned> fade){
                for(unsigned at=from;at<through;){
                    const auto count=std::min(through-at,127u);
                    const auto a=render(*actual,count),b=render(*old,count),c=render(*reference,count);
                    for(unsigned i=0;i<count;++i){
                        const double blend=fade && at+i>=*fade?std::min(at+i-*fade+1,256u)/256.:0.;
                        for(unsigned channel=0;channel<2;++channel)
                            near(a[2*i+channel],b[2*i+channel]*(1-blend)+c[2*i+channel]*blend,1e-6,
                                "The sampler fade and SF2 history did not share their exact handoff");
                    }
                    at+=count;
                }
            };
            advance(0,prefix,std::nullopt);
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            check(result->error.empty() && result->update && result->sourceChange,
                "Joint SF2 history and builtin source replacement did not prepare: "+result->error);
            auto &plan=*result->update;
            check(plan.sourceMask==3 && plan.replaySourceMask==2 && !plan.midiControlMask && !plan.sf2Restore,
                "Expected replayed SF2 beside ordinary source, source mask="+std::to_string(plan.sourceMask)+
                " replay mask="+std::to_string(plan.replaySourceMask)+" control mask="+std::to_string(plan.midiControlMask));
            if(missesDeadline){
                check(result->retryMidi && !plan.adoptionTime && plan.safeUntil==4100,
                    "Changed future gate did not protect the timed handoff");
                advance(prefix,14500+block,std::nullopt);
                check(actual->instrument(0)==source && actual->instrument(1)==partner &&
                    actual->playbackGeneration()==generation && !actual->playbackUpdatePending() &&
                    !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                    "Missed preparation deadline changed one of the original sources");
                continue;
            }
            check(plan.adoptionTime.has_value(),"Missing shared adoption frame, deadline="+std::to_string(plan.safeUntil));
            const auto target=unsigned(plan.adoptionTime->frame);
            check(target>prefix && target+256<14500,"Prepared handoff did not leave room before pedal release");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Joint replace and history replay not queued");
            advance(prefix,14500+block,target);
            actual->mainThreadTick();
            check(actual->instrument(0)!=source && actual->instrument(1)!=partner &&
                actual->playbackGeneration()==generation && actual->position()==14500+block &&
                !actual->playbackUpdatePending() && !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                "Timed handoff did not transfer both sources without resetting transport");
        }
    });
    test("SF2 controlled source import joins an ordinary builtin swap in a recording loop",[&]{
        constexpr unsigned rate=48000,loopEnd=12000,prefix=2003,block=512;
        for(bool editControls:{false,true}){
            auto before=base();
            before.loopRange=true;before.loopStart=Beat{};before.loopEnd=Beat(loopEnd,rate/2);
            before.channels[1].kind="sf2";
            before.channels[1].asset=pathToUtf8(sf2);
            auto &pattern=before.patterns[0];
            pattern.notes[0].duration=Beat(1,3);
            pattern.notes[1].midiChannel=2;
            pattern.notes[1].pitch.value=449.25;
            pattern.midiControls={{"partner-level",Beat{},"partner",2,7,100,false},
                {"partner-hold",Beat(1,24),"partner",2,64,127,false}};
            auto revised=before;
            if(editControls)revised.patterns[0].midiControls[0].value=60;
            else revised.patterns[0].notes[1].velocity=.72;
            auto after=revised;
            after.channels[0].asset=pathToUtf8(second);
            auto actual=std::make_unique<AudioEngine>(),native=std::make_unique<AudioEngine>();
            auto fresh=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),native.get(),fresh.get()}){
                engine->prepare(engine==fresh.get()?after:before,out,rate);
                engine->setLoop(true);engine->setMidiLoopRecording(true);
            }
            const auto oldSource=actual->instrument(0),receiver=actual->instrument(1);
            const auto generation=actual->playbackGeneration();
            auto advance=[&](unsigned from,unsigned through,std::optional<unsigned> fade){
                std::array<float,256> a{};
                for(unsigned at=from;at<through;){
                    const auto count=std::min(127u,through-at);
                    probe::Allocations allocations;
                    probe::enter(&allocations);
                    actual->process(a.data(),count);
                    probe::leave();
                    check(!allocations.allocations && !allocations.deallocations,"Mixed SF2 callback allocated or freed storage");
                    const auto b=render(*native,count),c=render(*fresh,count);
                    for(unsigned i=0;i<count;++i){
                        const double blend=fade && at+i>=*fade?std::min(at+i-*fade+1,256u)/256.:0.;
                        near(a[2*i],b[2*i]*(1-blend)+c[2*i]*blend,1e-6,"Sampler did not fade at the SF2 adoption frame");
                        near(a[2*i+1],b[2*i+1],1e-6,"Original SF2 receiver differs from the standalone import");
                    }
                    at+=count;
                }
            };
            advance(0,loopEnd+prefix,std::nullopt);
            const auto clock=actual->playbackCursorSnapshot();
            check(clock && clock->transportIteration==loopEnd && !(clock->replayMask&2) &&
                (clock->noteReplayMask&2),"Recording loop did not establish current-pass-only SF2 replay");
            const auto context=actual->playbackCompileContext();
            auto unprepared=compilePlaybackChange(before,after,context);
            check(unprepared && !unprepared->sf2Restore &&
                actual->queueCompiledPlayback(unprepared,context.generation)==PlaybackQueueResult::Unsafe &&
                !actual->playbackUpdatePending(),"Source swap published without its SF2 restore");
            PlaybackCompiler worker;
            auto mixed=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),context));
            auto standalone=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(revised),native->playbackCompileContext()));
            check(mixed->error.empty() && mixed->update && mixed->sourceChange && mixed->update->sourceMask==1 &&
                !mixed->update->replaySourceMask && mixed->update->sf2Restore &&
                mixed->update->sf2Restore->currentOnlyMask()==2 && mixed->update->adoptionTime,
                "Mixed swap did not prepare a current-iteration import: "+mixed->error);
            check(standalone->error.empty() && standalone->update && standalone->update->adoptionTime &&
                standalone->update->adoptionTime->frame==mixed->update->adoptionTime->frame,
                "The standalone SF2 import did not select the same native boundary");
            const auto target=unsigned(mixed->update->adoptionTime->frame);
            auto packet=mixed->update->sf2Restore;
            check(target>prefix && target+block<loopEnd,"Expected a same-loop adoption with room for the full fade");
            check(actual->queueCompiledPlayback(mixed->update,mixed->generation)==PlaybackQueueResult::Queued &&
                native->queueCompiledPlayback(standalone->update,standalone->generation)==PlaybackQueueResult::Queued,
                "Prepared SF2 imports did not queue");
            advance(loopEnd+prefix,loopEnd+target+block,loopEnd+target);
            actual->mainThreadTick();
            check(actual->instrument(0)!=oldSource && actual->instrument(1)==receiver &&
                packet->state()==Sf2PreparedRestore::State::Complete && actual->playbackGeneration()==generation &&
                actual->position()==target+block && !actual->playbackUpdatePending() &&
                !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                "Mixed update did not preserve the SF2 receiver and publish the source");
        }
    });
    test("SF2 controlled source stale candidates retain the original playing receiver",[&]{
        const auto piano=std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2";
        for(bool inputChange:{false,true}){
            auto before=base();before.channels[0].kind="sf2";before.channels[0].asset=pathToUtf8(sf2);
            before.patterns[0].notes[0].channelId=before.channels[0].id;
            before.patterns[0].midiControls={{"source-cc",Beat{},before.channels[0].id,0,7,93,false}};
            auto after=before;after.channels[0].asset=pathToUtf8(piano);
            auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),reference.get()}){engine->prepare(before,out,48000);render(*engine,2003);}
            const auto owner=actual->instrument(0);
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            check(result->update && result->error.empty() && result->update->adoptionTime,
                "Source stale fixture was not prepared");
            auto early=compilePlaybackChange(before,after,actual->playbackCompileContext());
            check(early && actual->queueCompiledPlayback(early,actual->playbackGeneration())==PlaybackQueueResult::Unsafe,
                "Unreplayed SF2 source candidate entered the audio owner");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Source stale fixture was not queued");
            if(inputChange){
                check(actual->previewControlChange(0,0,65,127) && reference->previewControlChange(0,0,65,127),
                    "Cannot inject portamento outside the supported audition handoff");
            }else{actual->seek(2111);reference->seek(2111);}
            for(unsigned block=0;block<4;++block){
                const auto a=render(*actual,256),b=render(*reference,256);
                for(unsigned i=0;i<a.size();++i)near(a[i],b[i],1e-6,"Rejected source candidate changed the old audio");
            }
            actual->mainThreadTick();
            check(actual->instrument(0)==owner && actual->sourceMatches(0,before.channels[0]) &&
                  !actual->playbackUpdatePending() && !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                  "Stale source candidate stopped or replaced the original receiver");
        }
    });
    test("SF2 controlled source replacement fits the loop or keeps the original receiver",[&]{
        const auto piano=std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2";
        constexpr unsigned rate=48000;
        for(const auto [loopFrames,initialPrefix]:{std::pair{4096u,3200u},std::pair{4096u,3900u},std::pair{480u,256u}}){
            auto before=base();
            auto &source=before.channels[0];
            source.kind="sf2";
            source.asset=pathToUtf8(sf2);
            before.patterns[0].midiControls={{"loop-source-volume",Beat{},source.id,0,7,93,false}};
            before.loopRange=true;
            before.loopStart=Beat{};
            before.loopEnd=Beat(loopFrames,rate/2);
            auto after=before;
            after.channels[0].asset=pathToUtf8(piano);
            auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            auto prefix=initialPrefix;
            for(auto *engine:{actual.get(),reference.get()}){
                engine->prepare(before,out,rate);
                engine->setLoop(true);
                for(unsigned at=0;at<prefix;){
                    const auto count=std::min(256u,prefix-at);
                    render(*engine,count);
                    at+=count;
                }
            }
            const auto owner=actual->instrument(0);
            const auto generation=actual->playbackGeneration();
            auto clock=actual->playbackCursorSnapshot();
            check(clock && clock->loop && clock->frame==prefix,"Short loop fixture lost its playback cursor");
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            if(initialPrefix==3900){
                check(result->retryMidi && result->retryAfterLoop &&
                    result->retryAfterLoop->transportIteration==clock->transportIteration,
                    "Late source preparation did not defer until the next loop");
                const auto a=render(*actual,256),b=render(*reference,256);
                check(a==b && actual->instrument(0)==owner,"Deferred source preparation changed audio before the wrap");
                const auto previousIteration=clock->transportIteration;
                clock=actual->playbackCursorSnapshot();
                check(clock && clock->transportIteration!=previousIteration,"Source fixture did not wrap");
                prefix=static_cast<unsigned>(clock->frame);
                result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                    std::make_shared<const Document>(after),actual->playbackCompileContext()));
            }
            if(loopFrames==4096){
                check(result->error.empty() && result->update && result->update->adoptionTime,
                    "Remaining loop window did not accept a safe source transition");
                const auto frame=result->update->adoptionTime->frame;
                check(frame>prefix+std::max(256u,clock->callbackFrames*2u) &&
                    frame+result->update->sourceWarmFrames+256<loopFrames,
                    "Source transition exceeded the loop's safety window");
                check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                    "Short loop source transition could not queue");
                for(unsigned at=prefix;at<loopFrames;){
                    const auto count=std::min(128u,loopFrames-at);
                    render(*actual,count);
                    at+=count;
                }
                actual->mainThreadTick();
                check(actual->instrument(0)!=owner && actual->sourceMatches(0,after.channels[0]) &&
                    !actual->playbackUpdatePending(),"Short loop wrapped before the source transition completed");
            }else{
                check(result->error.find("too short")!=std::string::npos && !result->retryMidi,
                    "Impossible loop window was retried");
                const auto a=render(*actual,512),b=render(*reference,512);
                check(a==b && actual->instrument(0)==owner && !actual->playbackUpdatePending(),
                    "Impossible loop window changed the playing source");
            }
            check(actual->playbackGeneration()==generation && !actual->takePlanRejection(),
                "Loop source transition reset or rejected the playing plan");
        }
    });
    test("A builtin source swap crossfades exactly and preserves another channel and Transport",[&]{
        auto before=base(),after=before;after.channels[0].asset=pathToUtf8(second);auto a=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),next=std::make_unique<AudioEngine>();for(auto *e:{a.get(),old.get()}){e->prepare(before,out,48000);render(*e,12000);}next->prepare(after,out,48000);next->seek(12000);const auto owner=a->instrument(0),partner=a->instrument(1);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);check(result->update->sources.size()==1 && result->update->sourceMask==1,"Source change affected another slot");check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Prepared source not queued");
        unsigned offset=0;for(unsigned frames:{37u,219u}){const auto x=render(*a,frames),b=render(*old,frames),c=render(*next,frames);for(unsigned i=0;i<frames;++i){const double mix=double(offset+i+1)/256;near(x[2*i],b[2*i]*(1-mix)+c[2*i]*mix,1e-6,"Source crossfade changed music timing");near(x[2*i+1],b[2*i+1],1e-6,"Unchanged source was restarted");}offset+=frames;if(offset<256){a->mainThreadTick();check(a->instrument(0)==owner && a->playbackUpdatePending(),"GUI reclaimed source during audio fade");}}
        a->mainThreadTick();check(a->instrument(0)!=owner && a->instrument(1)==partner && !a->playbackUpdatePending() && a->position()==12256,"Source ownership did not transfer after fade");const auto x=render(*a,512),y=render(*next,512);for(unsigned i=0;i<x.size();++i)near(x[i],y[i],1e-6,"New source phase or partner changed after transition");
    });
    test("Sampler controlled source swap keeps same-frame CC120 before an unrelated note",[&]{
        for(unsigned scene=0;scene<6;++scene){
            constexpr unsigned boundary=12000,block=512;
            const unsigned edit=scene<3?scene:(scene==4?2:1);
            const bool consumed=scene==5;
            auto before=base();
            auto &pattern=before.patterns[0];
            auto &note=pattern.notes[1];
            note.start=Beat(boundary,24000);
            note.midiChannel=2;
            pattern.midiControls.push_back({"partner-all-sound-off",note.start,note.channelId,note.midiChannel,120,0,false});
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            if(edit){
                after.patterns[0].notes[1].pitch.value=691.25;
                after.patterns[0].notes[1].velocity=.66;
            }
            if(edit==2)before.patterns[0].notes.pop_back();
            const unsigned adoptAt=scene==1 || scene==2?boundary-64:boundary;
            auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),reference.get()}){
                engine->prepare(engine==actual.get()?before:after,out,48000);
                render(*engine,adoptAt);
            }
            if(consumed)actual->seek(boundary);
            const auto owner=actual->instrument(0),partner=actual->instrument(1);
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            check(result->error.empty() && result->update && result->sourceChange,
                "Source edit case "+std::to_string(edit)+" did not prepare: "+result->error+
                    (result->retryMidi?" (stale)":""));
            check(result->update->sourceMask==1 && !result->update->adoptionTime,
                "Expected immediate ordinary source replacement");
            if(edit)check(result->update->requiresUnchangedPrefix && result->update->safeUntil==boundary &&
                result->update->sourceOnsetBoundary,"The first pending onset was not selected as the deadline");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Boundary source replacement did not queue");
            const auto samples=render(*actual,block),expected=render(*reference,block);
            actual->mainThreadTick();
            if(consumed){
                check(actual->instrument(0)==owner && actual->instrument(1)==partner && actual->takePlanRejection(),
                    "A seek-consumed boundary allowed the edited onset to be dispatched again");
                continue;
            }
            check(actual->instrument(0)!=owner && actual->instrument(1)==partner &&
                !actual->takePlanRejection() && actual->position()==adoptAt+block,
                "Boundary source replacement did not complete");
            float referencePeak=0;
            for(unsigned frame=0;frame<block;++frame){
                const auto right=2*frame+1;
                referencePeak=std::max(referencePeak,std::abs(expected[right]));
                check(std::abs(samples[right]-expected[right])<=1e-6,
                    "Same-frame CC120 interrupted onset in scene "+std::to_string(scene));
            }
            check(referencePeak>.001f,"Reference onset was inaudible");
        }
    });
    test("Sampler controlled source swap retargets pedal-held notes on an unrelated track",[&]{
        constexpr unsigned rate=48000,boundary=12000,block=512;
        const auto beat=[](unsigned frame){return Beat(frame,rate/2);};
        for(unsigned pedal:{0u,64u,66u}){
            auto before=base();
            auto &pattern=before.patterns[0];
            auto &held=pattern.notes[1];
            held.midiChannel=2;
            held.duration=beat(pedal?4000:boundary+200);
            if(pedal)pattern.midiControls.push_back({"hold-partner",beat(1500),"partner",2,pedal,127,false});
            pattern.midiControls.push_back({"partner-volume",beat(boundary),"partner",2,7,91,false});
            if(pedal)pattern.midiControls.push_back({"release-partner",beat(boundary+256),"partner",2,pedal,0,false});
            auto future=held;
            future.id="partner-at-handoff";future.start=beat(boundary);future.duration=beat(144);future.pitch.value=522;
            pattern.notes.push_back(future);
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            constexpr double newHz=698.35;
            after.patterns[0].notes[1].pitch.value=newHz;
            const auto plan=compilePlayback(before,rate);
            const auto event=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &item){
                return item.channel==1 && item.frame==0 && item.on && !item.pitch && !item.expression;
            });
            check(event!=plan.events.end(),"Missing initial partner onset");
            auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),reference.get()}){
                engine->prepare(before,out,rate);
                render(*engine,boundary);
                const auto &sampler=static_cast<const SamplerInstrument &>(*engine->instrument(1));
                check(pedal?sampler.hasPedalHeldVoice(event->midi.context):sampler.isNoteHeld(event->id),
                    "Partner voice did not survive to adoption with pedal "+std::to_string(pedal));
            }
            reference->instrument(1)->setPitch(event->id,newHz);
            const auto source=actual->instrument(0),partner=actual->instrument(1);
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            check(result->error.empty() && result->update && result->sourceChange,
                "Independent live pitch and source replacement did not prepare: "+result->error);
            check(result->update->sourceMask==1 && result->update->hasMidiPitchRetarget &&
                !result->update->adoptionTime,"Pitch edit did not use the existing live voice");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Mixed pitch update did not queue");
            const auto observed=render(*actual,block),expected=render(*reference,block);
            actual->mainThreadTick();
            check(actual->instrument(0)!=source && actual->instrument(1)==partner &&
                actual->position()==boundary+block && !actual->takePlanRejection() &&
                !actual->takePluginProcessingError() && !partner->logicalVoices() &&
                !static_cast<const SamplerInstrument &>(*partner).hasPedalHeldVoice(event->midi.context),
                "Mixed update interrupted transport or left a held partner voice");
            for(unsigned i=1;i<observed.size();i+=2)
                near(observed[i],expected[i],1e-6,"Independent pitch, phase or pedal order changed on source handoff");
        }
    });
    test("Sampler controlled source swap adopts another sampler's controller history",[&]{
        constexpr unsigned rate=48000,boundary=12000,block=512;
        const auto beat=[](unsigned frame){return Beat(frame,rate/2);};
        for(unsigned pedal:{64u,66u})for(bool removeHold:{false,true}){
            auto before=base();
            auto &pattern=before.patterns[0];
            pattern.notes[1].midiChannel=2;
            pattern.notes[1].duration=beat(4000);
            pattern.midiControls={{"partner-level",beat(0),"partner",2,7,100,false},
                {"partner-hold",beat(1500),"partner",2,pedal,127,false},
                {"partner-boundary-expression",beat(boundary),"partner",2,11,79,false},
                {"partner-release",beat(boundary+256),"partner",2,pedal,0,false}};
            auto atBoundary=[&](std::size_t n,const char *id,double hz){
                auto note=pattern.notes[n];
                note.id=id;note.start=beat(boundary);note.duration=beat(144);note.pitch.value=hz;
                pattern.notes.push_back(note);
            };
            atBoundary(0,"source-boundary",498);
            atBoundary(1,"partner-boundary",522);
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            after.patterns[0].midiControls[0].value=55;
            if(removeHold)after.patterns[0].midiControls[1].value=0;
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            for(auto *engine:{actual.get(),old.get(),reference.get()}){
                engine->prepare(engine==reference.get()?after:before,out,rate);
                render(*engine,boundary);
            }
            const auto source=actual->instrument(0),partner=actual->instrument(1);
            const auto plan=compilePlayback(before,rate);
            const auto context=std::find_if(plan.midiEvents.begin(),plan.midiEvents.end(),[](const auto &e){
                return e.kind==1 && e.channel==1;
            });
            check(context!=plan.midiEvents.end() &&
                static_cast<const SamplerInstrument &>(*partner).hasPedalHeldVoice(context->address.context),
                "The control update did not start with a pedal-held voice");
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),actual->playbackCompileContext()));
            check(result->error.empty() && result->update && result->sourceChange,
                "Independent sampler control history and replacement did not prepare: "+result->error);
            check(result->update->sourceMask==1 && result->update->midiControlMask==2 &&
                result->update->hasMidiGateEdits && !result->update->adoptionTime,
                "Expected a disjoint sampler control and gate batch in the source transaction");
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Mixed source and control plan did not queue");
            std::array<float,block*2> observed{};
            probe::Allocations trace;
            probe::enter(&trace);
            actual->process(observed.data(),block);
            probe::leave();
            const auto expected=render(*reference,block),outgoing=render(*old,block);
            actual->mainThreadTick();
            check(actual->instrument(0)!=source && actual->instrument(1)==partner &&
                !actual->takePlanRejection() && !actual->takePluginProcessingError() &&
                actual->position()==boundary+block && !actual->playbackUpdatePending() &&
                !static_cast<const SamplerInstrument &>(*partner).hasPedalHeldVoice(context->address.context),
                "Mixed update interrupted transport, changed ownership incorrectly, or left a pedal-held voice");
            check(!trace.allocations && !trace.deallocations,"Mixed control publication allocated on the audio owner");
            for(unsigned i=0;i<block;++i){
                const double blend=std::min(i+1,256u)/256.;
                near(observed[2*i],outgoing[2*i]*(1-blend)+expected[2*i]*blend,1e-6,
                    "Control history changed the source's boundary onset or crossfade");
                near(observed[2*i+1],expected[2*i+1],1e-6,
                    "The revised controller history did not reach the unaffected sampler at adoption");
            }
        }
    });
    test("Sampler controlled source swap preserves live volume pan and expression",[&]{
        constexpr unsigned rate=48000;
        auto before=base();
        before.channels[0].pan=0;
        before.patterns[0].notes.clear();
        auto after=before;
        after.channels[0].asset=pathToUtf8(second);
        auto actual=std::make_unique<AudioEngine>(),a=std::make_unique<AudioEngine>(),b=std::make_unique<AudioEngine>();
        const std::array<AudioEngine *,3> engines{actual.get(),a.get(),b.get()};
        for(auto *engine:engines)engine->prepare(engine==b.get()?after:before,out,rate);
        auto cc=[&](unsigned channel,unsigned control,unsigned value){
            for(auto *engine:engines)
                check(engine->previewControlChange(0,channel,control,value),"Live mix control did not queue");
        };
        cc(2,7,78);cc(2,10,28);cc(2,11,61);cc(3,7,58);cc(3,10,103);
        for(auto *engine:engines){
            check(engine->previewNote((std::uint64_t(1)<<62)+1,0,431.25,.7,true,2) &&
                engine->previewNote((std::uint64_t(1)<<62)+2,0,662.75,.55,true,3),"Live mix test notes did not queue");
            render(*engine,12000);
        }
        PlaybackCompiler worker;
        for(bool back:{false,true}){
            const auto owner=actual->instrument(0);
            const auto &from=back?after:before,&to=back?before:after;
            auto result=prepare(*actual,worker,from,to);
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Live mix source replacement did not queue");
            unsigned offset=0;
            for(unsigned count:{93u,51u,112u,256u}){
                if(!back && offset==93){cc(2,7,53);cc(3,11,73);}
                if(!back && offset==144)cc(2,121,0);
                std::vector<float> observed(count*2);
                probe::Allocations trace;
                probe::enter(&trace);
                actual->process(observed.data(),count);
                probe::leave();
                check(!trace.allocations && !trace.deallocations,"Live controller handoff allocated on the callback");
                const auto left=render(*(back?b:a),count),right=render(*(back?a:b),count);
                for(unsigned i=0;i<count;++i){
                    const double blend=std::min(offset+i+1,256u)/256.;
                    for(unsigned channel=0;channel<2;++channel)
                        near(observed[2*i+channel],left[2*i+channel]*(1-blend)+right[2*i+channel]*blend,1e-6,
                            "Live MIDI mixing changed across the source fade");
                }
                offset+=count;
            }
            actual->mainThreadTick();
            check(actual->instrument(0)!=owner && actual->sourceMatches(0,to.channels[0]) &&
                !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                "Live mix source swap did not complete");
        }
    });
    test("SF2 controlled source swap retains explicit audition mixing",[&]{
        constexpr unsigned rate=48000;
        auto before=base();
        before.channels[0].kind="sf2";
        before.channels[0].asset=pathToUtf8(sf2);
        before.channels[0].pan=0;
        before.patterns[0].notes.clear();
        auto after=before;
        after.channels[0].asset=pathToUtf8(std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2");
        auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        for(auto *engine:{actual.get(),reference.get()}){
            engine->prepare(engine==actual.get()?before:after,out,rate);
            check(engine->previewControlChange(0,1,7,52) && engine->previewControlChange(0,1,10,17) &&
                engine->previewControlChange(0,1,11,76),"SF2 audition mix setup failed");
            render(*engine,1024);
        }
        PlaybackCompiler worker;
        auto result=prepare(*actual,worker,before,after);
        check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
            "SF2 audition mix source replacement did not queue");
        for(auto *engine:{actual.get(),reference.get()}){
            render(*engine,256);
            check(engine->previewNote((std::uint64_t(1)<<62)+3,0,441.25,.75,true,1),"SF2 audition note did not queue");
        }
        actual->mainThreadTick();
        const auto observed=render(*actual,512),expected=render(*reference,512);
        float peak=0;
        for(std::size_t i=0;i<observed.size();++i){
            near(observed[i],expected[i],1e-6,"SF2 audition changed its live MIDI mixing after source replacement");
            peak=std::max(peak,std::abs(expected[i]));
        }
        check(peak>.001f && actual->sourceMatches(0,after.channels[0]) &&
            !actual->takePluginProcessingError(),"SF2 replacement did not produce the reference's audible result");
    });
    test("Sampler controlled source history retains independent live pedals",[&]{
        constexpr auto held=(std::uint64_t(1)<<62)+81,uncaptured=held+1;
        constexpr unsigned rate=48000,midi=2;
        for(const bool late:{false,true})for(const unsigned pedal:{64u,66u}){
            auto before=base();
            before.channels.resize(1);
            auto &channel=before.channels[0];
            channel.pan=0;
            channel.sampler.attack=.02;channel.sampler.decay=.03;
            auto &pattern=before.patterns[0];
            pattern.notes.resize(1);
            pattern.notes[0].channelId=channel.id;
            pattern.notes[0].midiChannel=midi;
            pattern.midiControls={{"arrangement-volume",Beat{},channel.id,midi,7,95,false},
                                  {"arrangement-pan",Beat{},channel.id,midi,10,0,false}};
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            const std::array<AudioEngine *,3> engines{actual.get(),old.get(),fresh.get()};
            for(auto *engine:engines){engine->prepare(engine==fresh.get()?after:before,out,rate);render(*engine,2003);}
            const auto generation=actual->playbackGeneration();
            const auto original=actual->instrument(0);
            const auto advance=[&](unsigned frames){
                for(auto *engine:engines)render(*engine,frames);
            };
            const auto cc=[&](unsigned controller,unsigned value){
                for(auto *engine:engines)
                    check(engine->previewControlChange(0,midi,controller,value),"Sampler live CC did not queue");
            };
            const auto key=[&](std::uint64_t id,double hz,bool on){
                for(auto *engine:engines)
                    check(engine->previewNote(id,0,hz,.68,on,midi),"Sampler live key did not queue");
            };
            const auto heldNotes=[&]{
                cc(7,52);cc(10,127);cc(11,81);
                key(held,431.25,true);advance(64);
                cc(pedal,127);advance(17);
                if(pedal==66){key(uncaptured,517.5,true);advance(64);key(uncaptured,517.5,false);}
                key(held,431.25,false);advance(35);
                check(static_cast<const SamplerInstrument &>(*original).hasPedalHeldVoice(0),
                    "The sampler audition was not pedal-held before replay");
            };
            if(!late)heldNotes();
            PlaybackCompiler worker;
            auto result=prepare(*actual,worker,before,after);
            check(result->update->replaySourceMask==1 && result->update->auditionReplayMask==1 &&
                result->update->adoptionTime,"Sampler replay did not prepare a scoped audition handoff");
            const auto target=result->update->adoptionTime->frame;
            auto receipt=std::make_shared<LoopPlaybackPublication>();
            result->update->loopPublication=receipt;
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Sampler replay with live CC did not queue");
            if(late)heldNotes();
            std::array<float,256> buffer{};
            probe::Allocations trace;
            float leftAfter=0,rightAfter=0,rightHeld=0;
            const auto mixChange=target+49,pedalRelease=target+123,end=target+640;
            while(actual->position()<end){
                const auto at=actual->position();
                if(at==mixChange)cc(11,65);
                if(at==pedalRelease)cc(pedal,0);
                const auto next=at<mixChange?mixChange:at<pedalRelease?pedalRelease:end;
                const auto count=unsigned(std::min<std::uint64_t>(128,next-at));
                probe::enter(&trace);actual->process(buffer.data(),count);probe::leave();
                const auto previous=render(*old,count),replacement=render(*fresh,count);
                for(unsigned i=0;i<count;++i){
                    const auto now=at+i;
                    const auto mix=now<target?0.:std::min(1.,double(now-target+1)/256.);
                    for(unsigned side=0;side<2;++side){
                        const auto sample=2*i+side;
                        near(buffer[sample],previous[sample]*(1-mix)+replacement[sample]*mix,1e-6,
                            "Sampler history or live control changed the reference PCM");
                    }
                    if(now>=target && now<pedalRelease)rightHeld=std::max(rightHeld,std::abs(buffer[2*i+1]));
                    if(now>=target+256){
                        leftAfter=std::max(leftAfter,std::abs(buffer[2*i]));
                        rightAfter=std::max(rightAfter,std::abs(buffer[2*i+1]));
                    }
                }
                actual->mainThreadTick();
            }
            check(rightHeld>.001f && leftAfter>.001f && rightAfter<1e-6f &&
                !trace.allocations && !trace.deallocations && !actual->takePlanRejection() &&
                !actual->takePluginProcessingError() && actual->playbackGeneration()==generation &&
                actual->instrument(0)!=original && receipt->phase()==LoopPlaybackPublication::Phase::Adopted,
                "Sampler replay did not retain the live hold, release or independent score");
        }
    });
    test("Sampler controlled source swap carries released live pedal notes",[&]{
        constexpr auto firstKey=(std::uint64_t(1)<<62)+19,lateKey=firstKey+1;
        for(unsigned pedal:{64u,66u}){
            auto before=base();
            before.channels[0].pan=0;
            before.patterns[0].notes.clear();
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
            const std::array<AudioEngine *,3> engines{actual.get(),old.get(),fresh.get()};
            auto cc=[&](unsigned number,unsigned value){
                for(auto *engine:engines)check(engine->previewControlChange(0,2,number,value),"Pedal did not queue");
            };
            auto key=[&](std::uint64_t id,double hz,bool on){
                for(auto *engine:engines)check(engine->previewNote(id,0,hz,.6,on,2),"Live pedal note did not queue");
            };
            for(auto *engine:engines)engine->prepare(engine==fresh.get()?after:before,out,48000);
            key(firstKey,431.25,true);
            for(auto *engine:engines)render(*engine,1000);
            cc(pedal,127);
            for(auto *engine:engines)render(*engine,25);
            key(lateKey,657.5,true);
            for(auto *engine:engines)render(*engine,2000);
            key(firstKey,431.25,false);key(lateKey,657.5,false);
            for(auto *engine:engines){
                render(*engine,9000);
                check(!engine->instrument(0)->logicalVoices() &&
                    static_cast<const SamplerInstrument &>(*engine->instrument(0)).hasPedalHeldVoice(0),
                    "The swap fixture did not reach pedal-only playback");
            }
            const auto source=actual->instrument(0);
            PlaybackCompiler worker;
            auto result=prepare(*actual,worker,before,after);
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Pedal swap did not queue");
            unsigned offset=0;
            for(unsigned frames:{97u,159u,256u}){
                if(offset==97)cc(pedal,0);
                std::vector<float> a(2*frames);
                probe::Allocations trace;
                probe::enter(&trace);
                actual->process(a.data(),frames);
                probe::leave();
                const auto b=render(*old,frames),c=render(*fresh,frames);
                check(!trace.allocations && !trace.deallocations,"Pedal handoff allocated on the callback");
                for(unsigned i=0;i<frames;++i){
                    const double blend=std::min(offset+i+1,256u)/256.;
                    for(unsigned channel=0;channel<2;++channel)
                        near(a[2*i+channel],b[2*i+channel]*(1-blend)+c[2*i+channel]*blend,1e-6,
                            "Pedal latch or release did not follow the source fade");
                }
                if(offset)check(std::all_of(a.begin(),a.end(),[](float sample){return std::abs(sample)<=1e-6f;}),
                    "A live note continued after pedal-up");
                offset+=frames;
            }
            actual->mainThreadTick();
            check(actual->instrument(0)!=source && !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                "Pedal swap did not finish cleanly");
        }
    });
    test("SF2 controlled source swap carries the live sostenuto gate",[&]{
        constexpr auto id=(std::uint64_t(1)<<62)+23;
        auto before=base();
        before.channels[0].kind="sf2";
        before.channels[0].asset=pathToUtf8(sf2);
        before.patterns[0].notes.clear();
        auto after=before;
        after.channels[0].asset=pathToUtf8(std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2");
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(before,out,48000);
        check(engine->previewNote(id,0,441.25,.73,true,3),"SF2 pedal note did not queue");
        render(*engine,512);
        check(engine->previewControlChange(0,3,66,127),"SF2 pedal-on did not queue");
        render(*engine,64);
        check(engine->previewNote(id,0,441.25,.73,false,3),"SF2 pedal note-off did not queue");
        render(*engine,512);
        const auto old=engine->instrument(0);
        PlaybackCompiler worker;
        auto result=prepare(*engine,worker,before,after);
        check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
            "SF2 pedal replacement did not queue");
        const auto samples=render(*engine,512);
        engine->mainThreadTick();
        auto *fresh=static_cast<Sf2Instrument *>(engine->instrument(0));
        Sf2NoteRecipe held{};
        check(fresh!=old && fresh->captureNoteRecipe(id,0,held) && held.releasing &&
            held.sostenuto && !held.noteOffSent && held.midi.channel==3 &&
            std::any_of(samples.begin()+512,samples.end(),[](float sample){return std::abs(sample)>.001f;}),
            "SF2 did not restore the released key under sostenuto");
        check(engine->previewControlChange(0,3,66,0),"SF2 pedal-off did not queue");
        render(*engine,64);
        Sf2NoteRecipe released{};
        check((!fresh->captureNoteRecipe(id,0,released) || (released.noteOffSent && !released.sostenuto)) &&
            !engine->takePlanRejection() && !engine->takePluginProcessingError(),
            "SF2 replacement did not honor pedal-up");
    });
    test("Sampler controlled source swap keeps live pedals separate from score notes",[&]{
        constexpr unsigned rate=48000;
        constexpr auto liveId=(std::uint64_t(1)<<62)+29;
        for(unsigned pedal:{64u,66u}){
            auto before=base();
            auto &notes=before.patterns[0].notes;
            notes.resize(1);
            notes[0].midiChannel=2;
            notes[0].duration=Beat(1,8);
            auto after=before;
            after.channels[0].asset=pathToUtf8(second);
            const auto plan=compilePlayback(before,rate);
            const auto event=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &e){
                return e.channel==0 && e.on && !e.pitch && !e.expression;
            });
            check(event!=plan.events.end() && event->midi==MidiControlAddress{UINT64_MAX,2},
                "The score note must own a different MIDI context from live input");
            auto actual=std::make_unique<AudioEngine>(),outgoing=std::make_unique<AudioEngine>(),incoming=std::make_unique<AudioEngine>();
            auto withoutScore=before;withoutScore.patterns[0].notes.clear();
            auto nextWithoutScore=after;nextWithoutScore.patterns[0].notes.clear();
            actual->prepare(before,out,rate);
            outgoing->prepare(withoutScore,out,rate);
            incoming->prepare(nextWithoutScore,out,rate);
            for(auto *engine:{actual.get(),outgoing.get(),incoming.get()}){
                check(engine->previewNote(liveId,0,431.25,.7,true,2),"Live key did not queue");
                render(*engine,1000);
                check(engine->previewControlChange(0,2,pedal,127),"Pedal down did not queue");
                render(*engine,64);
                check(engine->previewNote(liveId,0,431.25,0,false,2),"Live key release did not queue");
                render(*engine,6000);
            }
            std::array<PlaybackVoiceRef,128> voices{};
            auto *source=actual->instrument(0);
            check(!source->playbackVoices(voices) &&
                static_cast<const SamplerInstrument &>(*source).hasPedalHeldVoice(0),
                "Live pedal did not isolate the sounding audition voice");
            PlaybackCompiler worker;
            auto result=prepare(*actual,worker,before,after);
            check(actual->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "Pedal isolation source swap did not queue");
            const auto a=render(*actual,256),b=render(*outgoing,256),c=render(*incoming,256);
            for(unsigned i=0;i<256;++i){
                const double blend=(i+1)/256.;
                for(unsigned channel=0;channel<2;++channel)
                    near(a[2*i+channel],b[2*i+channel]*(1-blend)+c[2*i+channel]*blend,1e-6,
                        "A score note leaked into the live pedal source fade");
            }
            actual->mainThreadTick();
            auto *replacement=actual->instrument(0);
            check(replacement!=source && !replacement->playbackVoices(voices) &&
                static_cast<const SamplerInstrument &>(*replacement).hasPedalHeldVoice(0),
                "Source swap changed the live/score pedal boundary");
            check(actual->previewControlChange(0,2,pedal,0),"Pedal-up did not queue");
            const auto released=render(*actual,128);
            check(std::all_of(released.begin(),released.end(),[](float v){return std::abs(v)<=1e-6f;}) &&
                !actual->takePlanRejection() && !actual->takePluginProcessingError(),
                "A note remained stuck after releasing the live pedal");
        }
    });
    test("SF2 controlled source replacement retains live and pending programs",[&]{
        const auto original=std::filesystem::absolute(out/"live-program-original.sf2");
        const auto replacement=std::filesystem::absolute(out/"live-program-replacement.sf2");
        for(const auto &target:{original,replacement})
            std::filesystem::copy_file(pathFromUtf8(CW_SF2_PROGRAM_TEST_PATH),target,std::filesystem::copy_options::overwrite_existing);
        for(unsigned mode=0;mode<3;++mode){
            auto before=base();
            before.channels[0].kind="sf2";
            before.channels[0].asset=pathToUtf8(original);
            before.patterns[0].notes.clear();
            auto after=before;
            after.channels[0].asset=pathToUtf8(mode==2?sf2:replacement);
            if(mode==1){after.channels[0].bank=128;after.channels[0].preset=1;}
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(before,out,48000);
            constexpr auto held=(std::uint64_t(1)<<62)+51,voiceAfter=held+1,voicePending=held+2;
            constexpr unsigned midi=3;
            const auto bank=[&](unsigned value){
                check(engine->previewControlChange(0,midi,0,value>>7) &&
                    engine->previewControlChange(0,midi,32,value&127),"Live bank select did not queue");
            };
            const auto program=[&](unsigned value){
                check(engine->previewProgramChange(0,midi,value),"Live program change did not queue");
            };
            auto note=[&](std::uint64_t id,double hz){
                check(engine->previewNote(id,0,hz,.67,true,midi),"Live SF2 note did not queue");
                render(*engine,256);
            };
            const auto expect=[&](std::uint64_t id,int bank,int preset){
                const auto *source=dynamic_cast<const Sf2Instrument *>(engine->instrument(0));
                Sf2NoteRecipe recipe{};
                check(source && source->captureNoteRecipe(id,0,recipe) && recipe.bank==bank &&
                    recipe.preset==preset && recipe.midi==MidiControlAddress{0,midi},
                    "SF2 voice did not start on the expected live bank/preset, scenario "+std::to_string(mode));
            };
            bank(0);program(1);note(held,441.25);
            expect(held,0,1);
            bank(2);program(3);render(*engine,256);
            bank(128);render(*engine,256);
            const auto owner=engine->instrument(0);
            const auto generation=engine->playbackGeneration();
            PlaybackCompiler worker;
            auto result=prepare(*engine,worker,before,after);
            check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "SF2 live program swap did not queue");
            std::array<float,512> audio{};
            probe::Allocations trace;
            probe::enter(&trace);engine->process(audio.data(),256);probe::leave();
            engine->mainThreadTick();
            check(!trace.allocations && !trace.deallocations && engine->instrument(0)!=owner &&
                engine->sourceMatches(0,after.channels[0]) && engine->playbackGeneration()==generation,
                "Live program handoff reallocated or did not adopt the intended SoundFont");
            expect(held,mode==1?128:0,mode==2?0:1);
            note(voiceAfter,493.5);
            expect(voiceAfter,mode==0?2:mode==1?128:0,mode==0?3:mode==1?1:0);
            if(mode==0){
                program(1);note(voicePending,508.6);
                expect(voicePending,128,1);
                expect(held,0,1);
                expect(voiceAfter,2,3);
            }
            check(!engine->takePlanRejection() && !engine->takePluginProcessingError(),
                "Live program handoff reported an audio-owner error");
        }
    });
    test("SF2 controlled source ordinary swap retains live modulation through the fade",[&]{
        const auto original=std::filesystem::absolute(pathFromUtf8(CW_SF2_PROGRAM_TEST_PATH));
        const auto replacement=std::filesystem::absolute(out/"live-modulation-replacement.sf2");
        std::filesystem::copy_file(original,replacement,std::filesystem::copy_options::overwrite_existing);
        constexpr unsigned midi=3,rate=48000;
        constexpr std::uint64_t id=(std::uint64_t(1)<<62)+75;
        constexpr MidiControlAddress address{0,midi};
        for(bool changePreset:{false,true}){
            auto before=base();
            before.channels[0].kind="sf2";
            before.channels[0].asset=pathToUtf8(original);
            before.patterns[0].midiControls.clear();
            auto after=before;
            after.channels[0].asset=pathToUtf8(replacement);
            after.channels[0].preset=changePreset?1:0;
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(before,out,rate);
            check(engine->previewControlChange(0,midi,74,37) &&
                engine->previewControlChange(0,midi,101,0) && engine->previewControlChange(0,midi,100,1) &&
                engine->previewControlChange(0,midi,38,32) && engine->previewControlChange(0,midi,6,80) &&
                engine->previewNote(id,0,441.25,.75,true,midi),"Live SF2 modulation did not queue");
            render(*engine,256);
            auto *old=dynamic_cast<Sf2Instrument *>(engine->instrument(0));
            check(old,"Missing old live modulation receiver");
            const auto generation=engine->playbackGeneration(),position=engine->position();
            PlaybackCompiler worker;
            auto update=prepare(*engine,worker,before,after);
            auto *next=dynamic_cast<Sf2Instrument *>(update->update->sources[0].instrument.get());
            check(next && update->update->replaySourceMask==0 && update->update->auditionReplayMask==0,
                "Live modulation fixture must exercise the ordinary SF2 swap");
            check(engine->queueCompiledPlayback(update->update,update->generation)==PlaybackQueueResult::Queued,
                "Ordinary SF2 modulation swap did not queue");
            std::array<float,128> samples{};
            probe::Allocations trace;
            const auto step=[&]{
                probe::enter(&trace);engine->process(samples.data(),64);probe::leave();
            };
            const auto fine=[address](const Sf2Instrument &instrument){
                return Sf2ExpressionTestAccess::controllerGenerator(instrument,address,GEN_FINETUNE);
            };
            const auto beforeFine=fine(*old);
            const auto state=old->midiControlState(address);
            step();
            Sf2NoteRecipe note{};
            check(beforeFine>10 && fine(*next)==beforeFine && next->captureNoteRecipe(id,0,note) &&
                note.preset==int(changePreset) && Sf2ExpressionTestAccess::read(*next,id)[1]==37,
                "Ordinary SF2 swap changed live modulation or selected the wrong preset");
            if(!changePreset)check(Sf2ExpressionTestAccess::controllerStateMatches(*next,address,state),
                "Ordinary SF2 swap changed the controller snapshot");
            check((engine->playbackCompileContext().sourcePreviewControlMask&1)!=0,
                "Live modulation tracking was cleared after the preset handoff");
            check(engine->previewControlChange(0,midi,74,51) && engine->previewControlChange(0,midi,6,70),
                "SF2 modulation in the source fade could not queue");
            step();
            check(fine(*next)!=beforeFine && fine(*next)==fine(*old) &&
                Sf2ExpressionTestAccess::read(*next,id)[1]==51 && Sf2ExpressionTestAccess::read(*old,id)[1]==51,
                "CC changes during the source fade did not update both receivers");
            check(engine->previewNote(id,0,441.25,0,false,midi),"Live SF2 release did not queue");
            step();
            Sf2NoteRecipe released{};
            check((!old->captureNoteRecipe(id,0,released) || released.noteOffSent) &&
                (!next->captureNoteRecipe(id,0,released) || released.noteOffSent),
                "Live SF2 release missed one side of the fade");
            step();step();engine->mainThreadTick();
            check(engine->instrument(0)==next && engine->position()==position+320 &&
                engine->playbackGeneration()==generation && !engine->takePlanRejection() &&
                !engine->takePluginProcessingError() && !trace.allocations && !trace.deallocations,
                "Ordinary SF2 modulation interrupted playback or allocated");
        }
    });
    test("SF2 controlled source history retains supported live MIDI contexts",[&]{
        const auto programAsset=std::filesystem::absolute(pathFromUtf8(CW_SF2_PROGRAM_TEST_PATH));
        const auto copiedProgram=std::filesystem::absolute(out/"live-replay-programs.sf2");
        std::filesystem::copy_file(programAsset,copiedProgram,std::filesystem::copy_options::overwrite_existing);
        constexpr unsigned rate=48000,midi=3;
        constexpr auto liveNote=(std::uint64_t(1)<<62)+67;
        constexpr auto secondLiveNote=liveNote+3;
        for(bool late:{false,true})for(bool unsupported:{false,true}){
            auto before=base();
            auto &channel=before.channels[0];
            channel.kind="sf2";
            channel.asset=pathToUtf8(programAsset);
            auto &pattern=before.patterns[0];
            pattern.notes.resize(1);
            pattern.notes[0].midiChannel=midi;
            pattern.midiControls={{"score-volume",Beat{},channel.id,midi,7,95,false}};
            auto after=before;
            after.channels[0].asset=pathToUtf8(copiedProgram);
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(before,out,rate);
            render(*engine,173);
            const auto old=engine->instrument(0);
            const auto generation=engine->playbackGeneration();
            const auto changeInput=[&]{
                if(unsupported){
                    check(engine->previewControlChange(0,midi,99,127),"Synth-wide AWE32 NRPN selector did not queue");
                }else{
                    check(engine->previewControlChange(0,midi,7,51) && engine->previewControlChange(0,midi,10,107) &&
                        engine->previewControlChange(0,midi,11,76) && engine->previewControlChange(0,midi,1,82) &&
                        engine->previewControlChange(0,midi,33,23) && engine->previewControlChange(0,midi,101,0) &&
                        engine->previewControlChange(0,midi,100,1) && engine->previewControlChange(0,midi,38,32) &&
                        engine->previewControlChange(0,midi,6,76) && engine->previewProgramChange(0,midi,1) &&
                        engine->previewNote(liveNote,0,446.125,.8,true,midi) &&
                        engine->previewNote(secondLiveNote,0,453.5,.8,true,midi) &&
                        engine->previewExpression(liveNote,0,.9,true) &&
                        engine->previewExpression(liveNote,0,.25,false) &&
                        engine->previewControlChange(0,midi,74,41) &&
                        engine->previewExpression(secondLiveNote,0,.75,true) &&
                        engine->previewControlChange(0,midi,71,76) && engine->previewControlChange(0,midi,73,58) &&
                        engine->previewControlChange(0,midi,91,27) && engine->previewControlChange(0,midi,93,29) &&
                        engine->previewControlChange(0,midi,64,127) &&
                        engine->previewNote(liveNote,0,446.125,0,false,midi) &&
                        engine->previewControlChange(0,midi,0,1) && engine->previewControlChange(0,midi,32,0) &&
                        engine->previewControlChange(0,midi,99,120) &&
                        engine->previewControlChange(0,midi,98,GEN_FILTERFC) &&
                        engine->previewControlChange(0,midi,38,21),
                        "Could not prepare live SF2 mix, tuning, sustain and incomplete NRPN");
                }
                render(*engine,64);
            };
            if(!late)changeInput();
            PlaybackCompiler worker;
            auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),engine->playbackCompileContext()));
            if(!late && unsupported){
                check(result->error.find("Live input controls need stopped")!=std::string::npos &&
                    engine->instrument(0)==old && engine->playbackGeneration()==generation,
                    "Untracked SF2 input was accepted during history compilation");
                continue;
            }
            check(result->error.empty() && result->update && result->update->adoptionTime &&
                result->update->replaySourceMask==1 && result->update->auditionReplayMask==1,
                "Live SF2 control blocked arrangement replay: "+result->error);
            const auto target=result->update->adoptionTime->frame;
            auto receipt=std::make_shared<LoopPlaybackPublication>();
            result->update->loopPublication=receipt;
            check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,
                "SF2 replay did not queue with live context present");
            if(late)changeInput();
            const auto scoreContext=midiClipContext(before.clips[0].id,0);
            const auto oldSf2=static_cast<const Sf2Instrument *>(old);
            const auto score=oldSf2->midiControlState({scoreContext,midi});
            const auto audition=oldSf2->midiControlState({0,midi});
            std::array<float,256> samples{};
            probe::Allocations trace;
            while(engine->position()<target+512){
                probe::enter(&trace);engine->process(samples.data(),128);probe::leave();
                engine->mainThreadTick();
            }
            check(!trace.allocations && !trace.deallocations && engine->playbackGeneration()==generation &&
                !engine->takePlanRejection() && !engine->takePluginProcessingError(),
                "Audition-state replay changed the transport or incurred a callback error or allocation");
            if(unsupported){
                check(receipt->phase()==LoopPlaybackPublication::Phase::Rejected && engine->instrument(0)==old &&
                    oldSf2->midiControlState({0,midi})==audition,
                    "Late untracked input did not preserve the original live receiver");
                continue;
            }
            const auto *incoming=dynamic_cast<const Sf2Instrument *>(engine->instrument(0));
            Sf2NoteRecipe held{};
            check(incoming && incoming!=old && receipt->phase()==LoopPlaybackPublication::Phase::Adopted,
                "The prepared SF2 history receiver was not adopted");
            check(Sf2ExpressionTestAccess::controllerStateMatches(*incoming,{scoreContext,midi},score) &&
                Sf2ExpressionTestAccess::controllerStateMatches(*incoming,{0,midi},audition),
                "SF2 replay changed the effective controller state of the score or audition");
            check(Sf2ExpressionTestAccess::read(*engine->instrument(0),liveNote)==std::array<unsigned,2>{32,41} &&
                Sf2ExpressionTestAccess::read(*engine->instrument(0),secondLiveNote)[1]==95,
                "SF2 replay did not preserve the ordering of channel and per-note brightness");
            check(Sf2ExpressionTestAccess::controllerGenerator(*incoming,{0,midi},GEN_FINETUNE)>10 &&
                Sf2ExpressionTestAccess::controllerGenerator(*incoming,{scoreContext,midi},GEN_FINETUNE)==0,
                "RPN fine tuning leaked into the project context or went missing");
            Sf2Instrument expected(programAsset,rate);
            const MidiControlAddress liveScope{0,midi};
            check(expected.restoreMidiControlState(liveScope,audition) && expected.controlChange(liveScope,6,65),
                "Could not complete the NRPN on the reference channel");
            const auto filter= Sf2ExpressionTestAccess::controllerGenerator(expected,liveScope,GEN_FILTERFC);
            check(engine->previewControlChange(0,midi,6,65),"Could not complete the NRPN after adoption");
            render(*engine,128);
            check(filter!=0 && Sf2ExpressionTestAccess::controllerGenerator(*incoming,liveScope,GEN_FILTERFC)==filter,
                "The live NRPN selector or pending Data Entry was lost during replay");
            check(incoming->captureNoteRecipe(liveNote,0,held) && held.releasing && !held.noteOffSent &&
                held.midi==MidiControlAddress{0,midi} && held.bank==0 && held.preset==1,
                "SF2 replay lost the live held note or changed its onset preset");
            check(engine->previewProgramChange(0,midi,1) &&
                engine->previewNote(liveNote+1,0,493.5,.8,true,midi) &&
                engine->previewControlChange(0,midi,64,0),"Could not confirm the pending bank or release the live pedal");
            render(*engine,256);
            Sf2NoteRecipe fresh{};
            check(incoming->captureNoteRecipe(liveNote+1,0,fresh) && fresh.bank==128 && fresh.preset==1 &&
                (!incoming->captureNoteRecipe(liveNote,0,held) || held.noteOffSent) &&
                incoming->midiControlState({scoreContext,midi})==score,
                "Post-handoff live Program Change, pedal release or arrangement scope was incorrect");
        }
    });
    test("SF2 controlled source history retains timestamped MIDI expression",[&]{
        const auto targetFont=std::filesystem::absolute(out/"driver-expression-target.sf2");
        std::filesystem::copy_file(sf2,targetFont,std::filesystem::copy_options::overwrite_existing);
        constexpr unsigned rate=48000,block=128,key=69;
        constexpr std::uint64_t firstId=(std::uint64_t(3)<<61)|1,secondId=firstId+1;
        for(bool mpe:{false,true})for(bool afterQueue:{false,true}){
            const unsigned firstChannel=mpe?1:3,secondChannel=firstChannel+1,owner=mpe?0:firstChannel;
            auto before=base();
            auto &source=before.channels[0];
            source.kind="sf2";
            source.asset=pathToUtf8(sf2);
            auto &pattern=before.patterns[0];
            pattern.notes[0].midiChannel=firstChannel;
            pattern.midiControls={{"background-volume",Beat{},source.id,firstChannel,7,95,false}};
            const auto scope=MidiControlAddress{midiClipContext(before.clips[0].id,0),firstChannel};
            auto after=before;
            after.channels[0].asset=pathToUtf8(targetFont);
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(before,out,rate);
            MidiPerformance input;
            if(mpe)for(const auto &message:{MidiMessage{176,101,0},MidiMessage{176,100,6},MidiMessage{176,6,2}})
                input.dispatch(message,[](MidiAction){});
            std::array<double,128> keys{};
            keys[key]=431.25;
            engine->configureMidiInput(0,keys,input,0);
            const auto *old=dynamic_cast<const Sf2Instrument *>(engine->instrument(0));
            check(old,"Missing SF2 input receiver");
            const auto generation=engine->playbackGeneration();
            const auto clock=[&]{
                return 1000000000ull+(engine->position()*1000000000ull+rate/2)/rate;
            };
            const auto send=[&](unsigned status,unsigned a,unsigned b=0){
                check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,clock()}),"MIDI expression did not enqueue");
            };
            std::array<float,2*block> samples{};
            probe::Allocations trace;
            const auto step=[&]{
                probe::enter(&trace);
                engine->processInputAt(nullptr,0,samples.data(),block,clock());
                probe::leave();
                engine->mainThreadTick();
            };
            step();
            const auto score=old->midiControlState(scope);
            const auto play=[&]{
                send(144|firstChannel,key,100);
                send(144|secondChannel,key,100);
                // Cross a key boundary while the original sample is sounding.
                send(224|firstChannel,0,112);
                send(208|firstChannel,43);
                send(176|firstChannel,74,47);
                send(208|secondChannel,88);
                if(mpe){
                    send(208|owner,72);
                    send(176|owner,74,81);
                }else send(160|firstChannel,key,83);
                send(176|owner,64,127);
                send(128|firstChannel,key);
                step();
            };
            const auto firstHz=keys[key]*std::exp2((mpe?3600.:150.)/1200.);
            const auto read=[&](IInstrument &receiver){
                const auto *sf=dynamic_cast<const Sf2Instrument *>(&receiver);
                Sf2NoteRecipe first{},second{};
                check(sf && sf->captureNoteRecipe(firstId,0,first) && sf->captureNoteRecipe(secondId,0,second) &&
                    first.midi==MidiControlAddress{0,firstChannel} && second.midi==MidiControlAddress{0,secondChannel} &&
                    !first.noteOffSent && !second.noteOffSent,"Timestamped MIDI voice or pedal hold was lost");
                check(first.key==int(key) && second.key==int(key),
                    "Timestamped bend selected a different SF2 sample region after handoff");
                near(first.hz,firstHz,1e-9,"Timestamped bend changed the target pitch");
                near(second.hz,keys[key],1e-9,"Timestamped bend leaked to another MIDI channel");
                check(Sf2ExpressionTestAccess::read(receiver,firstId)==std::array<unsigned,2>{mpe?72u:83u,mpe?64u:47u} &&
                    Sf2ExpressionTestAccess::read(receiver,secondId)==std::array<unsigned,2>{88u,mpe?81u:64u},
                    "Timestamped pressure or brightness changed across the handoff");
            };
            if(!afterQueue){play();read(*engine->instrument(0));}
            PlaybackCompiler worker;
            auto update=wait(worker,worker.submit(std::make_shared<const Document>(before),
                std::make_shared<const Document>(after),engine->playbackCompileContext()));
            check(update->error.empty() && update->update && update->update->adoptionTime &&
                update->update->replaySourceMask==1 && update->update->auditionReplayMask==1,
                "Timestamped expression blocked SF2 replay: "+update->error);
            const auto target=update->update->adoptionTime->frame;
            auto receipt=std::make_shared<LoopPlaybackPublication>();
            update->update->loopPublication=receipt;
            check(engine->queueCompiledPlayback(update->update,update->generation)==PlaybackQueueResult::Queued,
                "Timestamped expression source update did not queue");
            if(afterQueue){play();read(*engine->instrument(0));}
            while(engine->position()<target+512)step();
            auto *incoming=engine->instrument(0);
            check(incoming!=old && receipt->phase()==LoopPlaybackPublication::Phase::Adopted,
                "Timestamped expression rejected the staged SF2 receiver");
            read(*incoming);
            check(Sf2ExpressionTestAccess::controllerStateMatches(static_cast<const Sf2Instrument &>(*incoming),scope,score),
                "Timestamped MIDI expression affected the score context");
            send(176|owner,64,0);
            send(128|secondChannel,key);
            step();
            const auto *sf=static_cast<const Sf2Instrument *>(incoming);
            Sf2NoteRecipe released{};
            check((!sf->captureNoteRecipe(firstId,0,released) || released.noteOffSent) &&
                (!sf->captureNoteRecipe(secondId,0,released) || released.noteOffSent),
                "Timestamped pedal or key release missed the new SF2 receiver");
            check(engine->playbackGeneration()==generation && !engine->takeMidiInputFailure() &&
                !engine->takePluginProcessingError() && !engine->takePlanRejection() &&
                !trace.allocations && !trace.deallocations,"MIDI source handoff interrupted playback or allocated");
        }
    });
    test("Held live keys survive source replacement; release reaches both sides of a partial fade",[&]{
        for(unsigned at:{37u,256u}){
            auto before=base();before.patterns[0].notes.clear();auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);const auto id=(1ull<<62)+13;check(a->previewNote(id,0,431,.8,true) && a->previewNote(id+1,1,660,.5,true),"Held source preview rejected");render(*a,12000);const auto old=a->instrument(0);
            auto after=before;after.channels[0].asset=pathToUtf8(second);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);const auto next=result->update->sources[0].instrument.get();check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Preview source not queued");render(*a,at);a->mainThreadTick();check(next->isNoteHeld(id) && a->instrument(1)->isNoteHeld(id+1),"Held live identities lost at source adoption");
            check(a->previewNote(id,0,431,0,false),"Post-swap Note Off queue rejected");render(*a,1);check(!next->logicalVoices() && a->instrument(1)->logicalVoices()==1,"Post-swap key release hit wrong source");if(at<256){check(!old->logicalVoices(),"Released key continued in the fading old source");render(*a,256-at-1);}a->mainThreadTick();check(!a->instrument(0)->logicalVoices(),"Released source voice returned after ownership transfer");
        }
    });
    test("SF2, sampler settings and RasterTone can replace a builtin while other voices continue",[&]{
        auto before=base();auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);render(*a,12000);const auto partner=a->instrument(1);PlaybackCompiler worker;
        for(unsigned type=0;type<4;++type){auto after=before;auto &channel=after.channels[0];if(type==0){channel.kind="sf2";channel.asset=pathToUtf8(sf2);}if(type==1){channel.kind="raster";channel.preset=0;}if(type==2){channel.kind="sampler";channel.asset=pathToUtf8(second);}if(type==3){channel.sampler.resamplingQuality=1;channel.sampler.reverse=true;channel.sampler.fineCents=32;}
            const auto position=a->position();auto result=prepare(*a,worker,before,after);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Builtin transition rejected");render(*a,256);a->mainThreadTick();check(a->position()==position+256 && a->instrument(1)==partner && a->instrument(1)->logicalVoices()==1 && !a->takePlanRejection() && !a->takePluginProcessingError(),"Builtin transition interrupted another voice");check(a->instrument(0)->logicalVoices()==1,"Builtin target did not resume the current note");before=after;
        }
    });
    test("Source preparation errors, stale generations, Busy and stopped partial fades retain ownership",[&]{
        auto before=base(),after=before;after.channels[0].asset=pathToUtf8(second);auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);render(*a,12000);const auto owner=a->instrument(0);PlaybackCompiler worker;
        auto missing=after;missing.channels[0].asset=pathToUtf8(out/"missing-source-swap.wav");auto error=wait(worker,worker.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(missing),a->playbackCompileContext()));check(error->sourceChange && !error->error.empty() && !error->update,"Missing source not reported");render(*a,256);check(a->instrument(0)==owner && a->position()==12256,"Preparation failure touched playing source");
        auto stale=prepare(*a,worker,before,after);a->seek(12000);check(a->queueCompiledPlayback(stale->update,stale->generation)==PlaybackQueueResult::Stale && stale->update,"Seek accepted stale prepared source");auto result=prepare(*a,worker,before,after);auto next=after;next.channels[0].sampler.fineCents=10;auto busy=prepare(*a,worker,after,next);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Source update rejected");render(*a,37);check(a->queueCompiledPlayback(busy->update,busy->generation)==PlaybackQueueResult::Busy && busy->update,"Busy fade consumed another source");a->reset();check(!a->playbackUpdatePending() && a->instrument(0)!=owner && a->instrument(0)->logicalVoices()==0,"Stopped partial fade failed to adopt/reclaim safely");
        auto graph=after;graph.channels[0].kind="clap";check(!compatiblePlaybackUpdate(after,graph),"Native plugin lifecycle bypassed owner constraints");graph=after;graph.mixer[0].effects.push_back({});check(!compatiblePlaybackUpdate(after,graph),"Effect topology bypassed graph rebuild");
    });
    test("Prepared source destruction stays on GUI after rendering on a distinct audio thread",[&]{
        struct Trace {std::thread::id rendered,destroyed;};auto trace=std::make_shared<Trace>();
        struct Traced final:IInstrument {std::unique_ptr<IInstrument> source;std::shared_ptr<Trace> trace;Traced(std::unique_ptr<IInstrument> s,std::shared_ptr<Trace> t):source(std::move(s)),trace(std::move(t)){}~Traced(){trace->destroyed=std::this_thread::get_id();}bool noteOn(std::uint64_t id,double hz,double v) override{return source->noteOn(id,hz,v);}bool seekNote(std::uint64_t id,double hz,double v,double age) override{return source->seekNote(id,hz,v,age);}void noteOff(std::uint64_t id) override{source->noteOff(id);}void releaseAllNotes(std::uint64_t id=UINT64_MAX) override{source->releaseAllNotes(id);}void silence() override{source->silence();}void render(float *out,int n) override{trace->rendered=std::this_thread::get_id();source->render(out,n);}std::size_t logicalVoices() const override{return source->logicalVoices();}};
        auto before=base(),after=before;after.channels[0].asset=pathToUtf8(second);auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);render(*a,12000);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);result->update->sources[0].instrument=std::make_unique<Traced>(std::move(result->update->sources[0].instrument),trace);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Traced source not queued");
        auto audio=[&](unsigned n){std::thread thread([&]{render(*a,n);});thread.join();};audio(256);a->mainThreadTick();check(trace->rendered!=std::this_thread::get_id() && trace->destroyed==std::thread::id{},"New source destroyed before retirement");auto replacement=prepare(*a,worker,after,before);check(a->queueCompiledPlayback(replacement->update,replacement->generation)==PlaybackQueueResult::Queued,"Second traced source not queued");audio(37);a->mainThreadTick();check(trace->destroyed==std::thread::id{},"Source destroyed during fade");audio(219);check(trace->destroyed==std::thread::id{},"Audio thread destroyed retired source");a->mainThreadTick();check(trace->destroyed==std::this_thread::get_id(),"Retired source not destroyed by GUI owner");
    });
    test("Pending source data keeps the old graph playing and failure rejects before adoption",[&]{
        struct Deferred final:IInstrument {std::shared_ptr<std::atomic<int>> state;std::uint64_t id=0;explicit Deferred(std::shared_ptr<std::atomic<int>> s):state(std::move(s)){}NoteReadiness noteReadiness(double,double) noexcept override{return state->load()==0?NoteReadiness::Pending:state->load()==1?NoteReadiness::Ready:NoteReadiness::Failed;}bool noteOn(std::uint64_t i,double,double) override{id=i;return true;}void noteOff(std::uint64_t i) override{if(i==id)id=0;}void releaseAllNotes(std::uint64_t=UINT64_MAX) override{id=0;}void silence() override{id=0;}void render(float *out,int n) override{std::fill_n(out,n*2,id?.02f:0.f);}std::size_t logicalVoices() const override{return id?1:0;}};
        for(int outcome:{1,2,3}){
            auto before=base(),after=before;for(auto &n:before.patterns[0].notes)n.duration=Beat(64);before.clips[0].length=Beat(64);after=before;after.channels[0].asset=pathToUtf8(second);
            auto a=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();for(auto *e:{a.get(),reference.get()}){e->prepare(before,out,48000);render(*e,12000);}const auto owner=a->instrument(0);auto state=std::make_shared<std::atomic<int>>(0);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);result->update->sources[0].instrument=std::make_unique<Deferred>(state);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Deferred source not queued");
            for(unsigned block=0;block<4;++block){const auto x=render(*a,256),y=render(*reference,256);for(unsigned i=0;i<x.size();++i)near(x[i],y[i],1e-6,"Waiting source modified original playback");a->mainThreadTick();check(a->instrument(0)==owner && a->playbackUpdatePending(),"Pending source was adopted/reclaimed");}
            if(outcome==1){state->store(1);render(*a,256);a->mainThreadTick();check(a->instrument(0)!=owner && !a->playbackUpdatePending() && !a->takePlanRejection(),"Ready source did not complete transition");}
            else{if(outcome==2)state->store(2);for(unsigned block=0;block<(outcome==2?1u:1876u);++block)render(*a,256);check(a->takePlanRejection() && a->instrument(0)==owner,"Failed/timed-out source partially adopted");a->mainThreadTick();check(!a->playbackUpdatePending() && a->instrument(0)==owner,"Failed prepared source leaked ownership");}
        }
    });
    test("A long streaming replacement warms the actual adoption position after a stale hint",[&]{
        const auto path=std::filesystem::absolute(out/"source-swap-long.wav");{SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_open(path.string().c_str(),SFM_WRITE,&info);check(file,"Long source open");std::array<float,4096> data{};for(unsigned offset=0;offset<4000000;){const auto n=std::min(unsigned(data.size()),4000000-offset);for(unsigned i=0;i<n;++i)data[i]=float(.1+double(offset+i)/40000000);check(sf_writef_float(file,data.data(),n)==n,"Long source write");offset+=n;}sf_close(file);}
        auto before=base();for(auto &n:before.patterns[0].notes)n.duration=Beat(128);before.clips[0].length=Beat(128);auto after=before;after.channels[0].asset=pathToUtf8(path);after.channels[0].sampler.loop=false;
        auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);a->seek(1440000);PlaybackCompiler worker;auto context=a->playbackCompileContext();context.frame=0;auto result=wait(worker,worker.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),context));check(result->error.empty() && result->update->sources[0].instrument->usesStreaming(),"Long source did not prepare as streaming");check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Streaming source not queued");
        for(unsigned block=0;a->playbackUpdatePending() && block<2000;++block){render(*a,37);a->mainThreadTick();check(!a->takePlanRejection() && !a->takePluginProcessingError(),"Streaming adoption read uncached data");std::this_thread::sleep_for(std::chrono::milliseconds(1));}check(!a->playbackUpdatePending() && a->instrument(0)->usesStreaming(),"Streaming source failed to become ready");
        auto b=std::make_unique<AudioEngine>();b->prepare(after,out,48000);b->seek(a->position());const auto x=render(*a,512),y=render(*b,512);for(unsigned i=0;i<x.size();++i)near(x[i],y[i],1e-6,"Streaming source resumed at the hint instead of actual cursor");check(!a->takePluginProcessingError(),"Stream failed after adoption");
    });
    test("Count-in postpones source publication and canceled loading cannot replace restarted playback",[&]{
        auto before=base(),after=before;after.channels[0].asset=pathToUtf8(second);auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);a->beginCountIn(1,1,64);const auto remaining=unsigned(a->countInRemaining());const auto owner=a->instrument(0);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Count-in source not queued");render(*a,remaining-1);a->mainThreadTick();check(a->position()==0 && a->instrument(0)==owner && !owner->logicalVoices(),"Source entered before musical clock");render(*a,257);a->mainThreadTick();check(a->position()==256 && a->instrument(0)!=owner && a->instrument(0)->logicalVoices()==1,"Count-in source failed to adopt");
        const auto ticket=worker.submit(std::make_shared<const Document>(after),std::make_shared<const Document>(before),a->playbackCompileContext());worker.cancel();a->reset();const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(worker.runningTicket()==ticket){check(std::chrono::steady_clock::now()<until,"Source cancellation did not finish");std::this_thread::sleep_for(std::chrono::milliseconds(1));}check(!worker.take() && !a->playbackUpdatePending(),"Canceled source escaped into new epoch");
    });

    test("Stopped capture preserves untouched plugin parameters without overwriting explicit state targets",[&]{
        auto seed=makeClap(plugin,48000,0);seed->setParameter(0,.2);const auto initial=capturePluginState(*seed);seed->setParameter(0,.3);const auto requested=capturePluginState(*seed);
        auto before=base();before.channels[1].kind="clap";before.channels[1].asset=pathToUtf8(plugin);before.channels[1].pluginState=initial;before.mixer[1].effects.push_back({"source-state-effect",pathToUtf8(plugin),initial,0,true});
        auto a=std::make_unique<AudioEngine>();a->prepare(before,out,48000);a->instrument(1)->setParameter(0,.81);a->effect(1,0)->setParameter(0,.63);render(*a,256);auto current=before;current.channels[0].asset=pathToUtf8(second);a->captureUnchangedStates(current,before);
        auto restored=makePlugin(plugin,48000,0,current.channels[1].pluginState),effect=makePlugin(plugin,48000,0,current.mixer[1].effects[0].state);near(restored->parameters()[0].value,.81,1e-6,"Unchanged instrument parameter lost");near(effect->parameters()[0].value,.63,1e-6,"Unchanged effect parameter lost");
        auto explicitTarget=before;explicitTarget.channels[1].pluginState=requested;explicitTarget.mixer[1].effects[0].state=requested;a->captureUnchangedStates(explicitTarget,before);check(explicitTarget.channels[1].pluginState==requested && explicitTarget.mixer[1].effects[0].state==requested,"Stopped capture overwrote an explicit plugin state edit");
    });

    test("Source adoption retains effect history, EQ automation, limiter and plugin PDC",[&]{
        auto before=base();auto &bus=before.mixer[1];bus.effects.push_back({"source-pdc-effect",pathToUtf8(plugin),{},0,true});bus.eqEnabled=true;bus.delayEnabled=true;bus.delayMs=5;bus.delayMix=.4;bus.delayFeedback=.35;before.mixer[0].limiterEnabled=true;before.mixer[0].limiterLookaheadMs=1;
        before.automation={{"source-pdc-eq","",eqAutomationKey({1,1,EqParameter::GainDb}),true,false,{{"source-eq-a",Beat(0),0},{"source-eq-b",Beat(4),6}}}};
        auto a=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();for(auto *e:{a.get(),reference.get()}){e->prepare(before,out,48000);render(*e,12000);}const auto effect=a->effect(1,0);const auto latency=a->latencyFrames();auto after=before;after.channels[0].asset=pathToUtf8(second);PlaybackCompiler worker;auto result=prepare(*a,worker,before,after);check(a->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"PDC source update not queued");
        const auto actual=render(*a,1024);auto controls=before;double difference=0;
        for(unsigned i=0;i<1024;++i){controls.channels[0].gain=1-.6*std::min(1.,double(i+1)/256);reference->updateMix(controls);const auto expected=render(*reference,1);for(unsigned side=0;side<2;++side)difference=std::max(difference,std::abs(double(actual[2*i+side])-expected[side]));}
        near(difference,0,1e-6,"Effect/PDC history changed during source transition");a->mainThreadTick();check(a->effect(1,0)==effect && a->latencyFrames()==latency && a->eqInputLatencyFrames(1)==reference->eqInputLatencyFrames(1) && !a->takePluginProcessingError(),"Source swap rebuilt an unrelated effect or PDC layout");
    });

}
