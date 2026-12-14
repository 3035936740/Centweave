// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/Export.h"
#include "project/MidiWireExport.h"
#include "engine/CompiledPluginSysEx.h"
#include "plugins/PluginPitchAdjustment.h"
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <chrono>
#include <nlohmann/json.hpp>
using namespace cw;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
struct Event {unsigned tick=0,port=0,status=0;std::vector<unsigned char> data;};
std::vector<Event> read(const std::filesystem::path &path){
    std::ifstream input(path,std::ios::binary);std::vector<unsigned char> b{std::istreambuf_iterator<char>(input),{}};std::size_t at=0;
    auto number=[&](unsigned n){check(at+n<=b.size(),"Truncated SMF");unsigned v=0;while(n--)v=(v<<8)|b[at++];return v;};
    auto var=[&]{unsigned v=0;for(unsigned i=0;i<4;++i){const auto byte=number(1);v=(v<<7)|(byte&127);if(!(byte&128))return v;}throw std::runtime_error("Invalid VLQ");};
    check(number(4)==0x4d546864 && number(4)==6 && number(2)==1,"Invalid SMF header");const auto tracks=number(2);check(number(2)==960,"Unexpected PPQ");std::vector<Event> out;
    for(unsigned t=0;t<tracks;++t){check(number(4)==0x4d54726b,"Missing track");const auto length=number(4);const auto end=at+length;check(end<=b.size(),"Track overrun");unsigned tick=0,port=0;
        while(at<end){tick+=var();const auto status=number(1);unsigned count=0;
            if(status==255){const auto type=number(1);count=var();check(at+count<=end,"Meta overrun");if(type==0x21){check(count==1,"Invalid port meta");port=b[at];}at+=count;continue;}
            if(status==0xf0){count=var();check(count && at+count<=end && b[at+count-1]==0xf7,"Malformed complete SysEx");}
            else {check(status>=0x80 && status<0xf0,"Unexpected MIDI status");count=((status&0xf0)==0xc0 || (status&0xf0)==0xd0)?1:2;check(at+count<=end,"Channel overrun");}
            Event event{tick,port,status,{}};event.data.assign(b.begin()+at,b.begin()+at+count);at+=count;out.push_back(std::move(event));
        }check(at==end,"Incorrect track length");
    }check(at==b.size(),"Trailing SMF bytes");return out;
}
Document fixture(){auto d=demoDocument();auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiSysEx.clear();p.midiCaptureId="capture";
    d.clips[0].start=Beat();d.clips[0].sourceOffset=Beat();d.clips[0].length=Beat(4);d.clips[0].repeat=false;d.clips[0].channelId.clear();
    for(unsigned lane:{2u,11u}){Note n;n.id="n"+std::to_string(lane);n.channelId=d.channels[0].id;n.start=Beat(1);n.duration=Beat(1);n.pitch.value=lane==2?431:567;n.midiChannel=lane;n.midiCaptureId=p.midiCaptureId;n.midiOrder=lane==2?3:5;n.midiOrderAt=n.start;p.notes.push_back(n);}
    MidiControlEvent c;c.id="cc";c.at=Beat(1);c.channelId=d.channels[0].id;c.midiChannel=2;c.controller=7;c.value=91;c.order=1;c.orderAt=c.at;p.midiControls.push_back(c);
    c.id="program";c.midiChannel=11;c.controller=5;c.value=0;c.kind=MidiControlKind::ProgramChange;c.order=6;p.midiControls.push_back(c);
    p.midiSysEx.push_back({"a",Beat(1),d.channels[0].id,{0xf0,0x7d,1,0xf7},2,Beat(1)});
    p.midiSysEx.push_back({"b",Beat(1),d.channels[0].id,{0xf0,0x7d,2,0xf7},4,Beat(1)});validate(d);return d;
}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected output directory");const auto root=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(root);
    const auto run=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    auto path=[&](const char *name){return root/(run+name);};auto d=fixture();const auto original=d;
    const auto file=path("-ordered.mid");MidiExportReport report;exportMidi(d,file,&report);check(d==original,"MIDI export edited source document");
    check(report.completed && report.notes==2 && report.ports==1 && report.maximumPitchErrorCents<.02,"Source MIDI report inaccurate");
    auto events=read(file);std::vector<std::string> tokens;std::array<int,16> bend{};bend.fill(8192);std::array<int,16> ranges{};ranges.fill(2);std::array<int,16> msb{},lsb{};msb.fill(127);lsb.fill(127);unsigned notes=0,sysex=0;
    for(const auto &e:events){const unsigned channel=e.status&15,kind=e.status&0xf0;
        if(e.status==0xf0){check(e.tick==960 && e.port==0 && e.data.size()==3 && e.data[0]==0x7d && e.data.back()==0xf7,"SysEx payload, routing or tick changed");tokens.push_back(e.data[1]==1?"a":"b");++sysex;}
        else if(kind==0xb0){if(e.data[0]==101)msb[channel]=e.data[1];if(e.data[0]==100)lsb[channel]=e.data[1];if(e.data[0]==6 && msb[channel]==0 && lsb[channel]==0)ranges[channel]=e.data[1];if(e.tick==960 && channel==2 && e.data[0]==7 && e.data[1]==91)tokens.push_back("cc");}
        else if(kind==0xe0)bend[channel]=e.data[0]+128*e.data[1];
        else if(kind==0xc0 && e.tick==960 && channel==11 && e.data[0]==5)tokens.push_back("program");
        else if(kind==0x90){check(e.tick==960 && e.port==0 && (channel==2 || channel==11),"Original note channel/timing changed");const auto actual=440*std::exp2((e.data[0]+double(bend[channel]-8192)*ranges[channel]/8192-69)/12);
            check(std::abs(1200*std::log2(actual/(channel==2?431:567)))<.02,"Decoded MIDI note frequency changed");tokens.push_back(channel==2?"note2":"note11");++notes;}
    }
    check(sysex==2 && notes==2 && tokens==std::vector<std::string>{"cc","a","note2","b","note11","program"},"Captured mixed same-tick order changed");
    // A host-only calibration or per-note transport must not alter any
    // byte of a MIDI 1.0 file, including the programming of the receiver.
    for(bool wire:{false,true}){
        auto score=fixture();
        auto &source=score.channels.front();
        source.kind="clap";
        source.asset="export-without-loading.clap";
        auto &pattern=score.patterns.front();
        if(!wire)pattern.midiSysEx.clear();
        pattern.notes.front().pitch.value=standardHz(69.5);
        pattern.notes.back().pitch.value=440.*5/4;
        const auto encode=[&](const std::string &state,const char *name){
            source.pluginState=state;
            const auto output=root/(run+(wire?"-wire-":"-private-")+name+".mid");
            MidiExportReport result;
            exportMidi(score,output,&result);
            check(result.completed && result.sourceChannelsPreserved==wire,"Unexpected export path");
            std::ifstream input(output,std::ios::binary);
            std::vector<char> bytes{std::istreambuf_iterator<char>(input),{}};
            check(bytes.size()>14 && !read(output).empty(),"Missing MIDI 1.0 data");
            return bytes;
        };
        const auto plain=pluginStateWithPitchAdjustment("",{});
        const auto expected=encode(plain,"baseline");
        check(encode(pluginStateWithPitchAdjustment(plain,{.5,2}),"gain")==expected,"Plugin wheel trim leaked into SMF");
        check(encode(pluginStateWithMpeOutput(plain,{false,15,48,true}),"mpe")==expected,"MPE zone leaked into SMF");
        check(encode(pluginStateWithPitchAdjustment(plain,{1,1,false,true}),"midi2")==expected,"MIDI 2.0 leaked into SMF");
    }
    {
        auto score=fixture();
        auto &p=score.patterns.front();
        for(const auto mode:{MidiFileFormat::Mts,MidiFileFormat::MtsBulk,MidiFileFormat::Pitch79}){
            const auto unsupported=path("-opaque.mid");
            bool rejected=false;
            try{exportMidiForReceiver(score,unsupported,{0,mode});}catch(const std::runtime_error &){rejected=true;}
            check(rejected && !std::filesystem::exists(unsupported),"Opaque source silently lost in alternate format");
        }
        p.midiSysEx.clear();
        p.midiControls.clear();
        p.notes[0].pitch.value=440*std::exp2(.25/12);
        p.notes[1].pitch.value=440*std::exp2(-.25/12);
        p.notes[0].pitchCurve={{Beat(),0},{Beat(1,2),150}};
        const auto mtsFile=path("-tuning.mid");
        MidiExportReport result;
        exportMidiForReceiver(score,mtsFile,{0,MidiFileFormat::Mts},&result);
        check(result.completed && result.maximumPitchErrorCents<.0031,"MTS pitch resolution");
        std::map<unsigned,unsigned> tuning;
        std::set<unsigned> attacks,assigned;
        bool held=false;
        for(const auto &e:read(mtsFile)){
            check((e.status&240)!=224,"MTS double-applied a bend");
            if(e.status==240){
                const auto &b=e.data;
                check(b.size()==11 && b[0]==127 && b[1]==127 && b[2]==8 && b[3]==2 &&
                      !b[4] && b[5]==1 && b[10]==247,"Invalid real-time MTS SysEx");
                const unsigned value=(b[7]<<14)|(b[8]<<7)|b[9];
                tuning[b[6]]=value;
                if(value==70*16384+12288)held=true;
            }else if((e.status&240)==144 && e.data[1]){
                check(e.tick==960 && tuning.contains(e.data[0]),"MTS tuning must precede attack");
                attacks.insert(tuning.at(e.data[0]));assigned.insert(e.data[0]);
            }
        }
        check(held && assigned.size()==2 && attacks==std::set<unsigned>{69*16384-4096,69*16384+4096},
              "MTS key collision, attack or held pitch wrong");
        const auto bulkFile=path("-bulk.mid");
        bool staticRejected=false;
        try{exportMidiForReceiver(score,bulkFile,{0,MidiFileFormat::MtsBulk});}
        catch(const std::runtime_error &){staticRejected=true;}
        check(staticRejected && !std::filesystem::exists(bulkFile),"Static table flattened a slide");
        auto fixedScore=score;
        fixedScore.patterns.front().notes.front().pitchCurve.clear();
        exportMidiForReceiver(fixedScore,bulkFile,{0,MidiFileFormat::MtsBulk},&result);
        std::set<unsigned> staticPitches;
        unsigned dumps=0;
        for(const auto &e:read(bulkFile)){
            if(e.status==240){
                ++dumps;
                const auto &b=e.data;
                check(e.tick==0 && b.size()==407 && b[0]==126 && b[1]==127 && b[2]==8 && b[3]==1 &&
                      b[4]==0 && b.back()==247,"Invalid MTS bulk dump");
                unsigned checksum=0;
                for(unsigned i=0;i<406;++i)checksum^=b[i];
                check(checksum==0,"MTS checksum incorrect");
                for(unsigned k=21;k<405;k+=3){
                    const unsigned pitch=(b[k]<<14)|(b[k+1]<<7)|b[k+2];
                    if(pitch!=0x1fffff)staticPitches.insert(pitch);
                }
            }
        }
        check(dumps==1 && staticPitches==attacks,"Static MTS table lost pitches");
        const auto clipFile=path("-pitch.midi2");
        exportMidiForReceiver(score,clipFile,{0,MidiFileFormat::Pitch79},&result);
        check(result.completed && result.maximumPitchErrorCents<=.098,"Clip pitch resolution");
        std::ifstream input(clipFile,std::ios::binary);
        const auto word=[&]{
            unsigned n=0;
            for(int i=0;i<4;++i){const int byte=input.get();check(byte>=0,"Truncated UMP");n=(n<<8)|byte;}
            return n;
        };
        check(word()==0x534d4632 && word()==0x434c4950 && word()==0x00400000 && word()==0x003003c0,
              "MIDI Clip header or 960 TPQ");
        unsigned tick=0,off=0;
        bool start=false,tempo=false,range=false;
        attacks.clear();held=false;
        for(;;){
            const auto delta=word();check((delta>>20)==4,"Delta Clockstamp missing");
            tick+=delta&0xfffff;
            const auto first=word(),second=word();
            if(first>>28==15 || first>>28==13){
                check(word()==0 && word()==0,"UMP reserved fields");
                if(first==0xf0210000)break;
                if(first==0xf0200000 && tick==0)start=true;
                if(first==0xd0100000 && second==unsigned(std::llround(60000000/score.bpm))*100)tempo=true;
            }else{
                check(start && tempo && first>>28==4,"Expected MIDI 2.0 after timing");
                const auto status=(first>>20)&15;
                if(status==9){
                    check(tick==960 && (first&255)==3 && second>>16,"Missing Pitch 7.9");
                    attacks.insert(second&65535);
                }
                if(status==8)++off;
                if(status==2 && (first&65535)==7 && second==(2u<<25))range=true;
                if(status==6 && second==0xe0000000 && range)held=true;
            }
        }
        check(input.peek()==EOF && off==2 && held && attacks==std::set<unsigned>{69*512-128,69*512+128},
              "Clip note attribute, bend offset, release or end incorrect");
    }
    // Parse both SMF paths as a range-aware receiver and as a synth that
    // ignores RPN 0. A 50-cent offset must not turn into a semitone.
    for (bool wire : {false,true}) for (int fixed : {0,1,2,4,12,48}) {
        auto score=fixture();
        auto &pattern=score.patterns.front();
        if (!wire) pattern.midiSysEx.clear();
        pattern.midiControls.clear();
        pattern.notes.front().pitch.value=440.*std::exp2(.5/12);
        auto &reset=pattern.midiControls.emplace_back();
        reset.id="reset";reset.at=Beat(3,2);reset.controller=121;
        reset.channelId=pattern.notes.front().channelId;reset.midiChannel=2;
        const auto output=root/(run+(wire?"-wire":"-private")+"-range-"+std::to_string(fixed)+".mid");
        MidiExportReport result;
        exportMidiForReceiver(score,output,{fixed},&result);
        check(result.completed && result.sourceChannelsPreserved==wire,"Wrong MIDI export path");
        struct State {int high=-1,low=-1,range=-1,wheel=-1;};
        std::array<State,16> state{};
        std::set<unsigned> active;
        int firstKey=-1,firstLane=-1;
        const int receiver=fixed?fixed:2;
        for (const auto &e:read(output)) {
            const auto lane=e.status&15;
            auto &s=state[lane];
            switch(e.status&0xf0) {
            case 0xc0: s.range=-1;s.wheel=-1;break;
            case 0xb0:
                if (e.data[0]==101)s.high=e.data[1];
                if (e.data[0]==100)s.low=e.data[1];
                if (e.data[0]==6 && s.high==0 && s.low==0)s.range=e.data[1];
                if (e.data[0]==121)s={};
                break;
            case 0xe0:
                check(s.range==receiver,"Pitch wheel sent before RPN 0 or after an unhandled reset");
                s.wheel=e.data[1]*128+e.data[0];
                if (lane==firstLane && e.tick==1440) {
                    const double value=firstKey+(s.wheel-8192)*receiver/8192.;
                    check(std::abs(value-69.5)<=receiver/16384.,"Held MIDI pitch lost on reset");
                }
                break;
            case 0x90:
                check(s.range==receiver && s.wheel>=0,"Note On preceded the negotiated pitch");
                check(active.insert(lane).second,"Simultaneous bends shared a MIDI channel");
                if (firstKey<0) {
                    firstKey=e.data[0];firstLane=lane;
                    const double value=firstKey+(s.wheel-8192)*receiver/8192.;
                    check(std::abs(value-69.5)<=receiver/16384.,"50 cents decoded incorrectly");
                }
                break;
            }
        }
        check(active.size()==2 && state[firstLane].wheel>=0,"Missing notes or reset dropped the pitch wheel");
    }
    for (bool wire : {false,true}) {
        auto score=fixture();
        auto &pattern=score.patterns.front();
        if(!wire)pattern.midiSysEx.clear();
        pattern.notes.resize(1);
        pattern.midiControls.clear();
        auto &key=pattern.notes.front();
        key.pitch.value=440;
        key.pitchCurve={{Beat(),-200},{Beat(1,2),200}};
        const auto output=path(wire?"-wire-full-wheel.mid":"-private-full-wheel.mid");
        MidiExportReport result;
        exportMidiForReceiver(score,output,{},&result);
        bool bottom=false,top=false,negotiated=false;
        struct Selector {int msb=-1,lsb=-1,range=-1;};
        std::array<Selector,16> selectors{};
        for(const auto &e:read(output)){
            auto &s=selectors[e.status&15];
            if((e.status&0xf0)==0xb0) {
                // CC6 also restores the user's Data Entry byte after RPN Null.
                switch(e.data[0]){
                case 101:s.msb=e.data[1];break;
                case 100:s.lsb=e.data[1];break;
                case 98:case 99:s.msb=s.lsb=-1;break;
                case 6:if(s.msb==0 && s.lsb==0)s.range=e.data[1];break;
                }
            }
            if((e.status&0xf0)==0x90 && e.data[1]){
                check(s.range==2 && e.data[0]==69,"Two-semitone sweep requires a non-default receiver range");
                negotiated=true;
            }
            if((e.status&0xf0)==0xe0){
                bottom|=e.data[0]==0 && e.data[1]==0;
                top|=e.data[0]==127 && e.data[1]==127;
            }
        }
        check(negotiated && top && bottom && result.sourceChannelsPreserved==wire &&
              result.maximumPitchErrorCents>.024 && result.maximumPitchErrorCents<.025,
              "Full MIDI 1.0 wheel sweep or one-LSB error report missing");
    }
    for(bool wire:{false,true}){
        auto score=fixture();
        auto &pattern=score.patterns.front();
        pattern.notes.resize(1);
        pattern.midiControls.clear();
        if(wire){
            auto &event=pattern.midiSysEx.back();
            event.at=event.orderAt=Beat(13,8);
        }else pattern.midiSysEx.clear();
        auto &note=pattern.notes.front();
        note.pitch.value=440;
        note.pitchCurve={{Beat(),0},{Beat(1,4),50},{Beat(1),50}};
        auto &reset=pattern.midiControls.emplace_back();
        reset.id="reset";reset.at=Beat(3,2);reset.controller=121;
        reset.channelId=note.channelId;reset.midiChannel=note.midiChannel;
        const auto output=path(wire?"-wire-plateau.mid":"-private-plateau.mid");
        exportMidi(score,output);
        int held=0;
        bool restored=false,afterSysEx=false;
        for(const auto &e:read(output)){
            if((e.status&0xf0)!=0xe0 || e.tick<=1202)continue;
            check((e.data[0]|(e.data[1]<<7))==10240,"Held quarter-tone shifted");
            ++held;
            restored|=e.tick==1440;
            afterSysEx|=e.tick>=1560 && e.tick<1570;
        }
        check(held==(wire?2:1) && restored && afterSysEx==wire,
              "Redundant wheel on a plateau or missing bend after reset or SysEx");
    }
    {
        auto score=fixture();
        auto &note=score.patterns.front().notes.front();
        note.pitchCurve={{Beat(),0},{Beat(1,2),900}};
        const auto output=path("-range-insufficient.mid");
        bool refused=false;
        try { exportMidiForReceiver(score,output,{2}); }
        catch (const std::runtime_error &e) { refused=std::string_view(e.what()).find("fixed MIDI bend range")!=std::string_view::npos; }
        check(refused && !std::filesystem::exists(output),"Fixed range clipped or wrote an unplayable MIDI file");
    }
    nlohmann::json fractionalReleases=nlohmann::json::array();
    for(const bool pedal:{false,true}){
        auto source=fixture();auto &pattern=source.patterns[0];
        pattern.notes.resize(1);pattern.midiControls.clear();
        const Beat physical(7,6),logical=pedal?Beat(11,6):physical;
        auto &note=pattern.notes.front();
        note.start=Beat(1,3);note.duration=pedal?Beat(3,2):Beat(5,6);
        note.midiOrderAt=note.start;note.midiOrder=1;note.pitch.value=440;
        if(!pedal){note.midiOffOrder=4;note.midiOffOrderAt=physical;}
        note.midiKeyRelease=NoteKeyRelease{physical,note.start,4,37,false,logical};
        if(pedal)pattern.midiControls.push_back({"fractional-pedal-on",Beat(1,2),note.channelId,2,64,127,true,MidiControlKind::Controller,2,Beat(1,2)});
        auto &program=pattern.midiControls.emplace_back();
        program.id="fractional-program";program.at=physical;program.channelId=note.channelId;
        program.midiChannel=2;program.controller=5;program.kind=MidiControlKind::ProgramChange;
        program.order=6;program.orderAt=physical;
        if(pedal)pattern.midiControls.push_back({"fractional-pedal-off",logical,note.channelId,2,64,0,true,MidiControlKind::Controller,7,logical});
        for(std::size_t i=0;i<2;++i){auto &event=pattern.midiSysEx[i];event.at=physical;event.orderAt=physical;event.order=i?5:3;}
        const auto target=path(pedal?"-fractional-pedal-release.mid":"-fractional-direct-release.mid");
        exportMidi(source,target,&report);
        std::vector<unsigned> ordered;
        for(const auto &event:read(target)){
            if(event.status==0x82){check(event.tick==1120 && event.data[1]==37,"Fractional physical release tick or velocity changed");ordered.push_back(37);}
            if(event.status==0xf0){check(event.tick==1120,"Fractional SysEx tick changed");ordered.push_back(event.data[1]);}
            if(event.status==0xc2 && event.data[0]==5){check(event.tick==1120,"Fractional Program tick changed");ordered.push_back(5);}
        }
        check(ordered==std::vector<unsigned>{1,37,2,5},"Fractional release lost its captured order among SysEx and Program");
        fractionalReleases.push_back(target.filename().string());
    }
    const auto fractionalChase=path("-fractional-release-chase.mid");
    {
        auto source=fixture();auto &pattern=source.patterns[0];
        pattern.notes.resize(1);pattern.midiControls.clear();pattern.midiSysEx.resize(1);
        auto &note=pattern.notes.front();
        note.start=Beat(1,999999937);note.duration=Beat(999999936,999999937);
        note.midiOrderAt=note.start;note.midiOrder=1;note.pitch.value=440;
        note.midiKeyRelease=NoteKeyRelease{Beat(399999971,999999929),note.start,3,37,false,Beat(1)};
        pattern.midiControls={{"chase-pedal",Beat(1,4),note.channelId,2,64,127,true,MidiControlKind::Controller,2,Beat(1,4)},
            {"chase-pedal-off",Beat(1),note.channelId,2,64,0,true,MidiControlKind::Controller,5,Beat(1)}};
        auto &message=pattern.midiSysEx.front();message.at=Beat(3,4);message.orderAt=message.at;message.order=4;
        source.clips[0].sourceOffset=Beat(1,2);source.clips[0].length=Beat(1);
        exportMidi(source,fractionalChase,&report);
        const auto encoded=read(fractionalChase);
        std::vector<std::pair<unsigned,unsigned>> edges;
        for(const auto &event:encoded)if(event.status==0x92 || event.status==0x82)edges.emplace_back(event.tick,event.status);
        check(edges==std::vector<std::pair<unsigned,unsigned>>{{0,0x92},{0,0x82}},
              "Pre-trim physical release did not reconstruct a pedal-held note");
    }
    {
        auto excluded=fixture();auto &clip=excluded.clips[0];
        clip.sourceOffset=Beat(1,10);clip.length=Beat(1,5);
        auto &pattern=excluded.patterns[0];pattern.notes.resize(1);pattern.midiControls.clear();
        auto &note=pattern.notes.front();note.start=Beat(1,5);note.duration=Beat(1,20);note.midiOrderAt=note.start;
        pattern.midiSysEx.resize(1);auto &event=pattern.midiSysEx.front();event.at=Beat(3,10);event.orderAt=event.at;
        const auto withEndpoint=path("-excluded-fractional-sysex.mid"),withoutEndpoint=path("-ordinary-fractional-reference.mid");
        exportMidi(excluded,withEndpoint,&report);
        check(report.completed && report.notes==1 && !report.sourceChannelsPreserved,
              "Excluded SysEx switched the MIDI export dialect");
        pattern.midiSysEx.clear();exportMidi(excluded,withoutEndpoint,&report);
        auto bytes=[](const auto &file){std::ifstream input(file,std::ios::binary);return std::vector<char>{std::istreambuf_iterator<char>(input),{}};};
        check(bytes(withEndpoint)==bytes(withoutEndpoint),"Excluded SysEx changed the MIDI file");
    }
    nlohmann::json subsampleReleases=nlohmann::json::array();
    const Beat beforeRelease(99999,100000),atRelease(1),afterRelease(100001,100000);
    for(bool croppedRelease:{false,true}){
        auto source=fixture();
        source.bpm=120;source.tempo.clear();
        auto &pattern=source.patterns[0];
        pattern.midiCaptureId.clear();pattern.midiControls.clear();
        auto note=pattern.notes.front();
        note.start=Beat(1,2);note.duration=croppedRelease?Beat(1):Beat(1,2);
        note.midiCaptureId.clear();note.midiOrder=0;note.midiOrderAt=Beat{};
        pattern.notes={note};
        pattern.midiSysEx={
            {"before-release",beforeRelease,note.channelId,{0xf0,0x7d,1,0xf7}},
            {"at-release",atRelease,note.channelId,{0xf0,0x7d,2,0xf7}},
            {"after-release",afterRelease,note.channelId,{0xf0,0x7d,3,0xf7}},
        };
        if(croppedRelease)source.clips.front().length=atRelease;
        else {
            auto &clip=source.clips.front();
            clip.start=clip.sourceOffset=Beat(1,4);
            clip.repeat=true;clip.loopLength=Beat(2);
        }
        const auto target=path(croppedRelease?"-subsample-clipped-release.mid":"-subsample-repeat-release.mid");
        exportMidi(source,target,&report);
        std::map<unsigned,std::vector<unsigned>> wireOrder;
        for(const auto &event:read(target))if(event.status==0xf0 || event.status==0x82){
            check(event.tick==960+event.port*1920,"Sub-sample release messages did not share a MIDI tick");
            wireOrder[event.port].push_back(event.status==0xf0?event.data[1]:0);
        }
        const auto expected=croppedRelease?std::vector<unsigned>{1,0}:std::vector<unsigned>{1,0,2,3};
        subsampleReleases.push_back({{"file",target.filename().string()},{"cropped",croppedRelease}});
        check(wireOrder.size()==(croppedRelease?1u:2u),"Sub-sample release export lost a port");
        for(const auto &[port,order]:wireOrder)
            check(order==expected,"Sub-sample MIDI release crossed an earlier SysEx");

        source.channels.front().kind="clap";source.channels.front().asset="not-loaded.clap";
        const auto plan=compilePlayback(source,48000);
        std::map<std::uint64_t,std::vector<unsigned>> pluginOrder;
        for(const auto &ref:plan.pluginDispatch){
            if(ref.sysEx){
                const auto &timeline=plan.pluginSysEx->timeline;
                pluginOrder[ref.frame].push_back(timeline.sources[timeline.events[ref.index].source].bytes[2]);
            }else if(!ref.midi && !plan.events[ref.index].on && !plan.events[ref.index].pitch &&
                     !plan.events[ref.index].expression)pluginOrder[ref.frame].push_back(0);
        }
        if(croppedRelease){
            const std::map<std::uint64_t,std::vector<unsigned>> clipped{{23999,{1}},{24000,{0}}};
            check(pluginOrder==clipped,"SysEx escaped its last in-range plugin frame before a clipped release");
        }else{
            const std::map<std::uint64_t,std::vector<unsigned>> repeated{{24000,expected},{72000,expected}};
            check(pluginOrder==repeated,"Sub-sample plugin release crossed an earlier SysEx");
        }
        std::cout<<"PASS sub-sample SysEx and note-off order, "<<(croppedRelease?"clip end":"two repeats")<<"\n";
    }
    // Export has no SDK parameter queues: representable wire order works for VST3 too.
    auto vst=d;vst.channels[0].kind="vst3";vst.channels[0].asset="not-loaded.vst3";vst.channels[0].preset=257;vst.channels[0].bank=16384;
    exportMidi(vst,path("-vst3.mid"),&report);check(report.nativePresetsOmitted,"Plugin factory index was mistaken for portable MIDI preset");
    auto cropped=d;cropped.patterns[0].midiSysEx.insert(cropped.patterns[0].midiSysEx.begin(),{"prefix",Beat(),cropped.channels[0].id,{0xf0,0x7d,42,0xf7},0,{}});
    cropped.clips[0].start=Beat(2);cropped.clips[0].sourceOffset=Beat(1);cropped.clips[0].length=Beat(4);cropped.clips[0].loopLength=Beat(2);cropped.clips[0].repeat=true;
    const auto crop=path("-crop-repeat.mid");exportMidi(cropped,crop,&report);check(report.ports==2 && report.notes==4,"Repeated source contexts shared port");
    auto repeated=read(crop);std::map<unsigned,std::vector<unsigned>> messages;for(const auto &e:repeated)if(e.status==0xf0){check(e.tick==(e.port?3840:1920),"Trim/repeat SysEx time changed");messages[e.port].push_back(e.data[1]);}
    check(messages[0]==std::vector<unsigned>{42,1,2} && messages[1]==messages[0],"Prefix history lost or leaked between repeats");
    auto only=d;only.patterns[0].notes.clear();only.patterns[0].midiControls.clear();auto &large=only.patterns[0].midiSysEx[0].bytes;large.assign(16384,0x55);large.front()=0xf0;large.back()=0xf7;
    const auto payload=path("-large.mid");exportMidi(only,payload,&report);auto longEvents=read(payload);check(std::any_of(longEvents.begin(),longEvents.end(),[](const auto &e){return e.status==0xf0 && e.data.size()==16383;}),"Long SysEx VLQ truncated payload");
    unsigned failures=0;auto rejected=[&](Document bad,const char *name,const char *reason){const auto target=path(name);bool failed=false;try{exportMidi(bad,target,&report);}catch(const std::runtime_error &e){failed=std::string(e.what()).find(reason)!=std::string::npos;}
        check(failed && !std::filesystem::exists(target) && !std::filesystem::exists(target.string()+".tmp") && !report.completed,"Failed source export left partial file or false completion");++failures;};
    // Inactive manager-expression data must not veto unrelated audible SysEx.
    // Decode every generated SMF and compare its actual wire events, not just success.
    unsigned inactiveManagers=0;
    for(bool brightness:{false,true}){
        auto hidden=d;Pattern pattern;pattern.id="inactive-manager";
        pattern.masterExpression.push_back({"hidden-expression",Beat(1),hidden.channels[0].id,2,.7,brightness});
        hidden.patterns.push_back(pattern);
        auto unchanged=[&](const Document &source,const std::string &suffix){
            const auto before=source;const auto target=path(suffix.c_str());exportMidi(source,target,&report);
            check(source==before && report.completed && report.notes==2,"Inactive manager changed document or report");
            const auto actual=read(target);check(actual.size()==events.size(),"Inactive manager changed wire event count");
            for(std::size_t i=0;i<actual.size();++i)check(actual[i].tick==events[i].tick && actual[i].port==events[i].port && actual[i].status==events[i].status && actual[i].data==events[i].data,"Inactive manager changed MIDI wire output");
            ++inactiveManagers;
        };
        const std::string stem=brightness?"-hidden-brightness":"-hidden-pressure";
        unchanged(hidden,stem+"-unused.mid");
        auto clip=hidden.clips[0];clip.id="hidden-clip";clip.patternId=pattern.id;clip.muted=true;hidden.clips.push_back(clip);
        unchanged(hidden,stem+"-muted-clip.mid");
        auto channel=hidden.channels[0];channel.id="hidden-channel";channel.muted=true;hidden.channels.push_back(channel);
        hidden.patterns.back().masterExpression[0].channelId=channel.id;hidden.clips.back().muted=false;
        unchanged(hidden,stem+"-muted-channel.mid");
        hidden.channels.back().muted=false;hidden.channels[0].solo=true;
        unchanged(hidden,stem+"-solo-excluded.mid");
        // Clip routing overrides the otherwise excluded source lane.
        hidden.clips.back().channelId=hidden.channels[0].id;
        auto active=[&](const std::string &suffix){const auto target=path(suffix.c_str());const auto before=hidden;exportMidi(hidden,target,&report);
            const auto encoded=read(target);check(hidden==before && report.completed && report.notes==2,"Active manager export changed source or report");
            check(std::any_of(encoded.begin(),encoded.end(),[&](const auto &event){return event.tick==960 && event.status==(brightness?0xb2u:0xd2u) && event.data==(brightness?std::vector<unsigned char>{74,89}:std::vector<unsigned char>{89});}),"Active manager expression missing from wire");};
        active(stem+"-active-override.mid");
        hidden.channels[0].solo=false;hidden.clips.back().channelId.clear();
        active(stem+"-active.mid");
    }
    std::cout<<"PASS inactive manager export scopes="<<inactiveManagers<<"; active pressure/brightness and Clip overrides encoded\n";
    auto conflict=d;conflict.patterns[0].notes[1].midiChannel=2;conflict.patterns[0].notes[0].pitch.value=440;rejected(conflict,"-pitch-conflict.mid","compatible pitch");
    conflict=d;conflict.patterns[0].notes[1].midiChannel=2;conflict.patterns[0].notes[1].pitch.value=431;rejected(conflict,"-key-conflict.mid","same source key");
    conflict=d;conflict.patterns[0].midiSysEx[0].order=0;conflict.patterns[0].midiSysEx[0].orderAt=Beat();rejected(conflict,"-order-conflict.mid","Ambiguous mixed");
    conflict=d;conflict.channels[0].preset=128;rejected(conflict,"-program-overflow.mid","bank/preset");
    conflict=only;conflict.clips.clear();for(unsigned i=0;i<257;++i){auto c=d.clips[0];c.id="port"+std::to_string(i);c.start=Beat(i*4);conflict.clips.push_back(c);}rejected(conflict,"-ports-overflow.mid","256 isolated ports");
    auto compatible=d;compatible.patterns[0].notes[0].pitch.value=440;compatible.patterns[0].notes[1].pitch.value=880;compatible.patterns[0].notes[1].midiChannel=2;exportMidi(compatible,path("-compatible-polyphony.mid"));
    auto expression=compatible;for(auto &n:expression.patterns[0].notes)n.pressureCurve={{Beat(),.5,false},{Beat(1,2),.8,false}};
    exportMidi(expression,path("-compatible-expression.mid"));expression.patterns[0].notes[1].pressureCurve[1].value=.2;rejected(expression,"-expression-conflict.mid","compatible expression");
    auto glide=compatible;for(auto &n:glide.patterns[0].notes){n.glideCents=50;n.glideBeats=1;}exportMidi(glide,path("-compatible-glide.mid"));
    auto sustain=d;sustain.patterns[0].notes[0].pitch.value=440;sustain.patterns[0].notes[1].midiChannel=2;sustain.patterns[0].notes[1].start=Beat(5,2);
    MidiControlEvent pedal;pedal.id="pedal";pedal.at=Beat(3,2);pedal.channelId=d.channels[0].id;pedal.midiChannel=2;pedal.controller=64;pedal.value=127;sustain.patterns[0].midiControls.push_back(pedal);
    rejected(sustain,"-sustain-conflict.mid","compatible pitch");pedal.id="pedal-off";pedal.at=Beat(9,4);pedal.value=0;sustain.patterns[0].midiControls.push_back(pedal);exportMidi(sustain,path("-sustain-release.mid"));
    const auto wire44100=compileMidiWirePlayback(d,44100);MidiExportReport rateReport;check(compileMidiWireTracks(d,wire44100,rateReport)==compileMidiWireTracks(d,compileMidiWirePlayback(d,48000),rateReport),"MIDI wire export changed at another compile sample rate");
    auto heldCrop=d;heldCrop.clips[0].sourceOffset=Beat(3,2);heldCrop.clips[0].length=Beat(1);rejected(heldCrop,"-opaque-cropped-voice.mid","source pre-roll");
    check(report.preRoll && report.preRoll->opaqueSysEx && report.preRoll->clipId==heldCrop.clips[0].id &&
          report.preRoll->sourceBeat==1 && report.preRoll->arrangementBeat==0 && report.preRoll->midiChannel==2,
          "Opaque pre-roll failure omitted its source location");
    auto audible=heldCrop;
    auto &audibleClip=audible.clips[0];
    audibleClip.start=Beat(1,2);audibleClip.length=Beat(2);audibleClip.loopLength=Beat(1);audibleClip.repeat=true;
    audible.tempo={{"lead-tempo",Beat(),96,false},{"late-tempo",Beat(2),144,false}};
    const auto audibleBefore=audible;
    const auto audibleFile=path("-audible-preroll.mid");
    exportMidi(audible,audibleFile,&report,nullptr,true);
    check(audible==audibleBefore && report.completed && report.expandedPreRollClips==1 &&
          report.preRollLeadBeats==1 && report.ports==2 && report.notes==4,
          "Audible pre-roll did not preserve the repeated source or project");
    std::map<unsigned,std::vector<std::pair<unsigned,unsigned>>> audibleEvents;
    for(const auto &e:read(audibleFile))if(e.status==0xf0 || e.status==0x92 || e.status==0x9b || (e.status==0xcb && e.data[0]==5))
        audibleEvents[e.port].emplace_back(e.tick,e.status);
    for(unsigned port:{0u,1u}){const auto at=(port+1)*960;
        check(audibleEvents[port]==std::vector<std::pair<unsigned,unsigned>>{{at,0xf0},{at,0x92},{at,0xf0},{at,0x9b},{at,0xcb}},
              "Audible pre-roll reordered SysEx, original onsets or Program");
    }
    const auto exactStartFile=path("-audible-preroll-exact-start.mid");
    {
        auto exactStart=heldCrop;
        exactStart.bpm=120;
        exactStart.tempo.clear();
        exactStart.clips[0].start=Beat(577,384);
        const auto before=exactStart;
        exportMidi(exactStart,exactStartFile,&report,nullptr,true);
        check(report.completed && report.expandedPreRollClips==1 && report.preRollLeadBeats==0 && exactStart==before,
              "Fractional pre-roll start fixture did not expand the source");
        std::vector<unsigned> orders;
        for(const auto &event:read(exactStartFile))if(event.status==0xf0 || event.status==0x92 || event.status==0x9b){
            check(event.tick==963,"Audible pre-roll shifted the SysEx or note by a MIDI tick");
            orders.push_back(event.status);
        }
        check(orders==std::vector<unsigned>{0xf0,0x92,0xf0,0x9b},
              "Fractional pre-roll start changed payload/onset order");
    }
    const auto exactLeadFile=path("-audible-preroll-exact-lead.mid");
    {
        auto exactLead=heldCrop;
        exactLead.bpm=120;
        exactLead.tempo={{"lead-step",Beat(1),120,false}};
        exactLead.markers={{"lead-meter","meter","7/8",Beat(1),7,8,{2,2,3}}};
        exactLead.clips[0].start=Beat(575,384);
        auto unchanged=d.clips[0];
        unchanged.id="exact-lead-untouched";
        unchanged.start=Beat(1);
        exactLead.clips.push_back(unchanged);
        const auto before=exactLead;
        exportMidi(exactLead,exactLeadFile,&report,nullptr,true);
        check(report.completed && report.expandedPreRollClips==1 &&
              report.preRollLeadBeats==Beat(1,384).value() && exactLead==before,
              "Fractional lead changed the source or reported the wrong shift");
        std::map<unsigned,std::vector<unsigned>> positions;
        for(const auto &event:read(exactLeadFile))if(event.status==0xf0 || event.status==0x92 || event.status==0x9b)
            positions[event.port].push_back(event.tick);
        check(positions==std::map<unsigned,std::vector<unsigned>>{{0,{960,960,960,960}},{1,{1923,1923,1923,1923}}},
              "The common lead moved an unaffected Clip across a MIDI tick boundary");
    }
    {
        auto boundary=heldCrop;
        auto &clip=boundary.clips[0];clip.sourceOffset=Beat(13,12);clip.length=Beat(1,12);
        auto &messages=boundary.patterns[0].midiSysEx;
        const auto channel=boundary.channels[0].id;
        messages.push_back({"fractional-before-end",Beat(23,20),channel,{0xf0,0x7d,0x54,0xf7}});
        messages.push_back({"fractional-exact-end",Beat(7,6),channel,{0xf0,0x7d,0x55,0xf7}});
        const auto target=path("-audible-preroll-fractional-end.mid");
        exportMidi(boundary,target,&report,nullptr,true);
        check(report.completed && report.expandedPreRollClips==1 && report.notes==2,
              "Fractional endpoint test did not expand the opaque source pre-roll");
        unsigned before=0,endpoint=0;
        for(const auto &event:read(target))if(event.status==0xf0){
            if(event.data==std::vector<unsigned char>{0x7d,0x54,0xf7})++before;
            if(event.data==std::vector<unsigned char>{0x7d,0x55,0xf7})++endpoint;
        }
        check(before==1 && endpoint==0,"Audible pre-roll leaked SysEx at the fractional endpoint");
    }
    {
        auto boundary=heldCrop;
        auto &clip=boundary.clips[0];clip.sourceOffset=Beat(13,12);clip.length=Beat(100000200,999999937);
        const Beat excludedAt(11833337,10000000);
        const double originalEnd=clip.sourceOffset.value()+clip.length.value();
        check(excludedAt.value()>originalEnd && excludedAt.value()<Beat::fromDouble(originalEnd).value(),
              "High-resolution fixture must put SysEx in the rounded extension");
        boundary.patterns[0].midiSysEx.push_back(
            {"outside-exact-window",excludedAt,boundary.channels[0].id,{0xf0,0x7d,0x56,0xf7}});
        const auto before=boundary;
        const auto target=path("-audible-preroll-inexact-end.mid");
        bool refused=false;
        try{exportMidi(boundary,target,&report,nullptr,true);}
        catch(const std::runtime_error &e){refused=std::string(e.what()).find("exact Clip endpoint")!=std::string::npos;}
        check(refused && !report.completed && boundary==before && !std::filesystem::exists(target) &&
              !std::filesystem::exists(target.string()+".tmp"),
              "Unrepresentable pre-roll endpoint must fail without emitting the excluded SysEx");
    }
    auto multiple=audible;
    auto secondClip=heldCrop.clips[0];secondClip.id="second-pre-roll";secondClip.start=Beat(5);
    multiple.clips.push_back(secondClip);
    auto unchangedClip=d.clips[0];unchangedClip.id="no-pre-roll";unchangedClip.start=Beat(8);
    multiple.clips.push_back(unchangedClip);
    const auto multipleBefore=multiple;
    std::set<std::string> needed;
    MidiExportReport preflightReport;
    const auto plan=compileMidiWirePlayback(multiple,48000);
    check(compileMidiWireTracks(multiple,plan,preflightReport,nullptr,&needed).empty() &&
          needed==std::set<std::string>{audible.clips[0].id,secondClip.id} && preflightReport.preRoll,
          "One pre-roll planning pass failed to collect exactly the affected Clips");
    const auto multipleFile=path("-audible-preroll-multiple.mid");
    exportMidi(multiple,multipleFile,&report,nullptr,true);
    check(report.completed && report.expandedPreRollClips==2 && report.preRollLeadBeats==1 &&
          report.ports==4 && report.notes==8 && multiple==multipleBefore,
          "Batched pre-roll changed the project or lost a Clip");
    std::map<unsigned,std::vector<unsigned>> starts;
    for(const auto &event:read(multipleFile))if(event.status==0x92 && event.data[1])starts[event.port].push_back(event.tick);
    check(starts==std::map<unsigned,std::vector<unsigned>>{{0,{960}},{1,{1920}},{2,{5280}},{3,{9600}}},
          "Batched pre-roll shifted an unaffected Clip beyond the common lead-in");
    auto fractional=audible;
    auto &fractionalClip=fractional.clips[0];
    fractionalClip.loopLength=Beat(3,10);
    for(const bool partial:{false,true}){
        fractionalClip.length=partial?Beat(11,5):Beat(21,10);
        const unsigned cycles=partial?8:7;
        check(clipCycleCount(fractionalClip)==cycles,"Fractional repeat count changed at its exact boundary");
        const auto target=path(partial?"-fractional-preroll-partial.mid":"-fractional-preroll-exact.mid");
        exportMidi(fractional,target,&report,nullptr,true);
        check(report.completed && report.expandedPreRollClips==1 && report.ports==cycles &&
              report.notes==2*cycles,"Fractional pre-roll added or dropped a source port");
        std::map<unsigned,std::vector<unsigned>> positions;
        for(const auto &event:read(target))if(event.status==0x92 && event.data[1])positions[event.port].push_back(event.tick);
        for(unsigned port=0;port<cycles;++port)
            check(positions[port]==std::vector<unsigned>{960+288*port},"Fractional pre-roll changed a note onset");
    }
    fractionalClip.length=Beat(2100000001,1000000000);
    check(clipCycleCount(fractionalClip)==8,"Exact count lost a real sub-sample partial repeat");
    auto earlyProgram=d;
    auto &programPattern=earlyProgram.patterns[0];
    programPattern.midiSysEx[0].at=programPattern.midiSysEx[0].orderAt=Beat(2);
    programPattern.midiSysEx[1].at=programPattern.midiSysEx[1].orderAt=Beat(9,4);
    earlyProgram.clips[0].start=Beat(2);earlyProgram.clips[0].sourceOffset=Beat(3,2);earlyProgram.clips[0].length=Beat(3,2);
    programPattern.midiControls[1].at=programPattern.midiControls[1].orderAt=Beat(1,2);
    std::swap(programPattern.midiControls[0],programPattern.midiControls[1]);
    const auto earlyFile=path("-cropped-early-program.mid");
    exportMidi(earlyProgram,earlyFile,&report);
    std::vector<std::pair<unsigned,unsigned>> earlyEvents;
    for(const auto &e:read(earlyFile)){
        if((e.status==0xcb && e.data[0]==5) || (e.status==0x9b && e.data[1]) || e.status==0x8b || e.status==0xf0)
            earlyEvents.emplace_back(e.tick,e.status);
    }
    check(report.completed && report.notes==2 && earlyEvents==std::vector<std::pair<unsigned,unsigned>>{{1920,0xcb},{1920,0x9b},{2400,0x8b},{2400,0xf0},{2640,0xf0}},
          "Pre-onset Program, cropped gate or following SysEx timing changed");
    auto lateProgram=earlyProgram;
    auto &lateControls=lateProgram.patterns[0].midiControls;
    std::swap(lateControls[0],lateControls[1]);
    lateControls[1].at=lateControls[1].orderAt=Beat(1);
    rejected(lateProgram,"-cropped-same-onset-program.mid","source pre-roll");
    auto anchoredProgram=lateProgram;
    anchoredProgram.patterns[0].notes[1].midiOrder=10;
    const auto anchoredFile=path("-cropped-anchored-program.mid");
    exportMidi(anchoredProgram,anchoredFile,&report);
    std::vector<std::pair<unsigned,unsigned>> anchoredEvents;
    for(const auto &e:read(anchoredFile)){
        if((e.status==0xcb && e.data[0]==5) || (e.status==0x9b && e.data[1]) || e.status==0x8b || e.status==0xf0)
            anchoredEvents.emplace_back(e.tick,e.status);
    }
    check(report.completed && report.notes==2 && anchoredEvents==earlyEvents,
          "Proven same-beat Program changed its note gate or SysEx timing");
    auto unanchoredProgram=anchoredProgram;
    unanchoredProgram.patterns[0].midiControls[1].order=0;
    unanchoredProgram.patterns[0].midiControls[1].orderAt=Beat();
    rejected(unanchoredProgram,"-cropped-unknown-program-order.mid","source pre-roll");
    lateControls[1].at=lateControls[1].orderAt=Beat(5,4);
    rejected(lateProgram,"-cropped-later-program.mid","source pre-roll");
    check(report.preRoll && !report.preRoll->opaqueSysEx && report.preRoll->sourceBeat==1 &&
          report.preRoll->arrangementBeat==2 && report.preRoll->midiChannel==11,
          "Program pre-roll failure omitted its source location");
    auto latch=d;latch.patterns[0].notes[1].midiChannel=2;latch.patterns[0].notes[1].pitch.value=862;latch.patterns[0].notes[1].start=Beat(7,4);latch.patterns[0].notes[1].duration=Beat(2);
    latch.patterns[0].midiSysEx[0].at=Beat(3);latch.patterns[0].midiSysEx[1].at=Beat(7,2);
    pedal.id="sost-on";pedal.at=Beat(3,2);pedal.controller=66;pedal.value=127;latch.patterns[0].midiControls.push_back(pedal);
    pedal.id="sost-off";pedal.at=Beat(13,4);pedal.value=0;latch.patterns[0].midiControls.push_back(pedal);
    latch.clips[0].sourceOffset=Beat(5,2);latch.clips[0].length=Beat(2);const auto latchFile=path("-cropped-sostenuto.mid");exportMidi(latch,latchFile,&report);check(report.notes==2,"Selective cropped latch lost a held or later unlatched note");
    for(bool reversed:{false,true}){
        auto orderedLatch=latch;
        for(auto &note:orderedLatch.patterns[0].notes){note.midiCaptureId.clear();note.midiOrder=0;note.midiOrderAt=Beat();}
        if(reversed)std::reverse(orderedLatch.patterns[0].notes.begin(),orderedLatch.patterns[0].notes.end());
        const auto target=path(reversed?"-latch-reversed.mid":"-latch-forward.mid");const auto before=orderedLatch;
        exportMidi(orderedLatch,target,&report);check(orderedLatch==before && report.notes==2,"Latch chase changed source or lost note");
        std::set<unsigned> down,held;bool caught=false,uncaught=false;
        for(const auto &event:read(target)){
            if((event.status&15)!=2)continue;const auto kind=event.status&0xf0;
            if(kind==0x90 && event.data[1]){down.insert(event.data[0]);if(event.data[0]==81){check(caught && held.contains(69) && !held.contains(81),"Uncaught cropped key entered the CC66 latch");uncaught=true;}}
            if(kind==0x80 || (kind==0x90 && !event.data[1]))down.erase(event.data[0]);
            if(kind==0xb0 && event.data[0]==66){if(event.data[1]>=64 && !down.empty()){held=down;check(held==std::set<unsigned>{69},"CC66 captured wrong cropped keys");caught=true;}else if(event.data[1]<64)held.clear();}
        }
        check(caught && uncaught && down.empty() && held.empty(),"Selective latch chase or final cleanup missing");
    }
    std::atomic<bool> cancel=true;const auto cancelled=path("-cancelled.mid");bool cancelledOk=false;try{exportMidi(d,cancelled,&report,&cancel);}catch(const std::runtime_error &e){cancelledOk=std::string(e.what()).find("cancelled")!=std::string::npos;}check(cancelledOk && !std::filesystem::exists(cancelled),"Cancelled MIDI export created output");
    nlohmann::json expected={{"ordered",file.filename().string()},{"repeated",crop.filename().string()},{"large",payload.filename().string()},
        {"glide",run+"-compatible-glide.mid"},{"expression",run+"-compatible-expression.mid"},{"sustain",run+"-sustain-release.mid"},{"latch",latchFile.filename().string()}};
    expected["audiblePreRoll"]=audibleFile.filename().string();
    expected["exactPreRollStart"]=exactStartFile.filename().string();
    expected["exactPreRollLead"]=exactLeadFile.filename().string();
    expected["fractionalReleases"]=fractionalReleases;
    expected["fractionalChase"]=fractionalChase.filename().string();
    expected["subsampleReleases"]=subsampleReleases;
    expected["croppedEarlyProgram"]=earlyFile.filename().string();
    expected["croppedAnchoredProgram"]=anchoredFile.filename().string();
    expected["nativeCases"]=nlohmann::json::array();
    for(const char *kind:{"clap","vst3","sampler","raster"}){
        auto native=d;native.channels[0].kind=kind;native.channels[0].preset=std::string(kind)=="raster"?14:257;native.channels[0].bank=16384;
        native.channels[0].asset="not-loaded.instrument";const auto before=native;
        const auto source=path((std::string("-")+kind+"-source.mid").c_str());exportMidi(native,source,&report);check(report.completed && report.nativePresetsOmitted && native==before,"Native source MIDI preset omission failed or changed module identity");
        auto plain=native;plain.patterns[0].midiSysEx.clear();
        const bool plugin=std::string(kind)=="clap" || std::string(kind)=="vst3";
        if(!plugin)plain.patterns[0].midiControls.clear(); // These builtins do not implement raw Program Change.
        Note later=plain.patterns[0].notes[1];later.id="later";later.start=Beat(2);later.duration=Beat(1);later.midiOrder=0;later.midiOrderAt=Beat();later.midiCaptureId.clear();plain.patterns[0].notes.push_back(later);
        const auto privateFile=path((std::string("-")+kind+"-private.mid").c_str());exportMidi(plain,privateFile,&report);check(report.completed && report.nativePresetsOmitted && !report.sourceChannelsPreserved,"Native private MIDI preset omission failed");
        nlohmann::json row={{"kind",kind},{"source",source.filename().string()},{"private",privateFile.filename().string()}};
        if(plugin){
            MidiControlEvent stop;stop.id="all-notes-off";stop.at=Beat(1);stop.channelId=plain.channels[0].id;stop.midiChannel=11;stop.controller=123;stop.order=7;stop.orderAt=stop.at;
            auto late=plain;late.patterns[0].midiControls.push_back(stop);const auto lateFile=path((std::string("-")+kind+"-late-stop.mid").c_str());exportMidi(late,lateFile);
            stop.order=4;auto early=plain;early.patterns[0].midiControls.push_back(stop);const auto earlyFile=path((std::string("-")+kind+"-early-stop.mid").c_str());exportMidi(early,earlyFile);
            row["lateStop"]=lateFile.filename().string();row["earlyStop"]=earlyFile.filename().string();
            auto bank=plain;MidiControlEvent select=stop;select.id="pending-bank";select.controller=0;select.value=1;select.order=4;bank.patterns[0].midiControls.push_back(select);
            const auto bankFile=path((std::string("-")+kind+"-bank-pending.mid").c_str());exportMidi(bank,bankFile);row["bankPending"]=bankFile.filename().string();
            bank.patterns[0].midiSysEx.push_back({"future-sysex",Beat(3),bank.channels[0].id,{0xf0,0x7d,42,0xf7},0,{}});
            const auto sourceBank=path((std::string("-")+kind+"-source-bank-pending.mid").c_str());exportMidi(bank,sourceBank);row["sourceBankPending"]=sourceBank.filename().string();
        }
        expected["nativeCases"].push_back(row);
    }
    auto mixed=d;mixed.channels[0].kind="clap";mixed.channels[0].preset=257;mixed.channels[0].bank=16384;mixed.channels[0].asset="not-loaded.clap";
    auto sf2=d.channels[0];sf2.id="second-sf2";sf2.bank=129;sf2.preset=48;mixed.channels.push_back(sf2);mixed.patterns[0].notes[1].channelId=sf2.id;
    const auto mixedSource=path("-mixed-native-sf2-source.mid");exportMidi(mixed,mixedSource,&report);check(report.nativePresetsOmitted && report.sourceChannelsPreserved,"Mixed source export lost native preset omission metadata");
    mixed.patterns[0].midiSysEx.clear();const auto mixedPrivate=path("-mixed-native-sf2-private.mid");exportMidi(mixed,mixedPrivate,&report);check(report.nativePresetsOmitted && !report.sourceChannelsPreserved,"Mixed private export lost native preset omission metadata");
    expected["mixedSource"]=mixedSource.filename().string();expected["mixedPrivate"]=mixedPrivate.filename().string();
    expected["channelModes"]=nlohmann::json::array();
    for(unsigned mode:{124u,125u,126u,127u})for(unsigned pedalCc:{0u,64u,66u}){
        auto source=d;auto &pattern=source.patterns[0];pattern.midiCaptureId.clear();pattern.midiControls.clear();pattern.notes.clear();pattern.midiSysEx={{"mode-sysex",Beat{},source.channels[0].id,{0xf0,0x7d,42,0xf7},0,{}}};
        const auto channelId=source.channels[0].id;
        for(unsigned i=0;i<3;++i){Note note;note.id="mode-note-"+std::to_string(i);note.channelId=channelId;note.midiChannel=i==1?11:2;note.start=Beat(i==2?2:0);note.duration=Beat(i==2?1:3);note.pitch.value=i==0?431:i==1?567:554;note.velocity=1;pattern.notes.push_back(note);}
        if(pedalCc)pattern.midiControls.push_back({"mode-pedal-on",Beat(1,2),channelId,2,pedalCc,127,false});
        pattern.midiControls.push_back({"mode-release",Beat(1),channelId,2,mode,mode==126?4u:0u,false});
        if(pedalCc){rejected(source,("-mode-held-"+std::to_string(mode)+"-"+std::to_string(pedalCc)+".mid").c_str(),"compatible pitch");pattern.midiControls.push_back({"mode-pedal-off",Beat(3,2),channelId,2,pedalCc,0,false});}
        const auto before=source;const auto modePath=path(("-mode-"+std::to_string(mode)+"-"+std::to_string(pedalCc)+".mid").c_str());exportMidi(source,modePath,&report);
        check(source==before && report.completed && report.notes==3 && report.sourceChannelsPreserved,"Mode export changed source or report");
        const auto parsed=read(modePath);unsigned modes=0,offs=0;
        for(const auto &e:parsed){if(e.status==0xb2 && e.data[0]==mode){check(e.tick==960 && e.data[1]==(mode==126?4u:0u),"Mode data/channel/time changed");++modes;}
            if(e.status==0x82 && e.tick==960)++offs;
            if(e.status==0x8b)check(e.tick==2880,"Mode stopped unrelated encoded source note");}
        check(modes==1 && offs==1,"Mode did not encode exactly one scoped release");
        auto trim=source;std::erase_if(trim.patterns[0].notes,[](const auto &note){return note.midiChannel==11;});trim.clips[0].sourceOffset=pedalCc?Beat(7,4):Beat(3,2);trim.clips[0].length=Beat(2);
        const auto cropPath=path(("-mode-crop-"+std::to_string(mode)+"-"+std::to_string(pedalCc)+".mid").c_str());exportMidi(trim,cropPath,&report);check(report.notes==1,"Crop resurrected a key released by a prefix mode");
        expected["channelModes"].push_back({{"controller",mode},{"pedal",pedalCc},{"file",modePath.filename().string()},{"crop",cropPath.filename().string()},{"cropTick",pedalCc?240:480}});
    }
    // Full manager/member composition, raw CC74, CC121 and physical pedal tails.
    // Expected bytes below are independent of the compiled event representation.
    expected["managerCases"]=nlohmann::json::array();
    for(unsigned pedalCc:{0u,64u,66u})for(unsigned view=0;view<3;++view){
        const bool pedalTail=pedalCc!=0;
        auto manager=fixture();auto &pattern=manager.patterns[0];const auto channel=manager.channels[0].id;
        pattern.notes.clear();pattern.midiControls.clear();pattern.midiSysEx={{"manager-sysex",Beat(25,8),channel,{0xf0,0x7d,77,0xf7},0,{}}};
        Note voice;voice.id="manager-voice";voice.channelId=channel;voice.start=Beat();voice.duration=Beat(3);voice.pitch.value=440;voice.midiChannel=2;
        voice.pressureCurve={{Beat(),31./127,true},{Beat(3,2),110./127,true}};
        voice.brightnessCurve={{Beat(),46./127,true},{Beat(3,2),120./127,true}};
        if(pedalTail){voice.midiCaptureId=pattern.midiCaptureId;voice.midiOrder=2;voice.midiOrderAt=Beat();voice.midiKeyRelease=NoteKeyRelease{Beat(1),Beat(),3,37,false,Beat(3)};}
        pattern.notes.push_back(voice);
        voice.id="other-lane-voice";voice.midiChannel=11;voice.pitch.value=880;voice.midiCaptureId.clear();voice.midiOrder=0;voice.midiKeyRelease.reset();
        voice.pressureCurve={{Beat(),20./127,true}};voice.brightnessCurve={{Beat(),80./127,true}};pattern.notes.push_back(voice);
        auto master=[&](Beat at,unsigned lane,unsigned value,bool brightness){pattern.masterExpression.push_back({newId(),at,channel,lane,value/127.,brightness});};
        master(Beat(),2,72,false);master(Beat(),2,100,true);master(Beat(1),2,96,false);master(Beat(1),2,33,true);
        master(Beat(9,4),2,16,false);master(Beat(9,4),2,127,true);master(Beat(11,4),2,64,false);master(Beat(11,4),2,0,true);
        master(Beat(),11,40,false);master(Beat(),11,96,true);
        pattern.midiControls.push_back({"member-cc74",Beat(2),channel,2,74,50,false});
        pattern.midiControls.push_back({"manager-reset",Beat(5,2),channel,2,121,0,false});
        if(pedalTail){pattern.midiControls.push_back({"manager-pedal-on",Beat(1,2),channel,2,pedalCc,127,false});pattern.midiControls.push_back({"manager-pedal-off",Beat(3),channel,2,pedalCc,0,false});}
        std::stable_sort(pattern.masterExpression.begin(),pattern.masterExpression.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
        std::stable_sort(pattern.midiControls.begin(),pattern.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
        const unsigned offset=view==2?720:0,cycles=view==1?2:1;
        if(view==1){manager.clips[0].repeat=true;manager.clips[0].loopLength=Beat(4);manager.clips[0].length=Beat(8);}
        if(view==2){manager.clips[0].sourceOffset=Beat(3,4);manager.clips[0].length=Beat(5,2);}
        const auto filename=run+"-manager-"+std::to_string(pedalCc)+"-"+std::to_string(view)+".mid";
        const auto before=manager;exportMidi(manager,root/filename,&report);check(manager==before && report.completed && report.notes==2*cycles && report.ports==cycles,"Manager wire report or source changed");
        nlohmann::json snapshots=nlohmann::json::array();
        for(unsigned cycle=0;cycle<cycles;++cycle){const auto base=cycle*3840;
            for(auto sample:{std::array<unsigned,3>{offset,72,82},{960,96,15},{1440,110,89},{1920,110,19},{2160,110,113},{2400,pedalTail?0u:110u,pedalTail?64u:50u},{2640,pedalTail?64u:110u,0}})
                snapshots.push_back({{"tick",base+sample[0]-offset},{"port",cycle},{"pressure",sample[1]},{"brightness",sample[2]}});
        }
        const auto encoded=read(root/filename);
        for(const auto &snapshot:snapshots){unsigned pressure=0,brightness=64,otherPressure=0,otherBrightness=64;
            for(const auto &event:encoded){if(event.port!=snapshot["port"].get<unsigned>() || event.tick>snapshot["tick"].get<unsigned>())continue;
                if(event.status==0xd2)pressure=event.data[0];if(event.status==0xb2 && event.data[0]==74)brightness=event.data[1];
                if(event.status==0xdb)otherPressure=event.data[0];if(event.status==0xbb && event.data[0]==74)otherBrightness=event.data[1];}
            check(pressure==snapshot["pressure"] && brightness==snapshot["brightness"] && otherPressure==40 && otherBrightness==112,"Manager/member composition or lane isolation mismatch");
        }
        expected["managerCases"].push_back({{"file",filename},{"pedalTail",pedalTail},{"offset",offset},{"cycles",cycles},{"snapshots",snapshots},{"polyphony",false}});
        if(!pedalTail && view==0)for(bool reverse:{false,true}){
            auto poly=manager;auto extra=poly.patterns[0].notes[0];extra.id="shared-member-voice";extra.pitch.value=880;poly.patterns[0].notes.push_back(extra);
            poly.patterns[0].masterExpression.push_back({"simultaneous-manager-pressure",Beat(3,2),channel,2,64./127,false});
            poly.patterns[0].masterExpression.push_back({"simultaneous-manager-brightness",Beat(3,2),channel,2,33./127,true});
            std::stable_sort(poly.patterns[0].masterExpression.begin(),poly.patterns[0].masterExpression.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            if(reverse)std::reverse(poly.patterns[0].notes.begin(),poly.patterns[0].notes.end());
            const auto polyFilename=run+(reverse?"-manager-poly-reversed.mid":"-manager-poly-forward.mid");const auto prior=poly;
            exportMidi(poly,root/polyFilename,&report);check(poly==prior && report.notes==3,"Same-frame manager/member polyphony rejected or changed source");
            expected["managerCases"].push_back({{"file",polyFilename},{"pedalTail",false},{"offset",0},{"cycles",1},{"snapshots",snapshots},{"polyphony",true}});
        }
    }
    // Different member values can share a wire channel only while their combined
    // expressions agree. Removing saturation must reject, never silently merge.
    for(bool brightness:{false,true}){
        auto shared=fixture();auto &pattern=shared.patterns[0];pattern.midiCaptureId.clear();pattern.midiControls.clear();pattern.notes.clear();
        pattern.midiSysEx={{"shared-sysex",Beat(7,2),shared.channels[0].id,{0xf0,0x7d,78,0xf7},0,{}}};
        pattern.masterExpression={{"shared-manager",Beat(),shared.channels[0].id,2,brightness?1.:96./127,brightness}};
        for(unsigned i=0;i<2;++i){Note note;note.id="shared-voice"+std::to_string(i);note.channelId=shared.channels[0].id;note.midiChannel=2;note.duration=Beat(3);note.pitch.value=i?880:440;
            (brightness?note.brightnessCurve:note.pressureCurve)={{Beat(),(brightness?(i?110.:100.):(i?70.:31.))/127,true}};pattern.notes.push_back(note);}
        exportMidi(shared,path(brightness?"-manager-clamped-brightness.mid":"-manager-clamped-pressure.mid"),&report);check(report.notes==2,"Compatible combined expression rejected");
        pattern.masterExpression.push_back({"unmask-members",Beat(2),shared.channels[0].id,2,brightness?64./127:16./127,brightness});
        rejected(shared,brightness?"-manager-conflicting-brightness.mid":"-manager-conflicting-pressure.mid","compatible expression");
        pattern.masterExpression.pop_back();pattern.midiControls.push_back({"unmask-reset",Beat(2),shared.channels[0].id,2,121,0,false});
        rejected(shared,brightness?"-manager-reset-conflicting-brightness.mid":"-manager-reset-conflicting-pressure.mid","compatible expression");
    }
    std::ofstream(root/"latest.json")<<expected.dump(2)<<'\n';
    std::cout<<"PASS source-preserving SysEx SMF, shared CC/Program/note order, decoded microtonal Hz, original channels, prefix/repeat port isolation, 16 KiB payload and "<<failures<<" transactional rejection cases; no SDK loaded\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
