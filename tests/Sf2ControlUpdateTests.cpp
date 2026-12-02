// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "engine/Sf2RestorePreparation.h"
#include "engine/Sf2PreparedRestore.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <iostream>
#include <thread>
#include <atomic>
#include <cmath>
using namespace cw;
namespace {
void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
std::vector<float> render(AudioEngine &e,unsigned frames,probe::Allocations *a=nullptr){std::vector<float> pcm(frames*2);unsigned at=0,i=0;constexpr unsigned blocks[]{1,73,256,97};while(at<frames){const auto n=std::min(blocks[i++%4],frames-at);if(a)probe::enter(a);e.process(pcm.data()+2*at,n);if(a)probe::leave();at+=n;}check(!e.takePluginProcessingError(),"SF2 history processing failed");return pcm;}
void equal(const std::vector<float> &a,const std::vector<float> &b){double peak=0;std::size_t where=0,lastBad=0;for(std::size_t i=0;i<a.size();++i){const double d=std::abs(double(a[i])-b[i]);if(d>1e-6)lastBad=i/2;if(d>peak){peak=d;where=i/2;}}if(peak>1e-6){std::cerr<<"SF2 history peak="<<peak<<" actual="<<a[where*2]<<" expected="<<b[where*2]<<" lastBad="<<lastBad<<" frame="<<where<<'\n';throw std::runtime_error("SF2 history differs from independent live-control audio");}}
void cc(Document &d,Beat at,unsigned n,unsigned v){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,0,n,v,false});std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});}
void queue(AudioEngine &e,const Document &a,const Document &b){const auto c=e.playbackCompileContext();auto u=compilePlaybackChange(a,b,c);check(bool(u),"SF2 history not compiled");check(e.queueCompiledPlayback(u,c.generation)==PlaybackQueueResult::Queued,"SF2 history not queued");}
void ack(AudioEngine &e){e.mainThreadTick();check(!e.takePlanRejection() && !e.playbackUpdatePending(),"SF2 history rejected after preflight");}
Document song(const std::filesystem::path &file){Document d;d.bpm=120;d.masterGain=1;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(file);auto other=d.channels[0];other.id=newId();d.channels.push_back(other);d.patterns[0].notes={{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id},{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id},{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,777},.2,d.channels[1].id}};d.patterns[0].notes[1].midiChannel=1;d.clips[0].length=Beat(12);cc(d,Beat(0),7,100);return d;}
}
static int spatialEngineSuite(const std::filesystem::path &file){
    unsigned cases=0;
    for(unsigned rate:{44100u,48000u}){
        auto document=song(file);for(auto &note:document.patterns[0].notes)note.duration=Beat(32);document.clips[0].length=Beat(40);document.channels[0].mixer=1;
        for(unsigned bus:{0u,1u}){auto &m=document.mixer[bus];m.reverbEnabled=m.limiterEnabled=true;m.reverbMix=.4;m.reverbDetune=0;m.limiterLookaheadMs=5;}
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(document,file.parent_path(),rate,true);reference->prepare(document,file.parent_path(),rate,true);equal(render(*engine,1024),render(*reference,1024));
        auto *source=engine->instrument(0);const auto generation=engine->playbackGeneration(),initial=engine->position();const auto latency=engine->latencyFrames();auto desired=document;
        std::atomic<bool> start{false},done{false};std::thread producer([&]{while(!start.load())std::this_thread::yield();for(unsigned i=0;i<5000;++i){for(unsigned bus:{0u,1u}){auto &m=desired.mixer[bus];m.reverbEnabled=(i%8)!=0;m.limiterEnabled=(i%7)!=0;m.reverbMix=i&1?.2:.7;m.reverbRoomMs=i&1?60:120;m.reverbRt60=i&1?.5:4;m.reverbPreDelayMs=(i%3)*5;m.limiterDriveDb=i&1?0:6;m.limiterCeilingDb=i&1?-1:-6;m.limiterReleaseMs=i&1?50:200;}engine->updateMix(desired);}done.store(true);});
        bool valid=true;double energy=0,difference=0;std::uint64_t frames=0;unsigned blocks=0;probe::Allocations trace;start.store(true);
        do{constexpr unsigned sizes[]{1,73,256,97};const auto n=sizes[blocks%4];std::array<float,512> actual{},baseline{};probe::enter(&trace);engine->process(actual.data(),n);probe::leave();reference->process(baseline.data(),n);for(unsigned i=0;i<n*2;++i){valid&=std::isfinite(actual[i]) && std::abs(actual[i])<=1.001f;energy+=double(actual[i])*actual[i];difference=std::max(difference,std::abs(double(actual[i])-baseline[i]));}valid&=engine->latencyFrames()==latency;frames+=n;++blocks;}while(!done.load() || blocks<512);
        producer.join();check(valid && energy>1e-12 && difference>1e-6,"Concurrent engine mix did not produce valid, observable audio under stable PDC");check(!trace.allocations.load() && !trace.deallocations.load(),"Full engine callback allocated/deleted C++ objects during spatial updates");
        check(!engine->takePluginProcessingError() && !engine->takePlanRejection() && engine->position()==initial+frames && engine->instrument(0)==source && engine->playbackGeneration()==generation,"Concurrent engine mix reset transport/source or rejected playback");check(desired.patterns==document.patterns && desired.clips==document.clips && desired.channels==document.channels,"Spatial producer modified note/source data");++cases;
    }
    std::cout<<"PASS concurrent engine spatial mix: "<<cases<<" sample rates; 5000 updates each, Master+Insert reverb/bypass/pre-delay/limiter, >=512 variable callbacks, finite observable audio, stable transport/source/PDC, unchanged notes and full tested callback C++ new/delete=0\n";return 0;
}
static int limiterResetSuite(const std::filesystem::path &file){
    unsigned cases=0;
    for(unsigned rate:{44100u,48000u})for(bool prepared:{false,true})for(unsigned enabled=0;enabled<4;++enabled){
        auto document=song(file);document.channels[0].mixer=1;
        for(auto &note:document.patterns[0].notes)note.duration=Beat(32);document.clips[0].length=Beat(40);
        document.mixer[0].limiterEnabled=document.mixer[1].limiterEnabled=prepared;
        document.mixer[0].limiterLookaheadMs=5;document.mixer[1].limiterLookaheadMs=7;
        auto actual=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();actual->prepare(document,file.parent_path(),rate,true);reference->prepare(document,file.parent_path(),rate,true);equal(render(*actual,1024),render(*reference,1024));
        auto requested=document,retained=document;
        for(unsigned bus:{0u,1u}){requested.mixer[bus].limiterEnabled=bool(enabled&(1u<<bus));requested.mixer[bus].limiterLookaheadMs=bus?13:20;retained.mixer[bus].limiterEnabled=prepared && requested.mixer[bus].limiterEnabled;}
        const auto latency=actual->latencyFrames();actual->updateMix(requested);reference->updateMix(retained);
        for(auto at:std::array<std::uint64_t,3>{0,rate/4,1}){
            actual->seek(at);reference->seek(at);check(actual->latencyFrames()==latency,"Seek changed prepared graph PDC");
            for(unsigned bus:{0u,1u})check(actual->hasPreparedLimiter(bus)==prepared,"Seek changed limiter resource identity/capability");
            probe::Allocations trace;equal(render(*actual,4096,&trace),render(*reference,4096));check(!trace.allocations.load() && !trace.deallocations.load(),"Limiter reset callback allocated/deleted C++ objects");++cases;
        }
        // Only a full graph preparation is allowed to adopt requested delay
        // and cold enable flags. Compare an independently prepared reference.
        actual->prepare(requested,file.parent_path(),rate,true);reference->prepare(requested,file.parent_path(),rate,true);
        const auto expected=(requested.mixer[0].limiterEnabled?unsigned(std::ceil(.02*rate)):0u)+(requested.mixer[1].limiterEnabled?unsigned(std::ceil(.013*rate)):0u);
        check(actual->latencyFrames()==expected,"Full graph prepare did not adopt requested limiter latency");equal(render(*actual,4096),render(*reference,4096));
    }
    std::cout<<"PASS limiter reset: "<<cases<<" seeks across two rates, prepared/cold resources and four Master/Insert bypass combinations; retained-configuration PCM, C++ callback new/delete=0, explicit prepare adopts requested PDC\n";return 0;
}
static int activeClipReleaseSuite(const std::filesystem::path &file){
    for(unsigned rate:{44100u,48000u})for(unsigned operation=0;operation<11;++operation){
        auto before=song(file);
        before.patterns[0].notes[0].duration=Beat(1,4);
        cc(before,Beat{},64,127);cc(before,Beat(1,8),66,127);cc(before,Beat(1,4),11,90);
        auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
        held.notes={held.notes.back()};held.notes[0].id=newId();held.notes[0].channelId=before.channels[0].id;
        before.patterns[0].notes.pop_back();before.patterns.push_back(held);
        auto heldClip=before.clips[0];heldClip.id=newId();heldClip.patternId=held.id;
        before.clips.push_back(heldClip);
        if(operation==10){
            before.patterns[0].midiControls.resize(1);
            for(auto &note:before.patterns[0].notes){note.start=Beat(1,4);note.duration=Beat(23,32);}
        }
        auto after=before;
        if(operation==10){after.clips[0].repeat=true;after.clips[0].loopLength=Beat(1);}
        if(operation==0)after.clips.erase(after.clips.begin());
        if(operation==1)after.clips[0].muted=true;
        if(operation==2)after.clips[0].start=Beat(1,2);
        if(operation==3)before.clips[0].start=Beat(1,2);
        if(operation==4){
            before.clips[0].start=Beat(1,8);before.clips[0].sourceOffset=Beat(1,8);before.clips[0].length=Beat(95,8);
        }
        if(operation==5)after.clips[0].start=Beat(2);
        if(operation==6){before.clips[0].repeat=true;before.clips[0].loopLength=Beat(1);}
        if(operation==7){after.clips[0].repeat=true;after.clips[0].loopLength=Beat(1);}
        if(operation==8 || operation==9){
            before.clips[0].repeat=after.clips[0].repeat=true;
            before.clips[0].loopLength=operation==8?Beat(3,4):Beat(1);
            after.clips[0].loopLength=operation==8?Beat(1):Beat(3,4);
        }
        auto shortened=before;shortened.clips[0].length=Beat(3,2);
        if(operation==5){
            auto later=after.clips[0];later.id=newId();shortened.clips.push_back(later);
        }
        auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        const auto at=rate*3/4;
        if(operation<2 || operation==5){
            live->prepare(before,file.parent_path(),rate,true);reference->prepare(shortened,file.parent_path(),rate,true);
            auto *receiver=live->instrument(0);const auto generation=live->playbackGeneration();
            equal(render(*live,at),render(*reference,at));
            queue(*live,before,after);
            probe::Allocations allocations;
            equal(render(*live,rate,&allocations),render(*reference,rate));
            check(!allocations.allocations && !allocations.deallocations,"SF2 active clip release allocated");
            ack(*live);
            check(live->instrument(0)==receiver && live->playbackGeneration()==generation && live->position()==reference->position(),"SF2 clip removal reset its source or cursor");
        }

        live->prepare(after,file.parent_path(),rate,true);reference->prepare(before,file.parent_path(),rate,true);
        auto absent=std::make_unique<AudioEngine>();absent->prepare(after,file.parent_path(),rate,true);
        equal(render(*live,at),render(*absent,at));render(*reference,at);
        const auto restoreGeneration=live->playbackGeneration();
        auto *receiver=live->instrument(0);auto *other=live->instrument(1);
        const auto context=live->playbackCompileContext();auto update=compilePlaybackChange(after,before,context);
        if(operation>=6)check(update && live->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Unsafe,
            "Past-seam repeat entered the callback without prepared SF2 history");
        check(update && prepareAutomaticSf2Restore(*update,after,before,context) && update->sf2Restore && update->adoptionTime,
            "SF2 active clip did not prepare a timed receiver");
        const auto receipt=update->sf2Restore;const auto target=update->adoptionTime->frame;
        check(live->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"SF2 active clip restore not queued");
        const auto lead=unsigned(target-live->position());
        equal(render(*live,lead),render(*absent,lead));render(*reference,lead);
        probe::Allocations restoreAllocations;
        const auto actual=render(*live,rate,&restoreAllocations),old=render(*absent,rate),full=render(*reference,rate);
        auto expected=full;double contrast=0;
        for(std::size_t i=0;i<expected.size();++i){
            const auto mix=std::min(1.,double(i/2+1)/64);
            expected[i]=float(old[i]*(1-mix)+full[i]*mix);
            contrast=std::max(contrast,std::abs(double(full[i])-old[i]));
        }
        try{equal(actual,expected);}catch(...){std::cerr<<"Active clip operation="<<operation<<" rate="<<rate<<std::endl;throw;}
        check(contrast>1e-3 && receipt->state()==Sf2PreparedRestore::State::Complete,"SF2 active clip restore was silent or failed");
        check(!restoreAllocations.allocations && !restoreAllocations.deallocations,"SF2 active clip restore allocated");
        ack(*live);
        check(live->instrument(0)==receiver && live->instrument(1)==other && live->playbackGeneration()==restoreGeneration,
            "SF2 active clip restore restarted a source");
    }
    for(unsigned rate:{44100u,48000u})for(unsigned edit=0;edit<3;++edit){
        auto before=song(file);
        before.clips[0].repeat=edit!=0;before.clips[0].loopLength=Beat(1);
        auto after=before;
        after.clips[0].repeat=edit!=2;
        if(edit==1)after.clips[0].loopLength=Beat(3,4);
        auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        live->prepare(before,file.parent_path(),rate,true);
        reference->prepare(after,file.parent_path(),rate,true);
        equal(render(*live,rate/4),render(*reference,rate/4));
        const auto *receiver=live->instrument(0);
        const auto generation=live->playbackGeneration();
        queue(*live,before,after);
        probe::Allocations trace;
        equal(render(*live,rate,&trace),render(*reference,rate));ack(*live);
        check(live->instrument(0)==receiver && live->playbackGeneration()==generation &&
            !trace.allocations && !trace.deallocations,"Future repeat replaced the live receiver or allocated");
        auto reverse=compilePlaybackChange(after,before,live->playbackCompileContext());
        check(reverse && reverse->safeUntil==UINT64_MAX,"Past-seam repeat edit did not select timed replay");

        live->prepare(before,file.parent_path(),rate,true);
        reference->prepare(before,file.parent_path(),rate,true);
        equal(render(*live,rate/4),render(*reference,rate/4));
        const auto context=live->playbackCompileContext();
        auto late=compilePlaybackChange(before,after,context);
        const auto seam=edit==1?(rate*3+4)/8:rate/2;
        check(late && late->safeUntil==seam,"Repeat update did not use the earliest affected seam");
        equal(render(*live,seam-rate/4),render(*reference,seam-rate/4));
        check(live->queueCompiledPlayback(late,context.generation)==PlaybackQueueResult::Unsafe &&
            !live->playbackUpdatePending(),"Repeat edit was accepted at the exclusive deadline");
        equal(render(*live,rate/2),render(*reference,rate/2));
    }
    std::cout<<"PASS twenty-eight SF2 active clip cases and six repeat enable, resize, disable and exclusive-deadline cases\n";
    return 0;
}
static int loopClipStructureSuite(const std::filesystem::path &file){
    for(unsigned rate:{44100u,48000u})for(unsigned edit=0;edit<6;++edit){
        auto before=song(file);
        before.loopRange=true;before.loopStart=Beat(1,2);before.loopEnd=Beat(2);
        before.patterns[0].notes[0].duration=Beat(1,4);
        cc(before,Beat{},64,127);cc(before,Beat(1,8),66,127);cc(before,Beat(5,4),7,50);
        auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
        held.notes={held.notes.back()};held.notes[0].id=newId();held.notes[0].channelId=before.channels[0].id;
        before.patterns[0].notes.pop_back();before.patterns.push_back(held);
        auto heldClip=before.clips[0];heldClip.id=newId();heldClip.patternId=held.id;
        before.clips.push_back(heldClip);
        if(edit>=4){before.clips[0].repeat=true;before.clips[0].loopLength=Beat(1);}
        auto after=before;
        if(edit==0)after.clips[0].start=Beat(3,4);
        if(edit==1)after.clips[0].muted=true;
        if(edit==2)after.clips.erase(after.clips.begin());
        if(edit==3){after.clips[0].repeat=true;after.clips[0].loopLength=Beat(1);}
        if(edit==4)after.clips[0].loopLength=Beat(3,4);
        if(edit==5)after.clips[0].repeat=false;
        auto live=std::make_unique<AudioEngine>(),prior=std::make_unique<AudioEngine>(),target=std::make_unique<AudioEngine>();
        for(auto *engine:{live.get(),prior.get(),target.get()})engine->setLoop(true);
        live->prepare(before,file.parent_path(),rate,true);prior->prepare(before,file.parent_path(),rate,true);
        target->prepare(after,file.parent_path(),rate,true);
        auto *source=live->instrument(0);auto *other=live->instrument(1);const auto generation=live->playbackGeneration();
        auto stage=[&](const Document &from,const Document &to){
            const auto context=live->playbackCompileContext();auto plan=compilePlaybackChange(from,to,context,true);
            check(bool(plan),"SF2 structural loop plan did not compile");
            if(&to==&after){
                const auto expected=target->playbackCompileContext().midi;
                check(expected && expected->events==plan->plan.midiEvents && expected->initial.size()==plan->plan.midiInitial.size(),
                    "Prepared SF2 boundary MIDI events differ from rebuild");
                for(std::size_t i=0;i<expected->initial.size();++i)
                    check(expected->initial[i].state==plan->plan.midiInitial[i].state,"Prepared SF2 boundary initial control bytes differ from rebuild");
                check(expected->loop.size()==plan->plan.loopMidi.size(),"SF2 boundary loop control count differs");
                for(std::size_t i=0;i<expected->loop.size();++i){
                    const auto &x=expected->loop[i],&y=plan->plan.loopMidi[i];
                    check(x.address==y.address && x.sostenuto==y.sostenuto && x.pressureReset==y.pressureReset &&
                          x.brightnessReset==y.brightnessReset && x.state==y.state,"SF2 boundary loop controller differs from rebuild");
                }
            }
            auto receipt=std::make_shared<LoopPlaybackPublication>();plan->loopPublication=receipt;
            check(live->queueCompiledPlayback(plan,context.generation)==PlaybackQueueResult::Queued,
                "Ordinary SF2 structural loop plan did not queue");
            return receipt;
        };
        const auto half=rate/2,period=rate*3/4;
        equal(render(*live,half),render(*prior,half));render(*target,half);render(*target,rate-half);render(*target,period);
        auto rejected=stage(before,after);check(rejected->cancel(),"Could not cancel pending loop candidate");
        equal(render(*live,1),render(*prior,1));ack(*live);
        auto loopDisabled=stage(before,after);
        live->setLoop(false);prior->setLoop(false);
        equal(render(*live,1),render(*prior,1));ack(*live);
        check(loopDisabled->phase()==LoopPlaybackPublication::Phase::Rejected,"Disabled loop kept a pending boundary plan");
        live->setLoop(true);prior->setLoop(true);
        equal(render(*live,rate-half-2),render(*prior,rate-half-2));
        equal(render(*live,period),render(*prior,period));ack(*live);
        check(rejected->phase()==LoopPlaybackPublication::Phase::Cancelled,"Cancelled SF2 structural edit changed playback");
        auto forward=stage(before,after);
        probe::Allocations trace;
        const auto edited=render(*live,period,&trace),expected=render(*target,period),old=render(*prior,period);
        equal(edited,expected);ack(*live);
        check(forward->phase()==LoopPlaybackPublication::Phase::Adopted,"SF2 boundary edit did not acknowledge adoption");
        double contrast=0;for(std::size_t i=0;i<old.size();++i)contrast=std::max(contrast,std::abs(double(old[i])-expected[i]));
        check(contrast>1e-3,"SF2 structural boundary fixture had no audible change");
        auto undo=stage(after,before);
        equal(render(*live,period,&trace),render(*prior,period));ack(*live);
        check(undo->phase()==LoopPlaybackPublication::Phase::Adopted && live->instrument(0)==source &&
            live->instrument(1)==other && live->playbackGeneration()==generation,"SF2 boundary undo did not retain its receivers");
        check(!trace.allocations && !trace.deallocations,"SF2 structural loop adoption allocated C++ objects");
    }
    std::cout<<"PASS twelve SF2 loop edits including repeat enable, resize and disable, immediate cancellation, loop-off retirement and undo\n";
    return 0;
}
static void recordingLoopStructureSuite(const std::filesystem::path &file){
    for(unsigned rate:{44100u,48000u}){
        auto before=song(file);
        before.loopRange=true;before.loopStart=Beat(1,2);before.loopEnd=Beat(2);
        before.channels[0].pan=-1;before.channels[1].pan=1;
        before.patterns[0].notes[0].duration=Beat(1,4);
        cc(before,Beat{},64,127);
        cc(before,Beat(5,4),7,50);
        auto unrelated=before.patterns[0];unrelated.id=newId();unrelated.midiControls.clear();
        unrelated.notes={before.patterns[0].notes.back()};
        before.patterns[0].notes.pop_back();before.patterns.push_back(unrelated);
        auto unrelatedClip=before.clips[0];unrelatedClip.id=newId();unrelatedClip.patternId=unrelated.id;
        before.clips.push_back(unrelatedClip);
        auto after=before;
        after.clips[0].repeat=true;after.clips[0].loopLength=Beat(1);
        auto live=std::make_unique<AudioEngine>(),prior=std::make_unique<AudioEngine>();
        for(auto *engine:{live.get(),prior.get()}){
            engine->setLoop(true);
            engine->prepare(before,file.parent_path(),rate,true);
            engine->setMidiLoopRecording(true);
        }
        const auto *source=live->instrument(0);
        const auto generation=live->playbackGeneration();
        auto stage=[&]{
            const auto context=live->playbackCompileContext();
            auto update=compilePlaybackChange(before,after,context,true);
            check(bool(update),"Recording loop repeat update did not compile");
            auto receipt=std::make_shared<LoopPlaybackPublication>();
            update->loopPublication=receipt;
            check(live->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,
                "Recording loop repeat update did not queue");
            return receipt;
        };
        equal(render(*live,rate),render(*prior,rate));
        const auto period=rate*3/4;
        auto denied=stage();
        live->deferMidiLoopPublication();
        equal(render(*live,period),render(*prior,period));ack(*live);
        check(denied->phase()==LoopPlaybackPublication::Phase::Rejected,"Recording wrap adopted without permission");
        live->setMidiLoopRecording(true);
        auto allowed=stage();
        probe::Allocations trace;
        const auto edited=render(*live,period,&trace),old=render(*prior,period);
        ack(*live);
        check(allowed->phase()==LoopPlaybackPublication::Phase::Adopted && live->instrument(0)==source &&
              live->playbackGeneration()==generation,"Permitted recording wrap did not adopt in place");
        double rightDelta=0,leftDelta=0;
        for(std::size_t i=0;i<edited.size();i+=2){
            leftDelta=std::max(leftDelta,std::abs(double(edited[i])-old[i]));
            rightDelta=std::max(rightDelta,std::abs(double(edited[i+1])-old[i+1]));
        }
        check(leftDelta>1e-3 && rightDelta<=1e-6,"Recording repeat failed to change only the edited SF2 track");
        check(!trace.allocations && !trace.deallocations,"Recording boundary allocated C++ objects");
    }
    std::cout<<"PASS SF2 recording repeat boundary: two rates, denied then adopted, unaffected track PCM matches\n";
}
int main(int argc,char **argv){try{
    if(argc==4 && std::string_view(argv[3])=="--recording-loop-structure"){recordingLoopStructureSuite(std::filesystem::absolute(argv[1]));return 0;}
    if(argc==4 && std::string_view(argv[3])=="--loop-clip-structure")return loopClipStructureSuite(std::filesystem::absolute(argv[1]));
    if(argc==4 && std::string_view(argv[3])=="--active-clip-release")return activeClipReleaseSuite(std::filesystem::absolute(argv[1]));
    if(argc==4 && std::string_view(argv[3])=="--limiter-reset")return limiterResetSuite(std::filesystem::absolute(argv[1]));
    if(argc==4 && std::string_view(argv[3])=="--spatial-engine")return spatialEngineSuite(std::filesystem::absolute(argv[1]));
    check(argc==3,"Expected SF2 fixture and output root");const auto fixture=std::filesystem::absolute(argv[1]),out=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(out);unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(unsigned variant=0;variant<12;++variant){std::cout<<"SF2 rate="<<rate<<" variant="<<variant<<std::endl;auto before=song(fixture);if(variant==3)before.patterns[0].midiControls.clear();if(variant==4)before.patterns[0].midiControls[0].value=50;if(variant==6){before.patterns[0].notes[0].duration=Beat(1,4);cc(before,Beat(0),64,127);}if(variant==8)cc(before,Beat(0),11,30);
        auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,rate,true);ref->prepare(before,out,rate,true);equal(render(*e,rate*3/4),render(*ref,rate*3/4));auto current=before;const MidiControlAddress address{variant==3?UINT64_MAX:midiClipContext(before.clips[0].id,0),0};
        if(variant>=10){current.patterns[0].notes.erase(current.patterns[0].notes.begin());std::uint64_t id=0;for(const auto &event:compilePlayback(before,rate).events)if(event.on && !event.pitch && !event.expression && event.hz==431)id=event.id;check(id!=0,"Missing deleted SF2 voice");queue(*e,before,current);ref->instrument(0)->noteOff(id);equal(render(*e,64),render(*ref,64));ack(*e);}
        auto after=current;
        std::vector<std::pair<unsigned,unsigned>> commands;auto command=[&](unsigned n,unsigned value){commands.emplace_back(n,value);check(ref->instrument(0)->controlChange(address,n,value),"SF2 reference command failed");};
        if(variant==0 || variant==10){after.patterns[0].midiControls[0].value=50;command(7,50);}if(variant==1){cc(after,Beat(1,2),10,0);command(10,0);}if(variant==2){cc(after,Beat(1,2),11,40);command(11,40);}if(variant==3){cc(after,Beat(0),7,50);command(7,50);}if(variant==4){after.patterns[0].midiControls.clear();command(7,100);}if(variant==5){for(const auto &[n,v]:std::array<std::pair<unsigned,unsigned>,4>{{{101,0},{100,1},{6,65},{38,3}}}){cc(after,Beat(1,2),n,v);command(n,v);}}if(variant==6){after.patterns[0].midiControls[1].value=0;command(64,0);}if(variant==7 || variant==11){cc(after,Beat(1,2),120,0);command(120,0);}if(variant==8){cc(after,Beat(1,2),121,0);command(121,0);}if(variant==9){cc(after,Beat(1,2),123,0);command(123,0);}
        auto *receiver=e->instrument(0);const auto generation=e->playbackGeneration();queue(*e,current,after);probe::Allocations a;const auto actual=render(*e,8192,&a);ack(*e);equal(actual,render(*ref,8192));check(!a.allocations && !a.deallocations,"SF2 history callback allocated host C++ objects");ack(*e);check(e->instrument(0)==receiver && e->playbackGeneration()==generation,"SF2 history restarted source or playback");
        if(variant<=5){
            queue(*e,after,current);check(ref->instrument(0)->controlChange(address,121,0) && ref->instrument(0)->controlChange(address,7,variant==4?50:100) && ref->instrument(0)->controlChange(address,10,64) && ref->instrument(0)->controlChange(address,11,127),"SF2 independent undo failed");equal(render(*e,8192),render(*ref,8192));ack(*e);
            queue(*e,current,after);for(const auto &[n,v]:commands)check(ref->instrument(0)->controlChange(address,n,v),"SF2 independent redo failed");equal(render(*e,8192),render(*ref,8192));ack(*e);
        }
        // Re-seeking uses the replacement receiver snapshots, not stale history.
        auto seekRef=std::make_unique<AudioEngine>();seekRef->prepare(after,out,rate,true);render(*seekRef,unsigned(e->position()));e->seek(rate/4);seekRef->seek(rate/4);equal(render(*e,4096),render(*seekRef,4096));++cases;
    }
    for(unsigned rate:{44100u,48000u,96000u})for(bool kill:{false,true}){
        auto before=song(fixture);before.channels.resize(1);before.patterns[0].notes.resize(1);auto other=before.patterns[0];other.id=newId();other.notes[0].id=newId();other.notes[0].pitch.value=439;other.midiControls[0].id=newId();before.patterns.push_back(other);auto clip=before.clips[0];clip.id=newId();clip.patternId=other.id;before.clips.push_back(clip);auto removed=before;for(auto &p:removed.patterns)p.notes.clear();auto changed=removed;if(kill)cc(changed,Beat(1,2),120,0);else changed.patterns[0].midiControls[0].value=50;
        auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,rate,true);ref->prepare(before,out,rate,true);equal(render(*e,rate*3/4),render(*ref,rate*3/4));queue(*e,before,removed);for(const auto &event:compilePlayback(before,rate).events)if(event.on && !event.pitch && !event.expression)ref->instrument(0)->noteOff(event.id);equal(render(*e,64),render(*ref,64));ack(*e);std::array<PlaybackVoiceRef,128> v{};check(e->instrument(0)->playbackVoices(v)==2,"SF2 cross-clip release fixture missing actual voices");
        check(ref->instrument(0)->controlChange({midiClipContext(before.clips[0].id,0),0},kill?120:7,kill?0:50),"SF2 cross-clip reference failed");queue(*e,removed,changed);equal(render(*e,4096),render(*ref,4096));ack(*e);++cases;
    }
    // A killed SF2 voice cannot be reconstructed with its original sample and
    // envelope state. Reject the entire undo before changing other controls.
    {auto before=song(fixture);cc(before,Beat(1,2),120,0);auto after=before;std::erase_if(after.patterns[0].midiControls,[](const auto &c){return c.controller==120;});auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(before,out,48000,true);equal(render(*e,36000),render(*ref,36000));const auto metadata=e->playbackCompileContext().midi;queue(*e,before,after);equal(render(*e,4096),render(*ref,4096));e->mainThreadTick();check(e->takePlanRejection() && e->playbackCompileContext().midi==metadata,"SF2 ended-voice reconstruction was not rejected atomically");++cases;}
    // Two new clip scopes need two slots after releasing one shared default
    // scope. Occupied live-input contexts must participate in the preflight.
    {auto before=song(fixture);before.channels.resize(1);before.patterns[0].notes.resize(1);before.patterns[0].midiControls.clear();auto duplicate=before.clips[0];duplicate.id=newId();before.clips.push_back(duplicate);auto after=before;cc(after,Beat(0),7,50);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(before,out,48000,true);equal(render(*e,36000),render(*ref,36000));for(unsigned i=0;i<127;++i){check(e->instrument(0)->beginMidiControls({1000+i,0}) && ref->instrument(0)->beginMidiControls({1000+i,0}),"SF2 occupied-context fixture failed");}const auto metadata=e->playbackCompileContext().midi;queue(*e,before,after);probe::Allocations a;equal(render(*e,4096,&a),render(*ref,4096));check(!a.allocations && !a.deallocations,"SF2 capacity rejection allocated");e->mainThreadTick();check(e->takePlanRejection() && e->playbackCompileContext().midi==metadata,"SF2 capacity overflow partially adopted history");++cases;}
    {auto before=song(fixture),after=before;cc(after,Beat(0),101,0);cc(after,Beat(0),100,3);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(before,out,48000,true);equal(render(*e,36000),render(*ref,36000));bool rejected=false;try{auto update=compilePlaybackChange(before,after,e->playbackCompileContext());rejected=!update;}catch(const std::exception &){rejected=true;}check(rejected,"Allocating RPN tuning-table selection accepted during SF2 preparation");equal(render(*e,4096),render(*ref,4096));++cases;}
    for(unsigned rate:{44100u,48000u,96000u})for(bool pressure:{false,true}){auto before=song(fixture);auto &curve=pressure?before.patterns[0].notes[0].pressureCurve:before.patterns[0].notes[0].brightnessCurve;curve={{Beat(0),.3},{Beat(2),.8}};auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,rate,true);ref->prepare(before,out,rate,true);equal(render(*e,rate*3/4),render(*ref,rate*3/4));check(ref->instrument(0)->controlChange({midiClipContext(before.clips[0].id,0),0},7,50),"Expression overlay reference failed");queue(*e,before,after);equal(render(*e,8192),render(*ref,8192));ack(*e);++cases;}
    for(unsigned reset:{74u,121u}){auto before=song(fixture);before.patterns[0].notes[0].brightnessCurve={{Beat(0),.3},{Beat(2),.8}};auto after=before;cc(after,Beat(1,2),reset,0);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);const auto update=compilePlaybackChange(before,after,e->playbackCompileContext());check(update && update->midiControlMask,"Merged SF2 expression/reset ordering not compiled");++cases;}
    {auto before=song(fixture);before.mixer[0].limiterEnabled=true;before.mixer[0].limiterLookaheadMs=5;auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(before,out,48000,true);check(e->latencyFrames()>0,"SF2 delayed-graph fixture has no PDC");equal(render(*e,36000),render(*ref,36000));check(ref->instrument(0)->controlChange({midiClipContext(before.clips[0].id,0),0},7,50),"SF2 PDC reference failed");queue(*e,before,after);equal(render(*e,8192),render(*ref,8192));ack(*e);++cases;}
    std::cout<<"PASS SF2 control history: "<<cases<<" independent audio/atomic cases, native CC/RPN, pedal release, mode messages, first/all CC migration, deleted tails, independent clips/channels/sources, expression overlays/PDC, undo/redo/seek, stable source and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
