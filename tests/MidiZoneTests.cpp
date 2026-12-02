// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiInput.h"
#include "core/MidiTakeRecorder.h"
#include "core/MidiLoopRecording.h"
#include "project/ProjectIO.h"
#include <iostream>
#include <stdexcept>
#include <fstream>
#include <nlohmann/json.hpp>
#include <miniz.h>
using namespace cw;
void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
void near(double a,double b){check(std::abs(a-b)<1e-9,"MPE value mismatch");}
struct Harness {
    MidiPerformance input;
    std::vector<MidiAction> notes;
    std::vector<MidiExpression> expressions;
    std::vector<MidiAction> physical;
    MidiTakeRecorder take{"piano",0};
    double beat=0;
    void send(unsigned channel,unsigned type,unsigned key,unsigned value=0){
        const auto message=decodeMidi((type|channel)|(key<<8)|(value<<16));check(bool(message),"Decode failed");
        input.dispatch(*message,[&](auto event){notes.push_back(event);take.capture(event,beat,event.on?std::optional<double>(431):std::nullopt);},
          [&](auto event){expressions.push_back(event);if(event.pitch)take.capturePitch(event.id,event.pitchCents,beat);else take.captureExpression(event,beat);},
          [&](auto event){physical.push_back(event);});
    }
    void rpn(unsigned channel,unsigned parameter,unsigned value){send(channel,176,101,0);send(channel,176,100,parameter);send(channel,176,6,value);}
    double pitch(std::uint64_t id)const {for(auto i=expressions.rbegin();i!=expressions.rend();++i)if(i->id==id && i->pitch)return i->pitchCents;return 0;}
    double control(std::uint64_t id,bool brightness)const {for(auto i=expressions.rbegin();i!=expressions.rend();++i)if(i->id==id && !i->pitch && i->brightness==brightness)return i->value;return brightness?64./127:0;}
};
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");
    {
        Harness h;h.rpn(0,6,2);h.rpn(15,6,2);
        check(h.input.lowerZoneMembers()==2 && h.input.upperZoneMembers()==2,"Dual zone configuration failed");
        h.send(1,144,69,100);h.send(2,144,69,100);h.send(14,144,69,100);h.send(8,144,69,100);
        const auto a=h.notes[0].id,b=h.notes[1].id,upper=h.notes[2].id,plain=h.notes[3].id;
        h.beat=.25;h.send(1,224,0,96);h.send(2,224,0,32);h.send(0,224,0,96);
        near(h.pitch(a),2500);near(h.pitch(b),-2300);near(h.pitch(upper),0);near(h.pitch(plain),0);
        h.rpn(1,0,12);near(h.pitch(a),700);near(h.pitch(b),-500);
        h.send(15,224,0,32);near(h.pitch(upper),-100);near(h.pitch(a),700);
        h.send(1,208,50);h.send(0,208,90);near(h.control(a,false),90./127);near(h.control(b,false),90./127);near(h.control(upper,false),0);
        h.send(1,176,74,80);h.send(0,176,74,70);near(h.control(a,true),86./127);near(h.control(b,true),70./127);
        // Member controls are frozen at Note Off even while the zone pedal holds.
        h.send(0,176,64,127);h.beat=.5;h.send(1,128,69);const auto oldCount=h.expressions.size();
        h.send(1,224,0,0);h.send(1,208,0);h.send(1,176,74,0);check(h.expressions.size()==oldCount,"Released member note received new expression");
        h.send(1,144,69,100);check(h.input.voices()==5,"Reused member/key cut sustained note");
        const auto newer=h.notes.back().id;check(newer!=a,"MPE note identity reused");near(h.pitch(newer),-1100);
        h.send(0,224,0,64);near(h.pitch(a),600);near(h.pitch(newer),-1200);
        h.send(0,176,64,0);check(h.input.voices()==4 && !h.notes.back().on && h.notes.back().id==a,"Master pedal released wrong note");
        h.beat=1;h.send(0,176,123,0);check(h.input.voices()==2,"Lower all-notes-off crossed zones");
        h.send(15,176,120,0);check(h.input.voices()==1,"Upper all-sounds-off crossed zones");
        h.send(8,176,120,0);check(h.input.voices()==0,"Conventional channel not independent");
        const auto recorded=h.take.finish(1);check(recorded.size()==5,"MPE recording lost overlapping notes");
        auto doc=demoDocument();doc.patterns[0].notes=recorded;doc.clips[0].length=Beat(2);validate(doc);
        auto path=std::filesystem::path(argv[1])/"mpe-zones.cwv";std::filesystem::create_directories(path.parent_path());saveProject(doc,path);check(loadProject(path)==doc,"MPE curves lost on save/reopen");
        History history;auto before=demoDocument(),after=doc;history.commit(before,after);check(history.undo(after) && after==before,"MPE take undo failed");check(history.redo(after) && after==doc,"MPE take redo failed");
    }
    {
        Harness h;h.send(5,144,60,100);h.send(1,144,60,100);h.rpn(0,6,2);
        check(h.input.voices()==1 && h.notes.back().key==60 && !h.notes.back().on,"Entering zone left hanging notes or killed unrelated channel");
        h.rpn(15,6,7);h.rpn(0,6,10);check(h.input.upperZoneMembers()==4,"Overlapping zones were not reduced");
        h.rpn(0,6,15);check(h.input.upperZoneMembers()==0 && h.input.lowerZoneMembers()==15,"Full zone did not deactivate other manager");
        h.rpn(3,6,7);h.rpn(0,6,16);check(h.input.lowerZoneMembers()==15,"Invalid MCM changed zones");
        h.rpn(15,6,15);check(h.input.lowerZoneMembers()==0 && h.input.upperZoneMembers()==15,"Upper full zone failed");
        h.input.panic([](MidiAction){});check(h.input.upperZoneMembers()==15,"Panic erased negotiated input configuration");
        h.input.resetInput([](MidiAction){});check(h.input.upperZoneMembers()==0 && h.input.lowerZoneMembers()==0,"New device retained old zones");
    }
    {
        Harness h;h.rpn(1,0,12);h.send(1,144,69,100);h.send(1,224,0,0);near(h.pitch(h.notes[0].id),-1200);
        h.send(1,176,99,1);h.send(1,176,6,48);near(h.pitch(h.notes[0].id),-1200);
        h.send(1,176,98,0);h.send(1,176,38,90);near(h.pitch(h.notes[0].id),-1200);
        h.rpn(0,6,2);h.rpn(1,0,96);h.rpn(0,0,96);h.send(1,224,0,0);h.send(0,224,0,0);h.send(1,144,69,100);
        near(h.pitch(h.notes.back().id),-19200);auto extended=demoDocument();extended.patterns[0].notes=h.take.snapshot(1);validate(extended);
        const auto path=std::filesystem::path(argv[1])/"extended-mpe.cwv";saveProject(extended,path);check(loadProject(path)==extended,"Combined large MPE curve lost on save");
        auto legacy=nlohmann::json::parse(documentJson(extended));legacy["formatVersion"]=26;
        const auto invalid=std::filesystem::path(argv[1])/"invalid-old-version.cwv";const auto json=legacy.dump();
        mz_zip_archive archive{};check(mz_zip_writer_init_file(&archive,invalid.string().c_str(),0),"Legacy ZIP init");
        const bool written=mz_zip_writer_add_mem(&archive,"document.json",json.data(),json.size(),0) && mz_zip_writer_finalize_archive(&archive);mz_zip_writer_end(&archive);check(written,"Legacy ZIP write");
        bool rejected=false;try{loadProject(invalid);}catch(const std::exception &e){rejected=std::string(e.what())=="Extended note pitch curves require project format 27";}check(rejected,"Extended curve mislabeled as legacy format accepted or rejected for wrong reason");
        h.send(1,176,64,127);h.send(1,128,69);check(h.input.voices()==0,"Member pedal incorrectly sustained zone notes");
    }
    {
        Harness h;h.rpn(0,6,1);h.send(0,144,69,100);const auto id=h.notes[0].id;
        h.send(0,176,64,127);h.send(0,128,69);h.send(0,224,0,96);near(h.pitch(id),100);
        h.send(0,208,80);near(h.control(id,false),80./127);h.send(0,176,74,90);near(h.control(id,true),90./127);
        h.send(0,176,121,0);check(h.input.voices()==0,"Zone reset left sustained manager note");
    }
    for(unsigned firstOff:{64u,66u}){
        Harness h;h.send(5,144,60,100);h.send(6,144,62,100);const auto id=h.notes[0].id;
        h.beat=.125;h.send(5,176,66,127);h.send(5,176,64,127);h.beat=.25;h.send(5,128,60);
        h.beat=.5;h.send(5,176,firstOff,0);check(h.input.voices()==2,"One pedal cut another pedal's hold");
        h.beat=1.5;h.send(5,176,firstOff==64?66:64,0);check(h.input.voices()==1 && h.notes.back().id==id && !h.notes.back().on,"Final pedal release crossed channels or stuck");
        auto recorded=h.take.finish(2);auto note=std::find_if(recorded.begin(),recorded.end(),[](const Note &n){return n.midiChannel==5;});check(note!=recorded.end(),"Pedal take lost source channel");near(note->duration.value(),1.5);
    }
    {
        Harness h;h.send(5,144,60,100);h.send(5,176,64,127);h.beat=.25;h.send(5,128,60);
        h.send(5,176,66,127);h.send(5,176,64,0);check(h.input.voices()==0,"Sostenuto captured a physically released sustain-held key");
        h.send(5,176,66,0);h.send(5,144,60,100);const auto first=h.notes.back().id;h.send(5,176,66,127);
        h.send(5,128,60);h.send(5,144,62,100);h.send(5,176,66,127);h.send(5,128,62);
        check(h.input.voices()==1,"Repeated sostenuto On captured a later key or lost held note");h.send(5,176,66,0);check(h.input.voices()==0 && h.notes.back().id==first,"Repeated pedal sequence released wrong note");
    }
    {
        Harness h;h.rpn(0,6,2);h.rpn(15,6,2);h.send(1,144,69,100);const auto old=h.notes.back().id;h.send(14,144,69,100);
        h.send(1,224,0,96);h.send(1,208,80);h.send(1,176,74,90);h.send(0,176,66,127);h.beat=.25;h.send(1,128,69);
        const auto count=h.expressions.size();h.send(1,224,0,0);h.send(1,208,0);h.send(1,176,74,0);check(h.expressions.size()==count,"Sostenuto-held MPE note received reused member expression");
        h.send(1,144,69,100);const auto newer=h.notes.back().id;check(newer!=old && h.input.voices()==3,"Sostenuto MPE same-key reuse cut old voice");
        h.send(0,176,66,127);h.send(0,176,64,127);h.beat=.5;h.send(1,128,69);h.send(0,176,64,0);
        check(h.input.voices()==2 && h.notes.back().id==newer && !h.notes.back().on,"Sustain release confused captured old and later same-key MPE voice");
        h.send(0,224,0,96);near(h.pitch(old),2500);h.send(0,208,100);near(h.control(old,false),100./127);
        h.send(0,176,66,0);check(h.input.voices()==1 && h.notes.back().id==old,"Manager sostenuto release crossed MPE zones");
        h.send(14,176,66,127);h.send(14,128,69);check(h.input.voices()==0,"Member sostenuto incorrectly controlled zone pedal");
    }
    {
        Harness h;h.rpn(0,6,2);h.send(1,144,60,100);h.send(0,176,66,127);h.send(0,176,64,127);h.send(1,128,60);h.send(0,176,121,0);check(h.input.voices()==0,"CC121 retained mixed-pedal note");
        h.send(1,144,62,100);h.send(1,128,62);check(h.input.voices()==0,"CC121 retained a pedal for later notes");
        h.send(1,144,60,100);h.send(0,176,66,127);h.send(1,128,60);h.input.panic([](MidiAction){});h.send(1,144,62,100);h.send(1,128,62);check(h.input.voices()==0 && h.input.lowerZoneMembers()==2,"Panic retained hold or erased zone");
        h.send(1,144,60,100);h.send(0,176,66,127);h.send(0,176,64,127);h.send(1,128,60);h.rpn(0,6,0);check(h.input.voices()==0,"Zone removal retained pedal-held voice");h.send(1,144,62,100);h.send(1,128,62);check(h.input.voices()==0,"Zone removal left stale pedal state");
    }
    for(bool upper:{false,true}){
        MidiPerformance input;
        const unsigned manager=upper?15:0, member=upper?14:1, outside=7;
        std::vector<std::pair<unsigned,double>> masterChanges;
        auto send=[&](unsigned channel,unsigned status,unsigned key,unsigned value){
            input.dispatch({channel|status,key,value},[](MidiAction){},{},{},
                           [&](unsigned source,double cents){masterChanges.emplace_back(source,cents);});
        };
        send(manager,176,101,0);
        send(manager,176,100,6);
        send(manager,176,6,1);
        send(manager,224,0,96);
        check(input.masterPitchCents(member)==100 && input.masterPitchCents(outside)==0,
              "Configured master bend crossed the zone");
        masterChanges.clear();
        send(manager,176,6,0);
        std::sort(masterChanges.begin(),masterChanges.end());
        auto expected=std::vector<std::pair<unsigned,double>>{{manager,0},{member,0}};
        std::sort(expected.begin(),expected.end());
        check(masterChanges==expected,"Disabling an MPE zone did not clear exactly its projected master lanes");
        check(input.masterPitchCents(member)==0 && input.masterPitchCents(outside)==0,
              "Disabled MPE zone retained its master pitch");
    }
    for(bool upper:{false,true}){
        Harness h;
        const unsigned manager=upper?15:0, kept=upper?14:1, removed=upper?13:2;
        h.rpn(manager,6,2);
        h.rpn(manager,0,12);
        h.rpn(kept,0,24);
        h.send(manager,224,0,96);
        h.send(kept,224,0,96);
        h.send(kept,144,69,100);
        const auto held=h.notes.back().id;
        h.send(removed,144,70,100);
        const auto leaving=h.notes.back().id;
        h.beat=1;
        h.expressions.clear();
        h.rpn(manager,6,1);
        check(h.input.voices()==1 && h.notes.back().id==leaving && !h.notes.back().on,
              "Zone resize released the wrong note");
        near(h.input.masterPitchCents(kept),100);
        near(h.input.masterPitchCents(removed),0);
        near(h.pitch(held),2500);
        check(h.expressions.size()==1 && h.expressions.front().id==held,
              "Zone resize duplicated pitch updates or targeted an unrelated voice");
        h.rpn(manager,6,2);
        near(h.pitch(held),2500);
        h.send(removed,224,0,96);
        h.send(removed,144,71,100);
        near(h.notes.back().pitchCents,2500);
    }
    for(bool upper:{false,true}){
        Harness h;
        const unsigned manager=upper?15:0, first=upper?14:1, second=upper?13:2, outside=7;
        h.rpn(manager,6,2);
        h.send(first,224,0,96);h.send(second,224,0,96);
        h.send(first,144,69,100);const auto old=h.notes.back().id;
        h.send(manager,176,64,127);h.send(first,128,69);
        h.send(first,144,69,100);const auto reused=h.notes.back().id;
        h.send(second,144,70,100);const auto peer=h.notes.back().id;
        h.send(outside,144,71,100);const auto foreign=h.notes.back().id;
        h.expressions.clear();
        h.rpn(first,0,12);
        check(h.expressions.size()==2,"Member sensitivity must update exactly the two held zone voices");
        near(h.pitch(reused),600);near(h.pitch(peer),600);
        for(const auto &e:h.expressions)check(e.id!=old && e.id!=foreign,"Sensitivity touched frozen or foreign voice");
        h.expressions.clear();
        h.send(first,176,38,50);
        check(h.expressions.size()==2,"Fine sensitivity did not update both members");
        near(h.pitch(reused),625);near(h.pitch(peer),625);
        h.send(manager,224,0,96);
        near(h.pitch(old),2500);near(h.pitch(reused),725);near(h.pitch(peer),725);
    }
    for(bool upper:{false,true}){
        Harness h;
        const unsigned manager=upper?15:0, member=upper?14:1, otherManager=upper?0:15;
        const unsigned outside=7;
        h.rpn(manager,6,2);
        h.rpn(otherManager,6,2);
        h.send(member,144,69,100);
        const auto tail=h.notes.back().id;
        h.send(manager,176,64,127);
        h.send(member,128,69);
        h.send(member,144,69,100);
        h.send(manager,144,69,100);
        const auto managed=h.notes.back().id;
        h.send(manager,144,71,100);
        h.send(otherManager,144,69,100);
        h.send(outside,144,69,100);
        const auto conventional=h.notes.back().id;
        h.beat=.5;
        h.expressions.clear();
        h.send(member,160,69,80);
        check(h.expressions.empty(),"Member Polyphonic Key Pressure was not ignored");
        h.send(manager,160,69,100);
        check(h.expressions.size()==1 && h.expressions.front().id==managed,
              "Manager Polyphonic Key Pressure leaked to an unrelated note");
        near(h.control(managed,false),100./127);
        near(h.control(tail,false),0);
        h.send(outside,160,69,90);
        check(h.expressions.size()==2 && h.expressions.back().id==conventional,
              "Ordinary Polyphonic Key Pressure no longer stays on its source channel");
        h.send(manager,208,40);
        near(h.control(tail,false),40./127);
        check(h.expressions.size()==6,"Channel Pressure lost its zone-wide scope");
        const auto &recorded=h.take.finish(1);
        check(recorded.size()==6,"Key pressure routing lost a recorded note");
        for(const auto &note:recorded)if(note.midiChannel==member)
            for(const auto &point:note.pressureCurve)
                check(point.value<=40./127,"Manager key pressure was stored on a member");
    }
    unsigned modeCases=0;
    for(unsigned routing:{0u,1u,2u})for(unsigned mode:{124u,125u,126u,127u})for(unsigned pedal:{0u,64u,66u}){
        Harness h;const unsigned manager=routing==2?15:routing==1?0:2,member=routing==2?14:2,outside=7;
        const unsigned basic=routing==2?13:routing==1?1:manager;
        if(routing)h.rpn(manager,6,2);
        h.send(member,144,69,100);const auto first=h.notes.back().id;
        h.send(outside,144,72,100);const auto foreign=h.notes.back().id;
        if(pedal)h.send(manager,176,pedal,127);
        h.beat=.5;
        if(mode!=126){h.send(basic,176,mode,1);check(h.input.voices()==2 && h.notes.size()==2 && h.physical.empty(),"Malformed mode command released an input key");}
        const auto value=mode==126?3u:0u;
        if(routing){
            for(unsigned invalid:{manager,member}){
                check(h.input.translatesController({176|invalid,mode,value}),"Wrong-channel MPE mode command reached the SDK");
                h.send(invalid,176,mode,value);
            }
            check(h.input.voices()==2 && h.physical.empty(),"Wrong-channel MPE mode command released a note");
            if(mode<126){
                check(h.input.translatesController({176|basic,mode,value}),"Basic-channel Omni command reached the SDK");
                h.send(basic,176,mode,value);
                check(h.input.voices()==2 && h.notes.size()==2 && h.physical.empty(),"Omni command altered an MPE zone");
                ++modeCases;
                continue;
            }
        }
        check(!h.input.translatesController({176|basic,mode,value}),"Valid channel mode command was consumed");
        h.send(basic,176,mode,value);
        check(h.input.voices()==(pedal?2u:1u),"Implicit All Notes Off left keys held or crossed source scope");
        if(pedal)check(h.notes.size()==2 && h.physical.size()==1 && h.physical[0].id==first,"Mode did not preserve the pedal tail and physical release");
        else check(h.notes.size()==3 && h.notes.back().id==first && !h.notes.back().on && h.physical.empty(),"Mode released the wrong logical note");
        const auto events=h.notes.size(),releases=h.physical.size();
        h.send(basic,176,mode,value);h.beat=.75;h.send(member,128,69);
        check(h.notes.size()==events && h.physical.size()==releases,"Repeated mode or physical key-up duplicated release");
        h.send(member,144,69,100);const auto newer=h.notes.back().id;check(newer!=first,"Post-mode retrigger reused the old ID");
        h.beat=1;if(pedal)h.send(manager,176,pedal,0);
        check(h.input.voices()==2,"Pedal-up killed a retrigger or failed to end the old mode tail");
        if(pedal)check(!h.notes.back().on && h.notes.back().id==first,"Mode tail released the wrong input ID");
        h.beat=1.5;h.send(member,128,69);h.send(outside,128,72);check(!h.input.voices(),"Mode lifecycle left a stuck key");
        const auto &notes=h.take.finish(1.5);
        check(notes.size()==3,"Mode recording lost independent notes");
        unsigned firstNotes=0,foreignNotes=0;
        for(const auto &note:notes){
            if(note.midiChannel==member && note.start==Beat{}){++firstNotes;check(note.duration==(pedal?Beat(1):Beat(1,2)),"Mode recording used physical key-up instead of logical release time");}
            if(note.midiChannel==outside){++foreignNotes;check(note.duration==Beat(3,2),"Mode changed the unrelated input's duration");}
        }
        check(firstNotes==1 && foreignNotes==1,"Mode recording source identity changed");
        ++modeCases;
    }
    check(modeCases==36,"Incomplete channel-mode input lifecycle matrix");
    std::cout<<"PASS 36 channel-mode cases: ordinary, lower/upper Basic channel, ignored Omni, damper/sostenuto, release and recording\n";
    std::cout<<"PASS MPE lower/upper configuration, manager/member expression, sustain/sostenuto and same-key reuse, recording and RPN/NRPN isolation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
