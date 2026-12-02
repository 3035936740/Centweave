// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2RestoreTransaction.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
#include "Sf2ExpressionTestAccess.h"
#include <string_view>
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
constexpr MidiControlAddress target{31,0},ambient{51,1};
std::vector<float> render(Sf2Instrument &s,unsigned n){std::vector<float> out(n*2);s.render(out.data(),int(n));return out;}
void equal(const std::vector<float> &a,const std::vector<float> &b){
    check(a.size()==b.size(),"Transaction PCM length differs");double peak=0,energy=0;
    for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}
    check(energy>1e-12,"Transaction oracle silent");
    if(peak>1e-6){std::cerr<<"Transaction PCM peak="<<peak<<'\n';throw std::runtime_error("Cross-instrument PCM changed");}
}
template<class F> auto realtime(F &&f){probe::Allocations a;probe::enter(&a);auto value=f();probe::leave();check(!a.allocations && !a.deallocations,"Transaction allocated/deleted host C++ objects");return value;}
bool apply(std::span<const Sf2RestoreTarget> targets){return realtime([&]{return restoreSf2Transaction(targets);});}
std::unique_ptr<Sf2Instrument> make(const std::filesystem::path &path,unsigned rate){return std::make_unique<Sf2Instrument>(path,rate);}
void context(Sf2Instrument &s){check(s.beginMidiControls(target) && s.controlChange(target,10,39),"Transaction context failed");}
void noStage(Sf2Instrument &s){check(!s.restoreNotesStaged() && !s.takeProcessingError(),"Transaction retained staging or cleanup error");}
}

static int instanceScopeSuite(char **argv){
    unsigned cases=0,physicalOld=0,expressionChecks=0,rejections=0;std::uint64_t values=0;double maximum=0,changedPeak=0;
    auto audio=[](Sf2Instrument &instrument,unsigned frames){std::vector<float> out(frames*2);realtime([&]{instrument.render(out.data(),int(frames));return true;});return out;};
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned variant=0;variant<5;++variant){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto receiver=make(file,rate),oldReference=make(file,rate),newReference=make(file,rate),donor=make(file,rate);
        constexpr std::uint64_t id=100;const PlaybackVoiceIdentity current{91,4096,4096,0,true};
        auto previous=current;if(variant==0)previous.iteration=0;
        for(auto *source:{receiver.get(),oldReference.get(),newReference.get()}){
            context(*source);check(source->noteOnWithMidi(200,523,.2,ambient),"Scope ambient start failed");
            check(source->noteOnWithMidi(id,431,.6,target),"Scope old voice start failed");source->bindPlaybackVoice(id,previous);audio(*source,64);source->noteOff(id);
            if(variant==2 || variant==3){check(source->noteOnWithMidi(id,437,.45,target),"Scope second tail start failed");source->bindPlaybackVoice(id,current);source->noteOff(id);}
            if(variant!=3){check(source->noteOnWithMidi(id,source==newReference.get()?567:445,.5,target),"Scope current voice start failed");source->bindPlaybackVoice(id,current);}
        }
        context(*donor);audio(*donor,64);check(donor->noteOnWithMidi(id,567,.5,target),"Scope donor start failed");donor->bindPlaybackVoice(id,current);
        for(auto *source:{receiver.get(),oldReference.get(),newReference.get(),donor.get()})check(source->synchronizeNativeBoundary(),"Scope fixture owner queue did not drain at native boundary");
        std::array<PlaybackVoiceRef,128> registry{};const auto count=receiver->playbackVoices(registry);
        std::vector<std::pair<std::uint64_t,std::array<unsigned,2>>> oldExpressions;
        unsigned tails=0;
        for(std::size_t i=0;i<count;++i)if(registry[i].id==id && registry[i].releasing){
            ++tails;const auto state=Sf2ExpressionTestAccess::binding(*receiver,id,registry[i].instance);
            if(state.layers){check(state.released,"Scope test did not create a released physical voice");++physicalOld;oldExpressions.push_back({registry[i].instance,Sf2ExpressionTestAccess::read(*receiver,id,registry[i].instance)});}
        }
        check(tails==(variant==2 || variant==3?2u:1u) && !oldExpressions.empty(),"Scope test lacks actual coexisting released instances");
        const Sf2Instrument::RestoreRequest request{donor.get(),id,0,0,variant!=4};
        const bool accepted=realtime([&]{return receiver->restoreNotesAtBoundary({&request,1});});
        if(variant==3 || variant==4){
            check(!accepted,"Ambiguous tails or non-explicit existing-ID import accepted");noStage(*receiver);
            const auto actual=audio(*receiver,512),expected=audio(*oldReference,512);equal(actual,expected);values+=actual.size();++rejections;++cases;continue;
        }
        if(!accepted)std::cerr<<"Scope replacement rejected: font="<<font<<" rate="<<rate<<" variant="<<variant<<'\n';
        check(accepted,"Unique scoped active instance replacement rejected");donor.reset();
        const auto actual=audio(*receiver,64),old=audio(*oldReference,64),next=audio(*newReference,64);
        double error=0;
        for(std::size_t i=0;i<actual.size();++i){const auto blend=double(i/2+1)/64;const auto expected=old[i]*(1-blend)+next[i]*blend;error=std::max(error,std::abs(double(actual[i])-expected));changedPeak=std::max(changedPeak,std::abs(double(old[i])-next[i]));++values;}
        check(error<=1e-6,"Scoped replacement changed an old tail or its fade");
        check(receiver->setPressure(id,.25) && receiver->setBrightness(id,.3) && newReference->setPressure(id,.25) && newReference->setBrightness(id,.3),"Scoped expression update failed");
        for(const auto &[instance,before]:oldExpressions){const auto state=Sf2ExpressionTestAccess::binding(*receiver,id,instance);if(state.layers){check(Sf2ExpressionTestAccess::read(*receiver,id,instance)==before,"Current-ID expression leaked into an older released instance");++expressionChecks;}}
        const auto more=audio(*receiver,512),expected=audio(*newReference,512);equal(more,expected);values+=more.size();maximum=std::max(maximum,error);noStage(*receiver);++cases;
    }
    check(physicalOld>0 && expressionChecks>0 && changedPeak>1e-5 && rejections==12,"Scope test lacked audible/physical or rejection coverage");
    std::cout<<"PASS scoped SF2 replacement: "<<cases<<" cases; old physical observations="<<physicalOld<<"; frozen expression checks="<<expressionChecks<<"; atomic rejections="<<rejections<<"; samples="<<values<<"; max fade error="<<maximum<<"; max old/new delta="<<changedPeak<<"; previous/current iteration, active-over-tail priority, ambiguous tails, strict missing-ID import, donor lifetime and host C++ new/delete=0\n";return 0;
}

static int historicalTailSuite(char **argv){
    unsigned cases=0,rejections=0;
    double maxError=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(bool reverse:{false,true}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));
        auto receiver=make(file,rate),before=make(file,rate),after=make(file,rate);
        std::array<std::unique_ptr<Sf2Instrument>,3> donors;
        for(auto &donor:donors)donor=make(file,rate);
        constexpr std::uint64_t id=100;
        const auto pitch=[](unsigned pass,bool edited){return double(430+40*pass+(edited?15:0));};
        for(unsigned pass=0;pass<3;++pass){
            const PlaybackVoiceIdentity identity{91,pass*4096,0,0,true};
            for(auto *source:{receiver.get(),before.get(),after.get(),donors[pass].get()}){
                context(*source);
                check(source->noteOnWithMidi(id,pitch(pass,source!=before.get() && source!=receiver.get()),.45,target),"Historical voice start failed");
                source->bindPlaybackVoice(id,identity);
            }
            for(auto *source:{receiver.get(),before.get(),after.get()})render(*source,128);
            for(auto &donor:donors)render(*donor,128);
            if(pass<2)for(auto *source:{receiver.get(),before.get(),after.get(),donors[pass].get()})
                source->endMidiControls(target);
        }
        for(auto *source:{receiver.get(),before.get(),after.get(),donors[0].get(),donors[1].get(),donors[2].get()})
            check(source->synchronizeNativeBoundary(),"Historical voice fixture did not reach a native boundary");
        std::array<PlaybackVoiceRef,128> voices{};
        const auto count=receiver->playbackVoices(voices);
        check(count==3,"Historical voice fixture needs two physical tails and a current voice");
        std::array<std::uint64_t,3> instances{};
        for(std::size_t i=0;i<count;++i)instances[voices[i].playback.iteration/4096]=voices[i].instance;
        std::array<Sf2Instrument::RestoreRequest,3> batch{{
            {donors[0].get(),id,0,0,true,instances[0]},
            {donors[1].get(),id,0,0,true,instances[1]},
            {donors[2].get(),id,0,0,true}
        }};
        auto invalid=batch;
        invalid[1].targetTailInstance=instances[0];
        check(!realtime([&]{return receiver->restoreNotesAtBoundary(invalid);}),"Duplicate exact history target was accepted");
        invalid=batch;
        invalid[0].targetTailInstance=instances[2];
        check(!realtime([&]{return receiver->restoreNotesAtBoundary(invalid);}),"Historical request accepted a held target");
        invalid=batch;
        invalid[0].targetTailInstance=UINT64_MAX;
        check(!realtime([&]{return receiver->restoreNotesAtBoundary(invalid);}),"Missing historical instance was accepted");
        rejections+=3;
        noStage(*receiver);
        if(reverse)std::reverse(batch.begin(),batch.end());
        check(realtime([&]{return receiver->restoreNotesAtBoundary(batch);}),"Multi-pass SF2 transfer was rejected");
        for(auto &donor:donors)donor.reset();
        const auto actual=render(*receiver,64),old=render(*before,64),wanted=render(*after,64);
        double delta=0;
        for(std::size_t i=0;i<actual.size();++i){
            const double blend=double(i/2+1)/64;
            maxError=std::max(maxError,std::abs(actual[i]-(old[i]+(wanted[i]-old[i])*blend)));
            delta=std::max(delta,std::abs(double(old[i])-wanted[i]));
        }
        check(maxError<=1e-6 && delta>1e-5,"Historical SF2 transfer failed its audible crossfade reference");
        equal(render(*receiver,512),render(*after,512));
        noStage(*receiver);
        ++cases;
    }
    std::cout<<"PASS exact SF2 historical tails: "<<cases<<" cases, two older tails and current voice per transfer, "
             <<rejections<<" atomic rejections, maximum sample error="<<maxError<<'\n';
    return 0;
}

int main(int argc,char **argv){try{
    if(argc==4 && std::string_view(argv[3])=="--historical-tails")return historicalTailSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--instance-scope")return instanceScopeSuite(argv);
    check(argc==4,"Expected calibrated, piano and partial-layer SF2");
    std::array<std::filesystem::path,3> files{pathFromUtf8(argv[1]),pathFromUtf8(argv[2]),pathFromUtf8(argv[3])};unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(unsigned gate=0;gate<4;++gate)for(bool reverse:{false,true})for(unsigned count:{2u,3u}){
        std::array<std::unique_ptr<Sf2Instrument>,3> receivers,donors,references;
        std::array<std::array<Sf2Instrument::RestoreRequest,1>,3> notes{};std::array<Sf2RestoreTarget,3> targets{};
        for(unsigned lane=0;lane<count;++lane){
            receivers[lane]=make(files[lane],rate);donors[lane]=make(files[lane],rate);references[lane]=make(files[lane],rate);
            for(auto *s:{receivers[lane].get(),donors[lane].get(),references[lane].get()}){
                context(*s);if(s!=donors[lane].get())check(s->noteOnWithMidi(200,523,.2,ambient),"Transaction ambient failed");
                if(s!=receivers[lane].get())check(s->noteOnWithMidi(100,431+lane*.75,.6,target),"Transaction target failed");
                render(*s,4096);if(s!=receivers[lane].get())s->setPitch(100,600+lane*.75);
                if(gate==1)check(s->controlChange(target,64,127),"Transaction sustain failed");
                if(gate==3)check(s->controlChange(target,66,127),"Transaction sostenuto failed");
                if(gate)s->noteOff(100);render(*s,64);
            }
            notes[lane][0]={donors[lane].get(),100,0,0};targets[lane]={receivers[lane].get(),notes[lane]};
        }
        if(reverse)std::reverse(targets.begin(),targets.begin()+count);
        check(apply(std::span<const Sf2RestoreTarget>(targets.data(),count)),"Valid transaction rejected");
        for(unsigned lane=0;lane<count;++lane){
            donors[lane].reset();noStage(*receivers[lane]);Sf2NoteRecipe recipe;check(receivers[lane]->captureNoteRecipe(100,0,recipe),"Transaction registry missing");
            equal(render(*receivers[lane],512),render(*references[lane],512));
            if(gate==1 || gate==3)check(receivers[lane]->controlChange(target,gate==1?64:66,0) && references[lane]->controlChange(target,gate==1?64:66,0),"Transaction pedal release failed");
            equal(render(*receivers[lane],512),render(*references[lane],512));
        }
        ++cases;
    }
    // Fail each position, including after another receiver has fully staged.
    // The failing receiver itself first imports one 3-layer note and then runs
    // out of capacity for the second original onset.
    for(unsigned failAt=0;failAt<3;++failAt)for(unsigned rate:{44100u,48000u,96000u}){
        std::array<std::unique_ptr<Sf2Instrument>,3> receivers,donors,references;
        std::array<std::array<Sf2Instrument::RestoreRequest,2>,3> notes{};std::array<Sf2RestoreTarget,3> targets{};
        std::array<unsigned,3> counts{};
        for(unsigned lane=0;lane<3;++lane){
            receivers[lane]=make(files[2],rate);references[lane]=make(files[2],rate);donors[lane]=make(files[2],rate);
            for(auto *s:{receivers[lane].get(),references[lane].get(),donors[lane].get()}){
                context(*s);if(lane==failAt && s!=donors[lane].get())check(fluid_synth_set_polyphony(Sf2ExpressionTestAccess::native(*s),6)==FLUID_OK,"Transaction capacity setup failed");
                if(s!=donors[lane].get())check(s->noteOnWithMidi(200,523,.2,ambient),"Rollback ambient failed");
                else check(s->noteOnWithMidi(100,431,.6,target) && s->noteOnWithMidi(101,433,.55,target),"Rollback donors failed");render(*s,4096);
            }
            counts[lane]=receivers[lane]->nativeVoices();notes[lane]={Sf2Instrument::RestoreRequest{donors[lane].get(),100,0,0},Sf2Instrument::RestoreRequest{donors[lane].get(),101,0,0}};targets[lane]={receivers[lane].get(),notes[lane]};
        }
        check(!apply(targets),"Partial-capacity transaction accepted");
        for(unsigned lane=0;lane<3;++lane){
            noStage(*receivers[lane]);Sf2NoteRecipe recipe;check(!receivers[lane]->captureNoteRecipe(100,0,recipe) && !receivers[lane]->captureNoteRecipe(101,0,recipe),"Earlier receiver partially committed");
            check(receivers[lane]->nativeVoices()==counts[lane] && receivers[lane]->stolen()==0,"Transaction retained/stole DSP voices");
            equal(render(*receivers[lane],512),render(*references[lane],512));
            check(receivers[lane]->noteOnWithMidi(300,600,.4,target) && references[lane]->noteOnWithMidi(300,600,.4,target),"Transaction rollback slot reuse failed");
            equal(render(*receivers[lane],512),render(*references[lane],512));
        }
        ++cases;
    }
    // A stage is private until commit, can be rolled back after donor teardown,
    // and cannot be overwritten by another transaction while still owned.
    for(bool commit:{false,true}){
        auto receiver=make(files[0],48000),reference=make(files[0],48000),donor=make(files[0],48000);
        for(auto *s:{receiver.get(),reference.get(),donor.get()}){context(*s);if(s!=donor.get())check(s->noteOnWithMidi(200,523,.2,ambient),"Stage ambient failed");if(s==donor.get() || (commit && s==reference.get()))check(s->noteOnWithMidi(100,431,.6,target),"Stage source failed");render(*s,4096);}
        const Sf2Instrument::RestoreRequest note{donor.get(),100,0,0};
        check(realtime([&]{return receiver->stageRestoreNotesAtBoundary({&note,1});}),"Direct stage failed");
        Sf2NoteRecipe recipe;check(receiver->restoreNotesStaged() && !receiver->captureNoteRecipe(100,0,recipe),"Staging published registry early");
        const Sf2RestoreTarget occupied{receiver.get(),{&note,1}};check(!apply({&occupied,1}) && receiver->restoreNotesStaged(),"Busy transaction overwrote existing staging");
        donor.reset();realtime([&]{if(commit)receiver->commitRestoreNotesAtBoundary();else receiver->rollbackRestoreNotesAtBoundary();return true;});
        noStage(*receiver);equal(render(*receiver,512),render(*reference,512));++cases;
    }
    for(unsigned variant=0;variant<5;++variant){
        auto a=make(files[0],48000),b=make(files[0],variant==3?44100:48000),donor=make(files[0],48000);
        context(*a);context(*b);check(donor->noteOnWithMidi(100,431,.6,target),"Guard donor failed");render(*donor,4096);
        const Sf2Instrument::RestoreRequest note{variant==2?a.get():donor.get(),100,0,0};
        std::array<Sf2RestoreTarget,2> targets{{{a.get(),{&note,1}},{b.get(),{&note,1}}}};
        if(variant==0)targets[1].receiver=nullptr;if(variant==1)targets[1].receiver=a.get();
        if(variant==4){std::array<Sf2RestoreTarget,33> oversized{};check(!apply(oversized),"Oversized transaction accepted");}
        else check(!apply(targets),"Invalid transaction graph accepted");
        noStage(*a);noStage(*b);check(a->logicalVoices()==0 && b->logicalVoices()==0,"Invalid graph mutated registry");++cases;
    }
    {
        auto donor=make(files[0],48000),reference=make(files[0],48000);check(donor->noteOnWithMidi(100,431,.6,target) && reference->noteOnWithMidi(100,431,.6,target),"32-target donor failed");render(*donor,4096);render(*reference,4096);
        std::array<std::unique_ptr<Sf2Instrument>,32> receivers;std::array<Sf2RestoreTarget,32> targets{};const Sf2Instrument::RestoreRequest note{donor.get(),100,0,0};
        for(unsigned i=0;i<32;++i){receivers[i]=make(files[0],48000);check(receivers[i]->beginMidiControls(target),"32-target context failed");targets[i]={receivers[i].get(),{&note,1}};}
        check(apply(targets),"32-receiver transaction failed");donor.reset();const auto expected=render(*reference,512);
        for(auto &receiver:receivers){noStage(*receiver);equal(render(*receiver,512),expected);}check(apply({}),"Empty transaction failed");++cases;
    }
    std::cout<<"PASS SF2 restore transaction: "<<cases<<" independent multi-instrument PCM/atomic cases; mixed assets, three rates/gates, reversed order, first/middle/last staged capacity failures, no partial registry, future slot reuse, donor destruction, private staging, graph guards, 32 receivers and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
