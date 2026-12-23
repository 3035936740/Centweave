// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/PlaybackNotePatch.h"
#include "engine/Sf2RestorePreparation.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "core/Paths.h"
#include "core/NotePitchCurve.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using namespace cw;
namespace {
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
void near(double a,double b,double error,const char *message){check(std::abs(a-b)<=error,message);}
void writeWave(const std::filesystem::path &path,double phase=0){SF_INFO info{};info.channels=2;info.samplerate=44100;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_wchar_open(path.c_str(),SFM_WRITE,&info);check(file,"History fixture open");std::vector<float> samples(44100*6*2);for(unsigned i=0;i<44100*6;++i){const auto x=double(i)/44100;samples[i*2]=float(.2*std::sin(2*std::numbers::pi*431*x+phase));samples[i*2+1]=float(.15*std::cos(2*std::numbers::pi*317*x+phase));}const auto written=sf_writef_float(file,samples.data(),samples.size()/2);check(sf_close(file)==0 && written==samples.size()/2,"History fixture write");}
Document document(const std::filesystem::path &path){Document d;d.masterGain=1;auto &c=d.channels[0];c.kind="sampler";c.asset=pathToUtf8(path);c.sampler.loop=true;c.sampler.fineCents=17;c.sampler.attack=.3;c.sampler.decay=.17;c.sampler.sustain=.6;d.patterns[0].notes={{"history-note",Beat{},Beat(10),Pitch{PitchBinding::AbsoluteHz,220},.8,c.id}};auto &n=d.patterns[0].notes[0];n.glideCents=1200;n.glideBeats=4;n.pitchCurve={{Beat{},0,false},{Beat(1),100,false},{Beat(3),-200,true},{Beat(4),300,false}};d.clips[0].length=Beat(12);return d;}
std::vector<float> render(AudioEngine &engine,unsigned frames){std::vector<float> result(std::size_t(frames)*2);const unsigned sizes[]{17,111,64,256,33};unsigned at=0,index=0;while(at<frames){const auto count=std::min(frames-at,sizes[index++%5]);engine.process(result.data()+at*2,count);check(!engine.takePluginProcessingError(),"History playback error");at+=count;}return result;}
void compare(const std::vector<float> &actual,const std::vector<float> &reference,std::size_t frame,double tolerance,const char *message){double peak=0,error=0;check(frame*2+actual.size()<=reference.size(),"History compare out of range");for(std::size_t i=0;i<actual.size();++i){peak=std::max(peak,std::abs(double(reference[frame*2+i])));error=std::max(error,std::abs(double(actual[i])-reference[frame*2+i]));}if(error>tolerance)std::cerr<<message<<" max="<<error<<'\n';check(peak>1e-4 && error<=tolerance,message);}
}
int main(int argc,char **argv){
    if(argc!=2)return 2;const auto root=std::filesystem::absolute(pathFromUtf8(argv[1]))/newId();std::filesystem::create_directories(root);const auto first=root/"history-a.wav",second=root/"history-b.wav";writeWave(first);writeWave(second,.7);unsigned passed=0,failed=0;
    auto test=[&](const char *name,auto run){try{run();++passed;std::cout<<"PASS "<<name<<'\n';}catch(const std::exception &e){++failed;std::cerr<<"FAIL "<<name<<": "<<e.what()<<'\n';}};
    test("High-rate A4 sweeps keep the 64-frame grid with bounded history",[]{
        Document d;
        const TempoMap tempo(d);
        const Note note{"sweep",Beat{},Beat(1),Pitch{},.8,d.channels[0].id};
        const AutomationLane lane{newId(),"","referenceHz",true,false,{{newId(),Beat{},440},{newId(),Beat(1),448}}};
        for(const double rate:{44100.,48000.,88200.,96000.,176400.,192000.}){
            const auto limit=playbackPitchBudget(rate);
            const auto end=std::int64_t(std::llround(tempo.secondsAt(1.)*rate));
            std::uint64_t work=rate>48000. ? playbackEventLimit : 0;
            const auto history=compilePitchHistory(note,tempo,440,rate,0,0,end,0,work,{}, {},&lane);
            check(history.points.size()>2 && history.points[1].frame==64 && history.points[2].frame==128,
                  "high-rate sweep grid changed");
            bool rejected=false;
            work=limit;
            try{compilePitchHistory(note,tempo,440,rate,0,0,end,0,work,{}, {},&lane);}
            catch(const std::runtime_error &){rejected=true;}
            check(rejected,"unbounded high-rate pitch history");
        }
        check(playbackPitchBudget(44100)==1'000'000 && playbackPitchBudget(48000)==1'000'000 &&
              playbackPitchBudget(96000)==2'000'000 && playbackPitchBudget(384000)==4'000'000,
              "unexpected pitch history limit");
    });
    test("Parallel A4 and tempo sweeps preserve every event and cropped pitch integral",[&]{
        auto d=document(first);
        d.automation.push_back({newId(),"","referenceHz",true,false,
            {{newId(),Beat{},475},{newId(),Beat(6),440},{newId(),Beat(12),457}}});
        d.tempo={{newId(),Beat{},120,true},{newId(),Beat(3),80,false}};
        d.clips.front().sourceOffset=Beat(1,7);
        for(int i=0;i<24;++i)
            d.patterns.front().notes.push_back({newId(),Beat(i%3),Beat(8),Pitch::relative(i*19.31),.3,d.channels.front().id});
        for(unsigned rate:{48000u,96000u}){
            auto serial=d;
            // A capture identity with no MIDI events forces the ordered compiler.
            serial.patterns.front().midiCaptureId=newId();
            const auto plan=compilePlayback(d,rate),reference=compilePlayback(serial,rate);
            check(plan.events.paged() && plan.events.size()>32768,"Not enough pitch events to exercise dense pages");
            check(plan.events==reference.events && plan.loopEnd==reference.loopEnd,"A4/tempo sweep changed event order or pitch");
        }
    });
    test("128 simultaneous microtonal SF2 notes match offline audio across restarts, loops and edits",[&]{
        const auto base=std::filesystem::absolute(pathFromUtf8(argv[0])).parent_path();
        Document d;
        d.bpm=120;
        d.channels.front().asset="resources/soundfonts/FM-Electric-Piano.sf2";
        auto &notes=d.patterns.front().notes;
        notes.clear();
        for(int i=0;i<128;++i){
            const auto hz=standardHz(48+i%36)*std::exp2((i%7-3)*13./1200);
            notes.push_back({newId(),Beat{},Beat(1,2),Pitch{PitchBinding::AbsoluteHz,hz},.25,d.channels.front().id});
        }
        d.clips.front().channelId.clear();
        d.clips.front().length=Beat(1,2);
        auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        live->setLoop(true);reference->setLoop(true);
        live->prepare(d,base,48000,false);reference->prepare(d,base,48000,true);
        compare(render(*live,256),render(*reference,256),0,0,"Prepared attack differs from normal dispatch");
        live->seek(0);reference->seek(0);
        compare(render(*live,28000),render(*reference,28000),0,0,"Rearmed attack changed after seek or loop");
        live->reset();
        auto next=d;
        next.patterns.front().notes.front().pitch=Pitch{PitchBinding::AbsoluteHz,331.23};
        next.patterns.front().notes.pop_back();
        check(live->refreshStoppedPlayback(d,next),"Could not refresh stopped SF2 attack");
        reference->prepare(next,base,48000,true);
        compare(render(*live,1024),render(*reference,1024),0,0,"Edit reused an obsolete attack");
    });
    test("Live pitch deltas preserve phase, offsets, expression and tie order",[]{
        PlaybackPlanUpdate::Voice voice;
        voice.on={100,1,431.25,.8,true};
        voice.on.elapsedSeconds=.25;
        voice.on.sampleOffsetSeconds=.125;
        auto event=voice.on;
        event.frame=128;event.on=false;event.pitch=true;
        event.hz=440.5;event.elapsedSeconds=.375;event.sampleOffsetSeconds=.0625;
        voice.pitches.push_back(event.pitchPoint());
        event.frame=192;event.hz=449.25;event.hasPitchHistory=true;
        event.pitchOriginFrame=-77;event.pitchAnchorFrame=180;
        event.frequencySeconds=12.375;event.sampleOffsetSeconds=.1875;
        voice.pitches.push_back(event.pitchPoint());
        event.hz=451.125;voice.pitches.push_back(event.pitchPoint());
        auto expression=voice.on;
        expression.frame=192;expression.expression=3;expression.expressionValue=.42;
        voice.expressions[2].push_back(expression);
        for(const auto rate:{44100.,48000.,96000.}){
            for(const auto frame:{100u,127u,128u,191u,192u,255u}){
                const auto history=voice.historyAt(frame,rate);
                const auto hz=frame<128?431.25:frame<192?440.5:451.125;
                const auto age=frame<128?.25+(frame-100)/rate:frame<192?.375+(frame-128)/rate:(frame+77)/rate;
                const auto integral=frame<192?hz*age:12.375+hz*(frame-180)/rate;
                check(voice.valueAt(0,frame,voice.on.hz)==hz &&
                      voice.valueAt(3,frame,1.)==(frame<192?1.:.42),"Wrong sample at live note boundary");
                check(history.seconds==age && history.frequencySeconds==integral &&
                      history.sampleOffsetSeconds==(frame<128?.125:frame<192?.0625:.1875),
                      "Live pitch history lost its original sample anchor");
            }
        }
    });
    test("Dense A4 note edits match freshly compiled audio and preserve mixer mute state",[&]{
        auto d=document(first);
        d.channels.front().mixer=1;
        d.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},475},{newId(),Beat(12),440}}});
        for(int i=0;i<3;++i) {
            Note n{newId(),Beat(i),Beat(9),Pitch::relative(i*100.),.4,d.channels.front().id};
            d.patterns.front().notes.push_back(n);
        }
        check(compilePlayback(d,48000).events.size()>8192,"Sparse test fixture");
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,root,48000);
        for(int edit=0;edit<6;++edit) {
            auto next=d;
            auto &notes=next.patterns.front().notes;
            if(edit==0)notes.insert(notes.begin()+1,Note{newId(),Beat(1),Beat(1),Pitch::relative(25.),.8,d.channels.front().id});
            if(edit==1)notes[1].pitch=Pitch::relative(-75.);
            if(edit==2)notes.erase(notes.begin()+1);
            if(edit==3)next.automation.front().points[0].value=455;
            if(edit==4)next.automation.push_back({newId(),d.channels.front().id,"gainDb",true,false,
                {{newId(),Beat{},-8},{newId(),Beat(4),-1}}});
            if(edit==5)next.tempo={{newId(),Beat{},120,true},{newId(),Beat(3),80,false}};
            engine->reset();
            const auto generation=engine->playbackGeneration();
            if(edit<3){
                const auto update=compilePlaybackChange(d,next,engine->playbackCompileContext());
                check(update && update->deltas.size()==1,"Wrong number of live voice edits");
                check(update->plan.events==compilePlayback(next,48000).events,"Live pitch event schedule changed");
            }
            check(engine->refreshStoppedPlayback(d,next) && engine->playbackGeneration()==generation,"Rebuilt receiver after note change");
            auto clean=std::make_unique<AudioEngine>();
            clean->prepare(next,root,48000);
            for(unsigned at:{0,24234,48888,96000}) {
                engine->seek(at);clean->seek(at);
                check(render(*engine,800)==render(*clean,800),"Pitch edit diverged from full render");
            }
            d=std::move(next);
        }
        d.mixer[1].muted=true;d.mixer[1].solo=true;
        engine->updateMix(d);
        check(std::ranges::any_of(render(*engine,256),[](float x){return x!=0;}),"Muted insert cannot solo");
        d.mixer[1].solo=false;engine->updateMix(d);
        check(std::ranges::all_of(render(*engine,256),[](float x){return x==0;}),"Stored insert mute not restored");
    });
    test("Dense pitch pages preserve event order across partial and whole page replacements",[&]{
        std::vector<PlaybackEvent> expected;
        std::uint64_t id=0;
        const auto make=[&]{return PlaybackEvent{0,++id,440.,.8,true};};
        for(int i=0;i<3289;++i)expected.push_back(make());
        PlaybackEvents events;
        events.buildPages(expected.size(),[&](auto i){return expected[i];});
        for(const auto &[at,removed,added]:std::vector<std::array<std::size_t,3>>{
                {0,0,1},{513,2000,3},{0,15,1300},{511,514,512},{1024,0,1025},
                {0,3567,10},{0,0,2100},{17,2010,0},{20,0,490}}){
            check(at+removed<=expected.size(),"Invalid edit fixture");
            const auto snapshot=events;
            std::vector<PlaybackEvent> insert;
            for(std::size_t i=0;i<added;++i)insert.push_back(make());
            events=events.replace(at,at+removed,insert);
            check(std::ranges::equal(snapshot,expected),"Edit modified the running snapshot");
            expected.erase(expected.begin()+at,expected.begin()+at+removed);
            expected.insert(expected.begin()+at,insert.begin(),insert.end());
            check(std::ranges::equal(events,expected),"Page edge changed event order");
        }
        events=events.replace(0,events.size(),{});
        check(events.empty(),"Delete all kept events");
        events=events.replace(0,0,expected);
        check(std::ranges::equal(events,expected),"Insertion into empty score failed");
        const auto last=make();
        events=events.replace(events.size(),events.size(),{last});
        check(events.back()==last,"Appending after a short last page failed");
    });
    test("A future note on a dense A4 sweep can be adopted only before its onset",[&]{
        auto d=document(first);
        d.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},462},{newId(),Beat(12),428}}});
        for(int i=0;i<3;++i)
            d.patterns.front().notes.push_back({newId(),Beat(i),Beat(8),Pitch::relative(i*103.),.2,d.channels.front().id});
        auto next=d;
        next.patterns.front().notes.push_back({newId(),Beat(1),Beat(1),Pitch::relative(155.),.7,d.channels.front().id});
        for(const bool late:{true,false}){
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(d,root,48000);
            auto context=engine->playbackCompileContext();
            auto update=compilePlaybackChange(d,next,context);
            check(context.noteSnapshot && update && update->futureNativeVoiceEvents && update->requiresUnchangedPrefix &&
                  !update->midiControlMask && update->safeUntil==24000,"Incorrect future voice guard");
            if(late){
                render(*engine,24000);
                check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Unsafe,
                      "An edit that missed its onset was applied as a future note");
            }else{
                auto clean=std::make_unique<AudioEngine>();clean->prepare(next,root,48000);
                render(*engine,23000);render(*clean,23000);
                check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,
                      "On-time future edit was rejected");
                check(render(*engine,3200)==render(*clean,3200) && !engine->takePlanRejection(),
                      "Adopted onset differs from the full score");
            }
        }
    });
    test("Looped A4 edits preserve held pitch, expression, live score and restart samples",[&]{
        auto d=document(first);
        d.loopRange=true;d.loopStart=Beat(3,2);d.loopEnd=Beat(9,2);
        d.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},465},{newId(),Beat(12),430}}});
        for(int i=0;i<4;++i){
            Note n{newId(),Beat(i,2),Beat(9),Pitch::relative(i*102.5),.3,d.channels.front().id};
            n.pressureCurve={{Beat{},.25},{Beat(2),.5}};
            n.brightnessCurve={{Beat{},.3},{Beat(2),.75}};
            d.patterns.front().notes.push_back(n);
        }
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,root,48000);engine->setLoop(true);
        check(bool(engine->playbackCompileContext().noteSnapshot),"Missing reusable A4 schedule");
        for(int edit=0;edit<7;++edit){
            auto next=d;
            auto &notes=next.patterns.front().notes;
            if(edit==0)notes.push_back({newId(),Beat(1),Beat(2),Pitch::relative(47.3),.25,d.channels.front().id});
            if(edit==1)notes.back().pitch=Pitch::relative(-35.7);
            if(edit==2)notes.back().start=Beat(3,2);
            if(edit==3)notes.back().start=Beat(8);
            if(edit==4)notes.pop_back();
            if(edit==5){
                notes.push_back({newId(),Beat(1,4),Beat(1,2),Pitch::relative(-10.),.5,d.channels.front().id});
                notes.push_back({newId(),Beat(9),Beat(1),Pitch::relative(23.8),.4,d.channels.front().id});
            }
            if(edit==6)next.loopStart=Beat(5,2);
            engine->reset();
            const auto full=compilePlayback(next,48000);
            check(full.events.paged() && full.loopHeld.size()>=4,"Missing loop fixture");
            auto held=chaseMidiPlayback(full,full.loopStart,false).notes;
            std::ranges::sort(held,{},&PlaybackEvent::id);
            check(held==full.loopHeld,"Loop chase differs from linear event replay");
            {
                const auto context=engine->playbackCompileContext();
                auto update=compilePlaybackChange(d,next,context);
                if(edit==6){
                    check(context.noteSnapshot && update && update->loopRangeEdit &&
                          &update->plan.events.front()==&context.noteSnapshot->plan.events.front() &&
                          update->plan.noteSnapshot && update->plan.noteSnapshot->source==next &&
                          update->plan.loopStart==full.loopStart && update->plan.loopEnd==full.loopEnd,
                          "Range-only edit failed to reuse the score or update the loop");
                }else check(update && update->deltas.size()==(edit==5?2:1),"Loop edit missed or replaced unaffected voices");
                check(update->plan.events==full.events && update->plan.loopEvent==full.loopEvent &&
                      update->plan.loopHeld==full.loopHeld,"Edited loop differs from a fresh compile");
                if(edit==3){
                    const auto middle=[](const RenderPlan &plan){
                        return std::ranges::lower_bound(plan.events,120000ULL,{},&PlaybackEvent::frame);
                    };
                    check(context.noteSnapshot && middle(update->plan)!=update->plan.events.end() &&
                          middle(context.noteSnapshot->plan)!=context.noteSnapshot->plan.events.end() &&
                          &*middle(update->plan)==&*middle(context.noteSnapshot->plan),
                          "Moving a short note copied the intervening bars");
                }
            }
            check(engine->refreshStoppedPlayback(d,next),"Looped edit rejected");
            auto clean=std::make_unique<AudioEngine>();
            clean->prepare(next,root,48000);clean->setLoop(true);
            for(auto at:{full.loopStart-1,full.loopStart,full.loopStart+1234,full.loopEnd-233}){
                engine->seek(at);clean->seek(at);
                const auto reference=render(*clean,1200);
                check(render(*engine,1200)==reference,"Stopped edit changed PCM at loop or seek");
            }
            d=std::move(next);
        }
    });
    test("Stopped tempo and sampler edits retain the graph and match a fresh render",[&]{
        auto before=document(first);
        before.patterns[0].notes[0].start=Beat(1);
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(before,root,48000);
        engine->reset();
        const auto generation=engine->playbackGeneration();
        auto tempo=before;
        tempo.bpm=96;
        check(engine->refreshStoppedPlayback(before,tempo) && engine->playbackGeneration()==generation,"Tempo edit rebuilt the graph");
        engine->beginCountIn(1,4,4);
        check(engine->countInRemaining()==120000,"Count-in kept the old tempo");
        engine->beginCountIn(0,4,4);

        auto after=tempo;
        auto &s=after.channels[0].sampler;
        s.startSeconds=.05;s.endSeconds=.08;s.reverse=true;
        s.rootHz=330;s.fineCents=-43;s.playbackRate=1.5;s.attack=.002;
        check(engine->refreshStoppedPlayback(tempo,after) && engine->playbackGeneration()==generation,"Sampler edit rebuilt the graph");
        check(engine->sourceMatches(0,after.channels[0]),"Sampler descriptor stayed stale");
        auto fresh=std::make_unique<AudioEngine>();
        fresh->prepare(after,root,48000);
        // At 96 BPM the second click and note onset move from frame 24000 to 30000.
        engine->setMetronome(true);fresh->setMetronome(true);
        engine->seek(29800,256,AudioEngine::SeekState::AlreadyReset);fresh->seek(29800);
        compare(render(*engine,4096),render(*fresh,4096),0,1e-6,"Retimed click or edited sampler differs from fresh playback");
    });
    test("Fractional ADSR times restore the same discrete envelope at stage boundaries",[&]{
        SamplerSettings settings;settings.loop=true;settings.attack=.000731;settings.decay=.000937;settings.sustain=.37;settings.fineCents=13;
        for(unsigned age:{0,1,35,36,37,80,81,100}){SamplerInstrument forward(first,48000,settings),seek(first,48000,settings);check(forward.noteOn(1,431,.8),"Envelope reference note");std::vector<float> reference((age+64)*2);forward.render(reference.data(),age+64);check(seek.seekNote(1,431,.8,double(age)/48000),"Envelope seek note");std::vector<float> actual(128);seek.render(actual.data(),64);compare(actual,reference,age,1e-6,"Fractional ADSR seek changed stage or envelope");}
    });
    test("Live BPM keeps stretched samples on the beat and matches the retimed render",[&]{
        auto d=document(first);
        d.bpm=120;
        auto &settings=d.channels.front().sampler;
        settings.tempoSync=true;
        settings.tempoVoices=2;
        settings.sourceBpm=120;
        auto &note=d.patterns.front().notes.front();
        note.pitch=Pitch{PitchBinding::AbsoluteHz,442.15};
        note.glideCents=0;
        note.pitchCurve.clear();
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(d,root,48000);
        render(*engine,21007);
        for(int bpm:{97,163,112}){
            auto next=d;
            next.bpm=bpm;
            auto ctx=engine->playbackCompileContext();
            ctx.followPlayheadTempo=true;
            auto update=compilePlaybackChange(d,next,ctx);
            check(update && update->retimeAtPlayhead && update->replaySourceMask==1,"Active tempo stretch was deferred");
            prepareBuiltinSourceReplacement(*update,d,ctx);
            check(update->adoptionTime && update->sources.size()==1,"Missing prepared tempo receiver");
            const auto frame=update->adoptionTime->frame;
            const auto target=std::uint64_t(std::llround(TempoMap(next).secondsAt(TempoMap(d).beatAt(double(frame)/48000))*48000));
            check(update->sources[0].replayFrame==target && target!=frame,"Prepared the wrong musical position");
            check(engine->queueCompiledPlayback(update,ctx.generation)==PlaybackQueueResult::Queued,"Tempo source queue failed");
            render(*engine,unsigned(frame-engine->position()-7));
            check(engine->position()==frame-7,"Source adopted before its prepared frame");
            render(*engine,4103);
            engine->mainThreadTick();
            check(!engine->takePlanRejection() && engine->position()==target+4096,"Source switch lost musical time");
            auto fresh=std::make_unique<AudioEngine>();
            fresh->prepare(next,root,48000,true);
            const auto reference=render(*fresh,unsigned(target)+5120);
            compare(render(*engine,1024),reference,target+4096,3e-5,"Time-stretched note differs in pitch, timbre or timing");
            d=std::move(next);
        }
    });
    test("A stretched sample follows a tempo ramp from a seek through the next loop",[&]{
        auto d=document(first);
        d.bpm=120;
        d.loopRange=true;
        d.loopStart=Beat(1);
        d.loopEnd=Beat(5);
        auto &settings=d.channels.front().sampler;
        settings.tempoSync=true;
        settings.tempoVoices=2;
        settings.sourceBpm=120;
        auto &note=d.patterns.front().notes.front();
        note.pitch=Pitch{PitchBinding::AbsoluteHz,442.15};
        note.glideCents=0;
        note.pitchCurve.clear();
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,root,48000);
        engine->setLoop(true);
        engine->seek(24000);
        render(*engine,21007);
        auto next=d;
        next.tempo={{newId(),Beat{},95,true},{newId(),Beat(4),153,false}};
        auto ctx=engine->playbackCompileContext();
        ctx.followPlayheadTempo=true;
        auto update=compilePlaybackChange(d,next,ctx);
        check(update && update->retimeAtPlayhead && !update->loopBoundary && update->replaySourceMask==1,
            "A running tempo ramp waited for the next loop");
        prepareBuiltinSourceReplacement(*update,d,ctx);
        check(update->adoptionTime && update->sources.size()==1,"Ramp receiver did not prepare");
        const auto frame=update->adoptionTime->frame;
        const auto target=std::uint64_t(std::llround(TempoMap(next).secondsAt(TempoMap(d).beatAt(double(frame)/48000))*48000));
        const auto start=update->plan.loopStart,end=update->plan.loopEnd;
        check(target>start && target+5120<end && update->sources[0].replayFrame==target,"Bad ramp position");
        check(engine->queueCompiledPlayback(update,ctx.generation)==PlaybackQueueResult::Queued,"Ramp queue failed");
        render(*engine,unsigned(frame-engine->position()+4096));
        engine->mainThreadTick();
        check(!engine->takePlanRejection() && engine->position()==target+4096,"Ramp missed musical playhead");
        auto fresh=std::make_unique<AudioEngine>();
        fresh->prepare(next,root,48000,true);
        fresh->setLoop(true);
        fresh->seek(start);
        render(*fresh,unsigned(target+4096-start));
        const auto frames=unsigned(end-target-4096+2048);
        const auto reference=render(*fresh,frames);
        compare(render(*engine,frames),reference,0,3e-5,"Ramp or loop entrance changed the stretched voice");
        check(engine->position()==start+2048,"Loop wrapped against the previous tempo");
    });
    test("Live BPM changes resample curves without retriggering the sustained note",[&]{
        auto d=document(first);
        d.bpm=120;
        auto &n=d.patterns[0].notes[0];
        n.pitch=Pitch::relative(-500.);
        n.duration=Beat(3);
        d.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},440},{newId(),Beat(3),460}}});
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,root,48000);
        render(*engine,24000);
        for(int bpm:{90,180}){
            auto revised=d;
            revised.bpm=bpm;
            auto context=engine->playbackCompileContext();
            context.followPlayheadTempo=true;
            auto update=compilePlaybackChange(d,revised,context);
            check(update && update->retimeAtPlayhead && update->retimedGates.size()==2,"Resampled curve rejected for live retiming");
            check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Retiming not queued");
            const auto audio=render(*engine,512);
            engine->mainThreadTick();
            const auto target=bpm==90?32000u:16256u;
            check(!engine->takePlanRejection() && engine->position()==target+512,"Beat did not follow tempo at the callback boundary");
            check(std::ranges::any_of(audio,[](float v){return std::abs(v)>.01f;}),"Held note restarted its attack or fell silent");
            d=std::move(revised);
        }
        render(*engine,38000);
        check(std::ranges::all_of(render(*engine,256),[](float v){return std::abs(v)<1e-6f;}),"Lost note-off during retime");
    });
    test("Changing BPM inside a click preserves the pulse and moves the next beat",[&]{
        auto d=document(first);
        d.patterns[0].notes.clear();
        d.bpm=120;
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        for(auto *e:{engine.get(),reference.get()}){
            e->prepare(d,root,48000);
            e->setMetronome(true);
            render(*e,24128);
        }
        auto context=engine->playbackCompileContext();
        context.followPlayheadTempo=true;
        auto revised=d;
        revised.bpm=96;
        auto update=compilePlaybackChange(d,revised,context);
        check(update && update->retimeAtPlayhead && engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Click retime not queued");
        compare(render(*engine,512),render(*reference,512),0,1e-6,"Active metronome pulse truncated");
        check(engine->position()==30672,"Click handoff did not retime the cursor");
        render(*engine,60000-30672);
        check(std::ranges::any_of(render(*engine,512),[](float v){return std::abs(v)>.01f;}),"Missing click at the new beat");
    });
    for(bool pedal:{false,true})test(pedal?"Live sustain automation reaches held sampler voices":"Live A4 automation retunes the active sampler",[&]{
        auto before=document(first);
        before.bpm=120;
        auto &n=before.patterns[0].notes[0];
        n.pitch=Pitch::relative(0.);
        n.glideCents=0;
        n.pitchCurve.clear();
        n.duration=Beat(1);
        before.automation.push_back({newId(),pedal?before.channels[0].id:"",pedal?"pedal:sustain":"referenceHz",true,true,
            {{newId(),Beat{},pedal?0.:440.},{newId(),Beat(2),pedal?0.:440.}}});
        auto after=before;
        after.automation[0].points[0].value=pedal?1.:460.;
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        engine->prepare(before,root,48000);
        render(*engine,6000);
        auto context=engine->playbackCompileContext();
        context.allowNative=true;
        auto update=compilePlaybackChange(before,after,context);
        check(update && engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Live automation not queued");
        render(*engine,512);
        engine->mainThreadTick();
        check(!engine->takePlanRejection() && engine->position()==6512,"Live automation failed to land");
        if(pedal){
            render(*engine,24000);
            check(std::ranges::any_of(render(*engine,256),[](float v){return std::abs(v)>.01f;}),"Changed sustain missed note-off");
        }else{
            reference->prepare(before,root,48000);
            const auto oldAudio=render(*reference,7024);
            const auto actual=render(*engine,512);
            double difference=0;
            for(std::size_t i=0;i<actual.size();++i)difference+=std::abs(actual[i]-oldAudio[6512*2+i]);
            check(difference>1,"A4 automation had no effect on audio");
        }
    });
    test("Glide and stepped pitch-curve seek retains actual source phase and ADSR",[&]{
        auto d=document(first);AudioEngine reference;reference.prepare(d,root,48000);const auto audio=render(reference,128000);
        for(unsigned at:{1,777,24000,57881,79000,105001}){AudioEngine seek;seek.prepare(d,root,48000);seek.seek(at);compare(render(seek,512),audio,at,3e-6,"Glide seek differs from uninterrupted playback");}
    });
    test("Non-grid crop retains past phase and evaluates the exact crop-boundary pitch",[&]{
        auto d=document(first),cropped=d;cropped.clips[0].start=Beat(1,7);cropped.clips[0].sourceOffset=Beat(1,7);cropped.clips[0].length=Beat(69,7);const auto at=unsigned(std::llround(TempoMap(d).secondsAt(1./7)*48000));
        const auto &note=d.patterns[0].notes[0];const auto exactHz=note.pitch.hz(d.referenceHz)*std::exp2((note.glideCents*(1./7)/note.glideBeats+notePitchCurveAt(note,1./7))/1200);
        const auto croppedPlan=compilePlayback(cropped,48000),originalPlan=compilePlayback(d,48000);const auto onset=std::find_if(croppedPlan.events.begin(),croppedPlan.events.end(),[](const auto &e){return e.on;});check(onset!=croppedPlan.events.end(),"Crop onset missing");near(onset->hz,exactHz,1e-10,"Crop onset quantized the musical curve");
        // Independent reference: retain uninterrupted source/envelope state, then
        // apply the exact boundary pitch before resuming the original-grid events.
        AudioEngine reference;reference.prepare(d,root,48000);render(reference,at);const auto original=std::find_if(originalPlan.events.begin(),originalPlan.events.end(),[](const auto &e){return e.on;});check(original!=originalPlan.events.end(),"Original onset missing");reference.instrument(0)->setPitch(original->id,exactHz);const auto audio=render(reference,72000-at);
        AudioEngine engine;engine.prepare(cropped,root,48000);const auto result=render(engine,72000);for(unsigned i=0;i<at*2;++i)check(result[i]==0,"Crop emitted before clip start");std::vector<float> selected(result.begin()+at*2,result.end());compare(selected,audio,0,4e-6,"Crop reset phase/pitch grid/envelope");
        // A later seek must also include the short exact-pitch segment at the crop.
        AudioEngine seek;seek.prepare(cropped,root,48000);seek.seek(at+137);compare(render(seek,512),audio,137,4e-6,"Seek lost the crop-boundary pitch segment");
    });
    test("Tempo ramps, nonzero note origins, reverse, loop and fine tuning retain history",[&]{
        auto d=document(first);d.patterns[0].notes[0].start=Beat(2,7);d.tempo={{newId(),Beat{},120,true},{newId(),Beat(3),80,false},{newId(),Beat(5),140,false}};auto &settings=d.channels[0].sampler;settings.reverse=true;settings.startSeconds=.05;settings.endSeconds=.61;
        AudioEngine reference;reference.prepare(d,root,48000);const auto audio=render(reference,150000);
        for(unsigned at:{12000,24831,56789,81321,121001}){AudioEngine engine;engine.prepare(d,root,48000);engine.seek(at);compare(render(engine,512),audio,at,4e-6,"Tempo/reverse/fine history seek differs");}
    });
    test("Transport loop resumes the held glide at its original phase",[&]{
        auto d=document(first);d.loopRange=true;d.loopStart=Beat(1,7);d.loopEnd=Beat(8,7);const auto plan=compilePlayback(d,48000);AudioEngine loop;loop.prepare(d,root,48000);loop.setLoop(true);const auto audio=render(loop,unsigned(plan.loopEnd)+512);AudioEngine seek;seek.prepare(d,root,48000);seek.seek(plan.loopStart);compare(render(seek,512),audio,plan.loopEnd,4e-6,"Loop held history disagrees with cold seek");
    });
    test("Live reverse and trim edits retarget a sounding note on the same WAV",[&]{
        auto before=document(first),after=before;
        auto &s=after.channels[0].sampler;
        s.reverse=true;s.startSeconds=.13;s.endSeconds=.47;
        auto engine=std::make_unique<AudioEngine>(),fresh=std::make_unique<AudioEngine>();
        engine->prepare(before,root,48000);
        constexpr unsigned at=57881,fade=256;
        check(std::ranges::any_of(render(*engine,at),[](float value){return std::abs(value)>1e-4f;}),"Silent sampler before edit");
        const auto context=engine->playbackCompileContext();
        auto update=compilePlaybackChange(before,after,context);
        check(update && engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Live sampler edit not queued");
        render(*engine,fade);
        engine->mainThreadTick();
        check(!engine->takePlanRejection() && engine->sourceMatches(0,after.channels[0]) &&
              engine->position()==at+fade,"Sampler edit did not land at the playing position");
        fresh->prepare(after,root,48000);
        fresh->seek(at);
        compare(render(*engine,1024),render(*fresh,fade+1024),fade,4e-6,"Live trimmed reverse playback lost note phase");
    });
    test("Source replacement resumes a curved note at its history position after the fade",[&]{
        auto before=document(first),after=before;after.channels[0].asset=pathToUtf8(second);AudioEngine engine;engine.prepare(before,root,48000);const unsigned at=57881;render(engine,at);auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && !update->sources.empty(),"Curved source update not prepared");check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Curved source update not queued");const auto actual=render(engine,768);AudioEngine reference;reference.prepare(after,root,48000);reference.seek(at);const auto expected=render(reference,768);std::vector<float> stable(actual.begin()+512,actual.end());compare(stable,expected,256,4e-6,"Source swap lost past pitch history");
    });
    test("Streamed source readiness and reads use integrated position, not current Hz times age",[&]{
        SamplerSettings settings;settings.loop=true;settings.reverse=true;settings.fineCents=23;settings.attack=.1;settings.decay=.2;settings.sustain=.7;SamplerInstrument memory(first,48000,settings,false,SampleLoadMode::Memory),stream(first,48000,settings,false,SampleLoadMode::Streaming);
        const NotePlaybackHistory history{2.5,440*2+880*.5};stream.prefetchNoteWithHistory(220,history,true);check(stream.noteReadinessWithHistory(220,history)==NoteReadiness::Ready,"History source range did not warm");check(memory.seekNoteWithHistory(1,220,.8,history) && stream.seekNoteWithHistory(1,220,.8,history),"History streaming note rejected");std::vector<float> a(512),b(512);memory.render(a.data(),256);stream.render(b.data(),256);compare(b,a,0,1e-7,"Streaming history reads another source page");check(!stream.takeProcessingError(),"History streaming underrun");
    });
    test("Held live key keeps multiple bend segments when its sampler is replaced",[&]{
        auto before=document(first),after=before;before.patterns[0].notes.clear();after.patterns[0].notes.clear();after.channels[0].asset=pathToUtf8(second);
        AudioEngine engine,reference;engine.prepare(before,root,48000);reference.prepare(after,root,48000);
        constexpr auto id=(std::uint64_t(1)<<63)+17;
        for(auto *current:{&engine,&reference}){
            check(current->previewNote(id,0,220,.8,true),"Live history note not queued");render(*current,17011);
            check(current->previewPitch(id,0,660),"Live history first bend not queued");render(*current,24003);
            check(current->previewPitch(id,0,330),"Live history second bend not queued");render(*current,16867);
        }
        auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(before,after,context);
        check(update && !update->sources.empty(),"Live history source not prepared");check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Live history source not queued");
        const auto actual=render(engine,768),expected=render(reference,768);std::vector<float> stable(actual.begin()+512,actual.end());compare(stable,expected,256,4e-6,"Live bend history lost during sampler replacement");
        check(engine.previewNote(id,0,330,.8,false),"Live history note-off not queued");render(engine,256);
    });
    test("History compilation remains cancellable and bounds extremely long cropped glides",[&]{
        auto d=document(first);auto &n=d.patterns[0].notes[0];n.duration=Beat(100000);n.glideBeats=100000;n.pitchCurve.clear();d.clips[0].sourceOffset=Beat(99998);d.clips[0].length=Beat(2);
        bool limited=false;try{compilePlayback(d,48000);}catch(const std::exception &e){limited=std::string(e.what())=="Playback pitch history limit exceeded";}check(limited,"Unbounded cropped pitch history accepted");
        std::atomic<std::uint64_t> revision{1};std::jthread cancel([&]{std::this_thread::sleep_for(std::chrono::milliseconds(3));revision.store(2);});bool cancelled=false;try{compilePlayback(d,48000,{&revision,1});}catch(const PlaybackCompileCancelled &){cancelled=true;}cancel.join();check(cancelled,"Pitch history compiler ignored cancellation");
    });
    std::cout<<"Pitch history tests: "<<passed<<" passed, "<<failed<<" failed\n";return failed?1:0;
}
