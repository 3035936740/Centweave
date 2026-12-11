// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiImport.h"
#include "project/MidiTuning.h"
#include "project/Export.h"
#include "core/NotePitchCurve.h"
#include "core/TuningPresets.h"
#include <iostream>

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
