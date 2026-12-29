// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiImport.h"
#include "project/MidiClipWriter.h"
#include "project/MidiTuning.h"
#include "project/Export.h"
#include "project/MidiTuningBundle.h"
#include "project/KeyboardMappingFile.h"
#include <miniz.h>
#include "core/NotePitchCurve.h"
#include "core/ExternalTuning.h"
#include "core/TuningPresets.h"
#include <iostream>
#include <sstream>

using namespace cw;
static void check(bool condition,const char *message) {
    if (!condition) throw std::runtime_error(message);
}
static std::vector<Note> notes(const ImportedMidi &midi) {
    std::vector<Note> out;
    for (const auto &track : midi.tracks) for (const auto &source : track.notes)
        out.push_back(importedMidiNote(source,midi.division,"piano"));
    std::ranges::stable_sort(out,{},[](const Note &note) {
        return std::pair{note.start.value(),note.pitch.value*1200.+notePitchCurveAt(note,0)};
    });
    return out;
}
static ImportedMidi fileWithTracks(const std::filesystem::path &root,
                                   const std::vector<std::vector<unsigned char>> &tracks) {
    const auto path=root/("controls-"+newId()+".mid");
    std::ofstream stream(path,std::ios::binary);
    const unsigned char header[]{'M','T','h','d',0,0,0,6,0,static_cast<unsigned char>(tracks.size()>1),
                                 0,static_cast<unsigned char>(tracks.size()),1,0xe0};
    stream.write(reinterpret_cast<const char *>(header),sizeof(header));
    for(const auto &track:tracks){
        check(track.size()<256,"Test track too large");
        stream.write("MTrk\0\0\0",7);
        stream.put(char(track.size()));
        stream.write(reinterpret_cast<const char *>(track.data()),track.size());
    }
    stream.close();
    return readMidiFile(path);
}

static std::map<std::string,std::string> readBundle(const std::filesystem::path &path){
    std::ifstream stream(path,std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(stream)),{});
    mz_zip_archive zip{};
    check(mz_zip_reader_init_mem(&zip,bytes.data(),bytes.size(),0),"invalid MIDI zip");
    struct Close {mz_zip_archive *zip;~Close(){mz_zip_reader_end(zip);}} close{&zip};
    std::map<std::string,std::string> entries;
    for(unsigned i=0;i<mz_zip_reader_get_num_files(&zip);++i){
        mz_zip_archive_file_stat stat{};
        check(mz_zip_reader_file_stat(&zip,i,&stat) && stat.m_uncomp_size<1048576,"bad ZIP entry");
        auto &text=entries[stat.m_filename];
        text.resize(std::size_t(stat.m_uncomp_size));
        check(mz_zip_reader_extract_to_mem(&zip,i,text.data(),text.size(),0),"bad ZIP entry CRC");
    }
    return entries;
}
static ImportedMidi bundledScore(const std::filesystem::path &root,const std::map<std::string,std::string> &files){
    const auto path=root/(newId()+".mid");
    std::ofstream(path,std::ios::binary)<<files.at("score.mid");
    return readMidiFile(path);
}
static void testTuningBends(const std::filesystem::path &root){
    Document d;
    d.edo=17;
    d.clips.front().length=Beat(7);
    auto &p=d.patterns.front();
    constexpr double step=1200./17.;
    for(int i=0;i<7;++i){
        const auto cents=-900.+(i==1?17:1)*step+(i==2?15.:0.);
        p.notes.push_back({newId(),Beat(i),Beat(1),Pitch::relative(cents),.6,"piano"});
    }
    p.notes[3].pitchCurve={{Beat{},90.},{Beat(1,2),-50.}};
    p.notes[4].glideCents=350.;p.notes[4].glideBeats=.5;
    p.notes[5].slide=NoteSlide{p.notes[6].id,AutomationShape::Linear};
    p.notes[6].pitch=Pitch::relative(-900.+5.*step);
    const auto plain=root/(newId()+".mid");
    exportMidi(d,plain);
    const auto ordinary=readMidiFile(plain);
    const auto normal=notes(ordinary);
    check(normal.size()==6 && std::abs(normal[0].pitch.value*1200.+900.-step)<.03,
          "standalone MIDI lost its tuning");
    for(bool preserve:{false,true}){
        if(preserve)p.midiControls.push_back({newId(),Beat{}, "piano",0,122,127,false});
        const auto path=root/(newId()+".zip");
        MidiExportReport report;
        exportMidiBundle(d,path,{},{},&report);
        const auto entries=readBundle(path);
        auto scale=parseScala(entries.at("1.scl"));
        scale.keyboardMapping=parseKeyboardMapping(entries.at("1.kbm"));
        const midi_import::KeyTuning tuning(scale);
        const auto score=bundledScore(root,entries);
        check(report.sourceChannelsPreserved==preserve && report.maximumPitchErrorCents<.03,
              "incorrect mapped bend range or pitch error");
        std::map<unsigned,ImportedMidi::Note> starts;
        for(const auto &track:score.tracks)for(const auto &n:track.notes)
            starts.emplace(unsigned(n.start/score.division),n);
        check(starts.size()==6 && report.notes==6,"slide retriggered or lost notes");
        for(unsigned i=0;i<6;++i){
            const auto &n=starts.at(i);
            check(n.key==(i==1?77:61),"mapped attack key changed with trajectory");
            const double initial=i==2?15.:i==3?90.:0.;
            check(std::abs(n.cents-initial)<.03,"static tuning was doubled or a performance bend was lost");
            const auto restored=importedMidiNote(n,score.division,"piano",true,&tuning);
            const auto delta=1200.*std::log2(restored.pitch.hz(440.)/p.notes[i].pitch.hz(440.));
            check(!restored.muted && std::abs(delta-(i==3?90.:0.))<.03,"mapped pitch did not round trip");
            const double end=i==3?-50.:i==4?350.:i==5?4.*step:initial;
            check(std::abs(n.cents+notePitchCurveAt(restored,restored.duration.value())-end)<.05,
                  "mapped MIDI changed the end of a bend or slide");
        }
    }
    const auto fixed=root/(newId()+".zip");
    bool refused=false;
    try{exportMidiBundle(d,fixed,{2},{});}catch(const std::runtime_error &){refused=true;}
    check(refused && !std::filesystem::exists(fixed),"clipped a slide to a fixed bend range");

    // Both notes are sounding after the marker. The first must keep
    // its original 17-EDO key while the second uses the new 5/4 degree.
    p.midiControls.clear();
    p.notes={{newId(),Beat{},Beat(3),Pitch::relative(-900.+step),.6,"piano"},
             {newId(),Beat(1),Beat(1),Pitch::relative(-900.+1200.*std::log2(1.25)),.6,"piano"}};
    p.notes.front().pitchCurve={{Beat{},0.},{Beat(1),0.},{Beat(2),25.}};
    Marker change;
    change.id=newId();change.type="scale";change.scaleId="scala";change.at=Beat(1);
    change.midiUnisonKey=48;
    change.scaleGrid=PatternPitchGrid{parseScala("Two steps\n2\n5/4\n2/1\n"),12};
    d.markers.push_back(change);
    const auto held=root/(newId()+".zip");
    exportMidiBundle(d,held,{},{});
    const auto files=readBundle(held);
    const auto score=bundledScore(root,files);
    unsigned attacks=0;
    for(const auto &track:score.tracks)for(const auto &n:track.notes){
        ++attacks;
        check(n.cents==0.,"a change of tuning altered a mapped onset");
        if(n.start==0)
            check(n.key==61 && n.end==3*score.division && !n.pitch.empty() &&
                  std::abs(n.pitch.back().cents-25.)<.03,"held note lost its original tuning or later bend");
        else
            check(n.key==49 && n.start==score.division && n.pitch.empty(),"new tuning not used at the marker");
    }
    check(attacks==2 && files.contains("2.kbm"),"held note retriggered or scale switch lost");
}
static void testTuningBundle(const std::filesystem::path &root){
    Document d;
    d.channels.push_back(d.channels.front());d.channels.back().id="other";d.channels.back().name="Second";
    auto &p=d.patterns.front();
    p.notes={{newId(),Beat(1),Beat(1,2),Pitch::relative(-900.),.6,"piano"},
             {newId(),Beat(2),Beat(1,2),Pitch::relative(-600.),.6,"other"}};
    auto &clip=d.clips.front();clip.length=Beat(5);clip.repeat=true;clip.loopLength=Beat(3);clip.sourceOffset=Beat(1);
    Marker a;
    a.id=newId();a.type="scale";a.scaleId="scala";a.label="Global \u5f8b\u5236";
    a.scaleGrid=PatternPitchGrid{parseScala("Four notes\n4\n15/16\n5/4\n7/4\n2/1\n"),12};
    a.midiUnisonKey=55;
    d.markers.push_back(a);
    a.id=newId();a.at=Beat(1);a.scaleGrid->scale=parseScala("Major\n3\n5/4\n3/2\n2/1\n");
    a.midiUnisonKey.reset();
    a.scaleGrid->scale.keyboardMapping=parseKeyboardMapping("3\n3\n121\n60\n60\n256\n3\n0\nx\n2\n");
    d.markers.push_back(a);
    a.id=newId();a.label="Local";a.patternId=p.id;a.channelId="piano";a.at=Beat(1,2);
    d.markers.push_back(a);
    a.id=newId();a.at=Beat(3);a.scaleGrid->scale=parseScala("Alternate\n2\n3/2\n3/1\n");
    d.markers.push_back(a);
    auto additional=p;additional.id=newId();additional.name="Pattern 2";
    for(auto &note:additional.notes)note.id=newId();
    additional.pitchGrid=PatternPitchGrid{TuningScale{},17};
    auto scoped=clip;scoped.id=newId();scoped.patternId=additional.id;scoped.channelScoped=true;
    scoped.channelId="other";scoped.start=Beat(5);scoped.repeat=false;scoped.length=Beat(3);
    d.patterns.push_back(additional);d.clips.push_back(scoped);
    const auto original=d;
    const auto midi=root/(newId()+".mid");
    exportMidi(d,midi);
    std::ifstream stream(midi,std::ios::binary);
    const std::string reference((std::istreambuf_iterator<char>(stream)),{});
    for(auto format:{MidiTuningFormat::Scala,MidiTuningFormat::SonicWeave,MidiTuningFormat::AnaMark}){
        auto path=root/(newId()+".zip");MidiExportReport report;
        exportMidiBundle(d,path,{},{format,true},&report);
        auto entries=readBundle(path);
        check(d==original && report.completed && entries.at("score.mid")!=reference,"archive used standalone MIDI keys");
        auto &txt=entries.at("timing.txt");
        check(std::ranges::all_of(txt,[](unsigned char c){return c<128;}) &&
              txt.find("Global \\u5f8b\\u5236")!=std::string::npos,"timing.txt must use English and escape non-ASCII names");
        check(entries.size()==8 && txt.find("0\t2\t0\t1920\t")!=std::string::npos &&
             txt.find("3\t5\t2880\t4800\t")!=std::string::npos && txt.find("Pattern 2\tSecond")!=std::string::npos &&
             txt.find("Pattern 2\tUpright")==std::string::npos,"wrong trimmed, repeated or scoped tuning intervals");
        std::map<std::string,TuningScale> scales;
        for(int i=1;i<=3;++i){
            const auto name=std::to_string(i);
            auto scale=format==MidiTuningFormat::Scala?parseScala(entries.at(name+".scl")):
                format==MidiTuningFormat::AnaMark?parseAnaMarkTun(entries.at(name+".tun")):
                                                  parseSonicWeaveInterchange(entries.at(name+".swi"));
            scale.keyboardMapping=parseKeyboardMapping(entries.at(name+".kbm"));
            if(i==1)check(std::abs(*mappedKeyHz(scale,60)-440.*std::exp2(-900./1200.)*2.*15./16.)<1.e-7,"degree/octave anchor lost");
            if(i==2)check(!mappedKeyHz(scale,61) && !mappedKeyHz(scale,122) &&
                          std::abs(*mappedKeyHz(scale,62)-384.)<1.e-8,"mapped keys or holes changed");
            if(i==3)check(std::abs(*mappedKeyHz(scale,62)-440.*std::exp2(-900./1200.)*3.)<1.e-7,"non-octave period lost");
            scales.emplace(name+".kbm",std::move(scale));
        }
        const auto score=bundledScore(root,entries);
        std::map<std::tuple<std::uint64_t,unsigned,unsigned,unsigned>,std::string> routes;
        std::istringstream rows(txt.substr(txt.find("[Note mappings]")));
        std::string line;
        std::getline(rows,line);std::getline(rows,line);
        while(std::getline(rows,line) && !line.empty()){
            std::istringstream row(line);
            std::uint64_t tick;unsigned port,channel,key,index;std::string file,kbm;
            check(bool(row>>tick>>port>>channel>>key>>file>>kbm>>index),"malformed MIDI tuning route");
            routes.emplace(std::tuple{tick,port,channel,key},kbm);
        }
        check(routes.size()==5 && report.notes==5,"missing or extraneous note mappings");
        for(const auto &track:score.tracks)for(const auto &n:track.notes){
            const auto &kbm=routes.at({n.start,n.port,n.channel+1,n.key});
            const auto hz=mappedKeyHz(scales.at(kbm),n.key);
            const bool piano=n.start==0 || n.start==3*score.division;
            const double expected=piano?-900.:-600.;
            check(hz && std::abs(1200.*std::log2(*hz/440.)+n.cents-expected)<.05,
                  "MIDI note and matching keyboard file disagree");
        }
        bool refused=false;
        try{exportMidiBundle(d,path,{},{});}catch(const std::exception &){refused=true;}
        check(refused && readBundle(path)==entries,"overwrote existing ZIP");
    }
    auto noKbm=root/(newId()+".zip");
    exportMidiBundle(d,noKbm,{},{MidiTuningFormat::Scala,false});
    check(readBundle(noKbm).size()==5,"unexpected KBM when disabled");
    for(auto mode:{MidiFileFormat::Mts,MidiFileFormat::MtsBulk}){
        const auto path=root/(newId()+".zip");
        exportMidiBundle(d,path,{0,mode},{});
        auto zip=readBundle(path);
        check(zip.at("score.mid")==readBundle(noKbm).at("score.mid") &&
              zip.at("timing.txt").find("No MTS tuning")!=std::string::npos,
              "MTS overrode an external tuning or KBM option changed MIDI keys");
    }
    Document inferred;
    inferred.patterns.front().notes={{newId(),Beat{},Beat(1),Pitch::relative(25.),.6,"piano"}};
    inferred.patterns.front().pitchGrid=PatternPitchGrid{TuningScale{},17};
    auto preset=root/(newId()+".zip");
    exportMidiBundle(inferred,preset,{},{});
    auto presetFiles=readBundle(preset);
    check(parseScala(presetFiles.at("1.scl")).intervals.size()==17 && presetFiles.size()==4,"missing default Pattern tuning");
    std::atomic<bool> stop{true};
    auto cancelled=root/(newId()+".zip");MidiExportReport report;
    try{exportMidiBundle(d,cancelled,{},{},&report,&stop);}catch(const std::exception &){}
    check(!report.completed && !std::filesystem::exists(cancelled),"cancelled archive was published");
}
static void testKeyTuning(){
    check(parseMappingFile(R"({"keyboardMapping":{"size":2,"firstKey":0,"lastKey":127,"middleKey":60,"referenceKey":60,"referenceHz":256,"formalOctave":2,"degrees":[0,null]}})")==parseKeyboardMapping("2\n0\n127\n60\n60\n256\n2\n0\nx\n"),"JSON and KBM mappings disagree");
    // Deliberately non-octave with a negative degree and a bent onset.
    auto scale=parseScala("Three steps\n3\n5/4\n3/2\n3/1\n");
    const midi_import::KeyTuning keys(scale,57);
    ImportedMidi::Note source{0,480,3,56,101};
    source.cents=35.;
    source.pitch={{240,-20.}};
    for(bool fold:{false,true}){
        const auto note=importedMidiNote(source,480,"piano",fold,&keys);
        const auto cents=note.pitch.value*1200.;
        check(std::abs(cents+notePitchCurveAt(note,0)-(-900.-1200.+35.))<1e-8 &&
              std::abs(cents+notePitchCurveAt(note,.5)-(-900.-1200.+15.))<1e-8,
              "Scale remap lost a bend or used the wrong period below the middle key");
    }
    // Key 62 is degree 2 at 333 Hz. The reference is not the unison.
    scale.keyboardMapping=parseKeyboardMapping("3\n55\n70\n60\n62\n333.0\n3\n0\nx\n2\n");
    const midi_import::KeyTuning kbm(scale);
    check(std::abs(kbm.pitch(60,0)->hz(442.)-222.)<1e-8 &&
          std::abs(kbm.pitch(62,0)->hz(432.)-333.)<1e-8 &&
          std::abs(kbm.pitch(63,0)->hz(432.)-666.)<1e-8,"KBM slots, reference or formal octave ignored");
    for(unsigned key:{54u,61u,71u}){
        source.key=key;
        const auto note=importedMidiNote(source,480,"piano",true,&kbm);
        check(note.muted && note.duration==Beat(1) && note.pitchCurve.size()==2,
              "A KBM gap must preserve the original note silently");
    }
    source.key=62;
    const auto mapped=importedMidiNote(source,480,"piano",true,&kbm);
    check(!mapped.muted && std::abs(mapped.pitch.hz(445.)-333.*std::exp2(35./1200.))<1e-8,
          "A mapped key lost its absolute pitch or pitch bend");
    const midi_import::KeyTuning tun(parseAnaMarkTun("[Functional Tuning]\nInitEqual = (69, 432.0)\n"));
    check(std::abs(tun.pitch(69,0)->hz(450.)-432.)<1e-7,"AnaMark reference ignored");
    const midi_import::KeyTuning swi(parseSonicWeaveInterchange("\"Ratio test\"\n1 = [1 8>@Hz.2\n[-1 1>\n[1>\n"));
    check(std::abs(swi.pitch(61,0)->hz(450.)-384.)<1e-7,"SWI absolute unison ignored");
}
static void testMidiClip(const std::filesystem::path &root) {
    const auto path=root/(newId()+".midi2");
    MidiClipWriter writer;
    writer.begin();
    writer.timing(0,{0xff,0x51,3,7,161,32});
    writer.timing(0,{0xff,0x58,4,3,2,24,8});
    writer.channel(0,0,{0xb0,0,1});writer.channel(0,0,{0xc0,40});
    writer.send(0,0,midi2::sensitivity(0,12));
    writer.send(0,0,midi2::note79(0,40,.75,*midi2::pitch79(69.25)));
    writer.send(0,0,midi2::note(0,72,.5,true));
    writer.send(0,1,midi2::pitch(0,40,*midi2::pitchValue(60.12345)));
    writer.send(0,1,midi2::note(0,40,.5,true));
    writer.send(240,0,*midi2::bend(0,40,-.375,12));
    writer.send(360,0,midi2::pressure(0,40,.875));
    writer.send(480,0,midi2::control(0,64,127));
    writer.send(960,0,midi2::note(0,40,0,false));
    writer.send(960,0,midi2::note(0,72,0,false));
    writer.send(960,1,midi2::note(0,40,0,false));
    writer.send(960,0,midi2::detachAndReset(0,40));
    writer.send(960,0,midi2::note(0,40,.7,true));
    writer.send(1440,0,midi2::note(0,40,0,false));
    const auto &bytes=writer.finish();
    auto write=[&](std::size_t size){
        std::ofstream file(path,std::ios::binary|std::ios::trunc);
        file.write(reinterpret_cast<const char *>(bytes.data()),size);
    };
    write(bytes.size());
    const auto midi=readMidiFile(path);
    check(midi.division==960 && midi.tracks.size()==2 && midi.tempo.at(0)==120 &&
          midi.meters.at(0).numerator==3 && midi.meters.at(0).denominator==4,"Clip timing or groups");
    const auto &track=midi.tracks.front();
    check(track.notes.size()==3 && track.controls.size()==4 && track.controls[2].program &&
          track.controls[3].number==64 && track.controls[3].at==480,"Clip bank, program, pedal");
    const auto note=importedMidiNote(track.notes[0],960,"test",false);
    check(note.duration==Beat(1) && std::abs(note.pitch.value*1200-25.)<1e-7 &&
          std::abs(note.velocity-.75)<.00001 && std::abs(notePitchCurveAt(note,.3)+37.5)<1e-6 &&
          !note.pressureCurve.empty() && std::abs(note.pressureCurve.back().value-.875)<1e-7,"Clip Pitch 7.9, bend, velocity or pressure");
    check(track.notes[1].pitch.empty() && track.notes[2].cents==0 &&
          std::abs(midi.tracks[1].notes[0].cents-2012.345)<.00001,"Per-note/group isolation or reset");
    for(auto n:{bytes.size()-1,bytes.size()-20}) {
        write(n);
        bool rejected=false;
        try{(void)readMidiFile(path);}catch(const std::runtime_error &){rejected=true;}
        check(rejected,"Truncated MIDI Clip accepted");
    }
    std::cout<<"PASS MIDI 2.0 groups, pitch, pressure, velocity, program, timing and truncation\n";
}

static void testInitialBend(const std::filesystem::path &root){
    // Note On between two wheel events at tick zero, then a bend and a reset.
    const auto file=fileWithTracks(root,{{0,0xe0,0,96,0,0x90,63,100,0,0xe0,0,48,
        120,0xe0,0,32,120,0xb0,121,0,120,0x80,63,0,0,0xff,0x2f,0}});
    const auto &source=file.tracks[0].notes.front();
    const auto folded=importedMidiNote(source,file.division,"piano");
    const auto raw=importedMidiNote(source,file.division,"piano",false);
    check(std::abs(folded.pitch.value*1200+650)<1.e-8 && raw.pitch.value*1200==-600,
          "Same-tick bend did not use the last value at onset");
    check(notePitchCurveAt(folded,0)==0 && notePitchCurveAt(folded,.25)==-50 &&
          notePitchCurveAt(folded,.5)==50 && notePitchCurveAt(raw,0)==-50 &&
          notePitchCurveAt(raw,.25)==-100 && notePitchCurveAt(raw,.5)==0,"Incorrect onset-relative curve");
    for(double beat:{0.,.125,.25,.375,.5,.6})
        check(std::abs((folded.pitch.value-raw.pitch.value)*1200+
              notePitchCurveAt(folded,beat)-notePitchCurveAt(raw,beat))<1.e-8,"Folding changed playback");
    auto fractional=source;
    fractional.cents=0;
    fractional.pitch={{0,-1.54},{120,-2.54}};
    const auto example=importedMidiNote(fractional,file.division,"piano");
    check(std::abs(example.pitch.value*1200+601.54)<1.e-8 && notePitchCurveAt(example,0)==0 &&
          std::abs(notePitchCurveAt(example,.25)+1)<1.e-8,"Fractional bend was rounded");
    const auto original=importedMidiNote(fractional,file.division,"piano",false);
    check(original.pitch.value==raw.pitch.value && notePitchCurveAt(original,0)==-1.54 &&
          notePitchCurveAt(original,.25)==-2.54,"Disabled folding changed the original D# curve");
    fractional.pitch.erase(fractional.pitch.begin());
    check(importedMidiNote(fractional,file.division,"piano").pitch.value==raw.pitch.value,
          "A late bend moved the initial key");
    fractional.cents=-1.54;
    fractional.pitch.clear();
    const auto held=importedMidiNote(fractional,file.division,"piano",false);
    check(held.pitch.value==raw.pitch.value && notePitchCurveAt(held,0)==-1.54,
          "Disabled folding lost a bend inherited from an earlier note");
}

static void testPortPairing(const std::filesystem::path &root){
    const auto file=fileWithTracks(root,{{0,0x90,60,24,0,0xff,0x21,1,1,0,0x90,60,113,
        120,0x80,60,77,0,0xff,0x21,1,0,120,0x90,60,0,0,0xff,0x2f,0}});
    const auto &v=file.tracks[0].notes;
    check(v.size()==2 && v[0].port==1 && v[0].velocity==113 && v[0].end==120 &&
          v[1].port==0 && v[1].velocity==24 && v[1].end==240,"Note Off terminated the other MIDI port");
}

static void testControlImport(const std::filesystem::path &root){
    std::array<bool,16> enabled{};
    enabled[0]=true;
    const auto file=fileWithTracks(root,{
        {0,0xb0,0,0,0,32,5,0,7,72,0,10,96,0,11,88,0,64,127,0,66,127,0,67,127,
         0,74,64,0,1,52,0,101,0,0,100,0,0,6,12,0,38,50,0,0xe0,0,96,
         0,0xd0,32,60,0xa0,60,101,60,0xd0,64,60,0xb0,121,0,0,0xff,0x2f,0},
        {0,0xc0,4,0,0x90,60,101,0,0xc0,5,0,0x90,67,80,0,0x91,69,20,
         120,0x91,69,0,120,0x80,60,58,0,0x90,67,0,0,0xff,0x2f,0},
        {0,0xff,0x21,1,1,0,0xb0,10,0,0,0x90,60,54,120,60,0,0,0xff,0x2f,0},
        {0,0x90,64,100,120,64,0,0,0xff,0x2f,0}});
    const auto lanes=midi_import::lanes(file,0,enabled,false,true);
    check(lanes.size()==3 && lanes[0].notes.size()==2 && lanes[1].controls.size()==1 &&
          lanes[2].controls.size()==lanes[0].controls.size(),"SMF track or port routing leaked");
    const auto selected=midi_import::lanes(file,2,enabled,false,true);
    check(selected.size()==1 && selected.front().controls.size()==lanes[0].controls.size(),
          "Selecting the note track lost the shared controller track");
    const auto merged=midi_import::lanes(file,0,enabled,true,false);
    check(merged.size()==2 && merged.front().notes.size()==3 && merged.front().controls.size()==13,
          "Target import doubled controllers or overwrote instrument selection");
    Document d;
    auto &part=d.patterns.front();
    std::uint64_t order=0;
    midi_import::appendLane(part,lanes[0],file.division,"piano",0,order);
    midi_import::appendLane(part,lanes[1],file.division,"piano",1,order);
    midi_import::sortEvents(part);
    validate(d);
    const auto &a=part.notes[0],&b=part.notes[1],&c=part.notes[2];
    check(a.pitchCurve.size()==2 && std::abs(a.pitch.value*1200.+275)<1.e-8 &&
          notePitchCurveAt(a,.375)==-625 && c.pitchCurve.empty(),"Fractional RPN, CC121 or port bend lost");
    check(a.pressureCurve.size()==4 && b.pressureCurve.size()==3 && c.pressureCurve.empty() &&
          a.pressureCurve[0].value==32./127 && a.pressureCurve[1].at==Beat(1,8) &&
          a.pressureCurve[1].value==101./127 && b.pressureCurve[1].value==64./127 &&
          a.pressureCurve.back().value==0 && a.pressureCurve.front().stepToNext,
          "Channel or polyphonic pressure was lost or applied to the wrong key");
    check(a.midiKeyRelease && a.midiKeyRelease->velocity==58 && !a.midiKeyRelease->zeroVelocityNoteOn &&
          b.midiKeyRelease && b.midiKeyRelease->zeroVelocityNoteOn,"Physical release data missing");
    const auto pc=std::ranges::find_if(part.midiControls,[](const auto &e){
        return e.kind==MidiControlKind::ProgramChange && e.controller==5;
    });
    check(pc!=part.midiControls.end() && a.midiOrder<pc->order && pc->order<b.midiOrder &&
          pc->orderAt==a.start && a.midiCaptureId==part.midiCaptureId,"Same-tick program and notes reordered");
}

static void testTuningInference() {
    Document score;
    Pattern part;
    ImportedMidi midi;
    midi.tracks.resize(1);
    auto populate=[&](std::vector<double> cents) {
        part.notes.clear();
        for (double value : cents) {
            Note n; n.pitch=Pitch::relative(value-900.);n.duration=Beat(1);
            part.notes.push_back(n);
        }
    };
    auto infer=[&] {return inferMidiTuning(score,std::span(&part,1),midi).grid;};
    for (int n : {3,4,5,6,7,8,12,17,20,22,31,53,96,313,4096}) {
        std::vector<double> cents;
        for (int degree : {0,1,2,5}) cents.push_back(14.+1200.*degree/n);
        populate(cents);
        const auto g=infer();
        check(g && g->scale.mode=="edo" && g->edo==n &&
              std::abs(std::remainder(g->scale.rootCents+900.-14.,1200./n))<.01,
              "Measured shifted equal temperament changed grid or origin");
    }
    midi.tracks[0].tuningText="12-EDO";
    populate({0.,1200./17.,2400./17.,3600./17.});
    auto inferred=infer();
    check(inferred && inferred->edo==17,"A conflicting text label displaced the sounding pitches");
    populate({0.,.15,.25});
    check(!infer(),"An isolated inflected unison claimed a full temperament");
    midi.tracks[0].tuningText="adaptive";
    populate({0.,137.33,482.1});
    check(!infer(),"An adaptive performance was assigned a fixed scale");
    midi.tracks[0].tuningText.clear();
    for (const auto &p : tuningPresets()) {
        if (!p.midiInference) continue;
        auto c=scaleCents(p.scale);c.pop_back();populate(std::move(c));
        const auto g=infer();
        check(g && g->scale.intervals==p.scale.intervals,"Historical temperament was projected onto the wrong grid");
    }
    populate({0.,0.,0.,0.});
    for (std::size_t i=0;i<part.notes.size();++i) {
        part.notes[i].midiChannel=unsigned(i);
        part.masterPitch.push_back({newId(),Beat{},part.notes[i].channelId,unsigned(i),1200.*i/17.});
    }
    inferred=infer();
    check(inferred && inferred->edo==17,"Stepped manager pitch was omitted from tuning evidence");
}
int main(int argc,char **argv) try {
    testKeyTuning();
    testTuningInference();
    using Group=HistoricalTuningGroup;
    const auto historical=[&](const char *name,Group group) {
        const auto &presets=tuningPresets();
        const auto preset=std::ranges::find(presets,std::string(name),&TuningPreset::name);
        check(preset!=presets.end() && preset->historicalGroup==group,"Historical preset missing from its group");
        auto cents=scaleCents(preset->scale);
        check(cents.size()==13 && cents.front()==0 && cents.back()==1200. &&
              std::ranges::is_sorted(cents),"Historical preset did not produce a chromatic octave");
        return cents;
    };
    const auto vallotti=historical("Vallotti (modern circulating)",Group::Well);
    const auto young=historical("Young II",Group::Well);
    check(std::abs(vallotti[1]-94.135)<.001 && std::abs(vallotti[5]-501.955)<.001 &&
          std::abs(young[1]-90.225)<.001 && std::abs(young[5]-498.045)<.001,
          "Young and Vallotti must have different C-root chromatic grids");
    const auto kirnberger=historical("Kirnberger III",Group::Well);
    check(std::abs(kirnberger[4]-1200.*std::log2(5./4))<1e-8,"Kirnberger III must have a pure C-E");
    const auto salinas=historical("Salinas (third-comma meantone, Eb-G#)",Group::Renaissance);
    check(std::abs(salinas[3]-1200.*std::log2(6./5))<1e-8,"Salinas must have a pure C-Eb");
    const auto fifth=historical("Fifth-comma meantone (Eb-G#)",Group::Meantone);
    const auto sixth=historical("Sixth-comma meantone (Eb-G#)",Group::Meantone);
    check(std::abs(fifth[7]-697.6537)<.0001 && std::abs(sixth[7]-698.3706)<.0001,
          "Meantone generator differs from the reference");
    historical("Werckmeister IV",Group::Baroque);
    historical("Kellner (Bach-inspired, 1975)",Group::Baroque);
    check(argc>=2,"Output directory required");
    const auto root=std::filesystem::path(argv[1]);
    std::filesystem::create_directories(root);
    testTuningBundle(root);
    testTuningBends(root);
    testInitialBend(root);
    testMidiClip(root);
    testPortPairing(root);
    testControlImport(root);
    // Port 0's RPN range and bends are in a different track from its notes.
    // Port 1 reuses MIDI channel 1 with an independent bend state.
    const auto fixture=root/("pitch-import-"+newId()+".mid");
    const std::vector<unsigned char> first{
        0,0xb0,101,0,0,0xb0,100,0,0,0xb0,6,12,0,0xe0,0,96,
        0x83,0x60,0xe0,0,64,0,0xff,0x2f,0};
    const std::vector<unsigned char> second{
        0,0x90,60,100,0,0x90,61,90,0,0x80,61,0,
        0x87,0x40,0x90,60,70,0,0x80,60,0,0,0x90,60,0,0,0xff,0x2f,0};
    const std::vector<unsigned char> third{
        0,0xff,0x21,1,1,0,0xe0,0,48,0,0x90,64,100,
        0x87,0x40,0x80,64,0,0,0xff,0x2f,0};
    std::ofstream stream(fixture,std::ios::binary);
    const unsigned char header[]{'M','T','h','d',0,0,0,6,0,1,0,3,1,0xe0};
    stream.write(reinterpret_cast<const char *>(header),sizeof(header));
    for (const auto &track : {first,second,third}) {
        const auto size=unsigned(track.size());
        const unsigned char head[]{'M','T','r','k',0,0,static_cast<unsigned char>(size>>8),static_cast<unsigned char>(size)};
        stream.write(reinterpret_cast<const char *>(head),sizeof(head));
        stream.write(reinterpret_cast<const char *>(track.data()),track.size());
    }
    stream.close();
    const auto imported=readMidiFile(fixture);
    check(imported.tracks[1].notes.size()==1 && imported.tracks[1].notes.front().velocity==100 &&
          imported.tracks[1].notes.front().end==960,"A simultaneous note-off created a phantom note or closed the wrong onset");
    const auto a=importedMidiNote(imported.tracks[1].notes.front(),imported.division,"piano");
    const auto b=importedMidiNote(imported.tracks[2].notes.front(),imported.division,"piano");
    check(a.pitch.value*1200.==-300 && a.pitchCurve.size()==2,"Cross-track bend range was lost at note onset");
    check(notePitchCurveAt(a,.5)==0 && notePitchCurveAt(a,1)==-600,"Bend step became a ramp or was applied twice");
    check(std::abs(b.pitch.value*1200.+550)<1.e-8 && b.pitchCurve.empty(),"Independent MIDI ports shared bend state");
    const auto source=argc>=3 ? readMidiFile(argv[2]) : imported;
    const auto before=notes(source);
    auto document=demoDocument();
    document.channels.resize(1); document.channels[0].id="piano";
    document.patterns.resize(1); document.clips.resize(1);
    auto &pattern=document.patterns.front();
    pattern.notes=before;
    pattern.masterPitch.clear(); pattern.midiControls.clear();
    auto &clip=document.clips.front();
    clip.patternId=pattern.id;clip.channelId.clear();clip.repeat=false;clip.start=Beat{};
    double end=0;
    for (const auto &note : before)end=std::max(end,note.start.value()+note.duration.value());
    clip.length=Beat::fromDouble(end+1);
    const auto output=root/("microtonal-roundtrip-"+newId()+".mid");
    MidiExportReport report;
    exportMidi(document,output,&report);
    const auto after=notes(readMidiFile(output));
    check(report.completed && before.size()==after.size(),"MIDI roundtrip lost notes");
    double worst=0; unsigned micro=0;
    for (std::size_t i=0;i<before.size();++i) {
        const auto &x=before[i],&y=after[i];
        check(std::abs(x.start.value()-y.start.value())<=1./960.+1.e-8,"MIDI roundtrip moved note starts");
        check(std::abs(x.duration.value()-y.duration.value())<=2./960.+1.e-8,"MIDI roundtrip moved note ends");
        micro+=std::abs(std::remainder(x.pitch.value*1200.,100.))>.1;
        for (double fraction : {0.,.125,.5,.875}) {
            const double at=x.duration.value()*fraction;
            worst=std::max(worst,std::abs((x.pitch.value-y.pitch.value)*1200.+notePitchCurveAt(x,at)-notePitchCurveAt(y,at)));
        }
    }
    check(worst<.1,"MIDI export/import lost microtonal cents");
    std::cout<<before.size()<<" notes, "<<micro<<" microtonal onsets, maximum pitch error "<<worst<<" cents\n";
    std::cout<<output.string()<<'\n';
    return 0;
} catch (const std::exception &error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
