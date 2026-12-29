#include "RasterToneFixtures.h"
#include "analysis/Spectrum.h"
#include "analysis/Oscilloscope.h"
#include "app/PluginPitchProbe.h"
#include "plugins/Vst3ModulePath.h"
#include "analysis/SpectralResynthesis.h"
#include "core/MidiRecordingClock.h"
#include "core/NoteCurveEdit.h"
#include "core/NotePitchCurve.h"
#include "core/ChannelEdit.h"
#include "plugins/WorkerOutputLayout.h"
#include <clap/ext/note-ports.h>
#include "plugins/MainThreadTasks.h"
#include "project/RecoveryWriter.h"
#include "plugins/OutputRouting.h"
#include "plugins/Vst3ComponentHandler.h"
#include "plugins/NativeEditor.h"
#include "plugins/Vst3PlugFrame.h"
#include "plugins/ParameterFeedback.h"
#include "plugins/Vst3ParameterChanges.h"
#define NOMINMAX
#include <windows.h>
#include <thread>
#undef near
#undef far
#include "core/ScalaExport.h"
#include "core/PluginAutomationTarget.h"
#include "core/PluginAutomationTake.h"
#include "core/EffectAutomationTarget.h"
#include "plugins/PluginEventClock.h"
#include "core/AutomationEdit.h"
#include "ui/AutomationCurveDrawing.h"
#include "core/TuningPresets.h"
#include "core/Paths.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AssetLibrary.h"
#include "core/Localization.h"
#include "core/Model.h"
#include "core/MidiInput.h"
#include "core/MidiInputDispatch.h"
#include "core/MidiControlInput.h"
#include "core/MidiTakeRecorder.h"
#include "core/NoteQuantize.h"
#include "core/NoteTranspose.h"
#include "core/NoteVelocity.h"
#include "core/NoteDuplicate.h"
#include "core/NotePaste.h"
#include "core/NoteTimeTransform.h"
#include "engine/AudioEngine.h"
#include "engine/AudioRecorder.h"
#include "instruments/rastertone/RasterInstrument.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/sf2/Sf2AssetIdentity.h"
#include "../tools/RealtimeAllocationTrace.h"
#include "mixer/BusEffects.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginAutomationOrigin.h"
#include "plugins/Vst2Mpe.h"
#include "plugins/Vst3StatePolicy.h"
#include "plugins/Vst3ProcessingPolicy.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include "project/ResourceRelink.h"
#include <chrono>
#include <complex>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <numbers>
#include <sndfile.h>
#include <thread>
#include <unordered_set>
using namespace cw;
// Instrument voices reach the mix at +12.04 dB. Raw audio clips bypass this gain.
static_assert(Note::velocityPlaybackGain==4.);
static int failures = 0;
static std::string selectedCase;
static unsigned selectedMatches=0;
void check(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}
void near(double actual, double expected, double tolerance, const char *message) {
    check(std::abs(actual - expected) <= tolerance, message);
}
void test(const char *name, std::function<void()> f) {
    if(!selectedCase.empty()){if(selectedCase!=name)return;++selectedMatches;}
    try {
        f();
        std::cout << "PASS " << name << "\n";
    } catch (const std::exception &e) {
        ++failures;
        std::cerr << "FAIL " << name << ": " << e.what() << "\n";
    }
}
template <class F> void rejects(F f) {
    bool caught = false;
    try {
        f();
    } catch (const std::exception &) {
        caught = true;
    }
    check(caught, "Expected rejection");
}
std::vector<float> sound(Sf2Instrument &s, int frames = 48000) {
    std::vector<float> output(size_t(frames) * 2);
    s.render(output.data(), frames);
    return output;
}
double frequency(const std::vector<float> &samples, int start = 6000, int end = 42000, double sampleRate = 48000) {
    std::vector<double> crossings;
    for (int i = start; i < end; ++i) {
        double a = samples[2 * (i - 1)], b = samples[2 * i];
        if (a < 0 && b >= 0)
            crossings.push_back(i - 1 - a / (b - a));
    }
    check(crossings.size() > 20, "Too few sine crossings");
    return sampleRate * (crossings.size() - 1) / (crossings.back() - crossings.front());
}
double spectral(const std::vector<float> &a, double hz, int first = 12000, int count = 24000) {
    std::complex<double> sum{};
    for (int n = 0; n < count; ++n) {
        double phase = -2 * std::numbers::pi * hz * (n + first) / 48000;
        sum += double(a[size_t(n + first) * 2]) *
               std::complex<double>(std::cos(phase), std::sin(phase));
    }
    return std::abs(sum) / count;
}
#include "StreamingTests.h"
#include "RecordingRecoveryTests.h"
#include "InputMonitoringTests.h"
#include "LatencyCalibrationTests.h"
#include "PunchRecordingTests.h"
#include "RecordingPostrollTests.h"
#include "MidiLoopRecordingTests.h"
#include "PlaybackCompilerTests.h"
#include "LiveNoteEditTests.h"
#include "SourceSwapTests.h"
#include "NativeSourceSwapTests.h"
#include "IsolatedLiveControlsTests.h"
#include "CallbackTimingTests.h"
#include "PluginPitchTestCases.h"
#include "PluginDirectPlaybackTests.h"
int main(int argc, char **argv) {
    if (argc < 3)
        return 2;
    std::filesystem::path piano = argv[1], out = argv[2];
    if(argc>3 && std::string(argv[3])=="--case"){
        if(argc!=5 || !*argv[4])return 2;
        selectedCase=argv[4];
    }
    std::filesystem::create_directories(out);
    if(argc>3 && std::string(argv[3])=="--recording-recovery-only"){recordingRecoveryTests(out);return failures?1:0;}
    if(argc>3 && std::string(argv[3])=="--latency-only"){latencyCalibrationTests(out);return failures?1:0;}
    auto sine = std::filesystem::path(CW_SOURCE_DIR) / "tests/fixtures/calibrated-sine.sf2";
    if(argc>=5 && argc<=7 && std::string_view(argv[3])=="--real-controlled-source"){
        const bool isolatedOnly=argc==7 && std::string_view(argv[6])=="--loop-device-isolated";
        const bool device=isolatedOnly || (argc==7 && std::string_view(argv[6])=="--loop-device");
        if(argc==7 && !device && std::string_view(argv[6])!="--loop")return 2;
        realControlledSourceSwapTests(out,std::filesystem::absolute(argv[4]),
            argc>=6?std::filesystem::absolute(argv[5]):std::filesystem::path{},argc==7,device,isolatedOnly);
        return failures?1:0;
    }
    const auto inputPlugin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
    if(argc>3 && std::string(argv[3])=="--input-monitor-only"){inputMonitoringTests(sine,out,inputPlugin);return failures?1:0;}
    if(argc>3 && std::string(argv[3])=="--playback-compiler-only"){playbackCompilerTests(inputPlugin);return failures?1:0;}
    if(selectedCase.starts_with("MIDI loop folding "))midiLoopRecordingTests();
    if(selectedCase.starts_with("Builtin mixer automation ") || selectedCase.starts_with("Initial graph score "))
        playbackCompilerTests(inputPlugin);
    if(selectedCase.starts_with("SF2 controlled source ") || selectedCase.starts_with("Sampler controlled source "))
        sourceSwapTests(out,sine,inputPlugin);
    if(selectedCase.empty()){
    callbackTimingTests();
    if(argc>3 && std::string(argv[3])=="--callback-timing-only")return failures?1:0;
    isolatedLiveControlsTests(inputPlugin);
    if(argc>3 && std::string(argv[3])=="--isolated-controls-only")return failures?1:0;
    nativeSourceSwapTests(out,sine,inputPlugin);
    if(argc>3 && std::string(argv[3])=="--native-source-only")return failures?1:0;
    sourceSwapTests(out,sine,inputPlugin);
    if(argc>3 && std::string(argv[3])=="--source-swap-only")return failures?1:0;
    liveNoteEditTests(out,sine,inputPlugin);
    if(argc>3 && std::string(argv[3])=="--live-notes-only")return failures?1:0;
    playbackCompilerTests(inputPlugin);
    midiLoopRecordingTests();
    if(argc>3 && std::string(argv[3])=="--midi-loop-only")return failures?1:0;
    recordingPostrollTests(out,sine,inputPlugin);
    if(argc>3 && std::string(argv[3])=="--postroll-only")return failures?1:0;
    punchRecordingTests(out);
    if(argc>3 && std::string(argv[3])=="--punch-only")return failures?1:0;
    latencyCalibrationTests(out);
    inputMonitoringTests(sine,out,inputPlugin);
    streamingTests(out);
    recordingRecoveryTests(out);
    }
    test("instrument track removal cleans references and supports undo", [] {
        auto d=demoDocument();auto second=d.channels.front();second.id="keep";d.channels.push_back(second);
        auto note=d.patterns.front().notes.front();note.id=newId();note.channelId="keep";d.patterns.front().notes.push_back(note);
        auto clip=d.clips.front();clip.id=newId();clip.channelId="piano";d.clips.push_back(clip);
        d.automation.push_back({newId(),"piano","gainDb",true,false,{}});
        d.automation.push_back({newId(),"keep","gainDb",true,false,{}});
        const auto before=d;History history;
        check(removeInstrumentChannel(d,"piano"),"Track deletion rejected");validate(d);
        check(d.channels.size()==1 && d.channels.front().id=="keep","Wrong track deleted");
        check(d.patterns.front().notes.size()==1 && d.patterns.front().notes.front()==note,"Other track note changed");
        check(d.clips.size()==before.clips.size()-1 && d.automation.size()==1 && d.automation.front().channelId=="keep","Dangling reference");
        check(d.mixer==before.mixer,"Shared Mixer changed");history.commit(before,d);
        check(history.undo(d) && d==before,"Track undo lost state");check(history.redo(d),"Track redo failed");
        check(removeInstrumentChannel(d,"keep") && d.channels.empty(),"Last track was not removed");
        validate(d);
        const auto after=d;check(!removeInstrumentChannel(d,"keep") && d==after,"Missing track deletion changed the document");
    });
    test("MIDI pressure and brightness preserve member and key identity", [] {
        MidiPerformance performance;std::vector<MidiAction> notes;std::vector<MidiExpression> expressions;
        auto note=[&](MidiAction action){notes.push_back(action);};auto expr=[&](MidiExpression event){expressions.push_back(event);};
        performance.dispatch({145,60,100},note,expr);performance.dispatch({146,60,100},note,expr);
        check(notes.size()==2 && notes[0].id!=notes[1].id,"Same-key MIDI identities collided");
        auto pressure=decodeMidi(209|(32u<<8));check(pressure.has_value(),"Channel pressure decoding failed");performance.dispatch(*pressure,note,expr);
        check(expressions.size()==1 && expressions[0].id==notes[0].id && !expressions[0].brightness,"Pressure crossed member channel");near(expressions[0].value,32./127,0,"Pressure value");
        performance.dispatch({178,74,96},note,expr);check(expressions.size()==2 && expressions[1].id==notes[1].id && expressions[1].brightness,"CC74 crossed member channel");
        performance.dispatch({161,60,64},note,expr);check(expressions.size()==3 && expressions[2].id==notes[0].id,"Poly pressure key identity");
        performance.dispatch({161,61,64},note,expr);check(expressions.size()==3,"Poly pressure created missing voice");
        check(!decodeMidi(209|(128u<<8)) && decodeMidi(161|(60u<<8)|(64u<<16)),"Pressure decoder bounds");
        performance.panic(note);performance.dispatch({209,64,0},note,expr);check(expressions.size()==3 && performance.voices()==0,"Pressure resurrected panic voices");
    });
    test("MIDI channel pitch bend RPN range inheritance and reset", [] {
        MidiPerformance performance;std::vector<MidiAction> notes;std::vector<MidiExpression> events;
        auto note=[&](MidiAction a){notes.push_back(a);};auto expr=[&](MidiExpression e){events.push_back(e);};
        auto send=[&](unsigned status,unsigned key,unsigned value){auto decoded=decodeMidi(status|(key<<8)|(value<<16));check(decoded.has_value(),"Bend decoding");performance.dispatch(*decoded,note,expr);};
        send(145,69,100);send(146,69,100);send(225,0,0);
        check(events.size()==1 && events[0].pitch && events[0].id==notes[0].id,"Bend crossed MIDI channel");near(events.back().pitchCents,-200,0,"Default bend range");
        send(177,101,0);send(177,100,0);send(177,6,48);send(177,38,50);near(events.back().pitchCents,-4850,0,"RPN semitone and cent range");
        send(145,70,100);check(events.back().id==notes.back().id && events.back().pitch,"New note did not inherit channel bend");near(events.back().pitchCents,-4850,0,"Inherited bend range");
        send(177,121,0);near(events.back().pitchCents,0,0,"Controller reset not centered");
        const auto count=events.size();send(177,6,12);check(events.size()==count,"Null RPN edited pitch range");
        send(225,127,127);near(events.back().pitchCents,4850*8191./8192,1e-12,"Positive bend endpoint");
        performance.panic(note);send(225,0,0);check(events.size()==count+2,"Panic bend recreated voices");
    });
    test("MIDI bend preview changes calibrated SF2 audio frequency", [&] {
        auto document=demoDocument();document.patterns.front().notes.clear();document.channels.front().asset=pathToUtf8(sine);
        AudioEngine engine;engine.prepare(document,sine,48000);engine.setAuditionOnly(true);MidiPerformance performance;
        auto note=[&](MidiAction action){check(engine.previewNote(action.id,0,standardHz(action.key),action.velocity,action.on),"SF2 MIDI preview note rejected");};
        auto expr=[&](MidiExpression event){if(event.pitch)check(engine.previewPitch(event.id,0,standardHz(event.key)*std::exp2(event.pitchCents/1200)),"SF2 bend queue rejected");};
        auto send=[&](unsigned status,unsigned key,unsigned value){const auto decoded=decodeMidi(status|(key<<8)|(value<<16));check(decoded.has_value(),"SF2 MIDI decode");performance.dispatch(*decoded,note,expr);};
        auto measure=[&]{std::vector<float> audio(96000);for(unsigned i=0;i<48000;i+=256)engine.process(audio.data()+i*2,std::min(256u,48000u-i));return frequency(audio);};
        send(177,101,0);send(177,100,0);send(177,6,12);send(225,0,0);send(145,69,100);
        const auto bent=measure();check(std::abs(1200*std::log2(bent/220))<.1,"SF2 octave bend audio inaccurate");
        send(225,0,64);const auto centered=measure();check(std::abs(1200*std::log2(centered/440))<.1,"SF2 centered bend audio inaccurate");
        check(!engine.previewPitch(1,0,24000) && !engine.previewPitch(0,0,440),"Invalid pitch preview accepted");
        performance.panic(note);engine.stopProcessing();
    });
    test("MIDI channel pressure and brightness precede notes and reset independently", [] {
        MidiPerformance performance;std::vector<MidiAction> notes;std::vector<MidiExpression> events;
        auto note=[&](MidiAction a){notes.push_back(a);};auto expression=[&](MidiExpression e){events.push_back(e);};
        performance.dispatch({209,80,0},note);performance.dispatch({177,74,100},note);
        performance.dispatch({145,69,100},note,expression);
        check(events.size()==2 && events[0].id==notes[0].id && !events[0].brightness && events[1].brightness,"Pre-note controls not inherited");
        near(events[0].value,80./127,0,"Inherited channel pressure");near(events[1].value,100./127,0,"Inherited brightness");
        performance.dispatch({146,69,100},note,expression);check(events.size()==2,"Controls crossed channel");
        performance.dispatch({177,121,0},note,expression);check(events.size()==5 && events[2].pitch && events[2].id==notes[0].id,"Reset did not target own channel");
        near(events[3].value,0,0,"Reset pressure");near(events[4].value,64./127,0,"Reset brightness");
        performance.dispatch({145,70,100},note,expression);check(events.size()==5,"New note inherited cleared controller state");
        performance.dispatch({209,90,0},note,expression);performance.panic(note);const auto count=events.size();
        performance.dispatch({145,69,100},note,expression);check(events.size()==count,"Panic retained cached expression");
    });
    test("Recorded pitch curve persists and renders calibrated SF2", [&] {
        MidiTakeRecorder take("piano",4);take.capture({1,69,.8,true},4,440);take.capturePitch(1,-1200,4);take.capturePitch(1,-1200,4.5);take.capturePitch(1,0,5);take.capture({1,69,0,false},6);
        auto notes=take.finish(6);check(notes.size()==1 && notes[0].pitchCurve.size()==3,"Recorded pitch curve missing");near(notePitchCurveAt(notes[0],.75),-1200,0,"Recorded pitch anticipated the next MIDI message");
        auto document=demoDocument();document.patterns.front().notes=notes;document.clips.front().length=Beat(2);document.channels.front().asset=pathToUtf8(sine);
        auto file=out/"recorded-pitch-curve.cwv";saveProject(document,file);check(loadProject(file)==document,"Pitch curve save loss");
        AudioEngine engine;engine.prepare(document,sine,48000,true);std::vector<float> audio(96000);
        for(unsigned i=0;i<48000;i+=256)engine.process(audio.data()+i*2,std::min(256u,48000u-i));
        check(std::abs(1200*std::log2(frequency(audio,4000,10000)/220))<.1,"Recorded low pitch playback");
        check(std::abs(1200*std::log2(frequency(audio,30000,45000)/440))<.1,"Recorded centered pitch playback");
        auto offset=document;offset.clips.front().sourceOffset=Beat(3,4);const auto offsetPlan=compilePlayback(offset,48000);
        const auto onset=std::find_if(offsetPlan.events.begin(),offsetPlan.events.end(),[](const auto &event){return event.on;});
        check(onset!=offsetPlan.events.end(),"Offset curve note missing");near(onset->hz,220,1e-9,"Clip offset ignored recorded step history");
        auto legacyCurveDocument=document;for(auto &point:legacyCurveDocument.patterns.front().notes[0].pitchCurve)point.stepToNext=false;
        auto legacyJson=documentJson(legacyCurveDocument);const auto versionAt=legacyJson.find("\"formatVersion\": 27");check(versionAt!=std::string::npos,"Curve version missing");
        legacyJson.replace(versionAt,19,"\"formatVersion\": 20");auto oldFile=out/"pitch-curve-v20.cwv";
        auto writeLegacy=[&]{mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,oldFile.string().c_str(),0),"Legacy ZIP init");const bool ok=mz_zip_writer_add_mem(&zip,"document.json",legacyJson.data(),legacyJson.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(ok,"Legacy ZIP write");};
        writeLegacy();bool rejected=false;try{loadProject(oldFile);}catch(const std::exception &error){rejected=std::string(error.what())=="Pitch curves require project format 21";}check(rejected,"Old schema did not reject nonempty pitch curve");
        auto legacyDocument=document;legacyDocument.patterns.front().notes[0].pitchCurve.clear();legacyJson=documentJson(legacyDocument);legacyJson.replace(legacyJson.find("\"formatVersion\": 27"),19,"\"formatVersion\": 20");
        writeLegacy();check(loadProject(oldFile)==legacyDocument,"Legacy v20 migration changed document");
        auto invalid=document;invalid.patterns.front().notes[0].pitchCurve[1].at=Beat{};rejects([&]{validate(invalid);});
    });
    test("Recorded pressure brightness save replay seek and loop through CLAP MPE", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto pressure=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_pressure"));
        auto brightness=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_brightness"));
        auto hz=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_mpe"));
        check(control && pressure && brightness && hz,"Normalized curve fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        MidiTakeRecorder take("piano",0);take.capture({1,69,.8,true},0,440);take.capture({2,69,.8,true},0,441);
        take.captureExpression({1,69,.25,false},0);take.captureExpression({1,69,.2,true},0);
        take.captureExpression({2,69,.75,false},0);take.captureExpression({2,69,.8,true},0);
        take.captureExpression({1,69,.5,false},1);take.captureExpression({1,69,.4,true},1);
        auto document=demoDocument();document.patterns.front().notes=take.finish(2);document.clips.front().length=Beat(2);document.channels.front().kind="clap";document.channels.front().asset=pathToUtf8(path);
        const auto saved=out/"normalized-curves.cwv";saveProject(document,saved);check(loadProject(saved)==document,"Normalized curves save loss");
        auto invalid=document;invalid.patterns.front().notes[0].pressureCurve[0].value=1.1;rejects([&]{validate(invalid);});
        for(unsigned dialect:{0u,131072u}){
            control(dialect);AudioEngine engine;engine.prepare(loadProject(saved),path,48000);std::array<float,512> audio{};
            engine.process(audio.data(),32);const auto tolerance=dialect?1./127:1e-12;
            near(pressure(1),.25,tolerance,"Initial curve pressure");near(brightness(1),.2,tolerance,"Initial curve brightness");near(pressure(2),.75,tolerance,"Second curve pressure");near(brightness(2),.8,tolerance,"Second curve brightness");
            for(unsigned frame=32;frame<24000;){const auto count=std::min(256u,24000u-frame);engine.process(audio.data(),count);frame+=count;}
            engine.process(audio.data(),32);near(pressure(1),.5,tolerance,"Pressure curve endpoint");near(brightness(1),.4,tolerance,"Brightness curve endpoint");near(pressure(2),.75,tolerance,"Curve crossed other voice");
            if(dialect){
                engine.seek(24000);engine.process(audio.data(),32);
                for(unsigned member:{1u,2u}){const bool first=hz(member)<440.5;near(pressure(member),first?.5:.75,tolerance,"Seek pressure recovery");near(brightness(member),first?.4:.8,tolerance,"Seek brightness recovery");}
                auto looping=document;looping.loopRange=true;looping.loopStart=Beat(1);looping.loopEnd=Beat(3,2);engine.stopProcessing();engine.prepare(looping,path,48000);engine.setLoop(true);engine.seek(36000);engine.process(audio.data(),32);
                for(unsigned member:{1u,2u}){const bool first=hz(member)<440.5;near(pressure(member),first?.5:.75,tolerance,"Loop pressure recovery");near(brightness(member),first?.4:.8,tolerance,"Loop brightness recovery");}
            }
            check(!engine.takePluginProcessingError(),"Normalized curve SDK processing failed");engine.stopProcessing();
        }
        auto midi=out/"normalized-curves.mid";std::filesystem::remove(midi);exportMidi(document,midi);check(std::filesystem::file_size(midi)>32,"Normalized curve MIDI export empty");
    });
    test("Note curve editing preserves order validates atomically and supports undo", [&] {
        auto document=demoDocument();const auto before=document;auto &note=document.patterns.front().notes.front();
        check(insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat{},-200) && insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat(1),0),"Pitch insertion failed");
        const auto ordered=note;check(!setNoteCurvePoint(note,NoteCurveType::Pitch,1,Beat{},300) && note==ordered,"Duplicate time edit mutated curve");
        check(!insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat(2),25601) && !insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat(2),-25601) && note==ordered,"Out-of-range pitch inserted");
        check(insertNoteCurvePoint(note,NoteCurveType::Pressure,Beat(1,2),.25) && insertNoteCurvePoint(note,NoteCurveType::Pressure,Beat(1,2),.75),"Pressure upsert failed");
        check(note.pressureCurve.size()==1 && note.pressureCurve.front().value==.75,"Same-time point not replaced");
        check(scaleNoteCurveTime(note,NoteCurveType::Pressure,3) && note.pressureCurve.front().at==Beat(3,2),"Curve time scale failed");
        const auto scaled=note;check(!scaleNoteCurveTime(note,NoteCurveType::Pressure,0) && note==scaled,"Invalid scale mutated note");
        check(insertNoteCurvePoint(note,NoteCurveType::Brightness,Beat{},.5),"Brightness insertion failed");
        check(eraseNoteCurvePoint(note,NoteCurveType::Pitch,0) && note.pitchCurve.size()==1 && note.pressureCurve==scaled.pressureCurve,"Curve removal changed other expression");
        validate(document);History history;history.commit(before,document);const auto after=document;
        check(history.undo(document) && document==before && history.redo(document) && document==after,"Curve history lost data");
        auto path=out/"edited-curves.cwv";saveProject(document,path);check(loadProject(path)==document,"Edited curve save loss");
    });
    test("Step expression curves hold until exact boundary and persist", [&] {
        auto document=demoDocument();document.patterns.front().notes.resize(1);auto &note=document.patterns.front().notes.front();note.pitch={PitchBinding::AbsoluteHz,440,{}};
        note.pitchCurve={{Beat{},-1200,true},{Beat(1),0,false}};
        note.pressureCurve={{Beat{},.25,true},{Beat(1),.75,false}};
        near(notePitchCurveAt(note,.999999),-1200,1e-12,"Step pitch ramped");
        near(notePitchCurveAt(note,1),0,1e-12,"Step boundary late");
        near(noteExpressionCurveAt(note.pressureCurve,.5,0),.25,1e-12,"Step pressure ramped");
        near(noteExpressionCurveAt(note.pressureCurve,1,0),.75,1e-12,"Pressure boundary late");
        document.clips.front().length=Beat(2);note.duration=Beat(2);document.channels.front().asset=pathToUtf8(sine);
        const auto plan=compilePlayback(document,48000);bool firstPressure=false,stepPressure=false;
        for(const auto &event:plan.events)if(event.expression==1){
            near(event.expressionValue,event.frame<24000?.25:.75,1e-12,"Scheduled step pressure ramped");
            firstPressure|=event.frame==0;stepPressure|=event.frame==24000;
        }
        check(firstPressure && stepPressure,"Scheduled pressure boundary missing");
        // SF2 pressure now drives the SoundFont's vibrato modulator. Isolate the
        // pitch-step measurement from that deliberate frequency modulation;
        // pressure scheduling above and SF2 audio modulation have separate tests.
        auto pitchOnly=document;pitchOnly.patterns.front().notes.front().pressureCurve.clear();
        AudioEngine engine;engine.prepare(pitchOnly,sine,48000,true);std::vector<float> audio(96000);
        for(unsigned i=0;i<48000;i+=256)engine.process(audio.data()+i*2,std::min(256u,48000u-i));
        check(std::abs(1200*std::log2(frequency(audio,14000,21000)/220))<.1,"Step hold audio ramped");
        check(std::abs(1200*std::log2(frequency(audio,30000,45000)/440))<.1,"Step boundary audio missing");
        auto json=documentJson(document);json.replace(json.find("\"formatVersion\": 27"),19,"\"formatVersion\": 22");
        auto legacy=out/"step-invalid-v22.cwv";mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,legacy.string().c_str(),0),"Step ZIP init");
        const bool written=mz_zip_writer_add_mem(&zip,"document.json",json.data(),json.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(written,"Step ZIP write");
        bool rejected=false;try{loadProject(legacy);}catch(const std::exception &e){rejected=std::string(e.what())=="Step note curves require project format 23";}check(rejected,"Old schema silently accepted step curve");
        note.pitchCurve[0].stepToNext=false;near(notePitchCurveAt(note,.5),-600,1e-12,"Linear regression");
        check(scaleNoteCurveTime(note,NoteCurveType::Pressure,2) && note.pressureCurve[0].stepToNext,"Scale lost interpolation");
        auto path=out/"step-expression.cwv";saveProject(document,path);check(loadProject(path)==document,"Step interpolation save loss");
    });
    test("Timestamped MIDI queue and callback history preserve delayed rhythm", [&] {
        MidiMessageQueue queue;check(queue.push(0x643c90,100) && queue.push(0x003c80,600),"Timestamp queue push");
        auto first=queue.popStamped(),last=queue.popStamped();check(first && last && first->driverMillis==100 && last->driverMillis==600 && first->packed==0x643c90,"Driver timestamps lost");
        MidiRecordingClock clock;constexpr std::uint64_t epoch=1000000000;
        for(unsigned i=0;i<100;++i)clock.publish(i*480,480,48000,epoch+i*10000000ull);
        auto on=midiDriverTimestampNs(epoch,first->driverMillis,epoch+1000000000),off=midiDriverTimestampNs(epoch,last->driverMillis,epoch+1000000000);
        check(clock.frameAt(on)==4800 && clock.frameAt(off)==28800,"GUI delay changed MIDI frames");
        MidiTakeRecorder take("piano",0);take.capture({1,60,.8,true},double(clock.frameAt(on))/24000,440);take.capture({1,60,0,false},double(clock.frameAt(off))/24000);
        auto notes=take.finish(2);check(notes.size()==1 && notes[0].start==Beat(1,5) && notes[0].duration==Beat(1),"Delayed MIDI rhythm changed");
        check(midiDriverTimestampNs(epoch,9,epoch+5000000)==0,"Future driver stamp accepted");
        constexpr auto wrap=1ull<<32;check(midiDriverTimestampNs(epoch,5,epoch+(wrap+10)*1000000)==epoch+(wrap+5)*1000000,"Driver rollover lost");
        clock.clear();check(clock.frameAt(on)==-1,"Seek retained old timestamp history");
        clock.publish(24000,480,48000,epoch);check(clock.frameAt(epoch+20000000)==-1,"Stale callback fabricated position");
        clock.publish(-1,480,48000,epoch+10000000);check(clock.frameAt(epoch+15000000)==-2,"Count-in mapped to project");
    });
    test("MIDI clock bridges callback jitter without crossing gaps or pre-roll", [&] {
        MidiRecordingClock clock;constexpr std::uint64_t ns=1000000000;
        clock.publish(0,480,48000,ns);clock.publish(480,480,48000,ns+12000000);
        check(clock.frameAt(ns+11000000)==440,"Late callback gap rejected or clamped");
        check(clock.frameAt(ns+6000000)==240,"Jitter interpolation incorrect");
        clock.publish(960,480,48000,ns+20000000);
        check(clock.frameAt(ns+16000000)==720,"Early callback interpolation incorrect");
        clock.publish(2000,480,48000,ns+32000000);check(clock.frameAt(ns+31000000)==-1,"Discontinuous frames bridged");
        clock.clear();clock.publish(0,480,48000,ns);clock.publish(480,480,48000,ns+50000000);
        check(clock.frameAt(ns+40000000)==-1,"Long callback stall fabricated rhythm");
        clock.clear();clock.publish(-1,480,48000,ns);clock.publish(0,480,48000,ns+10000000);
        check(clock.frameAt(ns+9999999)==-2 && clock.frameAt(ns+10000000)==0,"Pre-roll boundary shifted");
        clock.clear();clock.publish(-1,480,48000,ns);clock.publish(0,480,48000,ns+12000000);
        check(clock.frameAt(ns+11000000)==-2,"Ordinary pre-roll jitter lost the inactive boundary");
        for(const auto interval:{8000000ull,12000000ull}){
            clock.clear();
            clock.publish(960,480,48000,ns);
            clock.publish(-1,480,48000,ns+interval);
            check(clock.frameAt(ns+interval/2)==1200 &&
                  clock.frameAt(ns+interval-1)==1439 &&
                  clock.frameAt(ns+interval)==-2,
                  "Active-to-inactive callback jitter shifted the final recorded event");
        }
        clock.clear();clock.publish(INT64_MAX-10,480,48000,ns);
        clock.publish(-1,480,48000,ns+12000000);
        check(clock.frameAt(ns+11000000)==-1,"Final callback overflow fabricated a MIDI frame");
        clock.clear();clock.publish(960,480,48000,ns);
        clock.publish(-1,480,48000,ns+50000000);
        check(clock.frameAt(ns+40000000)==-1,"Long inactive-boundary stall fabricated a MIDI frame");
        clock.clear();clock.publish(-1,480,48000,ns);clock.publish(0,480,48000,ns+50000000);
        check(clock.frameAt(ns+5000000)==-2 && clock.frameAt(ns+40000000)==-1 &&
              clock.frameAt(ns+50000000)==0,"A callback stall was classified as pre-roll");
        clock.clear();
        for(unsigned i=0;i<=MidiRecordingClock::historyBlocks;++i)
            clock.publish(i*480,480,48000,ns+i*10000000ull);
        const auto newest=std::uint64_t(MidiRecordingClock::historyBlocks);
        check(clock.frameAt(ns)==-1 && clock.frameAt(ns+newest*10000000+5000000)==std::int64_t(newest*480+240),
              "History overwrite mapped a stale slot or lost the last callback");
        PluginEventClock slot;
        PluginEventClock::Snapshot first;
        slot.publish(480,480,48000,ns,1);
        check(slot.snapshot(first) && first.sequence==1,"Callback sequence was not published with its timing");
        slot.publish(960,480,48000,ns+10000000,257);
        PluginEventClock::Snapshot current;
        check(slot.snapshot(current) && current.sequence==257 &&
              PluginEventClock::frameAt(first,ns+5000000,true)==720 &&
              slot.frameAt(ns+5000000,true)==-1,
              "Ring turnover replaced the validated callback snapshot");
        clock.clear();
        check(!clock.firstTimestamp() && clock.frameAt(ns+2995000000ull)==-1,"Reset retained the old session");
        clock.publish(400,480,48000,ns+3000000000ull);
        check(clock.firstTimestamp()==ns+3000000000ull &&
              clock.frameAt(ns+2995000000ull)==-1 &&
              clock.frameAt(ns+3005000000ull)==640,
              "New session read old ring slots or lost its own first block");
    });
    test("STFT detects continuous stereo peaks preserves antiphase and imports exact Hz", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(96000);
        for(unsigned i=0;i<48000;++i){const auto value=float(.5*std::sin(2*std::numbers::pi*440.3*i/48000)+.25*std::sin(2*std::numbers::pi*660.7*i/48000));sample.stereo[2*i]=value;sample.stereo[2*i+1]=-value;}
        SpectrumSettings settings;settings.fftSize=32768;settings.hop=8192;settings.thresholdDb=-30;settings.minimumHz=100;settings.maximumHz=1000;
        auto result=analyzeSpectrum(sample,settings);check(!result.peaks.empty() && result.stftDb.size()==result.times.size()*result.averageDb.size(),"STFT layout or antiphase energy lost");
        for(auto expected:{440.3,660.7}){auto peak=std::min_element(result.peaks.begin(),result.peaks.end(),[&](auto &a,auto &b){return std::abs(a.hz-expected)<std::abs(b.hz-expected);});check(std::abs(1200*std::log2(peak->hz/expected))<1,"Continuous spectral frequency inaccurate");}
        auto notes=spectralPeakNotes(result.peaks,"piano",Beat(3,2));check(notes.size()==result.peaks.size() && notes[0].pitch.binding==PitchBinding::AbsoluteHz && notes[0].pitch.value==result.peaks[0].hz && notes[0].duration==Beat(3,2),"Spectral import quantized pitch");
        auto document=demoDocument();document.patterns.front().notes=notes;auto path=out/"spectral-notes.cwv";saveProject(document,path);check(loadProject(path)==document,"Spectral note save loss");
        std::fill(sample.stereo.begin(),sample.stereo.end(),0);check(analyzeSpectrum(sample,settings).peaks.empty(),"Silence produced peaks");
        settings.maxWindows=1;check(analyzeSpectrum(sample,settings).truncated,"Window limit not reported");settings.fftSize=123;rejects([&]{analyzeSpectrum(sample,settings);});settings.fftSize=32768;sample.stereo[0]=NAN;rejects([&]{analyzeSpectrum(sample,settings);});
    });
    test("STFT frame peaks and logarithmic heatmap follow changing tones", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(192000);
        for(unsigned i=0;i<96000;++i){const auto hz=i<48000?440.3:880.6;sample.stereo[2*i]=sample.stereo[2*i+1]=float(.5*std::sin(2*std::numbers::pi*hz*i/48000));}
        SpectrumSettings settings;settings.durationSeconds=2;settings.thresholdDb=-30;
        const auto result=analyzeSpectrum(sample,settings);check(result.framePeaks.size()==result.times.size() && result.heatmapDb.size()==result.times.size()*result.heatmapRows,"Heatmap layout lost time rows");
        for(auto pair:{std::pair{std::size_t(0),440.3},std::pair{result.times.size()-1,880.6}}){const auto &peaks=result.framePeaks[pair.first];check(!peaks.empty(),"Frame peaks absent");const auto strongest=std::max_element(peaks.begin(),peaks.end(),[](auto &a,auto &b){return a.db<b.db;});check(std::abs(1200*std::log2(strongest->hz/pair.second))<1,"Frame peak did not follow tone");const auto row=std::min(result.heatmapRows-1,unsigned(std::log(pair.second/result.minimumHz)/std::log(result.maximumHz/result.minimumHz)*result.heatmapRows));check(result.heatmapDb[pair.first*result.heatmapRows+row]>-12,"Heatmap missed narrow peak");auto notes=spectralPeakNotes({*strongest},"piano");check(notes.front().pitch.value==strongest->hz,"Frame import quantized");}
        settings.minimumHz=1e-320;auto tiny=analyzeSpectrum(sample,settings);check(std::all_of(tiny.heatmapDb.begin(),tiny.heatmapDb.end(),[](float db){return std::isfinite(db);}),"Log rows overflowed tiny reference frequency");
    });
    test("Spectral trajectories preserve polyphony gaps timing and pitch curves", [&] {
        SpectrumResult frames;frames.sampleRate=48000;frames.fftSize=8192;frames.hop=4800;frames.times={0,.1,.2,.3};frames.analyzedSeconds=.4;
        frames.framePeaks={{{440,-6},{660,-9}},{{440*std::exp2(10./1200),-6},{660,-9}},{{660,-9}},{{440*std::exp2(20./1200),-6},{660,-9}}};
        SpectralTrackingSettings settings;auto tracks=trackSpectralPeaks(frames,settings);check(tracks.size()==2 && tracks[0].points.size()==3 && tracks[1].points.size()==4,"Gap tracking lost polyphony");
        near(tracks[0].startSeconds,0,0,"Trajectory origin");near(tracks[0].endSeconds,.4,0,"Trajectory end");
        auto document=demoDocument();document.tempo={{newId(),Beat(4),60,false}};TempoMap tempo(document);auto notes=spectralTrackNotes(tracks,"piano",tempo,4);
        check(notes.size()==2 && notes[0].start==Beat{} && notes[0].pitch.value==440,"Trajectory pitch/start quantized");near(notes[0].duration.value(),.4,1e-9,"Tempo-aware trajectory duration");
        const auto finalBeat=tempo.beatAt(tempo.secondsAt(4)+tracks[0].points.back().seconds)-4;near(notePitchCurveAt(notes[0],finalBeat),20,1e-8,"Trajectory pitch curve lost");near(notePitchCurveAt(notes[1],finalBeat),0,1e-8,"Trajectory expression crossed voice");
        document.patterns.front().notes=notes;auto path=out/"spectral-trajectories.cwv";saveProject(document,path);check(loadProject(path)==document,"Trajectory save loss");
        settings.maxGapFrames=0;auto split=trackSpectralPeaks(frames,settings);check(split.size()==2 && split[0].points.size()==2,"Gap limit not applied");
        settings.toleranceCents=NAN;rejects([&]{trackSpectralPeaks(frames,settings);});settings.toleranceCents=80;frames.times[2]=.05;rejects([&]{trackSpectralPeaks(frames,settings);});
        auto invalid=tracks;invalid[0].points[1].hz=NAN;rejects([&]{spectralTrackNotes(invalid,"piano",tempo,4);});
    });
    test("Complex STFT reconstruction preserves stereo phase boundaries DC and Nyquist", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(24007*2);
        std::uint32_t random=17;
        for(std::size_t i=0;i<sample.frames();++i){random=1664525*random+1013904223;sample.stereo[2*i]=float(double(random)/4294967296.-.5);sample.stereo[2*i+1]=float(.1+.2*(i%2?1:-1)-sample.stereo[2*i]);}
        sample.stereo.front()=.9f;sample.stereo.back()=-.8f;
        for(unsigned size:{256u,2048u,8192u}){SpectralResynthesisSettings settings;settings.fftSize=size;settings.durationSeconds=1;
            auto result=resynthesizeSpectrum(sample,settings);check(result.frames()==sample.frames() && result.sampleRate==sample.sampleRate,"Resynthesis length changed");double error=0;for(std::size_t i=0;i<sample.stereo.size();++i)error=std::max(error,std::abs(double(sample.stereo[i])-result.stereo[i]));check(error<1e-6,"STFT reconstruction lost phase, boundaries or normalization");}
        SpectralResynthesisSettings settings;settings.startSeconds=123./48000;settings.durationSeconds=2./48000;
        auto shortClip=resynthesizeSpectrum(sample,settings);check(shortClip.frames()==2,"Short reconstruction duration");for(unsigned i=0;i<4;++i)near(shortClip.stereo[i],sample.stereo[246+i],1e-6,"Short clip boundary");
        settings.startSeconds=0;settings.durationSeconds=.25;auto reconstructed=resynthesizeSpectrum(sample,settings);
        const auto path=out/("spectral-reconstructed-"+newId()+".wav");saveSpectralWav(reconstructed,path);auto loaded=SampleAsset::load(path);check(loaded.sampleRate==sample.sampleRate && loaded.stereo==reconstructed.stereo,"Float WAV changed reconstructed samples");rejects([&]{saveSpectralWav(reconstructed,path);});check(SampleAsset::load(path).stereo==reconstructed.stereo,"Existing WAV overwritten");
        std::atomic<bool> cancel{true};rejects([&]{resynthesizeSpectrum(sample,settings,&cancel);});
        settings.gainDb=NAN;rejects([&]{resynthesizeSpectrum(sample,settings);});settings.gainDb=0;settings.fftSize=300;rejects([&]{resynthesizeSpectrum(sample,settings);});settings.fftSize=8192;sample.stereo[0]=NAN;rejects([&]{resynthesizeSpectrum(sample,settings);});
    });
    test("Spectral band gain attenuates selected frequencies and preserves other stereo channel", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(96000);
        for(unsigned i=0;i<48000;++i){sample.stereo[2*i]=float(.4*std::sin(2*std::numbers::pi*750*i/48000));sample.stereo[2*i+1]=float(.3*std::sin(2*std::numbers::pi*3000*i/48000));}
        SpectralResynthesisSettings settings;settings.fftSize=4096;settings.durationSeconds=1;settings.lowerHz=500;settings.upperHz=1000;settings.gainDb=-12;
        const auto result=resynthesizeSpectrum(sample,settings);double leftError=0,rightError=0;
        for(unsigned i=8192;i<48000-8192;++i){leftError=std::max(leftError,std::abs(result.stereo[2*i]-sample.stereo[2*i]*std::pow(10.,-12./20)));rightError=std::max(rightError,std::abs(double(result.stereo[2*i+1])-sample.stereo[2*i+1]));}
        check(leftError<1e-6 && rightError<1e-6,"Band gain changed pass band or stereo identity");
    });
    test("Time-frequency masks combine regions preserve unselected audio and reject invalid edits", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(96000);
        for(unsigned i=0;i<48000;++i){sample.stereo[2*i]=float(.4*std::sin(2*std::numbers::pi*750*i/48000));sample.stereo[2*i+1]=float(.3*std::sin(2*std::numbers::pi*3000*i/48000));}
        SpectralResynthesisSettings settings;settings.fftSize=2048;settings.durationSeconds=1;
        settings.regions={{.2,.65,500,1000,-6,.02,true},{.45,.85,500,1000,-6,.02,true},{0,1,0,24000,24,0,false}};
        auto result=resynthesizeSpectrum(sample,settings);
        for(auto section:{std::pair{.1,0.},std::pair{.32,-6.},std::pair{.55,-12.},std::pair{.76,-6.},std::pair{.95,0.}}){double leftError=0,rightError=0;const auto begin=unsigned(section.first*48000);for(unsigned i=begin;i<begin+480;++i){leftError=std::max(leftError,std::abs(result.stereo[2*i]-sample.stereo[2*i]*std::pow(10.,section.second/20)));rightError=std::max(rightError,std::abs(double(result.stereo[2*i+1])-sample.stereo[2*i+1]));}check(leftError<1e-6 && rightError<1e-6,"Region time/frequency/overlap gain failed");}
        auto reversed=settings;std::reverse(reversed.regions.begin(),reversed.regions.end());check(resynthesizeSpectrum(sample,reversed).stereo==result.stereo,"Mask order changed result");
        const auto &region=settings.regions[0];near(spectralRegionGainDb(region,.2,750),0,1e-12,"Region fade start");near(spectralRegionGainDb(region,.21,750),-3,1e-10,"Region fade midpoint");near(spectralRegionGainDb(region,.3,3000),0,0,"Outside band gain");near(spectralRegionGainDb(region,.65,750),0,0,"Region end must be exclusive");
        settings.regions[0].endSeconds=settings.regions[0].startSeconds;rejects([&]{resynthesizeSpectrum(sample,settings);});settings.regions={{0,1,0,24000,NAN,0,true}};rejects([&]{resynthesizeSpectrum(sample,settings);});settings.regions={{0,1,0,24000,0,.51,true}};rejects([&]{validateSpectralRegions(settings.regions);});settings.regions.assign(65,SpectralRegion{});rejects([&]{validateSpectralRegions(settings.regions);});
        settings.regions.assign(64,{0,1,0,24000,24,0,true});settings.fftSize=4096;auto limited=resynthesizeSpectrum(sample,settings);const auto gain=std::pow(10.,24./20);for(unsigned i=10000;i<11000;++i)near(limited.stereo[2*i],sample.stereo[2*i]*gain,1e-5,"Overlapping boost must cap at +24 dB");
    });
    test("FFT coherent amplitude uses Hann normalization", [&] {
        SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(32768*2);const double hz=300.*48000/32768;
        for(unsigned i=0;i<32768;++i)sample.stereo[2*i]=sample.stereo[2*i+1]=float(.5*std::sin(2*std::numbers::pi*hz*i/48000));
        SpectrumSettings settings;settings.fftSize=32768;settings.hop=8192;auto result=analyzeSpectrum(sample,settings);
        near(result.averageDb[300],20*std::log10(.5),1e-4,"FFT magnitude scaling");
    });
    test("Built-in limiter has declared lookahead stereo linking ceiling and block invariance", [&] {
        MixerStrip settings;settings.limiterEnabled=true;settings.limiterLookaheadMs=2;settings.limiterCeilingDb=-6;settings.limiterReleaseMs=40;
        BusEffects effect;effect.prepare(48000,settings);check(effect.latencyFrames()==96,"Limiter reported wrong latency");std::vector<float> impulse(4000);impulse[0]=.1f;impulse[1]=.05f;effect.limit(impulse.data(),2000);
        for(unsigned i=0;i<impulse.size();++i)near(impulse[i],i==192?.1:(i==193?.05:0),1e-6,"Below-threshold limiter delay changed signal");
        std::vector<float> input(12000);for(unsigned i=0;i<6000;++i){input[2*i]=float(2*std::sin(2*std::numbers::pi*777*i/48000));input[2*i+1]=input[2*i]*.5f;}
        auto contiguous=input,chunked=input;effect.reset();effect.limit(contiguous.data(),6000);BusEffects pieces;pieces.prepare(48000,settings);for(int at=0;at<6000;at+=37)pieces.limit(chunked.data()+at*2,std::min(37,6000-at));
        double error=0,stereoError=0;unsigned stereoAt=0;const auto ceiling=std::pow(10.,-6./20);for(unsigned i=0;i<6000;++i){check(std::abs(contiguous[2*i])<=ceiling+1e-6 && std::abs(contiguous[2*i+1])<=ceiling+1e-6,"Limiter overshoot");const auto difference=std::abs(double(contiguous[2*i+1])-contiguous[2*i]*.5);if(difference>stereoError){stereoError=difference;stereoAt=i;}error=std::max(error,std::abs(double(contiguous[2*i])-chunked[2*i]));}std::cout<<"LIMITER METRICS stereo "<<stereoError<<" at "<<stereoAt<<" L "<<contiguous[2*stereoAt]<<" R "<<contiguous[2*stereoAt+1]<<" block "<<error<<"\n";check(stereoError<1e-6,"Limiter altered stereo image");check(error<1e-6 && effect.limiterReduction()>0,"Limiter block behavior or meter incorrect");
        settings.limiterCeilingDb=-18;effect.update(settings);auto changed=input;effect.limit(changed.data(),6000);for(auto value:changed)check(std::abs(value)<=std::pow(10.,-18./20)+1e-6,"Updated limiter ceiling exceeded");
    });
    test("Built-in reverb has pre-delay decaying stereo tail reset and dry bypass", [&] {
        MixerStrip settings;settings.reverbEnabled=true;settings.reverbMix=1;settings.reverbPreDelayMs=40;settings.reverbRoomMs=30;settings.reverbRt60=.3;settings.reverbDetune=0;
        BusEffects effect;effect.prepare(48000,settings);std::vector<float> response(48000*4*2);response[0]=1;effect.reverb(response.data(),48000*4);double early=0,late=0,stereo=0;
        for(unsigned i=0;i<48000*4;++i){const auto l=response[2*i],r=response[2*i+1];check(std::isfinite(l) && std::isfinite(r),"Non-finite reverb output");if(i<1920)near(l,0,1e-8,"Wet signal preceded pre-delay");if(i>=1920 && i<24000)early+=double(l)*l+double(r)*r;if(i>=144000)late+=double(l)*l+double(r)*r;stereo+=std::abs(l-r);}
        check(early>1e-5 && late<early*1e-6 && stereo>1e-4,"Reverb missing stereo decay");effect.reset();std::vector<float> silence(48000*2);effect.reverb(silence.data(),48000);for(auto value:silence)near(value,0,1e-8,"Reverb reset leaked old tail");
        settings.reverbMix=0;effect.update(settings);
        // Wet mix changes ramp over 64 samples. Verify the dry signal after the ramp.
        effect.reverb(silence.data(),64);
        silence[0]=.3f;silence[1]=-.2f;auto dry=silence;effect.reverb(silence.data(),48000);check(silence==dry,"Reverb zero wet changed dry signal");
    });
    test("Built-in limiter routes align and Master ceiling includes fader gain", [&] {
        SampleAsset impulse;impulse.sampleRate=48000;impulse.stereo.resize(9600);impulse.stereo[0]=impulse.stereo[1]=1;const auto file=out/("fx-impulse-"+newId()+".wav");saveSpectralWav(impulse,file);
        auto document=demoDocument();document.masterGain=1;document.channels.clear();document.patterns[0].notes.clear();document.clips[0].length=Beat(1);
        for(int i=0;i<4;++i){Channel channel;channel.id="impulse-"+std::to_string(i);channel.kind="sampler";channel.asset=pathToUtf8(file);channel.mixer=i;channel.gain=.1;channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;document.channels.push_back(channel);document.patterns[0].notes.push_back({newId(),Beat{},Beat(1),Pitch{},1,channel.id});}
        document.mixer[1].limiterEnabled=true;document.mixer[1].limiterLookaheadMs=2;document.mixer[3].limiterEnabled=true;document.mixer[3].limiterLookaheadMs=7;document.mixer[0].limiterEnabled=true;document.mixer[0].limiterLookaheadMs=3;
        AudioEngine engine;engine.prepare(document,out,48000,true);check(engine.latencyFrames()==480,"Built-in limiter latency absent from compensation");std::vector<float> audio(4000);engine.process(audio.data(),2000);
        check(std::abs(audio[960])>.1,"Aligned impulse missing");for(unsigned i=0;i<audio.size();++i)if(i!=960 && i!=961)near(audio[i],0,1e-6,"Insert/direct paths not aligned");
        document.channels.resize(1);document.channels[0].gain=2;document.patterns[0].notes.resize(1);document.masterGain=2;document.mixer[0].gain=2;document.mixer[0].limiterCeilingDb=-6;engine.prepare(document,out,48000,true);engine.process(audio.data(),2000);for(auto value:audio)check(std::isfinite(value) && std::abs(value)<=std::pow(10.,-6./20)+1e-6,"Master post-fader ceiling failed");
        const auto rendered=out/("limiter-aligned-"+newId()+".wav");exportWav(document,out,rendered,48000,nullptr,0);const auto loaded=SampleAsset::load(rendered);check(std::abs(loaded.stereo[0])>.1,"Offline latency priming shifted limiter impulse");
    });
    test("Built-in effect settings persist migrate and keep reverb export tail", [&] {
        auto document=demoDocument();document.mixer[0].reverbEnabled=true;document.mixer[0].reverbMix=.5;document.mixer[0].reverbRt60=.3;document.mixer[0].reverbPreDelayMs=40;document.mixer[0].limiterEnabled=true;document.mixer[0].reverbRoomMs=37;document.mixer[0].reverbLowCutHz=120;document.mixer[0].reverbHighCutHz=6300;document.mixer[0].reverbDamping=4.5;document.mixer[0].reverbDetune=.7;document.mixer[0].reverbEarly=.8;document.mixer[0].limiterCeilingDb=-3;document.mixer[0].limiterLookaheadMs=8;document.mixer[0].limiterReleaseMs=84;document.mixer[0].limiterDriveDb=2;
        const auto file=out/"builtin-effects.cwv";saveProject(document,file);check(loadProject(file)==document,"Built-in effects state lost");
        auto j=nlohmann::json::parse(documentJson(document));j["formatVersion"]=24;const auto text=j.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,file.string().c_str(),0),"Legacy FX zip init");auto ok=mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(ok,"Legacy FX zip write");bool rejected=false;try{loadProject(file);}catch(const std::exception &e){rejected=std::string(e.what())=="Built-in reverb and limiter require project format 25";}check(rejected,"Legacy schema accepted built-in effects");
        auto invalid=document;invalid.mixer[0].reverbRt60=NAN;rejects([&]{validate(invalid);});invalid=document;invalid.mixer[0].limiterLookaheadMs=0;rejects([&]{validate(invalid);});
        document.channels[0].asset=pathToUtf8(sine);document.patterns[0].notes={{newId(),Beat{},Beat(1,100),Pitch{},1,document.channels[0].id}};document.clips[0].length=Beat(1,100);
        const auto output=out/("reverb-tail-"+newId()+".wav");check(!exportWav(document,sine,output,48000,nullptr,0,WavEncoding::Float32,true,-80,.05),"Reverb tail hit safety cap");const auto audio=SampleAsset::load(output);check(audio.frames()>=std::size_t(48000*(.005+.04+.6)) && audio.frames()<48000*4,"Reverb export tail truncated or unbounded");
        const auto matchFile=out/("builtin-realtime-offline-"+newId()+".wav");exportWav(document,sine,matchFile,48000,nullptr,1);auto rendered=SampleAsset::load(matchFile);AudioEngine live;live.prepare(document,sine,48000,false);std::array<float,512> prime{};auto remaining=live.latencyFrames();while(remaining){const auto count=std::min(256u,remaining);live.process(prime.data(),count);remaining-=count;}
        std::vector<float> realtime(rendered.stereo.size());for(std::size_t at=0;at<rendered.frames();at+=37)live.process(realtime.data()+at*2,std::uint32_t(std::min<std::size_t>(37,rendered.frames()-at)));double maxError=0;for(std::size_t i=0;i<realtime.size();++i)maxError=std::max(maxError,std::abs(double(realtime[i])-rendered.stereo[i]));std::cout<<"BUILTIN REALTIME/OFFLINE peak difference "<<maxError<<"\n";check(maxError<1e-6,"Built-in reverb/limiter realtime and offline mismatch");
        document.mixer[0].reverbRoomMs=200;document.mixer[0].reverbRt60=.03;const auto sparse=out/("reverb-late-reflections-"+newId()+".wav");check(!exportWav(document,sine,sparse,48000,nullptr,0,WavEncoding::Float32,true,-80,.05),"Large-room tail cap");check(SampleAsset::load(sparse).frames()>=std::size_t(48000*(.005+.04+1.6+.06)),"Quiet gap before late reflections caused premature export end");
    });
    test("pitch formula and 24-EDO", [] {
        near(standardHz(69), 440, 1e-12, "A4");
        near(standardHz(64.5), 339.28638158974695, 1e-9, "E4 + 50c");
        near(standardHz(73) * std::exp2(32.0 / 1200), 564.707394927678, 1e-9, "C#5+32c");
        near(edoSnap(standardHz(64.48), 24, 440), standardHz(64.5), 1e-9, "EDO snap");
        for (int i = -120; i < 200; ++i) {
            auto f = standardHz(i);
            near(440 * std::exp2(hzToCents(f, 440) / 1200) / f, 1, 1e-12, "Pitch roundtrip");
        }
    });
    test("binding and grid invariance", [] {
        auto d = demoDocument();
        auto notes = d.patterns[0].notes;
        d.edo = 31;
        check(d.patterns[0].notes == notes, "Grid mutated notes");
        Pitch absolute{PitchBinding::AbsoluteHz, 440, {}};
        auto relative = Pitch::relative(0);
        near(absolute.hz(442), 440, 0, "Absolute shifted");
        near(relative.hz(442), 442, 0, "Relative failed");
    });
    test("validation and rational beats", [] {
        check(Beat(2, 8) == Beat(1, 4), "Rational normalization");
        rejects([] { Beat invalid(1, 0); });
        rejects([] { Pitch{PitchBinding::AbsoluteHz, NAN, {}}.hz(440); });
        auto d = demoDocument();
        d.patterns[0].notes[0].pitch.value = -1;
        rejects([&] { validate(d); });
    });
    test("undo redo", [] {
        auto d = demoDocument(), before = d;
        History h;
        d.patterns[0].notes[0].pitch.value = 123.456;
        h.commit(before, d);
        auto after = d;
        check(h.undo(d) && d == before, "Undo");
        check(h.redo(d) && d == after, "Redo");
    });
    test("every visible edit survives rolling history eviction", [] {
        for(const std::size_t limit:{200u,400u,7u}){
            History h;
            if(limit!=200)h.setActionLimit(limit);
            Document d;
            const auto start=d.bpm;
            for(std::size_t i=1;i<=2*limit+1;++i){
                auto before=d;
                d.bpm=start+i;
                h.commit(std::move(before),d);
                const auto kept=std::min(i,limit);
                check(h.actions().size()==kept && h.undoSnapshots().size()==kept,"History cap mismatch");
                check(h.stepsToAction(0)==1-std::ptrdiff_t(kept),"Oldest edit became unreachable");
            }
            for(std::size_t i=limit;i-->0;){
                const auto steps=h.stepsToAction(i);
                check(steps && (*steps==0 || h.undo(d,std::size_t(-*steps))) &&
                      d.bpm==start+limit+2+i,"History row selected the wrong edit");
            }
            check(h.undo(d) && !h.undo(d) && d.bpm==start+limit+1,"Undo crossed evicted edits");
            check(h.redo(d,limit) && !h.canRedo() && d.bpm==start+2*limit+1,"Redo lost latest edit");
            check(h.undo(d,limit-1),"Could not return to oldest edit");
            auto before=d;
            d.referenceHz=443;
            h.commit(before,d);
            check(h.actions().size()==2 && !h.canRedo() && h.stepsToAction(0)==-1 &&
                  h.undo(d) && d==before,"Branch retained stale future edits");
        }
    });
    test("shorten history before the retained edits", [] {
        for(const int undone:{0,2,8,10}){
            History h;
            Document d;
            const auto start=d;
            for(int i=1;i<=10;++i){
                auto before=d;
                d.bpm=start.bpm+i;
                h.commit(before,d);
            }
            if(undone)check(h.undo(d,undone),"Failed to prepare redo");
            h.setActionLimit(4);
            check(h.actions().size()==4 && d.bpm==start.bpm+10-undone,"Resize moved the cursor");
            const auto jump=h.stepsToAction(0);
            check(jump && (*jump<0?h.undo(d,std::size_t(-*jump)):h.redo(d,std::size_t(*jump))) &&
                  d.bpm==start.bpm+7,"Resize lost first retained edit");
            check(h.undo(d) && !h.canUndo() && d.bpm==start.bpm+6,"Resize lost undo boundary");
            check(h.returnToReset(d) && d==start && h.redo(d,5) && d.bpm==start.bpm+10,
                  "Resized history did not survive reset and redo");
        }
    });
    test("last reset survives undo eviction and branching", [] {
        History h;
        Document d;
        const auto start=d;
        for(int i=1;i<=212;++i){
            auto before=d;
            d.bpm=start.bpm+i;
            h.commit(std::move(before),d);
        }
        const auto end=d;
        check(h.undoSnapshots().size()==200 && h.undo(d,4),"Snapshot budget changed");
        check(h.returnToReset(d) && d==start && h.atReset() && !h.canUndo() && h.canRedo(),"Opening state expired");
        check(h.stepsToAction(0)==2 && h.stepsToAction(199)==201 && !h.stepsToAction(200),"Reset lost retained steps");
        check(h.redo(d) && d.bpm==start.bpm+12 && !h.actionApplied(0),"Wrong first retained redo");
        check(h.redo(d,200) && d==end,"Reset lost the original redo chain");
        h.setActionLimit(1);
        check(h.returnToReset(d) && d==start && h.stepsToAction(0)==2,"Limited log lost reset");
        d.bpm=77;
        h.commit(start,d);
        check(!h.canRedo() && h.stepsToAction(0)==0 && h.undo(d) && d==start,"Branch from reset kept old actions");
        h.reset(std::make_shared<const Document>(end));
        d=end;d.bpm=81;
        h.commit(end,d);
        check(h.returnToReset(d) && d==end && !h.returnToReset(d),"New project kept previous opening snapshot");
    });
    test("project exact roundtrip and backup", [&] {
        auto d = demoDocument();
        d.patterns[0].notes[0].pitch = Pitch::relative(32.0);
        d.patterns[0].notes[0].pitch.exactRatio = Ratio{"9007199254740993", "6004799503160662"};
        d.patterns[0].notes[0].start = Beat(1, 7);
        auto path = out / "roundtrip.cwv";
        saveProject(d, path);
        check(loadProject(path) == d, "Project loss");
        auto unicode = out / cw::pathFromUtf8("音织工程.cwv");
        saveProject(d, unicode);
        check(loadProject(unicode) == d, "Unicode project path");
        d.edo = 53;
        saveProject(d, path);
        check(std::filesystem::exists(path.string() + ".bak"), "Missing backup");
        check(loadProject(path) == d, "Replacement loss");
        std::ofstream(out / "corrupt.cwv") << "broken";
        rejects([&] { loadProject(out / "corrupt.cwv"); });
    });
    test("Instrument-track note parts preserve pitch and legacy routing", [&] {
        auto d = demoDocument();
        Channel other = d.channels[0];
        other.id = newId();
        other.name = "Strings";
        d.channels.push_back(other);
        auto before = d.patterns[0].notes;
        d.clips[0].channelId = other.id;
        auto plan = compilePlayback(d, 48000);
        check(!plan.events.empty(), "Missing track events");
        for (auto &e : plan.events)
            check(e.channel == 1, "Part ignored instrument track binding");
        check(d.patterns[0].notes == before, "Track assignment modified pitches or notes");
        saveProject(d, out / "track-part.cwv");
        check(loadProject(out / "track-part.cwv") == d, "Track binding roundtrip loss");
        d.clips[0].channelId.clear();
        for (auto &e : compilePlayback(d, 48000).events)
            check(e.channel == 0, "Legacy routing changed");
        d.clips[0].channelId = "missing";
        rejects([&] { validate(d); });
    });
    test("Linear tempo integrates in musical beats and preserves automation", [&] {
        auto d=demoDocument();d.tempo={{newId(),Beat{},120,true},{newId(),Beat(4),240,false}};
        TempoMap map(d);near(map.secondsAt(4),2*std::log(2.),1e-12,"Ramp integral incorrect");near(map.bpmAt(2),180,1e-12,"Ramp midpoint incorrect");
        for(int n=0;n<=1000;++n){const double beat=n/100.;near(map.beatAt(map.secondsAt(beat)),beat,1e-11,"Ramp time roundtrip");}
        d.tempo[0].bpm=240;d.tempo[1].bpm=120;TempoMap down(d);near(down.secondsAt(4),2*std::log(2.),1e-12,"Descending integral incorrect");
        d.automation={{newId(),"","gainDb",true,false,{{newId(),Beat{},-12},{newId(),Beat(4),0}}}};
        const auto plan=compilePlayback(d,48000);near(plan.masterAutomation.valueAt(down.secondsAt(2)*48000,0),-6,1e-10,"Ramp automation not beat linear");
        saveProject(d,out/"linear-tempo.cwv");check(loadProject(out/"linear-tempo.cwv")==d,"Ramp persistence lost");std::filesystem::remove(out/"linear-tempo.mid");exportMidi(d,out/"linear-tempo.mid");
    });
    test("Plugin auxiliary inputs persist with explicit version and validation", [&] {
        auto document=demoDocument();document.mixer[1].effects.push_back({newId(),"fixture.clap",{},0,true});
        auto &routes=document.mixer[1].effects[0].inputRoutes;routes={{101,2,true},{2,3,false}};
        saveProject(document,out/"auxiliary-routes.cwv");check(loadProject(out/"auxiliary-routes.cwv")==document,"Auxiliary routes did not roundtrip");
        auto write=[&](nlohmann::json data,const char *name){auto file=out/name;auto text=data.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,file.string().c_str(),0),"Aux schema ZIP init");bool ok=mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(ok,"Aux schema ZIP write");return file;};
        auto legacy=nlohmann::json::parse(documentJson(document));legacy["formatVersion"]=25;
        rejects([&]{loadProject(write(legacy,"aux-invalid-v25.cwv"));});
        routes.clear();legacy=nlohmann::json::parse(documentJson(document));legacy["formatVersion"]=25;for(auto &strip:legacy["mixer"])for(auto &effect:strip["effects"])effect.erase("inputRoutes");
        check(loadProject(write(legacy,"aux-legacy-v25.cwv"))==document,"Old FX projects did not migrate with empty auxiliary routes");
        for(const auto &invalid:std::vector<std::vector<PluginInputRoute>>{{{0,2,false}},{{101,0,true}},{{101,99,true}},{{UINT32_MAX,2,true}},{{101,2,true},{101,3,true}}}){routes=invalid;rejects([&]{validate(document);});}
        routes={{101,2,true}};auto bad=nlohmann::json::parse(documentJson(document));bad["mixer"][1]["effects"][0]["inputRoutes"][0]["input"]=-1;rejects([&]{loadProject(write(bad,"aux-negative-input.cwv"));});
    });
    test("future project rejected", [&] {
        auto json = documentJson(demoDocument());
        auto pos = json.find("\"formatVersion\": 27");
        check(pos!=std::string::npos,"Current format field missing");
        const int future=projectData(demoDocument(),true).at("formatVersion").get<int>()+1;
        json.replace(pos, 19, "\"formatVersion\": "+std::to_string(future));
        mz_zip_archive zip{};
        auto path = out / "future.cwv";
        check(mz_zip_writer_init_file(&zip, path.string().c_str(), 0), "ZIP init");
        mz_zip_writer_add_mem(&zip, "document.json", json.data(), json.size(), 0);
        mz_zip_writer_finalize_archive(&zip);
        mz_zip_writer_end(&zip);
        rejects([&] { loadProject(path); });
    });
    test("SF2 identity pool reclaims expired banks of different lengths", [&] {
        const auto path=out/("bank-"+newId()+".bin");
        probe::Allocations trace;
        for(unsigned size=1;size<=128;++size){
            std::ofstream file(path,std::ios::binary|std::ios::trunc);
            file<<std::string(size,'x');
            file.close();
            check(bool(file),"Cannot write identity fixture");
            // Warm up streams and the hash tables before counting retained allocations.
            if(size>8)probe::enter(&trace);
            try { identifySf2Asset(path); }
            catch(...){probe::leave();throw;}
            probe::leave();
        }
        std::filesystem::remove(path);
        check(trace.allocations.load()>0 && trace.allocations.load()<=trace.deallocations.load()+8,
            "Expired identities still accumulate per file length");
    });
    test("calibrated SF2 pitch <=0.1 cent", [&] {
        for (double hz : {440., 442., 432., 431.123456, standardHz(64.5), 564.707394927678}) {
            Sf2Instrument s(sine, 48000);
            check(s.noteOn(1, hz, .8), "NoteOn");
            auto audio = sound(s);
            auto actual = frequency(audio);
            double error = std::abs(hzToCents(actual, hz));
            std::cout << "  target " << hz << " actual " << actual << " error " << error
                      << " cents\n";
            check(error <= .1, "SF2 pitch error");
        }
    });
    test("EDO snapping and grid share the fractional tonic", [&] {
        auto d = demoDocument();
        check(d.pitchSnap && d.timeSnap, "New projects must start with pitch and time snap");
        d.edo = 31;
        for(double offset : {0., 17.375, -23.625}) {
            d.tuning.rootCents = -900 + offset;
            const auto tonic = d.referenceHz * std::exp2(d.tuning.rootCents / 1200);
            const auto degree = tonic * std::exp2(2. / 31);
            near(tuningSnap(tonic * 1.001, d), tonic, 1e-10, "C tonic");
            near(tuningSnap(degree * 1.001, d), degree, 1e-10, "Second 31-EDO step");
            const auto grid = tuningGrid(d, tonic * .98, tonic * 1.08);
            for(const auto expected : {tonic, degree})
                check(std::ranges::any_of(grid,[&](double hz){return std::abs(hz-expected)<1e-10;}),
                      "Tuning grid and snap use different roots");
        }
        const auto file = out / "fractional-tonic.cwv";
        saveProject(d, file);
        const auto restored = loadProject(file);
        check(restored.tuning.rootCents == d.tuning.rootCents && restored.pitchSnap == d.pitchSnap,
              "Tonic or free-pitch preference did not roundtrip");
    });
    test("same-key voices and independent note-off", [&] {
        Sf2Instrument s(sine, 48000);
        double a = 440, b = 440 * std::exp2(32.0 / 1200);
        check(s.noteOn(1, a, .8) && s.noteOn(2, b, .8), "Dual note-on");
        check(s.logicalVoices() == 2, "Voices shared");
        auto mix = sound(s);
        check(spectral(mix, a) > .005 && spectral(mix, b) > .005, "Both pitches absent");
        s.noteOff(1);
        check(s.logicalVoices() == 1, "NoteOff stopped both");
        auto remaining = sound(s);
        check(spectral(remaining, b) > .005, "Remaining pitch absent");
        check(spectral(remaining, a) < spectral(remaining, b) * .1, "Stopped pitch remains");
    });
    test("128 logical voices and stealing", [&] {
        Sf2Instrument s(sine, 48000);
        for (unsigned i = 1; i <= 128; ++i)
            check(s.noteOn(i, 440 + i * .05, .2), "128-voice note-on");
        check(s.logicalVoices() == 128, "128 voices");
        s.noteOn(129, 450, .2);
        check(s.stolen() == 1 && s.logicalVoices() == 128, "Steal policy");
        s.silence();
        check(s.logicalVoices() == 0, "Panic");
        check(!s.noteOn(200, 28160, .5), "Nyquist pitch should not play");
    });
    test("default CC0 piano loads and sounds", [&] {
        Sf2Instrument s(piano, 48000);
        check(s.noteOn(1, 564.707394927678, .8), "Default noteOn");
        auto a = sound(s);
        double energy = 0;
        for (auto x : a)
            energy += x * x;
        check(energy > .1, "Default piano silent");
    });
    test("Default piano playback and WAV preserve the two Db4 microtones", [&] {
        Document d;
        d.channels.front().asset = pathToUtf8(std::filesystem::absolute(piano));
        d.edo = 31;
        d.pitchSnap = true;
        d.tuning.rootCents = -882.625;
        const double db = standardHz(61);
        const double lower = db * std::exp2(-20.34 / 1200.);
        const double upper = db * std::exp2(25.81 / 1200.);
        auto &notes = d.patterns.front().notes;
        notes.push_back({newId(), Beat(0), Beat(2), {PitchBinding::AbsoluteHz, lower, {}}, .75, d.channels.front().id});
        notes.push_back({newId(), Beat(4), Beat(2), {PitchBinding::AbsoluteHz, upper, {}}, .75, d.channels.front().id});

        const auto project = out / ("microtonal-piano-" + newId() + ".cwv");
        const auto wave = project.parent_path() / (project.stem().string() + ".wav");
        saveProject(d, project);
        const auto reopened = loadProject(project);
        check(reopened == d, "Project round trip changed the notes or tuning");
        exportWav(reopened, out, wave, 48000, nullptr, 0, WavEncoding::Float32);
        const auto rendered = SampleAsset::load(wave);
        constexpr unsigned frames = 120000;
        check(rendered.frames() >= frames, "Export ended before the second microtone");
        auto playback = std::make_unique<AudioEngine>();
        playback->prepare(reopened, out, 48000, false);
        std::vector<float> realtime(frames * 2);
        for (unsigned offset = 0; offset < frames;) {
            const auto count = std::min(256u, frames - offset);
            playback->process(realtime.data() + offset * 2, count);
            offset += count;
        }
        for (std::size_t i = 0; i < realtime.size(); ++i)
            near(realtime[i], rendered.stereo[i], 1e-6, "Playback differs from exported piano audio");
        // One-period normalized correlation is robust to the recorded piano's
        // overtones. The expected difference is independent of sample detuning.
        auto measured = [&](unsigned offset) {
            constexpr int firstLag = 155, lastLag = 195;
            std::array<double, lastLag - firstLag + 1> scores{};
            scores.fill(-1);
            for (int lag = firstLag; lag <= lastLag; ++lag) {
                double xy = 0, xx = 0, yy = 0;
                for (unsigned i = offset + 4000; i < offset + 20000; ++i) {
                    const double x = rendered.stereo[2 * i], y = rendered.stereo[2 * (i + lag)];
                    xy += x * y; xx += x * x; yy += y * y;
                }
                if (xx > 0 && yy > 0)
                    scores[lag - firstLag] = xy / std::sqrt(xx * yy);
            }
            const auto best = std::max_element(scores.begin(), scores.end());
            check(best != scores.begin() && best != scores.end() - 1 && *best > .8,
                  "Default piano pitch could not be measured");
            const double peakOffset = .5 * (*(best - 1) - *(best + 1)) /
                                      (*(best - 1) - 2 * *best + *(best + 1));
            return 48000. / (firstLag + (best - scores.begin()) + peakOffset);
        };
        const double lowHz = measured(0), highHz = measured(96000);
        const double cents = hzToCents(highHz, lowHz);
        near(cents, 46.15, 2., "Default piano playback lost the intended pitch interval");
        std::cout << "  Playback and WAV " << lowHz << " Hz / " << highHz << " Hz, measured " << cents << " cents\n";
    });
    test("scheduler clip identities and offline equivalence", [&] {
        auto d = demoDocument();
        auto plan = compilePlayback(d, 48000);
        check(plan.events.size() == 12, "Event count");
        d.clips.push_back({newId(), "pattern-1", Beat(1), Beat(8)});
        auto repeated = compilePlayback(d, 48000);
        check(repeated.events.size() == 24, "Clip instance count");
        AudioEngine a, b;
        a.prepare(d, sine, 48000);
        b.prepare(d, sine, 48000);
        std::array<float, 512> x{}, y{};
        for (int block = 0; block < 200; ++block) {
            a.process(x.data(), 256);
            b.process(y.data(), 256);
            for (size_t i = 0; i < x.size(); ++i)
                near(x[i], y[i], 1e-6, "Render mismatch");
        }
        auto path = out / "demo.wav";
        if (std::filesystem::exists(path))
            std::filesystem::remove(path);
        exportWav(d, sine, path);
        SF_INFO info{};
        auto *f = sf_open(path.string().c_str(), SFM_READ, &info);
        check(f != nullptr, "WAV reopen");
        check(info.samplerate == 48000 && info.channels == 2, "WAV format");
        AudioEngine realtime;
        realtime.prepare(d, sine, 48000);
        std::array<float, 512> actual{}, expected{};
        for (int block = 0; block < 100; ++block) {
            realtime.process(expected.data(), 256);
            check(sf_readf_float(f, actual.data(), 256) == 256, "WAV frame count");
            for (size_t i = 0; i < 512; ++i)
                near(actual[i], expected[i], 1e-6, "Offline WAV versus realtime internal capture");
        }
        sf_close(f);
    });

    test("Chinese English localization without document mutation", [] {
        auto document = demoDocument(), before = document;
        check(std::string(localized("Play", Language::Chinese)) == "播放", "Chinese translation");
        check(std::string(localized("Play", Language::English)) == "Play", "English translation");
        check(std::string(localized("Audio stop failed; check device connection.",Language::Chinese))=="音频停止失败，请检查设备连接。","Device stop warning untranslated");
        check(std::string(localized("Audio stop failed; check device connection.",Language::English))=="Audio stop failed; check device connection.","English stop warning changed");
        check(std::string(localized("WASAPI %.0f Hz / %u frames", Language::Chinese)).find("%u") !=
                  std::string::npos,
              "Translated format arguments");
        check(std::string(localized("Missing asset detail", Language::Chinese)) ==
                  "Missing asset detail",
              "Diagnostic fallback");
        check(document == before, "Language changed musical data");
    });
    auto writeSample = [&](const std::filesystem::path &path, bool ramp) {
        SF_INFO info{};
        info.channels = 1;
        info.samplerate = 48000;
        info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
        auto *f = sf_open(path.string().c_str(), SFM_WRITE, &info);
        check(f != nullptr, "Sample create");
        std::vector<float> samples(48000);
        for (int i = 0; i < 48000; ++i)
            samples[i] = ramp ? float(i) / 48000
                              : float(.5 * std::sin(2 * std::numbers::pi * 440 * i / 48000));
        check(sf_writef_float(f, samples.data(), 48000) == 48000, "Sample write");
        sf_close(f);
    };
    auto wav = out / "sampler-sine.wav", ramp = out / "sampler-ramp.wav";
    writeSample(wav, false);
    writeSample(ramp, true);
    std::filesystem::create_directories(out / "ui-assets");
    std::filesystem::copy_file(wav, out / "ui-assets/sampler-sine.wav",
                               std::filesystem::copy_options::overwrite_existing);
    test("sampler continuous pitch and independent note release", [&] {
        SamplerSettings settings;
        settings.loop = true;
        settings.attack = 0;
        settings.decay = 0;
        settings.release = 0;
        for (double hz : {339.286381589746, 564.707394927678}) {
            SamplerInstrument instrument(wav, 48000, settings);
            check(instrument.noteOn(1, hz, 1), "Sampler noteOn");
            std::vector<float> audio(96000);
            instrument.render(audio.data(), 48000);
            auto measured = frequency(audio);
            check(std::abs(1200 * std::log2(measured / hz)) < .1, "Sampler frequency error");
        }
        SamplerInstrument instrument(wav, 44100, settings);
        instrument.noteOn(1, 440, 1);
        instrument.noteOn(2, 445, .5);
        instrument.noteOff(1);
        check(instrument.logicalVoices() == 1, "Independent release");
        std::array<float, 882> audio{};
        instrument.render(audio.data(), 441);
        double energy = 0;
        for (auto x : audio)
            energy += x * x;
        check(energy > 1, "Remaining voice silent");
        instrument.silence();
        check(instrument.logicalVoices() == 0, "Sampler panic");
        check(!instrument.noteOn(1, 28160, 1), "Sampler Nyquist rejection");
    });
    test("sampler regions reverse loop velocity and voice capacity", [&] {
        SamplerSettings settings;
        settings.startSeconds = .1;
        settings.endSeconds = .2;
        settings.attack = 0;
        settings.decay = 0;
        settings.release = 0;
        SamplerInstrument forward(ramp, 48000, settings);
        forward.noteOn(1, 440, .5);
        std::vector<float> audio(10000);
        forward.render(audio.data(), 5000);
        near(audio[0], .05, 1e-6, "Region start/velocity");
        check(forward.logicalVoices() == 0, "One shot termination");
        settings.reverse = true;
        settings.loop = true;
        SamplerInstrument reverse(ramp, 48000, settings);
        reverse.noteOn(1, 440, 1);
        reverse.render(audio.data(), 5000);
        near(audio[0], 9599. / 48000, 1e-6, "Reverse start");
        near(audio[2 * 4800], audio[0], 1e-6, "Reverse loop");
        reverse.silence();
        for (int i = 1; i <= 129; ++i)
            reverse.noteOn(i, 440, .1);
        check(reverse.logicalVoices() == 128 && reverse.stolen() == 1,
              "Sampler deterministic stealing");
        settings.endSeconds = 2;
        rejects([&] { SamplerInstrument invalid(wav, 48000, settings); });
        rejects([&] { SampleAsset::load(out / "missing.wav"); });
    });
    test("sampler ADSR and resampling ratio", [&] {
        SamplerSettings settings;
        settings.loop = true;
        settings.attack = .01;
        settings.decay = .01;
        settings.sustain = .5;
        settings.release = .01;
        SamplerInstrument instrument(ramp, 48000, settings);
        instrument.noteOn(1, 440, 1);
        std::vector<float> audio(4000);
        instrument.render(audio.data(), 2000);
        near(audio[2 * 479], 479. / 48000, 1e-6, "Attack endpoint");
        near(audio[2 * 959], 959. / 48000 * .5, 1e-6, "Decay endpoint");
        instrument.noteOff(1);
        instrument.render(audio.data(), 600);
        near(audio[2 * 500], 0, 0, "Release silence");
        settings.attack = 0;
        settings.decay = 0;
        settings.sustain = 1;
        SamplerInstrument twice(ramp, 24000, settings);
        twice.noteOn(1, 440, 1);
        twice.render(audio.data(), 100);
        near(audio[2 * 50], 100. / 48000, 1e-6, "Source/output sample rate ratio");
    });
    test("Sinc sampler preserves microtonal pitch independent voices reverse loops and fractional seek", [&] {
        SamplerSettings settings;settings.resamplingQuality=1;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        for(double hz:{339.286381589746,564.707394927678}){SamplerInstrument sampler(wav,44100,settings);check(sampler.noteOn(1,hz,1),"Sinc noteOn failed");std::vector<float> audio(88200);sampler.render(audio.data(),44100);check(std::abs(1200*std::log2(frequency(audio,4000,35000,44100)/hz))<.1,"Sinc microtonal pitch error");check(!sampler.takeProcessingError(),"Sinc processing failed");}
        SamplerInstrument sampler(wav,48000,settings);sampler.noteOn(1,440,1);sampler.noteOn(2,445,.5);sampler.noteOff(1);check(sampler.logicalVoices()==1,"Sinc release affected other note");std::vector<float> audio(48000);sampler.render(audio.data(),24000);check(std::abs(1200*std::log2(frequency(audio,4000,20000)/445))<.1,"Remaining sinc voice pitch changed");sampler.setPitch(2,880);sampler.render(audio.data(),24000);check(std::abs(1200*std::log2(frequency(audio,4000,20000)/880))<.1,"Sinc setPitch did not update ratio");sampler.silence();check(!sampler.noteOn(1,.001,1),"Unsupported sinc ratio accepted");
        settings.startSeconds=.1;settings.endSeconds=.2;settings.reverse=true;
        SamplerInstrument reverse(wav,48000,settings);const double elapsed=1234.25/48000;
        check(reverse.seekNote(1,440,1,elapsed),"Fractional reverse seek rejected");audio.resize(12000);reverse.render(audio.data(),6000);double error=0;
        for(int i=1000;i<6000;++i){const auto position=9599-1234.25-i;const auto expected=.5*std::sin(2*std::numbers::pi*440*position/48000);error=std::max(error,std::abs(double(audio[2*i])-expected));}check(error<2e-5,"Sinc reverse loop or fractional phase changed");check(!reverse.seekNote(2,440,1,NAN),"Invalid sampler seek accepted");reverse.silence();for(int i=1;i<=129;++i)check(reverse.noteOn(i,440,.1),"Sinc voice allocation failed");check(reverse.logicalVoices()==128 && reverse.stolen()==1,"Sinc stealing not deterministic");
    });
    test("Sinc sampler suppresses downsampling aliasing while retaining pass band", [&] {
        SampleAsset source;source.sampleRate=48000;source.stereo.resize(96000);
        for(unsigned i=0;i<48000;++i){source.stereo[2*i]=float(.5*std::sin(2*std::numbers::pi*20000*i/48000));source.stereo[2*i+1]=float(.5*std::sin(2*std::numbers::pi*2000*i/48000));}
        const auto path=out/("sampler-alias-"+newId()+".wav");saveSpectralWav(source,path);
        SamplerSettings settings;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        auto render=[&](int quality){settings.resamplingQuality=quality;SamplerInstrument sampler(path,48000,settings);check(sampler.noteOn(1,880,1),"Alias note rejected");std::vector<float> audio(32000);sampler.render(audio.data(),16000);check(!sampler.takeProcessingError(),"Sinc alias render error");return audio;};
        const auto linear=render(0),sinc=render(1);double aliasLinear=0,aliasSinc=0,passError=0;
        for(unsigned i=4000;i<16000;++i){aliasLinear+=double(linear[2*i])*linear[2*i];aliasSinc+=double(sinc[2*i])*sinc[2*i];passError=std::max(passError,std::abs(double(sinc[2*i+1])-.5*std::sin(2*std::numbers::pi*4000*i/48000)));}
        std::cout<<"SINC ALIAS METRICS: rejection "<<10*std::log10(aliasLinear/std::max(aliasSinc,1e-30))<<" dB, pass error "<<passError<<"\n";
        check(aliasLinear>100 && aliasSinc/aliasLinear<1e-7,"Sinc alias rejection below 70 dB relative to linear");check(passError<2e-5,"Sinc pass-band phase or amplitude changed");
    });
    test("Sinc sampler block boundaries and project format 24 compatibility", [&] {
        SamplerSettings settings;settings.resamplingQuality=1;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        std::vector<float> contiguous(12000),chunked(12000);
        {SamplerInstrument sampler(wav,48000,settings);sampler.noteOn(1,564.707394927678,1);sampler.render(contiguous.data(),6000);}
        {SamplerInstrument sampler(wav,48000,settings);sampler.noteOn(1,564.707394927678,1);for(int at=0;at<6000;at+=37)sampler.render(chunked.data()+at*2,std::min(37,6000-at));}
        double error=0;for(unsigned i=0;i<12000;++i)error=std::max(error,std::abs(double(contiguous[i])-chunked[i]));check(error<1e-6,"Sinc output changed with render block boundaries");
        auto document=demoDocument();document.channels[0].kind="sampler";document.channels[0].asset=pathToUtf8(wav);document.channels[0].sampler=settings;const auto file=out/"sinc-sampler.cwv";saveProject(document,file);check(loadProject(file)==document,"Sinc quality save loss");
        auto write=[&](const nlohmann::json &j){const auto text=j.dump();mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,file.string().c_str(),0),"Sinc legacy zip init");const auto ok=mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);check(ok,"Sinc legacy zip write");};
        auto j=nlohmann::json::parse(documentJson(document));j["formatVersion"]=23;write(j);bool rejected=false;try{loadProject(file);}catch(const std::exception &e){rejected=std::string(e.what())=="Sinc resampling requires project format 24";}check(rejected,"Legacy schema accepted sinc mode");j["channels"][0]["sampler"].erase("resamplingQuality");write(j);document.channels[0].sampler.resamplingQuality=0;check(loadProject(file)==document,"Legacy sampler did not retain linear mode");settings.resamplingQuality=2;rejects([&]{validateSampler(settings);});
    });
    test("Sinc sampler realtime engine and offline WAV match", [&] {
        auto document=demoDocument();auto &channel=document.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(wav);channel.sampler.resamplingQuality=1;channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.loop=true;
        document.patterns[0].notes={{newId(),Beat{},Beat(1),Pitch{PitchBinding::AbsoluteHz,564.707394927678,{}},1,channel.id}};document.clips[0].length=Beat(1);
        auto path=out/("sinc-engine-"+newId()+".wav");check(!exportWav(document,wav,path,48000,nullptr,0),"Unexpected sinc WAV tail safety cap");const auto offline=SampleAsset::load(path);AudioEngine engine;engine.prepare(document,wav,48000,false);std::vector<float> live(offline.stereo.size());
        for(std::size_t at=0;at<offline.frames();at+=256)engine.process(live.data()+at*2,std::uint32_t(std::min<std::size_t>(256,offline.frames()-at)));
        double error=0,energy=0;for(std::size_t i=0;i<live.size();++i){error=std::max(error,std::abs(double(live[i])-offline.stereo[i]));energy+=double(live[i])*live[i];}check(energy>1 && error<1e-6 && !engine.takePluginProcessingError(),"Sinc live/offline audio mismatch");
    });
    test("multi instrument routing mute solo and sampler persistence", [&] {
        auto d = demoDocument();
        d.channels[0].asset = pathToUtf8(sine);
        d.channels[0].pan = -1;
        Channel channel;
        channel.id = "sampler";
        channel.name = "Test sampler";
        channel.kind = "sampler";
        channel.asset = pathToUtf8(wav);
        channel.pan = 1;
        channel.sampler.loop = true;
        channel.sampler.attack = 0;
        d.channels.push_back(channel);
        auto note = d.patterns[0].notes[0];
        note.id = newId();
        note.channelId = "sampler";
        note.pitch.value = 445;
        d.patterns[0].notes.push_back(note);
        auto path = out / "multi.cwv";
        saveProject(d, path);
        check(loadProject(path) == d, "Sampler state roundtrip");
        AudioEngine engine;
        engine.prepare(d, out, 48000);
        std::vector<float> audio(2000);
        engine.process(audio.data(), 1000);
        double left = 0, right = 0;
        for (int i = 0; i < 1000; ++i) {
            left += audio[2 * i] * audio[2 * i];
            right += audio[2 * i + 1] * audio[2 * i + 1];
        }
        check(left > 0 && right > 0, "Multi source pan");
        d.channels[1].solo = true;
        auto plan = compilePlayback(d, 48000);
        check(std::ranges::count_if(plan.events,[](const auto &e){return !e.pitch && !e.expression;})==14, "Muted voices remain scheduled for live unmute");
        engine.prepare(d, out, 48000);
        engine.process(audio.data(), 1000);
        for (int i = 0; i < 1000; ++i)
            near(audio[2 * i], 0, 0, "Solo left channel");
        d.channels[1].muted = true;
        engine.updateMix(d);
        engine.process(audio.data(), 1000);
        check(std::ranges::any_of(audio, [](float value){return value!=0;}), "Solo should override mute");
        d.channels[0].muted = true;
        d.channels[1].solo = false;
        engine.updateMix(d);
        engine.process(audio.data(), 1000);
        for (auto x : audio)
            near(x, 0, 0, "Mute restored on leaving solo");
    });
    test("version one migration preserves notes", [&] {
        auto d = demoDocument();
        auto legacy = nlohmann::json::parse(documentJson(d));
        legacy["formatVersion"] = 1;
        legacy.erase("mixer");
        for (auto &channel : legacy["channels"]) {
            channel.erase("solo");
            channel.erase("sampler");
        }
        auto text = legacy.dump();
        mz_zip_archive zip{};
        auto path = out / "version-one.cwv";
        check(mz_zip_writer_init_file(&zip, path.string().c_str(), 0), "Legacy ZIP init");
        mz_zip_writer_add_mem(&zip, "document.json", text.data(), text.size(), 0);
        mz_zip_writer_finalize_archive(&zip);
        mz_zip_writer_end(&zip);
        check(loadProject(path) == d, "Legacy document migration");
    });

    test("SoundFont import and audition can open a bank without preset 0:0", [&] {
        std::ifstream input(sine,std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(input)),{});
        const auto table=data.find("phdr");
        check(table!=std::string::npos && data.size()-table>=84,"Missing fixture preset header");
        data[table+8+20]=7;
        data[table+8+22]=1;
        const auto file=out/"nonzero-bank.sf2";
        std::ofstream(file,std::ios::binary).write(data.data(),data.size());
        Document d;
        assignAsset(d,file,0);
        const auto &c=d.channels.front();
        check(c.bank==1 && c.preset==7,"Imported a nonexistent SoundFont preset");
        Sf2Instrument synth(file,48000,c.bank,c.preset);
        check(synth.noteOn(1,440,.75),"Nonzero SoundFont preset rejected note");
        near(frequency(sound(synth)),440,1,"Imported SoundFont preset did not play");
        const std::array files{file,sine};
        appendAssets(d,files);
        check(d.channels[1].bank==1 && d.channels[1].preset==7 &&
              d.channels[2].bank==0 && d.channels[2].preset==0,"Batch import mixed up presets");
    });
    test("asset browse replacement and track independence", [&] {
        auto d = demoDocument(), original = d;
        auto notes = d.patterns;
        assignAsset(d, wav, 0);
        check(d.patterns == notes && d.channels[0].id == original.channels[0].id,
              "Replacing a sample changed note data or channel identity");
        check(d.channels[0].kind == "sampler", "Sample kind");
        auto index = assignAsset(d, sine);
        check(index == 1 && d.channels[1].kind == "sf2" && d.channels[1].mixer == 2,
              "New independent track");
        std::filesystem::create_directories(out / "sample-folder");
        std::ofstream(out / "ignore.txt") << "not an audio asset";
        auto entries = listAssets(out);
        check(std::any_of(entries.begin(), entries.end(),
                          [&](auto &e) { return e.path.filename() == wav.filename(); }),
              "WAV missing from browser");
        check(std::none_of(entries.begin(), entries.end(),
                           [](auto &e) { return e.path.extension() == ".txt"; }),
              "Unsupported file in browser");
        auto before = d;
        rejects([&] { assignAsset(d, out / "missing.wav", 0); });
        check(d == before, "Failed replacement modified document");
        saveProject(d, out / "tracks.cwv");
        check(loadProject(out / "tracks.cwv") == d, "Track state loss");
    });
    test("Output scope retains channel identity and compares fractional cycles", [&] {
        auto tap = std::make_unique<OutputAudioTap>();
        auto snapshot = std::make_unique<OutputAudioTap::Stereo>();
        unsigned valid = 0;
        check(!tap->read(*snapshot, &valid), "Inactive scope has no samples");
        constexpr double root = 523.2511306011972;
        for (double rate : {44100., 48000., 192000.}) {
            tap->select(0, MixerTapPoint::Eq);
            check(!tap->read(*snapshot), "Scope reused the previous transport's samples");
            std::array<float, 512> block{};
            for (int offset = 0; offset < 70000; offset += 256) {
                for (int i = 0; i < 256; ++i) {
                    const double t = 2 * std::numbers::pi * root * (offset + i) / rate;
                    block[2*i] = float((std::sin(t) + std::sin(t*1.25) + std::sin(t*1.5)) / 3);
                    block[2*i+1] = float((std::sin(t) + std::sin(t*std::exp2(4./12)) + std::sin(t*std::exp2(7./12))) / 3);
                }
                tap->write(tap->source(), block.data(), 256);
                if (!offset) {
                    check(tap->read(*snapshot, &valid) && valid == 256, "Scope counted startup padding as audio");
                    check(!OscilloscopeTrace(block, rate, root/4, 1).ready(), "Too little data for two cycles");
                }
            }
            check(tap->read(*snapshot, &valid) && valid == OutputAudioTap::frames, "Scope ring did not wrap");
            const OscilloscopeTrace just(*snapshot, rate, root/4, 1), equal(*snapshot, rate, root/4, 2);
            check(just.ready() && just.peak > .5 && just.errorPercent < .2, "4:5:6 cycles should line up");
            check(equal.ready() && equal.errorPercent > 8, "12-EDO cycles were incorrectly aligned");
            tap->select(33, MixerTapPoint::Eq);
            check(!tap->read(*snapshot), "Disabled scope retained an active source");
        }
        snapshot->fill(0);
        const OscilloscopeTrace silence(*snapshot, 48000, root/4, 0);
        check(silence.ready() && silence.peak == 0 && silence.errorPercent == 0, "Invalid silent trace");
    });
    test("live insert mixer routing meters and mute solo", [&] {
        auto d = demoDocument();
        assignAsset(d, wav, 0);
        d.channels[0].sampler.loop = true;
        d.channels[0].sampler.attack = 0;
        d.channels[0].sampler.decay = 0;
        d.channels[0].mixer = 1;
        d.masterGain = 1;
        d.patterns[0].notes = {{newId(), Beat(0), Beat(8), Pitch{}, 1, d.channels[0].id}};
        AudioEngine mixer, reference;
        mixer.prepare(d, out, 48000);
        reference.prepare(d, out, 48000);
        std::array<float, 512> actual{}, expected{};
        mixer.process(actual.data(), 256);
        reference.process(expected.data(), 256);
        check(mixer.busPeak(1) > .1, "Insert meter silent");
        d.mixer[1].gain = .5;
        d.mixer[1].pan = 1;
        mixer.updateMix(d);
        mixer.process(actual.data(), 256);
        reference.process(expected.data(), 256);
        for (int i = 0; i < 256; ++i) {
            near(actual[2 * i], 0, 0, "Live pan left");
            near(actual[2 * i + 1], expected[2 * i + 1] * .5, 1e-6, "Live insert gain");
        }
        d.mixer[1].muted = true;
        mixer.updateMix(d);
        mixer.process(actual.data(), 256);
        reference.process(expected.data(), 256);
        for (auto x : actual)
            near(x, 0, 0, "Live insert mute");
        d.mixer[1].muted = false;
        d.mixer[2].solo = true;
        mixer.updateMix(d);
        mixer.process(actual.data(), 256);
        reference.process(expected.data(), 256);
        for (auto x : actual)
            near(x, 0, 0, "Insert solo suppression");
        d.channels[0].mixer = 2;
        mixer.updateMix(d);
        mixer.process(actual.data(), 256);
        reference.process(expected.data(), 256);
        for (std::size_t i = 0; i < 512; ++i)
            near(actual[i], expected[i], 1e-6, "Live route did not reach solo insert");
        d.mixer[0].muted = true;
        mixer.updateMix(d);
        mixer.process(actual.data(), 256);
        for (auto x : actual)
            near(x, 0, 0, "Master mute");
        check(mixer.busPeak(2) > .1 && mixer.busPeak(0) == 0, "Pre-master and post-master meters");
        saveProject(d, out / "mixer.cwv");
        check(loadProject(out / "mixer.cwv") == d, "Mixer state roundtrip");
    });
    test("keyboard preview queue sounds without changing document", [&] {
        auto d = demoDocument();
        assignAsset(d, wav, 0);
        d.channels[0].sampler.loop = true;
        d.channels[0].sampler.attack = 0;
        d.channels[0].sampler.decay = 0;
        d.channels[0].sampler.release = 0;
        auto before = d;
        AudioEngine engine;
        engine.prepare(d, out, 48000);
        engine.setAuditionOnly(true);
        auto id = (std::uint64_t(1) << 63) | 1;
        check(engine.previewNote(id, 0, 564.707394927678, 1, true), "Preview enqueue");
        std::vector<float> audio(96000);
        engine.process(audio.data(), 48000);
        check(std::abs(1200 * std::log2(frequency(audio) / 564.707394927678)) < .1,
              "Keyboard preview pitch");
        check(engine.position() == 0 && d == before, "Preview changed transport or notes");
        engine.previewNote(id, 0, 440, 1, false);
        engine.process(audio.data(), 256);
        for (int i = 0; i < 512; ++i)
            near(audio[i], 0, 0, "Preview release");
        for (int i = 0; i < 255; ++i)
            check(engine.previewNote(id + i, 0, 440, .1, true), "Preview queue capacity");
        check(!engine.previewNote(id, 0, 440, .1, false), "Expected full queue fallback");
        engine.process(audio.data(), 256);
        for (int i = 0; i < 512; ++i)
            near(audio[i], 0, 0, "Emergency note-off lost");
    });
    test("timestamped audition uses exact sample boundaries and stable control ordering", [&] {
        auto d=demoDocument();assignAsset(d,wav,0);
        d.patterns[0].notes.clear();d.channels[0].sampler.loop=true;
        d.channels[0].sampler.attack=0;d.channels[0].sampler.decay=0;d.channels[0].sampler.release=0;
        const auto before=d;constexpr std::uint64_t epoch=10000000000ULL,id=(1ULL<<63)|1;
        for(const double rate:{44100.,48000.,96000.})for(const bool audition:{false,true}){
            AudioEngine timed,reference;timed.prepare(d,out,rate);reference.prepare(d,out,rate);
            timed.setAuditionOnly(audition);reference.setAuditionOnly(audition);
            const auto at=[&](unsigned frame){return epoch+std::uint64_t(std::llround(frame*1e9/rate));};
            // Intentionally enqueue out of timestamp order. Equal timestamps retain arrival order.
            check(timed.previewNote(id,0,431,.8,false,0,at(311)),"Timed off rejected");
            check(timed.previewNote(id,0,431,.8,true,0,at(73)),"Timed on rejected");
            check(timed.previewPitch(id,0,445,at(129)),"Timed pitch rejected");
            check(timed.previewControlChange(0,0,7,0,at(199)),"Timed CC rejected");
            check(timed.previewControlChange(0,0,7,100,at(199)),"Timed CC order rejected");
            check(timed.previewExpression(id,0,.3,false,at(151)),"Timed expression rejected");
            std::vector<float> actual(1024),expected(1024);
            // Different callback sizes must not move any event.
            unsigned cursor=0;for(unsigned count:{64u,64u,128u,256u}){
                timed.processInputAt(nullptr,0,actual.data()+2*cursor,count,at(cursor));cursor+=count;
            }
            cursor=0;
            for(unsigned boundary:{73u,129u,151u,199u,311u,512u}){
                reference.processInputAt(nullptr,0,expected.data()+2*cursor,boundary-cursor,at(cursor));cursor=boundary;
                if(boundary==73)reference.previewNote(id,0,431,.8,true);
                if(boundary==129)reference.previewPitch(id,0,445);
                if(boundary==151)reference.previewExpression(id,0,.3,false);
                if(boundary==199){reference.previewControlChange(0,0,7,0);reference.previewControlChange(0,0,7,100);}
                if(boundary==311)reference.previewNote(id,0,431,0,false);
            }
            double peak=0;for(unsigned i=0;i<actual.size();++i){near(actual[i],expected[i],1e-6,"Scheduled audio differs from sample-split reference");peak=std::max(peak,double(std::abs(actual[i])));}
            check(peak>.01,"Scheduled audition silent");
            for(unsigned i=0;i<146;++i)near(actual[i],0,0,"Audition started before frame73");
            for(unsigned i=622;i<actual.size();++i)near(actual[i],0,0,"Audition stopped after frame311");
            check(!timed.latePreviewEvents() && !timed.droppedPreviewEvents(),"On-time event counted as late/dropped");
        }
        check(d==before,"Timed audition modified document");
    });
    test("timestamped audition defers future events, reports late input and panics on overflow", [&] {
        auto d=demoDocument();assignAsset(d,wav,0);d.patterns[0].notes.clear();d.channels[0].sampler.loop=true;
        d.channels[0].sampler.attack=0;d.channels[0].sampler.decay=0;d.channels[0].sampler.release=0;
        AudioEngine engine;engine.prepare(d,out,48000);engine.setAuditionOnly(true);
        constexpr std::uint64_t epoch=10000000000ULL,id=(1ULL<<63)|1;
        std::array<float,512> samples{};
        // An extremely distant future timestamp cannot overflow integer conversion or block immediate events.
        check(engine.previewNote(id+1,0,440,1,true,0,UINT64_MAX),"Future enqueue rejected");
        check(engine.previewNote(id,0,431,1,true),"Immediate enqueue rejected");
        engine.processInputAt(nullptr,0,samples.data(),256,epoch);
        check(std::any_of(samples.begin(),samples.end(),[](float x){return std::abs(x)>.01f;}),"Future event blocked immediate note");
        engine.previewNote(id,0,431,0,false,0,epoch-1000000);
        engine.processInputAt(nullptr,0,samples.data(),256,epoch+6000000);
        check(engine.latePreviewEvents()==1,"Late event not reported");
        for(float x:samples)near(x,0,0,"Late NoteOff not executed immediately");
        // The distant event above occupies one of the 512 slots. Fill persistent pending storage over multiple callbacks, not merely the producer ring.
        for(unsigned batch=0;batch<4;++batch) {
            for(unsigned i=0;i<(batch==3 ? 127u : 128u);++i)check(engine.previewNote(id+2+128*batch+i,0,440,.1,true,0,UINT64_MAX),"Pending batch rejected");
            engine.processInputAt(nullptr,0,samples.data(),256,epoch+12000000+batch*6000000);
        }
        check(engine.droppedPreviewEvents()==0,"Pending queue overflowed before capacity");
        check(engine.previewNote(id+600,0,440,.1,true,0,UINT64_MAX),"Pending overflow enqueue rejected");
        engine.processInputAt(nullptr,0,samples.data(),256,epoch+36000000);
        check(engine.droppedPreviewEvents()==1,"Pending overflow not reported");
        for(float x:samples)near(x,0,0,"Pending overflow did not panic");
        engine.previewNote(id,0,431,1,true);engine.processInputAt(nullptr,0,samples.data(),256,epoch+42000000);
        check(std::any_of(samples.begin(),samples.end(),[](float x){return std::abs(x)>.01f;}),"Queue did not recover after pending panic");
        engine.seek(0);engine.setAuditionOnly(true);engine.processInputAt(nullptr,0,samples.data(),256,epoch+48000000);
        for(float x:samples)near(x,0,0,"Seek retained scheduled preview notes");
    });
    test("MIDI input lead converts the hardware period to engine sample units", [&] {
        check(midiInputLeadFrames(320,96000,48000)==160 && midiInputLeadFrames(256,44100,48000)==279 && midiInputLeadFrames(128,48000,48000)==128,"Native MIDI scheduling lead used engine rate as native rate");
        rejects([]{midiInputLeadFrames(0,48000,48000);});rejects([]{midiInputLeadFrames(256,0,48000);});rejects([]{midiInputLeadFrames(UINT32_MAX,1,48000);});
    });
    test("driver MIDI dispatch sounds before GUI consumption and preserves timestamped recording bytes", [&] {
        auto d=demoDocument();assignAsset(d,wav,0);d.patterns[0].notes.clear();
        d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
        AudioEngine actual,reference;actual.prepare(d,out,48000);reference.prepare(d,out,48000);actual.setAuditionOnly(true);reference.setAuditionOnly(true);
        std::array<double,128> keys{};keys[69]=431;actual.configureMidiInput(0,keys,MidiPerformance{},64);
        MidiInputDispatch input;input.setSink([](void *p,const MidiStampedMessage &m) noexcept {return static_cast<AudioEngine*>(p)->enqueueMidiInput(m);},&actual,17);
        constexpr std::uint64_t epoch=10000000000ULL;const auto at=[&](unsigned f){return epoch+std::uint64_t(std::llround(f*1e9/48000));};
        const auto send=[&](unsigned f,unsigned status,unsigned key,unsigned value){check(input.deliver({status|(key<<8)|(value<<16),f/48,at(f)}),"Driver delivery rejected");};
        send(73,144,69,100);send(129,224,0,96);send(199,176,7,80);send(267,176,64,127);send(311,128,69,0);send(399,176,64,0);
        // Unsupported Active Sensing must not disconnect an otherwise healthy keyboard.
        send(401,254,0,0);
        constexpr auto id=(1ULL<<63)|11;
        reference.previewNote(id,0,431,100./127,true,0,at(137));reference.previewPitch(id,0,431*std::exp2(100./1200),at(193));reference.previewControlChange(0,0,7,80,at(263));reference.previewNote(id,0,431,0,false,0,at(463));
        std::vector<float> a(1024),b(1024);actual.processInputAt(nullptr,0,a.data(),512,epoch);reference.processInputAt(nullptr,0,b.data(),512,epoch);
        double peak=0;for(unsigned i=0;i<a.size();++i){near(a[i],b[i],1e-6,"Raw driver translation differs from timed reference");peak=std::max(peak,double(std::abs(a[i])));}check(peak>.01,"Driver path did not sound without GUI");
        auto first=input.pop();check(first && first->audioRouted && first->routeGeneration==17 && first->timestampNs==at(73) && first->packed==(144|(69<<8)|(100<<16)),"Recording copy lost original driver timestamp or bytes");
        check(!actual.takeMidiInputFailure() && !input.takeFailure(),"Valid/realtime driver input caused failure");
        input.setSink(nullptr,nullptr);actual.cancelMidiInput();actual.processInputAt(nullptr,0,a.data(),512,at(512));
        for(float x:a)near(x,0,0,"Detached raw input left a held voice");
        actual.configureMidiInput(0,keys,MidiPerformance{},0);
        for(unsigned i=0;i<255;++i)check(actual.enqueueMidiInput({144|(69<<8)|(100<<16),0,at(2048+i)}),"Raw queue capacity rejected");
        check(!actual.enqueueMidiInput({128|(69<<8),0,at(2304)}),"Raw input overflow accepted");
        check(actual.takeMidiInputFailure(),"Raw overflow not reported");
        check(!actual.enqueueMidiInput({144|(69<<8)|(100<<16),0,at(2305)}),"Faulted route accepted another note");
        actual.processInputAt(nullptr,0,a.data(),512,at(1024));for(float x:a)near(x,0,0,"Raw overflow sounded queued notes");
        actual.configureMidiInput(0,keys,MidiPerformance{},0);check(actual.enqueueMidiInput({144|(69<<8)|(100<<16),0,at(1536)}),"Raw route did not recover");actual.processInputAt(nullptr,0,a.data(),512,at(1536));check(std::any_of(a.begin(),a.end(),[](float x){return std::abs(x)>.01f;}),"Recovered route silent");
    });
    test("driver sink handoff waits for admitted callbacks and freezes recording provenance", [&] {
        MidiInputDispatch input;struct State {std::atomic<bool> entered{false},release{false};std::atomic<unsigned> calls{0};} state;
        input.setSink([](void *p,const MidiStampedMessage &) noexcept {auto &s=*static_cast<State*>(p);s.entered=true;while(!s.release.load())std::this_thread::yield();++s.calls;return true;},&state,41);
        std::thread driver([&]{input.deliver({144|(69<<8)|(100<<16),0,1000000});});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!state.entered && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
        std::atomic<bool> detached=false;std::thread gui([&]{input.setSink(nullptr,nullptr);detached=true;});
        std::this_thread::sleep_for(std::chrono::milliseconds(10));const bool premature=detached.load();
        state.release=true;driver.join();gui.join();
        check(state.entered && !premature && detached && state.calls==1,"Sink target lifetime handoff raced callback");
        input.deliver({128|(69<<8),0,2000000});auto on=input.pop(),off=input.pop();
        check(on && on->audioRouted && on->routeGeneration==41 && off && !off->audioRouted && !off->routeGeneration && state.calls==1,"Disabled sink called stale target or lost provenance");
        MidiControlInput controls;MidiPerformance performance;
        for(const auto &m:std::vector<MidiMessage>{{176,101,0},{176,100,0},{176,6,12},{176,38,50},{176,99,3},{176,6,14},{176,64,127},{176,74,23},{176,7,101},{192,12,0}}){
            const bool translated=performance.translatesController(m),consumed=controls.consume(m);check(translated==consumed,"Realtime and recording controller classification diverged");performance.dispatch(m,[](MidiAction){});
        }
    });
    test("version two mixer defaults migrate", [&] {
        auto d = demoDocument();
        auto legacy = nlohmann::json::parse(documentJson(d));
        legacy["formatVersion"] = 2;
        legacy.erase("mixer");
        auto text = legacy.dump();
        mz_zip_archive zip{};
        auto path = out / "version-two.cwv";
        check(mz_zip_writer_init_file(&zip, path.string().c_str(), 0), "V2 ZIP");
        mz_zip_writer_add_mem(&zip, "document.json", text.data(), text.size(), 0);
        mz_zip_writer_finalize_archive(&zip);
        mz_zip_writer_end(&zip);
        check(loadProject(path) == d, "V2 migration");
    });
    test("continuous pitch labels and enharmonic spelling", [] {
        auto a = describePitch(431);
        check(a.frequency == "431.00 Hz" && a.name.find("A4 -35.") != std::string::npos,
              "431Hz label");
        auto db = describePitch(standardHz(73) * std::exp2(20. / 1200));
        check(db.name == "Db5 +20.00 cent", "Flat spelling and cents");
        auto sharp = describePitch(564.707394927678, 440, false);
        check(sharp.name == "C#5 +32.00 cent", "Sharp microtonal label");
        check(describePitch(442, 442).name == "A4", "Project reference labels");
        check(describePitch(28160).name == "A10", "Label outside MIDI range");
    });
    test("just intonation ratios snap and project persistence", [&] {
        auto d = demoDocument();
        auto notes = d.patterns;
        d.tuning = justScale();
        auto root = d.referenceHz * std::exp2(-900. / 1200);
        near(tuningSnap(root * 1.251, d), root * 5 / 4, 1e-10, "Pure major third");
        near(tuningSnap(root * .751, d), root * 3 / 4, 1e-10, "Negative octave");
        saveProject(d, out / "just.cwv");
        check(loadProject(out / "just.cwv") == d, "Ratio tuning roundtrip");
        check(d.patterns == notes, "Changing tuning modified notes");
    });
    test("Scala ratios cents integer periods validation", [&] {
        auto scale = parseScala("! example\nMixed scale\n3\n5/4 E\n700.0 cents\n3\n");
        auto c = scaleCents(scale);
        near(c[1], 1200 * std::log2(1.25), 1e-10, "Ratio");
        near(c[2], 700, 0, "Cents");
        near(c[3], 1200 * std::log2(3.), 1e-10, "Integer is ratio, nonoctave period");
        auto d = demoDocument();
        d.tuning = scale;
        auto root = d.referenceHz * std::exp2(-900. / 1200);
        near(tuningSnap(root * 3.751, d), root * 3.75, 1e-9, "Non octave repeat");
        saveProject(d, out / "scala.cwv");
        check(loadProject(out / "scala.cwv") == d, "Scala exact interval tokens roundtrip");
        check(!tuningGrid(d, root / 2, root * 8).empty(), "Scala grid");
        rejects([] { parseScala("bad\n2\n3/2\n"); });
        rejects([] { parseScala("bad\n1\n-2/1\n"); });
        rejects([] { parseScala("bad\n1\n0.0\n"); });
        rejects([] { parseScala("bad\n1\nNaN\n"); });
        auto bom = parseScala("\xef\xbb\xbf! comment\n\n1\n2/1\n");
        check(bom.name.empty(), "Empty description or BOM comments");
    });
    test("meter changes modes and cursor seek", [&] {
        auto d = demoDocument();
        d.markers.push_back({newId(), "meter", "", Beat(4), 3, 4});
        d.markers.push_back({newId(), "meter", "", Beat(10), 7, 8});
        check(meterAt(d, 7).bar == 3 && meterAt(d, 7).barStart == 7, "3/4 bar numbering");
        check(meterAt(d, 13.5).bar == 5 && meterAt(d, 13.5).denominator == 8, "7/8 bar numbering");
        d.tuning = modeScale("Major", 0);
        near(tuningSnap(standardHz(61), d), standardHz(60), 1e-9, "Major excludes Db");
        auto notes = d.patterns;
        d.tuning = modeScale("Minor", 2);
        check(d.patterns == notes, "Mode modified notes");
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(wav);
        d.channels[0].sampler.loop = true;
        d.patterns[0].notes = {{newId(),
                                Beat(0),
                                Beat(4),
                                {PitchBinding::AbsoluteHz, 440, {}},
                                .8,
                                d.channels[0].id,
                                1200,
                                1}};
        auto plan = compilePlayback(d, 48000);
        check(std::count_if(plan.events.begin(), plan.events.end(),
                            [](auto &e) { return e.pitch; }) > 100,
              "Glide events not compiled");
        AudioEngine engine;
        engine.prepare(d, std::filesystem::path(CW_SOURCE_DIR), 48000);
        engine.seek(24000);
        check(engine.position() == 24000, "Seek position");
        std::vector<float> audio(48000);
        engine.process(audio.data(), 24000);
        check(std::abs(1200 * std::log2(frequency(audio, 1000, 20000) / 880)) < .1,
              "Seek-held glide target not sounding");
        saveProject(d, out / "glide.cwv");
        check(loadProject(out / "glide.cwv") == d, "Glide roundtrip");
    });
    test("SF2 playback and WAV keep calibrated pitch at every export sample rate", [&] {
        Document d;
        d.channels[0].asset = pathToUtf8(sine);
        d.clips[0].length = Beat(2);
        constexpr double target = 448.5;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(2), {PitchBinding::AbsoluteHz, target, {}}, .7, "piano"}};
        d.masterGain = .2;
        // A shared fallback to 44.1 kHz can make both paths match at the wrong pitch.
        for (int rate : {44100, 48000, 88200, 96000, 176400, 192000}) {
            const auto path = out / ("sf2-rate-" + newId() + ".wav");
            exportWav(d, sine, path, rate, nullptr, 0);
            const auto audio = SampleAsset::load(path);
            check(audio.sampleRate == rate && audio.frames() == std::size_t(rate), "Wrong SF2 WAV duration or rate");
            const double actual = frequency(audio.stereo, rate / 8, rate * 7 / 8, rate);
            std::cout << "  SF2 " << rate << " Hz: " << actual << " Hz\n";
            check(std::abs(hzToCents(actual, target)) < .1, "SF2 export pitch error exceeds 0.1 cent");
            auto engine = std::make_unique<AudioEngine>();
            engine->prepare(d, sine, rate, false);
            std::vector<float> live(audio.stereo.size());
            for (int pos = 0; pos < rate; pos += 137)
                engine->process(live.data() + 2 * pos, std::min(137, rate - pos));
            check(live == audio.stereo, "SF2 high-rate playback differs from WAV");
        }
    });
    test("SF2 per-note live pitch and RasterTone migrated DSP", [&] {
        Sf2Instrument synth(sine, 48000);
        synth.noteOn(1, 440, .8);
        auto first = sound(synth, 10000);
        synth.setPitch(1, 880);
        auto shifted = sound(synth, 48000);
        check(std::abs(1200 * std::log2(frequency(shifted) / 880)) < .1, "SF2 live pitch update");
        SamplerSettings env;
        env.attack = 0;
        env.decay = 0;
        env.release = .03;
        RasterInstrument raster(48000, 0, env);
        check(raster.noteOn(1, 440, .7), "RasterTone note");
        check(raster.noteOn(2, 448.2, .7) && raster.logicalVoices() == 2,
              "RasterTone same-key polyphony");
        std::array<float, 512> block{};
        raster.render(block.data(), 256);
        check(std::any_of(block.begin(), block.end(), [](float x) { return std::abs(x) > 1e-5; }),
              "RasterTone silence");
        raster.noteOff(1);
        check(raster.logicalVoices() == 1, "RasterTone independent note off");
        raster.setPitch(2, 880);
        raster.silence();
        check(raster.logicalVoices() == 0, "RasterTone panic");
    });
    test("MIDI microtonal and compressed audio export", [&] {
        auto d = demoDocument();
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(wav);
        d.patterns[0].notes = {
            {newId(), Beat(0), Beat(1), {PitchBinding::AbsoluteHz, 431, {}}, .8, d.channels[0].id}};
        d.clips[0].length = Beat(1);
        auto midi = out / "microtonal.mid";
        std::filesystem::remove(midi);
        exportMidi(d, midi);
        std::ifstream stream(midi, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(stream)), {});
        check(bytes.starts_with("MThd") && bytes.find("MTrk") != std::string::npos,
              "MIDI structure");
        check(bytes.find(char(0xe0)) != std::string::npos, "MIDI pitch bend missing");
        rejects([&] { exportMidi(d, midi); });
        for (auto extension : {".ogg", ".mp3"}) {
            auto path = out / (std::string("encoded") + extension);
            std::filesystem::remove(path);
            exportProject(d, std::filesystem::path(CW_SOURCE_DIR), path);
            check(std::filesystem::file_size(path) > 1000, "Compressed output missing");
            std::ifstream file(path, std::ios::binary);
            char header[4]{};
            file.read(header, 4);
            if (std::string(extension) == ".ogg")
                check(std::string(header, 4) == "OggS", "OGG header");
        }
    });
    test("EQ automation control updates audio and rejects unsafe values", [&] {
        BusEffects fx;fx.prepare(48000);MixerStrip strip;strip.eqEnabled=true;fx.update(strip);
        check(fx.setEqAutomation(1,EqParameter::Frequency,1000) && fx.setEqAutomation(1,EqParameter::GainDb,6) && fx.setEqAutomation(1,EqParameter::Q,.707),"EQ automation controls rejected");
        for(const auto parameter:{EqParameter::Frequency,EqParameter::GainDb,EqParameter::Q}){
            check(!fx.setEqAutomation(maxEqBands,parameter,1) && !fx.setEqAutomation(1,parameter,NAN) && !fx.setEqAutomation(1,parameter,INFINITY),"Unsafe EQ automation accepted");
        }
        check(!fx.setEqAutomation(1,EqParameter::Frequency,19) && !fx.setEqAutomation(1,EqParameter::Frequency,20001) && !fx.setEqAutomation(1,EqParameter::GainDb,25) && !fx.setEqAutomation(1,EqParameter::Q,0) && !fx.setEqAutomation(1,static_cast<EqParameter>(99),0),"Invalid EQ automation range accepted");
        std::vector<float> audio(96000);
        auto sine=[&]{for(int i=0;i<48000;++i)audio[2*i]=audio[2*i+1]=float(std::sin(2*std::numbers::pi*1000*i/48000));};
        auto peak=[&]{double result=0;for(int i=24000;i<48000;++i)result=std::max(result,double(std::abs(audio[2*i])));return result;};
        sine();fx.eq(audio.data(),48000);near(peak(),std::pow(10.,6./20),.005,"Automated EQ gain or invalid write changed audio");
        check(fx.setEqAutomation(1,EqParameter::GainDb,-6),"EQ negative gain rejected");sine();fx.eq(audio.data(),48000);near(peak(),std::pow(10.,-6./20),.005,"EQ automation did not update running filter");
    });
    test("EQ smoothing is sample consistent and converges", [&] {
        BusEffects a,b;MixerStrip strip;strip.eqEnabled=true;
        a.prepare(48000);b.prepare(48000);a.update(strip);b.update(strip);
        std::vector<float> warm(2048,.1f),other=warm;a.eq(warm.data(),1024);b.eq(other.data(),1024);
        a.setEqManualParameter(1,EqParameter::GainDb,24);b.setEqManualParameter(1,EqParameter::GainDb,24);
        a.setEqManualParameter(1,EqParameter::Frequency,440);b.setEqManualParameter(1,EqParameter::Frequency,440);
        a.setEqManualParameter(1,EqParameter::Q,10);b.setEqManualParameter(1,EqParameter::Q,10);
        std::vector<float> x(96000),y;
        for(int n=0;n<48000;++n)x[2*n]=x[2*n+1]=float(.1*std::sin(2*std::numbers::pi*440*n/48000));
        y=x;a.eq(x.data(),48000);
        for(int at=0;at<48000;at+=17)b.eq(y.data()+2*at,std::min(17,48000-at));
        for(std::size_t n=0;n<x.size();++n){check(std::isfinite(x[n]),"EQ transition nonfinite");near(x[n],y[n],1e-7,"EQ smoothing depends on block size");}
        double peak=0;for(int n=24000;n<48000;++n)peak=std::max(peak,double(std::abs(x[2*n])));
        near(peak,.1*std::pow(10.,24./20),.04,"EQ smoothing did not converge");
    });
    test("EQ curves persist compile and control actual bus audio", [&] {
        for(const auto bus:{0u,2u}){
            Document d;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(wav);d.channels[0].mixer=2;
            auto &settings=d.channels[0].sampler;settings.loop=true;settings.attack=settings.decay=settings.release=0;
            d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(4);
            d.mixer[bus].eqEnabled=true;d.mixer[bus].eq[1]={440,0,.707};
            const auto key=eqAutomationKey({bus,1,EqParameter::GainDb});
            d.automation={{newId(),"",key,true,true,{{newId(),Beat{},6},{newId(),Beat(1),-6}}}};
            validate(d);saveProject(d,out/"eq-curves.cwv");check(loadProject(out/"eq-curves.cwv")==d,"EQ curve roundtrip failed");
            const auto plan=compilePlayback(d,48000);check(plan.eqAutomation.size()==1 && plan.pluginAutomation.empty() && plan.eqAutomation[0].target==EqAutomationTarget{bus,1,EqParameter::GainDb},"EQ target compiled incorrectly");
            near(plan.eqAutomation[0].curve.valueAt(23999,0),6,0,"EQ step early");near(plan.eqAutomation[0].curve.valueAt(24000,0),-6,0,"EQ step late");
            AudioEngine a,b;a.prepare(d,out,48000);b.prepare(d,out,48000);std::vector<float> aa(96000),bb(96000);a.process(aa.data(),48000);
            for(unsigned cursor=0;cursor<48000;){auto frames=std::min(37u,48000-cursor);b.process(bb.data()+cursor*2,frames);cursor+=frames;}
            for(std::size_t n=0;n<aa.size();++n)near(aa[n],bb[n],1e-6,"EQ curve depends on callback size");
            auto peak=[&](unsigned first,unsigned last){double result=0;for(unsigned n=first;n<last;++n)result=std::max(result,double(std::abs(aa[n*2])));return result;};
            near(peak(12000,20000)/peak(36000,44000),std::pow(10.,12./20),.02,"EQ automation did not change actual bus response");
            const auto rendered=out/("eq-bus-"+std::to_string(bus)+".wav");std::filesystem::remove(rendered);exportWav(d,out,rendered);
            const auto exported=SampleAsset::load(rendered);check(exported.stereo.size()>=aa.size(),"EQ rendered file too short");
            for(std::size_t n=0;n<aa.size();++n)near(exported.stereo[n],aa[n],1e-6,"EQ WAV differs from realtime engine");
            a.prepare(d,out,48000);a.seek(24000);a.process(bb.data(),24000);
            double sought=0;for(unsigned frame=12000;frame<20000;++frame)sought=std::max(sought,double(std::abs(bb[frame*2])));
            near(sought,peak(36000,44000),.001,"EQ seek selected wrong curve value");
            auto looping=d;looping.loopRange=true;looping.loopStart=Beat{};looping.loopEnd=Beat(1);
            a.prepare(looping,out,48000);a.setLoop(true);std::vector<float> repeated(96000);a.process(repeated.data(),48000);
            for(unsigned frame=4000;frame<20000;++frame)near(repeated[frame*2],repeated[(frame+24000)*2],1e-5,"EQ loop did not return to first curve segment");
            if(bus==0){
                auto delayed=looping;
                delayed.loopStart=Beat(1,4);
                delayed.mixer[2].limiterEnabled=true;
                delayed.mixer[2].limiterLookaheadMs=10.0625;
                delayed.automation[0].points={{newId(),Beat{},0},{newId(),Beat(1,4),6},{newId(),Beat(23813,24000),-6}};
                auto dry=delayed;dry.mixer[0].eqEnabled=false;dry.automation.clear();
                a.prepare(delayed,out,48000);b.prepare(dry,out,48000);a.setLoop(true);b.setLoop(true);
                const auto latency=a.eqInputLatencyFrames(0);
                check(latency==483 && b.eqInputLatencyFrames(0)==latency,"Delayed EQ fixture lost its odd input latency");
                constexpr unsigned length=64000,firstEnd=24000,loopStart=6000,period=18000;
                std::vector<float> wet(length*2),reference(length*2);
                a.process(wet.data(),length);
                for(unsigned at=0;at<length;){const auto count=std::min(37u,length-at);b.process(reference.data()+at*2,count);at+=count;}
                BusEffects oracle;oracle.prepare(48000);oracle.update(delayed.mixer[0]);
                double seamPeak=0;
                for(unsigned frame=0;frame<length;++frame){
                    auto input=frame>latency?frame-latency:0;
                    if(input>=firstEnd)input=loopStart+(input-firstEnd)%period;
                    const double gain=input>=23813?-6:input>=loopStart?6:0;
                    check(oracle.setEqAutomation(1,EqParameter::GainDb,gain),"Delayed EQ oracle rejected gain");
                    oracle.eq(reference.data()+frame*2,1);
                    if(frame>=firstEnd && frame<firstEnd+latency)seamPeak=std::max(seamPeak,double(std::abs(reference[frame*2])));
                    near(wet[frame*2],reference[frame*2],2e-6,"Delayed loop EQ left channel differs from independent PCM");
                    near(wet[frame*2+1],reference[frame*2+1],2e-6,"Delayed loop EQ right channel differs from independent PCM");
                }
                check(seamPeak>1e-4,"Delayed loop EQ seam reference was silent");

                auto manual=delayed;manual.automation.clear();
                a.prepare(manual,out,48000);b.prepare(dry,out,48000);
                a.setLoop(true);b.setLoop(true);a.setMidiLoopRecording(true);b.setMidiLoopRecording(true);
                a.process(wet.data(),firstEnd);
                check(a.queuePlaybackUpdate(manual,delayed,true),"Delayed EQ addition was rejected");
                a.process(wet.data()+firstEnd*2,1);a.mainThreadTick();
                check(a.playbackUpdatePending(),"Old EQ plan retired before its delayed prefix drained");
                a.process(wet.data()+(firstEnd+1)*2,latency-1);a.mainThreadTick();
                check(!a.playbackUpdatePending(),"Old EQ plan did not retire at the final delayed sample");
                const auto secondEnd=firstEnd+period;
                a.process(wet.data()+(firstEnd+latency)*2,period-latency);
                check(a.queuePlaybackUpdate(delayed,manual,true),"Delayed EQ removal was rejected");
                a.process(wet.data()+secondEnd*2,length-secondEnd);a.mainThreadTick();
                check(!a.takePlanRejection() && !a.playbackUpdatePending(),"Delayed EQ change did not settle");
                for(unsigned at=0;at<length;){const auto count=std::min(37u,length-at);b.process(reference.data()+at*2,count);at+=count;}
                BusEffects updateOracle;updateOracle.prepare(48000);updateOracle.update(delayed.mixer[0]);
                for(unsigned frame=0;frame<length;++frame){
                    const auto input=frame>latency?frame-latency:0;
                    const auto gain=input>=firstEnd && input<secondEnd?(loopStart+input-firstEnd>=23813?-6.:6.):0.;
                    check(updateOracle.setEqAutomation(1,EqParameter::GainDb,gain),"Delayed EQ update oracle rejected gain");
                    updateOracle.eq(reference.data()+frame*2,1);
                    for(unsigned channel=0;channel<2;++channel)
                        near(wet[frame*2+channel],reference[frame*2+channel],2e-6,"Delayed EQ update changed the outgoing PCM prefix");
                }
            }
            auto unautomated=looping;unautomated.automation.clear();
            a.prepare(unautomated,out,48000);a.setLoop(true);a.setMidiLoopRecording(true);
            std::vector<float> transition(144000);
            a.process(transition.data(),4000);
            check(!a.queuePlaybackUpdate(unautomated,looping,false),"Linear update accepted an EQ curve change");
            check(a.queuePlaybackUpdate(unautomated,looping,true),"First EQ lane could not be queued at the loop boundary");
            a.process(transition.data()+8000,20000);
            a.process(transition.data()+48000,24000);
            a.mainThreadTick();
            check(!a.takePlanRejection() && a.queuePlaybackUpdate(looping,unautomated,true),"Removing the EQ lane could not be queued after adoption");
            a.process(transition.data()+96000,24000);
            a.mainThreadTick();check(!a.takePlanRejection(),"EQ lane removal was rejected at the boundary");
            auto cyclePeak=[&](unsigned cycle){
                double result=0;
                for(unsigned frame=12000;frame<20000;++frame)result=std::max(result,double(std::abs(transition[2*(24000*cycle+frame)])));
                return result;
            };
            check(cyclePeak(0)>1e-4,"EQ transition reference is silent");
            near(cyclePeak(1)/cyclePeak(0),std::pow(10.,6./20),.02,"Added EQ lane did not reach the next loop");
            near(cyclePeak(2)/cyclePeak(0),1,.02,"Removed EQ lane did not restore the manual value");
            auto linear=d;linear.automation[0].step=false;linear.automation[0].points[1].at=Beat(2);linear.tempo={{newId(),Beat(1),60}};
            const auto linearPlan=compilePlayback(linear,48000);near(linearPlan.eqAutomation[0].curve.valueAt(12000,0),3,1e-12,"EQ linear interpolation before tempo change");near(linearPlan.eqAutomation[0].curve.valueAt(48000,0),-3,1e-12,"EQ linear interpolation across tempo change");
            a.prepare(linear,out,48000);b.prepare(linear,out,48000);a.process(aa.data(),48000);
            for(unsigned cursor=0;cursor<48000;){auto frames=std::min(37u,48000-cursor);b.process(bb.data()+cursor*2,frames);cursor+=frames;}
            for(std::size_t n=0;n<aa.size();++n)near(aa[n],bb[n],1e-6,"Linear EQ across tempo depends on block size");

            auto invalid=d;invalid.automation[0].points[0].value=25;bool refused=false;try{validate(invalid);}catch(...){refused=true;}check(refused,"EQ invalid curve value accepted");
            invalid=d;invalid.automation[0].channelId=d.channels[0].id;refused=false;try{validate(invalid);}catch(...){refused=true;}check(refused,"EQ curve accepted instrument target");
            d.automation[0].enabled=false;a.prepare(d,out,48000);a.process(aa.data(),48000);near(peak(12000,20000)/peak(36000,44000),1,.005,"Disabled EQ curve left automated value");
        }
        for(const auto key:{"eq:00:1:db","eq:33:1:hz","eq:0:7:q","eq:0:1:unknown","eq:0:1:q:extra"})check(!eqAutomationTarget(key),"Invalid EQ key accepted");
    });
    test("EQ live gestures independently suspend and resume curve reads", [&] {
        Document d;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(wav);d.channels[0].sampler.loop=true;
        d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
        d.patterns[0].notes={{newId(),Beat{},Beat(12),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(12);
        const EqAutomationTarget target{1,1,EqParameter::GainDb};d.mixer[1].eqEnabled=true;d.mixer[1].eq[1]={440,0,.707};
        d.automation={{newId(),"",eqAutomationKey(target),true,false,{{newId(),Beat{},6},{newId(),Beat(12),6}}}};
        AudioEngine engine;engine.prepare(d,out,48000);std::vector<float> audio(48000);
        auto peak=[&]{double result=0;for(unsigned n=12000;n<24000;++n)result=std::max(result,double(std::abs(audio[n*2])));return result;};
        engine.process(audio.data(),24000);const auto automated=peak();
        check(engine.setEqAutomationRead(target,false) && engine.setEqLiveParameter(target,-6),"EQ gesture controls rejected");engine.process(audio.data(),24000);const auto manual=peak();near(automated/manual,std::pow(10.,12./20),.02,"EQ active gesture overwritten by curve");
        d.mixer[2].gain=.5;engine.updateMix(d);engine.process(audio.data(),24000);
        near(peak(),manual,.001,"Unrelated fader change overwrote the latched EQ value");
        check(engine.setEqAutomationRead({0,1,EqParameter::GainDb},false),"Independent EQ target rejected");
        check(engine.setEqAutomationRead(target,true),"EQ read resume rejected");engine.process(audio.data(),24000);near(peak(),automated,.001,"EQ release failed to restore curve");
        check(!engine.setEqAutomationRead({33,1,EqParameter::GainDb},false) && !engine.setEqAutomationRead({1,maxEqBands,EqParameter::GainDb},false) && !engine.setEqAutomationRead({1,1,static_cast<EqParameter>(99)},false),"Invalid EQ read target accepted");
        check(!engine.setEqLiveParameter(target,NAN) && !engine.setEqLiveParameter(target,25),"Unsafe live EQ write accepted");
        engine.prepare(d,out,48000);engine.process(audio.data(),24000);near(peak(),automated,.001,"EQ read state not reset on prepare");check(engine.eqInputLatencyFrames(0)==engine.latencyFrames(),"Master EQ recording latency differs from graph");
    });
    test("EQ response sidechain compression and effect persistence", [&] {
        BusEffects fx;
        fx.prepare(48000);
        MixerStrip strip;
        strip.eqEnabled = true;
        strip.eq[1] = {1000, 6, .707};
        fx.update(strip);
        std::vector<float> audio(96000);
        for (int i = 0; i < 48000; ++i)
            audio[2 * i] = audio[2 * i + 1] =
                float(std::sin(2 * std::numbers::pi * 1000 * i / 48000));
        fx.eq(audio.data(), 48000);
        double peak = 0;
        for (int i = 24000; i < 48000; ++i)
            peak = std::max(peak, double(std::abs(audio[2 * i])));
        near(peak, std::pow(10., 6. / 20), .005, "EQ 6dB peak gain");
        strip.eqEnabled = false;
        strip.compressorEnabled = true;
        strip.thresholdDb = -20;
        strip.ratio = 4;
        strip.attackMs = .1;
        strip.releaseMs = 10;
        fx.update(strip);
        std::array<float, 256> detector;
        detector.fill(1);
        std::array<float, 512> signal;
        for (int block = 0; block < 100; ++block) {
            signal.fill(.1f);
            fx.processCompression(signal.data(), 256, detector.data());
        }
        near(fx.reduction(), 15, .01, "Sidechain detector gain reduction");
        near(signal.back(), .1 * std::pow(10., -15. / 20), 1e-5, "Sidechain audio attenuation");
        auto d = demoDocument();
        d.mixer[1] = strip;
        d.mixer[1].sidechain = 2;
        saveProject(d, out / "effects.cwv");
        check(loadProject(out / "effects.cwv") == d, "Mixer FX persistence");
    });
    test("Main-thread task pump transfers values errors and shutdown", [&] {
        MainThreadTasks tasks;const auto owner=std::this_thread::get_id();
        auto checkIdle=[&]{
            probe::Allocations trace;
            std::size_t count=0;
            {
                probe::enter(&trace);
                struct Leave {~Leave(){probe::leave();}} leave;
                for(int i=0;i<32;++i)count+=tasks.pump();
            }
            check(!count && !trace.allocations && !trace.deallocations,"Idle task pump did work or allocated");
        };
        checkIdle();
        check(tasks.invoke([]{return 17;})==17,"Owner task failed");
        auto work=std::async(std::launch::async,[&]{return tasks.invoke([&]{check(std::this_thread::get_id()==owner,"Task ran on worker");return 42;});});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(work.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
            tasks.pump();if(std::chrono::steady_clock::now()>deadline){tasks.close();throw std::runtime_error("Task pump timeout");}
        }
        check(work.get()==42,"Task result lost");
        checkIdle();
        auto error=std::async(std::launch::async,[&]{try{tasks.invoke([]()->int{throw std::runtime_error("task failure");});}catch(const std::runtime_error &e){return std::string(e.what())=="task failure";}return false;});
        while(error.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){tasks.pump();if(std::chrono::steady_clock::now()>deadline){tasks.close();throw std::runtime_error("Error task timeout");}}
        check(error.get(),"Task exception lost");
        auto wrong=std::async(std::launch::async,[&]{try{tasks.pump();}catch(const std::logic_error &){return true;}return false;});
        check(wrong.get(),"Wrong-thread pump accepted");
        auto stopped=std::async(std::launch::async,[&]{try{tasks.invoke([]{return 1;});}catch(const std::exception &){return true;}return false;});
        tasks.close();check(stopped.get(),"Closed task left worker blocked");
        tasks.close();checkIdle();
        bool rejected=false;try{tasks.invoke([]{});}catch(const std::runtime_error &){rejected=true;}check(rejected,"Closed owner task accepted");
    });
    test("Plug-in note mix preserves independent chord pan and shared volume", [&] {
        Document d;
        auto &track=d.channels.front();
        track.kind="clap";
        track.asset="CentweaveTestSynth.clap";
        auto &notes=d.patterns.front().notes;
        notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440.},.7,track.id}};
        notes.front().pan=-.5;
        notes.front().volumeCurve={{Beat{},.4},{Beat(1),.8}};
        auto solo=compilePlayback(d,48000);
        check((solo.sharedNotePanMask&1) && solo.events.front().pan==0.,"CLAP pan applied twice");
        near(solo.automation[0][4].valueAt(0,0),-.5,1e-6,"Shared pan");
        near(solo.automation[0][3].valueAt(0,1),.4,1e-6,"Initial note volume");
        near(solo.automation[0][3].valueAt(24000,1),.8,1e-6,"Later volume point");
        notes.push_back({newId(),Beat{},Beat(1),Pitch{PitchBinding::AbsoluteHz,660.},.7,track.id});
        notes.back().pan=.75;
        auto chord=compilePlayback(d,48000);
        check(!(chord.sharedNotePanMask&1) && chord.events[0].pan==-.5 && chord.events[1].pan==.75,
              "Overlapping voices lost native pan");
        near(chord.automation[0][3].valueAt(0,1),.7,1e-6,"Overlapping volume");
        near(chord.automation[0][4].valueAt(0,0),.125,1e-6,"Mixed bus balance");
        near(chord.automation[0][4].valueAt(24000,0),-.5,1e-6,"Released note retained pan");
    });
    test("CLAP restart and latency notifications reach instrument and engine", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto request=reinterpret_cast<bool (*)(bool)>(GetProcAddress(module,"cw_test_restart"));
        check(request!=nullptr,"Restart fixture export missing");
        check(plugin->tailFrames()==240000,"CLAP declared tail not exposed");
        check(!plugin->takeRestartRequest(),"Unexpected initial restart");
        check(request(false) && plugin->takeRestartRequest() && !plugin->takeRestartRequest(),"CLAP restart not consumed once");
        check(request(true) && plugin->takeRestartRequest(),"CLAP latency extension missing notification");
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        AudioEngine engine;engine.prepare(d,out,48000);
        check(!engine.takePluginRestartRequest(),"Engine initially requested restart");
        check(request(false) && engine.takePluginRestartRequest() && !engine.takePluginRestartRequest(),"Engine did not forward restart");
    });
    test("CLAP audio port rescans notify rebuild without changing active buffers", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto rescan=reinterpret_cast<bool (*)(unsigned,bool)>(GetProcAddress(module,"cw_test_audio_rescan"));
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        check(rescan && control,"Audio rescan fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        check(!rescan(0,false) && !rescan(64,false),"Unsupported rescan flag advertised");
        check(rescan(1,true),"Audio name rescan unsupported");
        plugin->mainThreadTick();
        check(!plugin->takeRestartRequest() && plugin->takeAudioPortNameChange(),"Name-only rescan stopped the plugin");
        control(262144);check(rescan(1,true),"Mislabeled layout notification rejected before validation");
        plugin->mainThreadTick();
        check(plugin->takeRestartRequest() && plugin->outputBusCount()==1 && !plugin->takeAudioPortNameChange(),
              "Name-only rescan accepted a changed port count");
        control(0);
        for(unsigned flag=2;flag<=32;flag*=2){check(rescan(flag,true),"Valid audio rescan unsupported");check(plugin->takeRestartRequest() && !plugin->takeRestartRequest(),"Audio rescan restart not consumed once");}
        control(262144);check(rescan(32,true) && plugin->takeRestartRequest(),"Layout rescan not forwarded");
        check(plugin->outputBusCount()==1,"Callback changed active output buffers");
        auto rebuilt=makeClap(path,48000,0);check(rebuilt->outputBusCount()==2,"Rebuild did not query new layout");
        const auto ports=rebuilt->outputBusInfo();check(ports.size()==2 && ports[0].id==100 && ports[1].id==101 && ports[0].stableId && ports[1].stableId && ports[0].main && !ports[1].main && ports[1].channels==2 && ports[1].name=="Auxiliary","Output port metadata lost");
        Document d;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes={1,2};
        AudioEngine engine;engine.prepare(d,out,48000);check(rescan(32,true) && engine.takePluginRestartRequest(),"Engine lost audio layout notification");
    });
    test("CLAP offline mode and realtime-only rejection", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"Render fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        check(control(0)==0,"Initial mode not realtime");plugin->setOfflineRender(true);check(control(0)==1,"Offline mode not delivered");
        plugin->setOfflineRender(false);control(1);bool rejected=false;try{plugin->setOfflineRender(true);}catch(const std::exception &){rejected=true;}check(rejected,"Hard realtime plugin accepted offline");
        control(2);rejected=false;try{plugin->setOfflineRender(true);}catch(const std::exception &){rejected=true;}check(rejected,"Rejected mode ignored");control(0);
        auto d=demoDocument();d.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000,true);
        check(control(0)==1 && engine.latencyFrames()==64,"Effect offline mode/PDC failed");
        std::filesystem::remove(out/"clap-offline.wav"); // Only this test fixture output.
        exportWav(d,std::filesystem::path(CW_SOURCE_DIR),out/"clap-offline.wav",48000,nullptr,0);
        check(control(0)==1 && std::filesystem::file_size(out/"clap-offline.wav")>44,"WAV export did not use offline mode");
    });
    test("Offline restart aborts priming and rendering without publishing WAV", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"Export restart fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        auto d=demoDocument();d.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        auto wav=out/"restart-abort.wav";auto tmp=wav;tmp+=".tmp";
        for(unsigned policy:{4u,12u,20u,28u}) {
            std::filesystem::remove(wav);std::filesystem::remove(tmp);control(policy);
            bool rejected=false;try{exportWav(d,std::filesystem::path(CW_SOURCE_DIR),wav,48000,nullptr,0);}
            catch(const std::exception &e){rejected=std::string(e.what()).find("restart during offline export")!=std::string::npos;}
            check(rejected && !std::filesystem::exists(wav) && !std::filesystem::exists(tmp),"Restart export published or retained partial file");
        }
        control(0);exportWav(d,std::filesystem::path(CW_SOURCE_DIR),wav,48000,nullptr,0);
        check(std::filesystem::file_size(wav)>44,"Export did not recover after rejected restart");
    });
    test("Plugin state capture is atomic when a later effect fails", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"State failure fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        engine.effect(0,0)->setParameter(0,.73);std::array<float,512> audio{};engine.process(audio.data(),256);
        const auto before=d;control(32);bool failed=false;
        try{engine.captureStates(d);}catch(const std::exception &e){failed=std::string(e.what()).find("state save failed")!=std::string::npos;}
        check(failed && d==before,"Late plugin failure partially changed document");
        control(0);engine.captureStates(d);
        check(!d.channels[0].pluginState.empty() && !d.mixer[0].effects[0].state.empty(),"State capture did not recover");
        auto saved=before;saved.channels[0].pluginState=d.channels[0].pluginState;saved.mixer[0].effects[0].state=d.mixer[0].effects[0].state;
        check(saved==d,"State capture changed musical data");
        saveProject(d,out/"atomic-plugin-state.cwv");check(loadProject(out/"atomic-plugin-state.cwv")==d,"Atomic capture roundtrip failed");
    });
    test("Malformed plugin state fails loading while valid state restores", [&] {
        for(const std::string text:{"0","zz","0g"}) {
            bool failed=false;try{decodePluginState(text);}catch(const std::exception &){failed=true;}
            check(failed,"Malformed state hex accepted");
        }
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);auto state=plugin->saveState();
        check(decodePluginState(encodePluginState(state))==state,"State encoding roundtrip failed");
        auto broken=state;broken.pop_back();bool failed=false;
        try{auto bad=makePlugin(path,48000,0,encodePluginState(broken));}catch(const std::exception &){failed=true;}
        check(failed,"Truncated CLAP state accepted");
        auto valid=makePlugin(path,48000,0,encodePluginState(state));
        near(valid->parameters()[0].value,.5,1e-12,"Valid state restore failed after rejection");
    });
    test("Plugin project snapshot restores parameters and rejects invalid envelopes", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);plugin->setParameter(0,.73);
        const auto snapshot=capturePluginState(*plugin);
        auto restored=makePlugin(path,48000,0,snapshot);
        near(restored->parameters()[0].value,.73,1e-12,"Project snapshot parameter lost");
        const std::string prefix="cwv-plugin-state:";
        auto valid=nlohmann::json::parse(snapshot.substr(prefix.size()));
        const auto control=reinterpret_cast<unsigned (*)(unsigned)>(
            GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"CLAP state-save fixture missing");
        auto pending=valid;
        pending["parameters"][0]["pending"]=true;
        control(32);
        {
            struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
            auto corrected=makePlugin(path,48000,0,prefix+pending.dump());
            near(corrected->parameters()[0].value,.73,1e-12,"CLAP pending edit was not flushed");
            bool saveRejected=false;
            try{capturePluginState(*corrected);}catch(const std::exception &){saveRejected=true;}
            check(saveRejected,"CLAP fixture did not reject native state capture");
        }
        for(int fault=0;fault<5;++fault){
            auto malformed=valid;
            if(fault==0)malformed["version"]=2;
            if(fault==1)malformed["parameters"].push_back(malformed["parameters"][0]);
            if(fault==2)malformed["parameters"][0]["value"]=2.;
            if(fault==3)malformed["parameters"][0]["id"]=.5;
            if(fault==4)malformed["native"]="zz";
            bool rejected=false;try{auto bad=makePlugin(path,48000,0,prefix+malformed.dump());}catch(const std::exception &){rejected=true;}
            check(rejected,"Malformed plugin snapshot accepted");
        }
        auto document=demoDocument();document.channels[0].kind="clap";document.channels[0].asset=pathToUtf8(path);document.channels[0].pluginState=snapshot;
        saveProject(document,out/"plugin-snapshot.cwv");auto reopened=loadProject(out/"plugin-snapshot.cwv");check(reopened==document,"Snapshot envelope changed during project IO");
    });
    test("Plugin snapshots compensate incomplete native state and fail explicitly", [&] {
        struct Incomplete final : IInstrument {
            double value=.73,pending=-1;int edits=0;bool refuse=false;std::vector<PluginParameter> metadata;
            std::vector<PluginParameter> parameters() override {return metadata.empty()?std::vector<PluginParameter>{{7,"Gain",value}}:metadata;}
            std::vector<std::uint8_t> saveState() override {if(pending>=0){value=pending;pending=-1;}return {1};}
            void loadState(const std::vector<std::uint8_t> &) override {value=.5;pending=-1;}
            void setParameter(std::uint32_t,double v) override {++edits;if(!refuse)pending=v;}
            bool noteOn(std::uint64_t,double,double) override {return true;}
            void noteOff(std::uint64_t) override {}void releaseAllNotes(std::uint64_t=UINT64_MAX) override {}void silence() override {}
            void render(float *audio,int frames) override {std::fill_n(audio,frames*2,0.f);}
            std::size_t logicalVoices() const override {return 0;}
        };
        Incomplete source;const auto saved=capturePluginState(source);Incomplete restored;
        restorePluginState(restored,saved);near(restored.value,.73,1e-12,"Missing native parameter not compensated");check(restored.edits==1 && restored.pending<0,"Snapshot correction not flushed exactly once");
        Incomplete refuses;refuses.refuse=true;bool failed=false;try{restorePluginState(refuses,saved);}catch(const std::exception &){failed=true;}check(failed,"Rejected parameter silently restored");
        for(int fault=0;fault<3;++fault){Incomplete bad;if(fault==0)bad.metadata={{7,"A",.5},{7,"B",.5}};if(fault==1){bad.metadata.resize(pluginParameterCapacity+1);for(unsigned i=0;i<bad.metadata.size();++i)bad.metadata[i]={i,"Parameter",.5};}if(fault==2)bad.value=std::numeric_limits<double>::infinity();failed=false;try{capturePluginState(bad);}catch(const std::exception &){failed=true;}check(failed,"Invalid metadata saved into project snapshot");}
        Incomplete large;large.metadata.resize(pluginParameterCapacity);
        for(unsigned i=0;i<large.metadata.size();++i)large.metadata[i]={i,"Parameter",.5};
        const auto largeState=capturePluginState(large);
        Incomplete largeRestored;largeRestored.metadata=large.metadata;restorePluginState(largeRestored,largeState);
        check(capturePluginState(largeRestored)==largeState,"Large bounded plugin snapshot did not roundtrip");
        struct QueuedParameters final : IInstrument {
            std::vector<PluginParameter> values;
            std::vector<std::pair<std::uint32_t,double>> pending;
            unsigned maximumPending=0,flushes=0,captures=0;bool overflow=false;
            QueuedParameters(){
                for(unsigned i=0;i<pluginParameterCapacity;++i)values.push_back(
                    {std::uint32_t(pluginParameterCapacity-1-i),"Parameter",.73});
                pending.reserve(64);
            }
            std::vector<PluginParameter> parameters() override{return values;}
            void flushRestoredParameterEdits() override {
                ++flushes;
                for(const auto &[id,value]:pending)values.at(values.size()-1-id).value=value;
                pending.clear();
            }
            std::vector<std::uint8_t> saveState() override {++captures;return {1};}
            void loadState(const std::vector<std::uint8_t> &) override{for(auto &p:values)p.value=.5;pending.clear();}
            void setParameter(std::uint32_t id,double value) override {
                if(pending.size()==64){overflow=true;return;}
                pending.emplace_back(id,value);maximumPending=std::max(maximumPending,unsigned(pending.size()));
            }
            bool noteOn(std::uint64_t,double,double) override{return true;}
            void noteOff(std::uint64_t) override{}void releaseAllNotes(std::uint64_t=UINT64_MAX) override{}void silence() override{}
            void render(float *out,int frames) override{std::fill_n(out,frames*2,0.f);}
            std::size_t logicalVoices() const override{return 0;}
        };
        QueuedParameters queuedSource,queuedRestored;
        const auto queuedState=capturePluginState(queuedSource);
        restorePluginState(queuedRestored,queuedState);
        check(!queuedRestored.overflow && queuedRestored.maximumPending==64 && queuedRestored.pending.empty() &&
              queuedRestored.captures==0 && queuedRestored.flushes==pluginParameterCapacity/64 &&
              capturePluginState(queuedRestored)==queuedState,"Large snapshot overflowed the bounded parameter queue");
        Incomplete invalid;invalid.metadata={{7,"Gain",std::numeric_limits<double>::quiet_NaN()}};failed=false;try{restorePluginState(invalid,saved);}catch(const std::exception &){failed=true;}check(failed,"Nonfinite restored parameter accepted");
    });
    test("VST3 frame synchronizes callbacks and rolls back rejected resize", [&] {
        using namespace Steinberg;
        struct View final : IPlugView, IPlugViewContentScaleSupport {
            float contentScale=1;int scaleCalls=0;
            tresult PLUGIN_API setContentScaleFactor(float factor) override {contentScale=factor;++scaleCalls;return kResultOk;}
            ViewRect size{0,0,320,180};HWND window=nullptr;int calls=0;bool reject=false,ordered=true,resizable=true;
            tresult PLUGIN_API queryInterface(const TUID id,void **out) override {
                if(!out)return kInvalidArgument;*out=nullptr;
                if(!std::memcmp(id,IPlugViewContentScaleSupport_iid,16)){*out=static_cast<IPlugViewContentScaleSupport *>(this);addRef();return kResultOk;}
                return kNoInterface;
            }
            uint32 PLUGIN_API addRef() override {return 1;}
            uint32 PLUGIN_API release() override {return 1;}
            tresult PLUGIN_API isPlatformTypeSupported(FIDString) override {return kResultOk;}
            tresult PLUGIN_API attached(void *,FIDString) override {return kResultOk;}
            tresult PLUGIN_API removed() override {return kResultOk;}
            tresult PLUGIN_API onWheel(float) override {return kResultFalse;}
            tresult PLUGIN_API onKeyDown(char16,int16,int16) override {return kResultFalse;}
            tresult PLUGIN_API onKeyUp(char16,int16,int16) override {return kResultFalse;}
            tresult PLUGIN_API getSize(ViewRect *rect) override {*rect=size;return kResultOk;}
            tresult PLUGIN_API onSize(ViewRect *rect) override {
                ++calls;RECT client{};GetClientRect(window,&client);
                ordered=ordered && client.right==rect->getWidth() && client.bottom==rect->getHeight();
                if(reject && rect->getWidth()==700)return kResultFalse;
                size=*rect;return kResultOk;
            }
            tresult PLUGIN_API onFocus(TBool) override {return kResultOk;}
            tresult PLUGIN_API setFrame(IPlugFrame *) override {return kResultOk;}
            tresult PLUGIN_API canResize() override {return resizable?kResultOk:kResultFalse;}
            tresult PLUGIN_API checkSizeConstraint(ViewRect *rect) override {
                rect->right=std::max(rect->left+400,rect->right);
                rect->bottom=std::max(rect->top+250,rect->bottom);return kResultOk;
            }
        } view,other;
        NativeEditor editor;view.window=editor.create(320,180,false);
        Vst3PlugFrame frame;frame.view=&view;frame.editor=&editor;
        ViewRect next{0,0,500,300};
        check(frame.resizeView(&view,&next)==kResultOk && view.calls==1 && view.ordered,"Resize did not synchronize client before callback");
        check(frame.resizeView(&view,&next)==kResultOk && view.calls==2 && view.ordered,"Resize did not acknowledge an already published size");
        view.reject=true;ViewRect rejected{0,0,700,400};
        check(frame.resizeView(&view,&rejected)==kResultFalse,"Plugin resize refusal swallowed");
        RECT client{};GetClientRect(view.window,&client);
        check(client.right==500 && client.bottom==300 && view.size.getWidth()==500 && view.calls==4 && view.ordered,"Failed resize not rolled back");
        check(frame.resizeView(&other,&next)==kInvalidArgument && frame.resizeView(&view,nullptr)==kInvalidArgument,"Invalid resize target accepted");
        tresult wrongThread=kResultOk;std::thread worker([&]{wrongThread=frame.resizeView(&view,&next);});worker.join();
        check(wrongThread==kInvalidArgument && view.calls==4,"Worker thread resized native editor");
        frame.bindUserResize();
        check((GetWindowLongW(view.window,GWL_STYLE)&WS_THICKFRAME)!=0,"Resizable plugin lacks sizing border");
        const auto border=NativeEditorChrome::frameInsets(GetDpiForWindow(view.window),view.window);
        const int bw=border.right+border.left,bh=border.bottom+border.top;
        RECT proposed{100,100,100+200+bw,100+100+bh};
        check(SendMessageW(view.window,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&proposed))==TRUE,"Sizing constraint not handled");
        check(proposed.right-proposed.left-bw==400 && proposed.bottom-proposed.top-bh==250,"Plugin minimum dimensions ignored");
        check(SetWindowPos(view.window,nullptr,0,0,450+bw,280+bh,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE)!=0,"User sizing failed");
        check(view.size.getWidth()==450 && view.size.getHeight()==280 && view.ordered,"User resize did not notify plugin");
        view.resizable=false;frame.bindUserResize();
        check((GetWindowLongW(view.window,GWL_STYLE)&(WS_THICKFRAME|WS_MAXIMIZEBOX))==0,"Fixed plugin remains user resizable");
        int fixedW=900,fixedH=700;
        check(frame.constrainUserSize(fixedW,fixedH) && fixedW==450 && fixedH==280,"Fixed plugin size not preserved");
        frame.updateScale(1.5f);
        check(view.contentScale==1.5f && view.scaleCalls==1,"VST3 initial content scale not delivered");
        RECT dpiRect{100,100,900,700};
        SendMessageW(view.window,WM_DPICHANGED,MAKELONG(192,192),reinterpret_cast<LPARAM>(&dpiRect));
        check(view.contentScale==2 && view.scaleCalls==2,"VST3 monitor DPI not delivered");
        std::thread scaleWorker([&]{frame.updateScale(1.25f);});scaleWorker.join();
        check(view.scaleCalls==2,"Worker thread delivered plugin content scale");
        frame.unbindUserResize();check(!editor.context && !editor.constrain && !editor.resized && !editor.scaleChanged,"Window retained view callbacks after unbinding");
        void *identity=nullptr;check(frame.queryInterface(IPlugFrame_iid,&identity)==kResultOk && identity==static_cast<IPlugFrame *>(&frame),"Frame interface identity invalid");
        static_cast<IPlugFrame *>(identity)->release();
    });
    test("Native plugin editor preserves requested client dimensions", [&] {
        NativeEditor editor;
        check(!editor.create(0,180,false) && !editor.create(16385,180,false),"Invalid initial editor dimensions accepted");
        check(!editor.resizeClient(400,300),"Resize accepted before window creation");
        HWND window=editor.create(320,180,false);
        check(window && !IsWindowVisible(window),"Hidden editor fixture failed");
        RECT rect{};GetClientRect(window,&rect);
        check(rect.right==320 && rect.bottom==180,"Initial plugin dimensions changed");
        check(editor.resizeClient(517,293),"Plugin resize rejected");
        GetClientRect(window,&rect);
        check(rect.right==517 && rect.bottom==293,"Client area differs from plugin request");
        check(!editor.resizeClient(0,293) && !editor.resizeClient(400,16385),"Invalid plugin dimensions accepted");
        GetClientRect(window,&rect);
        check(rect.right==517 && rect.bottom==293 && !IsWindowVisible(window),"Rejected resize changed window");
        RECT bounds{};GetWindowRect(window,&bounds);
        editor.constrain=[](void *,int &,int &){return false;};
        RECT proposed{0,0,900,700};
        check(SendMessageW(window,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&proposed))==TRUE,"Rejected constraint fell through");
        check(EqualRect(&proposed,&bounds),"Rejected constraint did not preserve window bounds");
        editor.constrain=[](void *,int &w,int &h){w=20000;h=0;return true;};
        proposed={0,0,900,700};SendMessageW(window,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&proposed));
        check(EqualRect(&proposed,&bounds),"Malformed accepted constraint changed window bounds");
        proposed={LONG_MIN,0,LONG_MAX,700};SendMessageW(window,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&proposed));
        check(EqualRect(&proposed,&bounds),"Extreme sizing rectangle overflowed validation");
    });
    test("Touch automation transaction preserves outside curves and commits one undo", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(10),1}}}};
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.25},{1,.3}});
        check(take.readsParameter(0) && take.capture({PluginEditKind::Begin,0},2) && !take.readsParameter(0),"Touch did not suspend reading");
        check(take.capture({PluginEditKind::Value,0,.8},2) && take.capture({PluginEditKind::Value,0,.6},3) && take.capture({PluginEditKind::End,0},4) && take.readsParameter(0),"Touch values/end failed");
        auto changed=d;changed.patterns[0].notes[0].velocity=.2;
        const auto result=take.finish(changed,5);check(result.patterns==changed.patterns && result.mixer==d.mixer && result.automation.size()==1 && result.automation[0].id==d.automation[0].id,"Take overwrote unrelated edits or curve identity");
        const auto &curve=result.automation[0];near(automationValueAtBeat(curve,1,0),.1,1e-9,"Touch changed earlier curve");near(automationValueAtBeat(curve,2,0),.8,1e-12,"Touch initial value lost");near(automationValueAtBeat(curve,3.5,0),.6,1e-12,"Touch did not hold final value until release");near(automationValueAtBeat(curve,5,0),.5,1e-9,"Touch did not restore later curve");
        History history;auto undo=result;history.commit(changed,result);check(history.undo(undo) && undo==changed && history.redo(undo) && undo==result,"Take not one undo transaction");
        saveProject(result,out/"touch-take.cwv");check(loadProject(out/"touch-take.cwv")==result,"Touch take roundtrip lost");
    });
    test("Touch waits for movement and preserves the previous loop pass", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo.clear();
        d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(4);
        const auto channel=d.channels[0].id;
        d.automation={{newId(),channel,"plugin:0",true,false,
                       {{newId(),Beat{},0,AutomationShape::Smooth},{newId(),Beat(4),1}}}};
        PluginAutomationTake take(d,channel,AutomationWriteMode::Touch,0,{{0,.2}},48000,
                                  std::nullopt,std::pair{d.loopStart,d.loopEnd});
        check(take.captureControl({PluginEditKind::Begin,0},.5) &&
              take.captureControl({PluginEditKind::Value,0,.8},1) &&
              take.captureControl({PluginEditKind::End,0},3),"First Touch gesture failed");
        const auto first=take.snapshot(d,4);
        near(automationValueAtBeat(first.automation.front(),.75,-1),
             automationValueAtBeat(d.automation.front(),.75,-1),1e-10,"Touch anticipated the first movement");
        check(take.captureControl({PluginEditKind::Begin,0},5) &&
              take.captureControl({PluginEditKind::Value,0,.6},6) &&
              take.captureControl({PluginEditKind::Value,0,.4},6.5) &&
              take.captureControl({PluginEditKind::End,0},6.75),"Second Touch gesture failed");
        const auto saved=take.finish(d,7);
        const auto &lane=saved.automation.front();
        near(automationValueAtBeat(lane,1.5,-1),.8,1e-10,"Stationary Touch overwrote the previous pass");
        near(automationValueAtBeat(lane,2.25,-1),.5,1e-10,"Touch stopped interpolating inside a drag");
        near(automationValueAtBeat(lane,2.9,-1),.8,1e-10,"Touch release lost the previous pass");
        near(automationValueAtBeat(lane,3.5,-1),automationValueAtBeat(d.automation.front(),3.5,-1),1e-10,
             "Touch release lost the original curved suffix");
    });
    test("Automation punches preserve untouched shape sections in playback and projects", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo.clear();
        const auto channel=d.channels[0].id;
        const auto punch=[&](const Document &source,double begin,double end){
            PluginAutomationTake take(source,channel,AutomationWriteMode::Latch,0,{{0,.1}});
            check(take.capture({PluginEditKind::Begin,0},begin) &&
                  take.capture({PluginEditKind::Value,0,.55},begin) &&
                  take.capture({PluginEditKind::End,0},end),"Automation punch gesture failed");
            return take.finish(source,end);
        };
        for(unsigned mode=0;mode<=unsigned(AutomationShape::Wave);++mode){
            d.automation={{newId(),channel,"plugin:0",true,false,
                           {{newId(),Beat{},0,AutomationShape(mode)},{newId(),Beat(10),1}}}};
            auto once=punch(d,4,6);
            auto twice=punch(once,7,8);
            const auto file=out/"automation-section.cwv";
            saveProject(twice,file);
            auto loaded=loadProject(file);
            check(loaded==twice && loaded.automation.front().points.size()<16,"Shape section lost or expanded into extra points");
            const auto plan=compilePlayback(loaded,48000);
            const auto &curve=plan.pluginAutomation.at(0).curve;
            const auto &lane=loaded.automation.front();
            for(int i=0;i<=1000;++i){
                const double beat=i*.01;
                if((beat>=4 && beat<=6) || (beat>=7 && beat<=8))continue;
                const double expected=automationValueAtBeat(d.automation.front(),beat,-1);
                near(automationValueAtBeat(lane,beat,-1),expected,1e-9,"Recording reshaped an untouched segment");
                near(curve.valueAt(24000.*beat,-1),expected,1e-9,"Compiled curve lost the retained shape");
            }
            near(automationValueAtBeat(lane,5,-1),.55,1e-10,"Later recording changed an earlier take");
            if(mode==unsigned(AutomationShape::Smooth)){
                auto disabled=d;disabled.automation.front().enabled=false;
                const auto enabled=punch(disabled,4,6);
                near(automationValueAtBeat(enabled.automation.front(),8,-1),.896,1e-10,
                     "A disabled lane lost its original curve after recording");
                auto data=projectData(loaded,false);
                check(data.at("formatVersion")==99 && projectData(d,false).at("formatVersion")<99,"Only partial curves need format 99");
                data["automation"][0]["points"][0]["shapeSection"]={0.,1.001,0.,1.};
                bool rejected=false;
                try{(void)parseProjectData(data);}catch(const std::exception &){rejected=true;}
                check(rejected,"Invalid automation section was accepted");
                loaded.automation.front().points.front().value=.2;
                near(automationValueAtBeat(loaded.automation.front(),0,-1),.2,1e-12,"Endpoint edit lost to shape metadata");
                check(!loaded.automation.front().points[0].sectionTo(loaded.automation.front().points[1]),
                      "Editing a guard point should release its old section");
            }
        }
        AutomationPoint start{newId(),Beat{},0,AutomationShape::Pulse};
        start.section=std::make_shared<const AutomationSection>(AutomationSection{.2,.8,0.,1.});
        const AutomationPoint end{newId(),Beat(1),0};
        std::vector<float> jumps;
        visitAutomationPointSegment({0,0},{120,0},start,end,start.shape,[](double v){return float(v);},
            [&](gui::Vec2 a,gui::Vec2 b){if(a.y!=b.y && a.x==b.x)jumps.push_back(a.x);});
        check(jumps.size()==2,"A clipped pulse thumbnail lost a jump");
        near(jumps[0],10,1e-4,"A clipped pulse rose at the wrong pixel");
        near(jumps[1],110,1e-4,"A clipped pulse fell at the wrong pixel");
        d.automation.front().points={{newId(),Beat(1,10),0,AutomationShape::Pulse},{newId(),Beat(9,10),1}};
        const auto edge=punch(d,.15,.299999);
        near(automationValueAtBeat(edge.automation.front(),.4,-1),1,1e-10,
             "An off-grid punch at the quarter boundary lost the remaining pulse");
        near(automationValueAtBeat(edge.automation.front(),.75,-1),0,1e-10,
             "The remaining pulse did not end at the original beat");

        // A 384-frame segment starting at beat 4. Its first quarter rounds
        // down by 2.8e-14 after subtraction, despite landing on a control tick.
        for(const auto shape:{AutomationShape::Pulse,AutomationShape::Stairs}){
            d.automation.front().points={{newId(),Beat(4),0,shape},{newId(),Beat(502,125),1}};
            const bool pulse=shape==AutomationShape::Pulse;
            const auto verify=[&](const Document &score){
                const auto plan=compilePlayback(score,48000);
                const auto &curve=plan.pluginAutomation.at(0).curve;
                const auto boundary=[&](unsigned frame,double before,double after){
                    check(automationValueAtBeat(score.automation.front(),double(frame)/24000,-1)==after &&
                          curve.valueAt(frame-1,-1)==before && curve.valueAt(frame,-1)==after &&
                          curve.valueAt(frame+1,-1)==after,"Short automation quarter moved by a sample");
                    constexpr unsigned delay=257;
                    check(curve.valueAt(curve.controlFrameAt(frame+delay,delay),-1)==after,
                          "Delayed automation missed the quarter tick");
                };
                boundary(96096,0,pulse?1.:.25);
                boundary(96288,pulse?1.:.5,pulse?0.:.75);
            };
            verify(d);
            verify(punch(d,4.006,4.010));
            const auto cut=punch(d,4.002,4.003999);
            check(automationValueAtBeat(cut.automation.front(),4.005,-1)==(pulse?1.:.25),
                  "Punch ending at a quarter edge lost the retained section");
        }
    });
    test("Automation recording can end at the last project beat", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.tempo.clear();
        const auto channel=d.channels[0].id;
        d.automation={{newId(),channel,"plugin:0",true,false,
                       {{newId(),Beat(999998),0,AutomationShape::Smooth},{newId(),Beat(1000000),1}}}};
        for(auto mode:{AutomationWriteMode::Touch,AutomationWriteMode::Latch}){
            PluginAutomationTake take(d,channel,mode,999998,{{0,.1}});
            check(take.capture({PluginEditKind::Begin,0},999999) &&
                  take.capture({PluginEditKind::Value,0,.8},999999),"Final automation gesture rejected");
            const auto early=take.finish(d,999999.999999);
            const auto &guard=early.automation.front().points.back();
            check(guard.at==Beat(1000000) && guard.value==1,"Last available guard was dropped");
            const auto result=take.finish(d,1000000);
            const auto &lane=result.automation.front();
            check(lane.points.back().at==Beat(1000000) && lane.points.back().value==.8,
                  "Right guard displaced the final recorded value");
            near(automationValueAtBeat(lane,999998.5,-1),.15625,1e-9,"Final punch changed the earlier curve");
        }
    });
    test("Editing automation points cannot revive an obsolete pulse section", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.tempo.clear();
        const auto channel=d.channels[0].id;
        d.automation={{newId(),channel,"plugin:0",true,false,
                       {{newId(),Beat{},0,AutomationShape::Pulse},{newId(),Beat(8),1}}}};
        const auto punch=[&](const Document &source,double start,double end){
            PluginAutomationTake take(source,channel,AutomationWriteMode::Latch,0,{{0,.1}});
            check(take.capture({PluginEditKind::Value,0,.55},start),"Pulse punch rejected");
            return take.finish(source,end);
        };
        auto cut=punch(d,6.5,7);
        const auto &original=cut.automation.front();
        check(original.points.size()==6 && original.points[0].section && original.points[4].section &&
              automationValueAtBeat(original,4,-1)==1,"Expected an intact pulse between equal guard levels");
        auto edited=original;
        setAutomationPointValue(edited,edited.points.begin()+1,0);
        check(edited==original,"Reapplying the same value reset an intact section");
        setAutomationPointValue(edited,edited.points.begin()+1,.2);
        setAutomationPointValue(edited,edited.points.begin()+1,0);
        check(!edited.points.front().section && automationValueAtBeat(edited,4,-1)==0 &&
              edited.points[4]==original.points[4],"Editing a guard revived a pulse or changed its suffix");
        edited=original;
        insertAutomationPoint(edited,Beat(4),0);
        check(automationValueAtBeat(edited,2,-1)==0 && edited.points[5]==original.points[4],
              "Inserted point inherited a pulse from a different pair of endpoints");
        edited=original;
        eraseAutomationPoint(edited,edited.points.begin()+1);
        check(!edited.points.front().section && edited.points[3]==original.points[4],
              "Deleting a guard failed to isolate its incoming section");

        // Older edits could leave a dormant section on a lone tail point.
        cut.automation.front().points.resize(1);
        const auto reopened=parseProjectData(projectData(cut,false));
        const auto appended=punch(reopened,9,10);
        const auto &lane=appended.automation.front();
        check(automationValueAtBeat(lane,4,-1)==0 && automationValueAtBeat(lane,9.5,-1)==.55,
              "Appending to an old project replayed a deleted pulse before the take");
    });
    test("Latch automation holds only changed parameters through release and loop passes", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo.clear();
        const auto channel=d.channels[0].id;
        d.automation={{newId(),channel,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(10),1}}},
                      {newId(),channel,"plugin:1",true,true,{{newId(),Beat{},.3},{newId(),Beat(4),.9}}}};
        PluginAutomationTake take(d,channel,AutomationWriteMode::Latch,0,{{0,.2},{1,.3}});
        check(take.capture({PluginEditKind::Begin,1},0) && take.readsParameter(1) &&
              take.capture({PluginEditKind::End,1},1) && take.finish(d,1)==d,"An untouched Latch changed playback");
        check(take.capture({PluginEditKind::Begin,0},1) && take.readsParameter(0) &&
              take.capture({PluginEditKind::Value,0,.8},2) && !take.readsParameter(0) &&
              take.capture({PluginEditKind::End,0},3) && !take.touchingParameter(0) &&
              !take.readsParameter(0) && take.readsParameter(1),"Latch release changed the read policy");
        check(take.capture({PluginEditKind::Begin,0},4) && take.capture({PluginEditKind::Value,0,.4},5) &&
              take.capture({PluginEditKind::Value,0,.6},6) && take.capture({PluginEditKind::End,0},6),"Second Latch gesture failed");
        const auto result=take.finish(d,8);
        check(result.automation.size()==2 && result.automation[1]==d.automation[1] && result.patterns==d.patterns,"Latch changed another target");
        const auto &lane=result.automation[0];
        near(automationValueAtBeat(lane,1.5,0),.15,1e-9,"Latch wrote before the first edit");
        near(automationValueAtBeat(lane,4.9,0),.8,1e-9,"Latch interpolated through a released gesture");
        near(automationValueAtBeat(lane,5.5,0),.5,1e-9,"Latch lost interpolation within a gesture");
        near(automationValueAtBeat(lane,7,0),.6,1e-9,"Latch did not hold until Stop");
        near(automationValueAtBeat(lane,9,0),.9,1e-9,"Latch overwrote the later curve");
        take.invalidate();check(take.readsParameter(0),"Rejected Latch did not restore automation reads");
        d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(4);
        PluginAutomationTake loop(d,channel,AutomationWriteMode::Latch,0,{{0,.2}},48000,std::nullopt,std::pair{d.loopStart,d.loopEnd});
        check(loop.capture({PluginEditKind::Value,0,.7},3),"Discrete Latch value was rejected");
        const auto first=loop.snapshot(d,4);
        check(loop.capture({PluginEditKind::Value,0,.4},5) && loop.snapshot(d,4)==first,"Future edit leaked into a completed pass");
        const auto second=loop.snapshot(d,8);
        near(automationValueAtBeat(second.automation[0],.5,0),.7,1e-9,"Latch lost its value at loop wrap");
        near(automationValueAtBeat(second.automation[0],2,0),.4,1e-9,"Latch did not hold through the new pass");
        check(loop.finish(d,8)==second,"Completed Latch preview did not match the committed curve");
    });
    test("Automation recording preserves detached clips without blocking other parameters", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo.clear();
        const auto channel=d.channels[0].id;
        d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(4);
        d.automation={{newId(),channel,"plugin:0",true,false,{{newId(),Beat{},.1},{newId(),Beat(3),.9}}}};
        d.automation.front().outsideArrangement=true;
        PluginAutomationTake take(d,channel,AutomationWriteMode::Latch,0,{{0,.2},{1,.3}},48000,std::nullopt,
                                  std::pair{d.loopStart,d.loopEnd});
        check(!take.skippedDetachedParameters(),"An untouched detached clip triggered a warning");
        check(take.capture({PluginEditKind::Value,0,.7},1) && take.skippedDetachedParameters() &&
              take.finish(d,2)==d,"A detached parameter alone changed the project");
        check(take.capture({PluginEditKind::Value,1,.8},2),"A detached parameter blocked another edit");
        const auto preview=take.snapshot(d,4);
        check(preview.automation.size()==2 && preview.automation.front()==d.automation.front() &&
              preview.automation.back().parameter=="plugin:1" && take.finish(d,4)==preview,
              "Loop recording lost the detached asset or the active edit");
        near(automationValueAtBeat(preview.automation.back(),3,0),.8,1e-9,"Recorded sibling parameter was inaudible");
    });
    test("Automation preview snapshots are stable exclusive and nondestructive", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo.clear();d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(4);d.automation.clear();
        const auto window=std::pair{Beat{},Beat(4)};
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}},48000,std::nullopt,window);
        check(!take.completedEndAtFrame(95999) && take.completedEndAtFrame(96000)==4 && take.completedEndAtFrame(193000)==8,"Preview completed-pass boundary drifted");
        check(take.capture({PluginEditKind::Begin,0},3) && take.capture({PluginEditKind::Value,0,.3},3) && take.capture({PluginEditKind::Value,0,.9},5),"Cannot capture preview gesture");
        const auto first=take.snapshot(d,4);validate(first);check(first==take.snapshot(d,4) && !take.failed() && !take.readsParameter(0),"Snapshot changed IDs or consumed an open gesture");
        near(automationValueAtBeat(first.automation[0],3.5,0),.3,1e-12,"Preview interpolated from the unfinished next pass");near(automationValueAtBeat(first.automation[0],.5,0),.2,1e-12,"Preview folded a future point into the completed pass");
        check(take.capture({PluginEditKind::Value,0,.1},6) && take.capture({PluginEditKind::End,0},6),"Snapshot blocked subsequent capture");
        check(take.snapshot(d,4)==first,"Later capture changed an earlier preview");
        const auto final=take.finish(d,6);check(final==take.finish(d,6),"Repeated finish replaced generated IDs");near(automationValueAtBeat(final.automation[0],1,0),.9,1e-12,"Preview consumed later recorded values");
        saveProject(first,out/"automation-preview.cwv");check(loadProject(out/"automation-preview.cwv")==first,"Preview IDs did not roundtrip");History history;auto committed=final;history.commit(d,final);check(history.undo(committed) && committed==d && history.redo(committed) && committed==final,"Snapshot changed final Undo/Redo transaction");
        PluginAutomationTake future(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}},48000,std::nullopt,window);future.capture({PluginEditKind::Begin,0},1);future.capture({PluginEditKind::Value,0,.8},5);check(future.snapshot(d,4)==d,"Future first Value made an untouched old pass dirty");
        PluginAutomationTake instant(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}},48000,std::nullopt,window);instant.capture({PluginEditKind::Begin,0},4);instant.capture({PluginEditKind::Value,0,.7},4);instant.capture({PluginEditKind::End,0},4);check(instant.snapshot(d,4)==d,"Exclusive cutoff included a boundary Touch");near(automationValueAtBeat(instant.snapshot(d,8).automation[0],0,0),.7,1e-12,"Later preview lost a complete instantaneous Touch");
        PluginAutomationTake write(d,d.channels[0].id,AutomationWriteMode::Write,0,{{0,.2}},48000,std::nullopt,window);write.capture({PluginEditKind::Value,0,.8},1);write.capture({PluginEditKind::Value,0,.1},5);const auto written=write.snapshot(d,4);near(automationValueAtBeat(written.automation[0],3,0),.8,1e-12,"Write preview leaked future interpolation");write.capture({PluginEditKind::Value,0,.9},7);check(write.snapshot(d,4)==written,"Future Write point changed a completed snapshot");
        auto existing=d;existing.automation={{"original-lane",d.channels[0].id,"plugin:0",true,true,{{"intro",Beat{},.25},{"outro",Beat(10),.45}}}};
        PluginAutomationTake step(existing,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}},48000,std::nullopt,window);step.capture({PluginEditKind::Begin,0},1);step.capture({PluginEditKind::Value,0,.7},1);step.capture({PluginEditKind::Value,0,.3},5);auto unrelated=existing;unrelated.channels[0].name="Unrelated edit";const auto stepped=step.snapshot(unrelated,4);check(stepped.channels==unrelated.channels && stepped.automation[0].id=="original-lane" && stepped.automation[0].points.back().id=="outro","Preview replaced unrelated edits or original IDs");near(automationValueAtBeat(stepped.automation[0],4,0),.25,1e-12,"Preview changed data at the exclusive loop end");
        auto conflict=existing;conflict.automation[0].points[0].value=.9;bool refused=false;try{step.snapshot(conflict,4);}catch(...){refused=true;}check(refused,"Preview bypassed a target-curve conflict");
        PluginAutomationTake joined(d,d.channels[0].id,AutomationWriteMode::Touch,5,{{0,.2}},48000,std::nullopt,window);check(!joined.completedEndAtFrame(96000) && joined.completedEndAtFrame(192000)==8,"Preview included a pass before recording began");
        auto eq=d;eq.mixer[2].eqEnabled=true;PluginAutomationTake equalizer(eq,"",AutomationWriteMode::Write,0,{{3,1000}},48000,2,window);equalizer.capture({PluginEditKind::Value,3,2000},1);equalizer.capture({PluginEditKind::Value,3,4000},5);const auto equalized=equalizer.snapshot(eq,4);near(automationValueAtBeat(equalized.automation[0],3,0),2000,1e-9,"EQ preview normalized natural frequency units");check(equalizer.snapshot(eq,4)==equalized,"EQ preview IDs changed");
    });
    test("Loop automation folds latest passes and maps repeated tempo", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.bpm=120;d.tempo={{newId(),Beat(3),90,false},{newId(),Beat(5),180,false}};d.loopRange=true;d.loopStart=Beat(2);d.loopEnd=Beat(6);
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},.1},{newId(),Beat(12),.7}}}};
        const auto window=std::pair{Beat(2),Beat(6)};const TempoMap tempo(d);const auto first=std::uint64_t(std::llround(tempo.secondsAt(2)*48000)),last=std::uint64_t(std::llround(tempo.secondsAt(6)*48000)),length=last-first;
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Touch,4,{{0,.2}},48000,std::nullopt,window);
        near(take.beatAtFrame(first),2,0,"Loop start clock drifted");near(take.beatAtFrame(last),6,0,"Loop end clock drifted");near(take.beatAtFrame(last+length),10,0,"Second loop clock moved backwards");
        const auto inside=std::uint64_t(std::llround(tempo.secondsAt(4)*48000));near(take.beatAtFrame(last+inside-first),8,1e-6,"Loop clock used tempo outside the repeated region");
        check(take.capture({PluginEditKind::Begin,0},5) && take.capture({PluginEditKind::Value,0,.8},5) && take.capture({PluginEditKind::End,0},7),"Cross-loop gesture rejected");
        check(take.capture({PluginEditKind::Begin,0},9.5) && take.capture({PluginEditKind::Value,0,.35},9.5) && take.capture({PluginEditKind::End,0},10.5),"Later pass rejected");
        const auto result=take.finish(d,11);validate(result);const auto &lane=result.automation[0];
        near(automationValueAtBeat(lane,2.25,0),.35,1e-9,"Latest partial pass did not overwrite the earlier touch");near(automationValueAtBeat(lane,2.75,0),.8,1e-9,"Later partial pass erased an untouched earlier interval");near(automationValueAtBeat(lane,5.75,0),.35,1e-9,"Later pass before wrap lost");
        near(automationValueAtBeat(lane,1,0),.15,1e-9,"Loop take changed intro");near(automationValueAtBeat(lane,6,0),.4,1e-9,"Exclusive loop end changed outside curve");near(automationValueAtBeat(lane,7,0),.45,1e-9,"Loop take changed outro");
        auto document=result;History history;history.commit(d,result);check(history.undo(document) && document==d && history.redo(document) && document==result,"Loop take was not one undo transaction");saveProject(result,out/"loop-automation.cwv");check(loadProject(out/"loop-automation.cwv")==result,"Loop take failed roundtrip");
        auto changed=d;changed.tempo[0].bpm=91;bool conflict=false;try{take.finish(changed,11);}catch(...){conflict=true;}check(conflict,"Changed loop tempo accepted");
        PluginAutomationTake write(d,d.channels[0].id,AutomationWriteMode::Write,2,{{0,.2}},48000,std::nullopt,window);check(write.capture({PluginEditKind::Value,0,.8},3) && write.capture({PluginEditKind::Value,0,.6},100002),"Long Write capture failed");const auto longResult=write.finish(d,100003);validate(longResult);check(longResult.automation[0].points.size()<40,"Long held Write expanded every completed traversal");near(automationValueAtBeat(longResult.automation[0],2.5,0),.6,2e-5,"Long Write last complete pass was not retained");
        PluginAutomationTake badClock(d,d.channels[0].id,AutomationWriteMode::Touch,2,{{0,.2}},48000,std::nullopt,window);check(badClock.capture({PluginEditKind::Begin,0},6) && !badClock.capture({PluginEditKind::Value,0,.3},2),"Folded playback cursor was accepted as a recording clock");
        auto ramp=d;ramp.tempo[0].linearToNext=true;const TempoMap rampTempo(ramp);
        for(double rate:{44100.,48000.,96000.}){
            PluginAutomationTake mapped(ramp,ramp.channels[0].id,AutomationWriteMode::Touch,2,{{0,.2}},rate,std::nullopt,window);
            const auto startFrame=std::uint64_t(std::llround(rampTempo.secondsAt(2)*rate)),endFrame=std::uint64_t(std::llround(rampTempo.secondsAt(6)*rate)),middleFrame=std::uint64_t(std::llround(rampTempo.secondsAt(4)*rate));
            near(mapped.beatAtFrame(endFrame),6,0,"Ramped loop boundary drifted");near(mapped.beatAtFrame(endFrame+endFrame-startFrame),10,0,"Ramped loop second boundary drifted");
            near(mapped.beatAtFrame(endFrame+middleFrame-startFrame),Beat::fromDouble(rampTempo.beatAt(double(middleFrame)/rate)+4).value(),1e-6,"Ramped loop interior changed tempo mapping");
        }
        PluginAutomationTake fraction(d,d.channels[0].id,AutomationWriteMode::Touch,.1,{{0,.2}},48000,std::nullopt,std::pair{Beat(1,10),Beat(3,10)});
        check(fraction.capture({PluginEditKind::Begin,0},.3) && fraction.capture({PluginEditKind::Value,0,.7},.3) && fraction.capture({PluginEditKind::End,0},.4),"Fractional loop events rejected");
        const auto fractional=fraction.finish(d,.4);near(automationValueAtBeat(fractional.automation[0],.15,0),.7,1e-12,"Decimal loop boundary folded into the wrong pass");near(automationValueAtBeat(fractional.automation[0],.3,0),.115,1e-9,"Decimal loop end modified outside data");
        auto fast=d;fast.tempo[0].bpm=180;fast.tempo[1].bpm=90;const TempoMap fastTempo(fast);
        PluginAutomationTake instant(fast,fast.channels[0].id,AutomationWriteMode::Touch,2,{{0,.2}},48000,std::nullopt,window);
        check(instant.capture({PluginEditKind::Begin,0},8.2) && instant.capture({PluginEditKind::Value,0,.93},8.2) && instant.capture({PluginEditKind::End,0},8.2),"Instant repeated-loop gesture rejected");
        const auto instantResult=instant.finish(fast,9);const auto &instantPoints=instantResult.automation[0].points;
        const auto instantStart=std::find_if(instantPoints.begin(),instantPoints.end(),[](const auto &point){return point.at==Beat(21,5) && point.value==.93;});
        check(instantStart!=instantPoints.end(),"Instant loop touch start lost");const auto instantEnd=std::next(instantStart);check(instantEnd!=instantPoints.end() && instantEnd->value==.93 && (fastTempo.secondsAt(instantEnd->at.value())-fastTempo.secondsAt(instantStart->at.value()))*48000>=1,"Instant loop touch used outro BPM and shrank below one sample");
        auto eq=d;eq.mixer[2].eqEnabled=true;PluginAutomationTake eqTake(eq,"",AutomationWriteMode::Touch,2,{{3,1000}},48000,2,window);
        check(eqTake.capture({PluginEditKind::Begin,3},5) && eqTake.capture({PluginEditKind::Value,3,1500},5) && eqTake.capture({PluginEditKind::End,3},7),"EQ loop gesture rejected");
        const auto eqResult=eqTake.finish(eq,7);const auto eqLane=std::find_if(eqResult.automation.begin(),eqResult.automation.end(),[](const auto &x){return x.parameter==eqAutomationKey({2,1,EqParameter::Frequency});});
        check(eqLane!=eqResult.automation.end(),"Loop EQ target identity lost");near(automationValueAtBeat(*eqLane,2.5,0),1500,0,"Loop EQ value was normalized as a plugin parameter");
        bool rejected=false;try{PluginAutomationTake invalid(d,d.channels[0].id,AutomationWriteMode::Write,2,{{0,.2}},48000,std::nullopt,std::pair{Beat(6),Beat(2)});}catch(...){rejected=true;}check(rejected,"Reversed loop accepted");
    });
    test("A single tick at the loop end keeps the last insert automation sample", [&] {
        Document d;d.bpm=10;d.loopRange=true;d.loopEnd=Beat(1);
        constexpr unsigned rate=192000,boundary=6*rate;
        const auto id=newId();
        d.mixer[0].effects={{id,"tail.clap",{},0,true}};
        d.automation={{newId(),id,"plugin:0",true,false,
                       {{newId(),Beat{},.2,AutomationShape::Pulse},{newId(),Beat(2),.6}}}};
        for(auto mode:{AutomationWriteMode::Touch,AutomationWriteMode::Latch,AutomationWriteMode::Write}){
            const auto start=mode==AutomationWriteMode::Write?boundary-1:0u;
            PluginAutomationTake take(d,id,mode,0,{{0,.2}},rate,std::nullopt,
                                      std::pair{d.loopStart,d.loopEnd},start);
            const auto at=take.beatAtFrame(boundary-1);
            check(at==.999999 && take.capture({PluginEditKind::Begin,0},at) &&
                  take.capture({PluginEditKind::Value,0,.9},at) && take.capture({PluginEditKind::End,0},at),
                  "Last-sample insert gesture rejected");
            const auto saved=take.finish(d,1);
            check(saved!=d && saved==take.snapshot(d,1),"Last tick missing from the take or completed pass");
            const auto loaded=parseProjectData(projectData(saved,false));
            check(loaded==saved,"Last-tick insert edit lost on reload");
            const auto plan=compilePlayback(loaded,rate);
            const auto &curve=plan.pluginAutomation.at(0).curve;
            const auto read=[&](unsigned frame){return curve.valueAt(curve.controlFrameAt(frame,0),-1);};
            near(read(boundary-2),.6,1e-10,"Final tick anticipated the edit");
            near(read(boundary-1),.9,1e-10,"Final sample missed the edited value");
            near(read(boundary),.6,1e-10,"Final tick changed the exclusive loop end");
            near(read(0),.2,1e-10,"Final tick leaked into the next pass");
        }
    });
    test("Effect automation takes preserve identity and reject replaced instances", [&] {
        auto d=demoDocument();const auto effectId=newId();
        d.mixer[0].effects.push_back({effectId,"fixture.clap","",0,true});
        PluginAutomationTake take(d,effectId,AutomationWriteMode::Touch,0,{{0,.2}});
        check(take.capture({PluginEditKind::Begin,0},1) && take.capture({PluginEditKind::Value,0,.8},1) && take.capture({PluginEditKind::End,0},2),"Effect touch capture failed");
        auto moved=d;moved.mixer[2].effects.push_back(moved.mixer[0].effects.back());moved.mixer[0].effects.clear();
        const auto result=take.finish(moved,3);
        check(result.mixer==moved.mixer && result.automation.size()==1 && result.automation[0].channelId==effectId,"Moved effect lost take identity");
        near(automationValueAtBeat(result.automation[0],1.5,0),.8,1e-12,"Effect take value lost");
        saveProject(result,out/"effect-touch-take.cwv");check(loadProject(out/"effect-touch-take.cwv")==result,"Effect take roundtrip lost");
        for(int change=0;change<4;++change){auto conflict=moved;
            if(change==0)conflict.mixer[2].effects.clear();
            if(change==1)conflict.mixer[2].effects[0].asset="replacement.vst3";
            if(change==2)conflict.mixer[2].effects[0].index=1;
            if(change==3)conflict.mixer[2].effects[0].enabled=false;
            bool refused=false;try{take.finish(conflict,3);}catch(...){refused=true;}check(refused,"Changed effect accepted stale take");
        }
        PluginAutomationTake write(d,effectId,AutomationWriteMode::Write,0,{{0,.2}});
        write.capture({PluginEditKind::Value,0,.6},1);check(write.finish(d,2).automation[0].channelId==effectId,"Effect write target lost");
    });
    test("EQ Touch Write transactions preserve units curves and undo", [&] {
        auto d=demoDocument();d.mixer[2].eqEnabled=true;
        const auto gainKey=eqAutomationKey({2,1,EqParameter::GainDb});
        d.automation={{newId(),"",gainKey,true,false,{{newId(),Beat{},0},{newId(),Beat(10),10}}}};
        PluginAutomationTake touch(d,"",AutomationWriteMode::Touch,0,{{3,1000},{4,0},{5,.707}},48000,2);
        check(touch.capture({PluginEditKind::Begin,4},2) && !touch.readsParameter(4),"EQ Touch failed to suspend reading");
        check(touch.capture({PluginEditKind::Value,4,-12},2) && touch.capture({PluginEditKind::End,4},4) && touch.readsParameter(4),"EQ dB natural value rejected");
        auto unrelated=d;unrelated.patterns[0].notes[0].velocity=.2;
        const auto result=touch.finish(unrelated,5);check(result.patterns==unrelated.patterns && result.automation.size()==1 && result.automation[0].id==d.automation[0].id,"EQ Touch lost unrelated edits or curve ID");
        near(automationValueAtBeat(result.automation[0],1,0),1,1e-9,"EQ Touch altered earlier curve");near(automationValueAtBeat(result.automation[0],3,0),-12,1e-12,"EQ Touch lost recorded dB");near(automationValueAtBeat(result.automation[0],5,0),5,1e-9,"EQ Touch failed to restore later curve");
        History history;auto restored=result;history.commit(unrelated,result);check(history.undo(restored) && restored==unrelated && history.redo(restored) && restored==result,"EQ take undo not atomic");
        saveProject(result,out/"eq-touch.cwv");check(loadProject(out/"eq-touch.cwv")==result,"EQ Take persistence failed");
        PluginAutomationTake write(d,"",AutomationWriteMode::Write,1,{{3,1000},{4,0},{5,.707}},48000,2);
        check(write.capture({PluginEditKind::Value,3,2000},2) && write.capture({PluginEditKind::Value,5,2},2),"EQ Hz/Q values rejected");
        const auto written=write.finish(d,3);check(written.automation.size()==3,"EQ Write omitted armed targets");
        for(const auto &lane:written.automation){const auto target=eqAutomationTarget(lane.parameter);check(target && target->bus==2 && target->band==1,"EQ Write target key lost");if(target->parameter==EqParameter::Frequency)near(automationValueAtBeat(lane,2.5,0),2000,0,"EQ Hz converted to normalized units");}
        auto changed=d;changed.mixer[2].eqEnabled=false;bool refused=false;try{touch.finish(changed,5);}catch(...){refused=true;}check(refused,"EQ bypass conflict committed");
        changed=d;changed.automation[0].step=true;refused=false;try{touch.finish(changed,5);}catch(...){refused=true;}check(refused,"EQ curve conflict committed");
        PluginAutomationTake invalid(d,"",AutomationWriteMode::Touch,0,{{3,1000}},48000,2);invalid.capture({PluginEditKind::Begin,3},1);check(!invalid.capture({PluginEditKind::Value,3,20001},1) && invalid.failed(),"Invalid EQ value recorded");
    });
    test("Write automation preserves idle intervals and interpolates only inside drags", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.automation.clear();
        const auto channel=d.channels[0].id;
        PluginAutomationTake write(d,channel,AutomationWriteMode::Write,1,{{0,.25}});
        check(write.capture({PluginEditKind::Value,0,.8},3) &&
              write.capture({PluginEditKind::Begin,0},4) &&
              write.capture({PluginEditKind::Value,0,.4},5) &&
              write.capture({PluginEditKind::Value,0,.6},6) &&
              write.capture({PluginEditKind::End,0},7) &&
              write.capture({PluginEditKind::Value,0,.1},8),"Write gesture rejected");
        const auto saved=write.finish(d,9);
        const auto &lane=saved.automation.at(0);
        near(automationValueAtBeat(lane,2,0),.25,1e-12,"Write anticipated the first change");
        near(automationValueAtBeat(lane,4.5,0),.8,1e-12,"Write interpolated before the first movement");
        near(automationValueAtBeat(lane,5.5,0),.5,1e-12,"Write broke a continuous drag");
        near(automationValueAtBeat(lane,7.9,0),.6,1e-12,"Write changed after release");
        near(automationValueAtBeat(lane,8.5,0),.1,1e-12,"Write lost the last value");
        d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(4);
        PluginAutomationTake loop(d,channel,AutomationWriteMode::Write,0,{{0,.2}},48000,std::nullopt,std::pair{d.loopStart,d.loopEnd});
        check(loop.capture({PluginEditKind::Value,0,.7},2),"Write before wrap failed");
        const auto first=loop.snapshot(d,4);
        check(loop.capture({PluginEditKind::Value,0,.9},6) && loop.snapshot(d,4)==first,"Write changed a completed preview");
        const auto second=loop.finish(d,8);
        near(automationValueAtBeat(second.automation.at(0),1,0),.7,1e-12,"Write anticipated a future loop edit");
        near(automationValueAtBeat(second.automation.at(0),3,0),.9,1e-12,"Write lost an edit after wrap");
        check(second==loop.snapshot(d,8),"Write preview and final pass differ");
    });
    test("Host Touch records wheel changes for plugin instruments inserts and EQ", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.automation.clear();d.mixer[1].eqEnabled=true;
        PluginSlot effect;effect.id=newId();effect.asset="wheel.clap";d.mixer[1].effects.push_back(effect);
        for(int kind=0;kind<3;++kind){
            const auto channel=kind==0?d.channels[0].id:kind==1?effect.id:std::string{};
            const auto param=kind==2?1u:77u;
            const auto value=kind==2?-4.5:.6;
            PluginAutomationTake take(d,channel,AutomationWriteMode::Touch,0,{{param,0.}},48000,kind==2?std::optional<std::size_t>(1):std::nullopt);
            check(take.captureControl({PluginEditKind::Value,param,value},1) &&
                  take.readsParameter(param) && !take.touchingParameter(param),"Single control change left Touch armed");
            const auto saved=take.finish(d,2);
            check(saved.automation.size()==1 && saved.automation[0].channelId==channel,"Wheel edit not recorded");
            const auto &lane=saved.automation[0];
            near(automationValueAtBeat(lane,1,0),value,1e-10,"Wheel edit lost");
            near(automationValueAtBeat(lane,1.1,0),0,1e-10,"Touch remained latched after a wheel edit");
            check(take.captureControl({PluginEditKind::Begin,param},2) &&
                  take.captureControl({PluginEditKind::Value,param,value},2) &&
                  !take.readsParameter(param) && take.captureControl({PluginEditKind::End,param},3),
                  "Wheel handling interfered with the next drag");
            near(automationValueAtBeat(take.finish(d,4).automation.at(0),2.5,0),value,1e-10,"Drag lost after a wheel edit");
        }
    });
    test("Large plugin Touch and Latch listen to all controls without writing untouched lanes", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";d.automation.clear();
        const auto channel=d.channels[0].id;
        std::vector<std::pair<std::uint32_t,double>> controls;
        for(unsigned i=0;i<pluginParameterCapacity;++i)controls.emplace_back(9876543u-37*i,.125);
        const auto id=controls.back().first;
        for(const auto mode:{AutomationWriteMode::Touch,AutomationWriteMode::Latch}){
            PluginAutomationTake take(d,channel,mode,0,controls);
            check(take.capture({PluginEditKind::Begin,id},1) && take.capture({PluginEditKind::Value,id,.7},1) &&
                  take.capture({PluginEditKind::End,id},2),"Last parameter rejected in large plugin");
            const auto saved=take.finish(d,3);
            check(saved.automation.size()==1 && saved.automation[0].parameter=="plugin:"+std::to_string(id),
                  "Wrong parameter or unused lanes recorded");
            near(automationValueAtBeat(saved.automation[0],1.5,0),.7,1e-12,"Large plugin lost the recorded control");
        }
        auto rejects=[&](AutomationWriteMode mode){
            try{PluginAutomationTake take(d,channel,mode,0,controls);}catch(const std::invalid_argument &){return true;}
            return false;
        };
        check(rejects(AutomationWriteMode::Write),"Oversized initial Write batch accepted");
        controls.back()=controls.front();
        check(rejects(AutomationWriteMode::Touch),"Duplicate parameter accepted");
    });
    test("Write automation transaction handles armed targets and rejects incomplete takes", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Write,1,{{0,.25},{1,.3}});
        check(!take.readsParameter(0) && take.readsParameter(77),"Write did not isolate armed reading");
        check(take.capture({PluginEditKind::Value,0,.8},3) && take.capture({PluginEditKind::Value,77,.9},3),"Write value capture failed");
        const auto result=take.finish(d,5);check(result.automation.size()==2,"Write failed to hold untouched armed parameter");
        const auto lane=std::find_if(result.automation.begin(),result.automation.end(),[](const auto &a){return a.parameter=="plugin:0";});
        near(automationValueAtBeat(*lane,1,0),.25,0,"Write initial value lost");near(automationValueAtBeat(*lane,4,0),.8,1e-12,"Write final value not held");
        take.invalidate();bool rejected=false;try{take.finish(d,5);}catch(...){rejected=true;}check(rejected,"Overflow/incomplete take committed");
        PluginAutomationTake clock(d,d.channels[0].id,AutomationWriteMode::Write,0,{{0,.2}});
        check(clock.capture({PluginEditKind::Value,0,.4},3) && !clock.capture({PluginEditKind::Value,0,.5},2) && clock.failed(),"Backwards clock silently reordered take");
        PluginAutomationTake empty(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}});empty.capture({PluginEditKind::Begin,0},1);empty.capture({PluginEditKind::End,0},2);check(empty.finish(d,3)==d,"Unmoved touch altered document");
    });
    test("Automation take rejects conflicts and handles adjacent gestures", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(10),1}}}};
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,.2}});
        take.capture({PluginEditKind::Begin,0},2);take.capture({PluginEditKind::Value,0,.8},2);take.capture({PluginEditKind::End,0},4);
        take.capture({PluginEditKind::Begin,0},4);take.capture({PluginEditKind::Value,0,.7},4);take.capture({PluginEditKind::End,0},6);
        const auto result=take.finish(d,7);near(automationValueAtBeat(result.automation[0],3,0),.8,1e-9,"Adjacent touch erased previous gesture");near(automationValueAtBeat(result.automation[0],5,0),.7,1e-9,"Adjacent touch lost later gesture");
        auto conflict=d;conflict.automation[0].step=true;bool refused=false;try{take.finish(conflict,7);}catch(...){refused=true;}check(refused && conflict.automation[0].step,"Conflicting curve overwritten");
        conflict=d;conflict.channels[0].asset="replacement.clap";refused=false;try{take.finish(conflict,7);}catch(...){refused=true;}check(refused,"Changed source accepted old take");
    });
    test("Plugin automation format and compiled normalized curves", [&] {
        auto d=demoDocument();d.channels[0].kind="clap";
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(1),1}}}};
        validate(d);saveProject(d,out/"plugin-automation.cwv");check(loadProject(out/"plugin-automation.cwv")==d,"Plugin automation roundtrip loss");
        const auto plan=compilePlayback(d,48000);
        check(plan.pluginAutomation.size()==1 && plan.pluginAutomation[0].parameter==0,"Plugin curve compiled as gain");
        near(plan.pluginAutomation[0].curve.valueAt(12000,0),.5,1e-12,"Plugin curve interpolation");
        auto bad=d;bad.automation[0].points[0].value=-.1;bool refused=false;
        try{validate(bad);}catch(...){refused=true;}check(refused,"Negative normalized curve accepted");
        for(const char *target:{"plugin:","plugin:-1","plugin:01","plugin:4294967295","plugin:0x","plugin:4294967296"})check(!pluginAutomationId(target),"Malformed parameter target accepted");
        bad=d;bad.channels[0].kind="sf2";refused=false;try{validate(bad);}catch(...){refused=true;}check(refused,"SF2 accepted plugin automation target");
    });
    test("Stopped mix and curve edits update audio without replacing the plug-in", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();
        d.channels[0].kind="clap";
        d.channels[0].asset=pathToUtf8(path);
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(1),0}}}};
        AudioEngine engine;
        engine.prepare(d,path,48000);
        auto *source=engine.instrument(0);
        std::vector<float> block(8192);
        auto render=[&]{
            engine.process(block.data(),4096);
            return std::ranges::any_of(block,[](float value){return std::abs(value)>.001f;});
        };
        check(!render(),"Initial plug-in curve was not silent");
        auto next=d;
        for(auto &point:next.automation.front().points)point.value=1.;
        next.channels.front().gain=.7;
        next.mixer[1].pan=-1.;
        engine.reset();
        check(engine.refreshStoppedPlayback(d,next) && source==engine.instrument(0),"Curve edit replaced plug-in");
        check(render(),"Old zero automation persisted after replay");
        for(std::size_t i=1;i<block.size();i+=2)near(block[i],0.,1e-6,"Mixer pan not applied on replay");
        auto muted=next;
        muted.masterGain=0.;
        engine.reset();
        check(engine.refreshStoppedPlayback(next,muted) && source==engine.instrument(0),"Fader edit replaced plug-in");
        check(!render(),"Master gain edit not applied on replay");
        auto changed=muted;
        changed.automation.front().parameter="plugin:1";
        check(!AudioEngine::sameStoppedPlaybackGraph(muted,changed),"Different parameter reused stale binding");
        changed=muted;
        changed.channels.front().asset="other.clap";
        check(!AudioEngine::sameStoppedPlaybackGraph(muted,changed),"Changed instrument reused old graph");
    });
    test("CLAP plugin automation controls actual audio and rejects unavailable parameters", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(1),0}}}};
        AudioEngine silent;silent.prepare(d,path,48000);std::vector<float> zero(8192);silent.process(zero.data(),4096);
        check(std::all_of(zero.begin(),zero.end(),[](float value){return value==0;}),"Zero plugin parameter produced sound");
        check(silent.setParameterAutomationRead(0,0,false),"Could not suspend plugin curve reading");
        silent.instrument(0)->setParameter(0,1);
        silent.process(zero.data(),4096);
        check(std::any_of(zero.begin(),zero.end(),[](float value){return std::abs(value)>.001f;}),"Curve overwrote manual write");
        check(silent.setParameterAutomationRead(0,0,true),"Could not resume plugin curve reading");
        silent.process(zero.data(),4096);silent.process(zero.data(),4096);
        check(std::all_of(zero.begin(),zero.end(),[](float value){return value==0;}),"Curve did not resume after writing");
        check(!silent.setParameterAutomationRead(99,0,false) && !silent.setParameterAutomationRead(0,999,false),"Unknown read target accepted");
        d.automation[0].points[0].value=1;d.automation[0].points[1].value=1;
        AudioEngine loud;loud.prepare(d,path,48000);std::vector<float> audio(8192);loud.process(audio.data(),4096);
        check(std::any_of(audio.begin(),audio.end(),[](float value){return std::abs(value)>.001f;}),"Full plugin parameter produced no sound");
        near(loud.instrument(0)->parameters()[0].value,1,1e-12,"Audio process did not apply normalized automation");
        check(!loud.takePluginProcessingError(),"Automation processing failed");
        check(!loud.instrument(0)->setAutomationParameter(999,.5) && !loud.instrument(0)->setAutomationParameter(0,NAN),"Invalid automation parameter accepted");
        d.automation[0].points[0].value=0;
        AudioEngine blockA,blockB;blockA.prepare(d,path,48000);blockB.prepare(d,path,48000);
        std::vector<float> a(8192),b(8192);blockA.process(a.data(),4096);
        for(unsigned cursor=0;cursor<4096;){const auto count=std::min(37u,4096-cursor);blockB.process(b.data()+cursor*2,count);cursor+=count;}
        for(std::size_t i=0;i<a.size();++i)near(a[i],b[i],1e-6,"Plugin curve depends on device block length");
        d.automation[0].parameter="plugin:999";bool refused=false;try{AudioEngine invalid;invalid.prepare(d,path,48000);}catch(...){refused=true;}check(refused,"Unavailable plugin parameter silently ignored");
        d.automation[0].enabled=false;AudioEngine disabled;disabled.prepare(d,path,48000);
    });
    test("CLAP native Latch retains a completed edit before the GUI drains feedback", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        for(bool effect:{true,false}){
            auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
            auto target=d.channels[0].id;
            if(effect){
                target=newId();
                d.mixer[0].effects.push_back({target,pathToUtf8(path),{},0,true});
            }
            d.automation={{newId(),target,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(8),0}}}};
            AudioEngine engine;engine.prepare(d,path,48000);
            auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
            check(control,"Latch fixture missing");
            struct Reset{unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
            auto arm=[&](bool enabled){
                check(effect?engine.setEffectNativeTouchReadGuard(0,0,enabled,true):engine.setNativeTouchReadGuard(0,enabled,true),
                      "Unable to arm Latch");
            };
            auto *receiver=effect?engine.effect(0,0):engine.instrument(0);
            std::array<float,512> audio{};
            auto audible=[&]{
                engine.process(audio.data(),256);
                check(!engine.takePluginProcessingError(),"Native Latch processing failed");
                return std::any_of(audio.begin()+128,audio.end(),[](float value){return std::abs(value)>.001f;});
            };
            arm(true);
            control(0);
            check(!audible(),"Latch hid a curve before an edit");
            control(32768|65536);
            engine.process(audio.data(),32);
            control(0);
            check(!receiver->parameterGestureActive(0),"Latch left the physical gesture open");
            check(audible() && audible(),effect?"Old effect curve replaced the released Latch value":
                                                "Old instrument curve replaced the released Latch value");
            PluginEditEvent event;
            int edits=0;
            while(receiver->popPluginEdit(event))if(event.kind==PluginEditKind::Value)++edits;
            check(edits==1 && audible(),"Draining the queue changed Latch playback");
            // No intervening audio callback between the end of one take and the next.
            arm(false);arm(true);
            audible();
            check(!audible(),"Latch carried over into a new take");
            control(8192|16384);engine.process(audio.data(),32);control(0);
            audible();
            check(!audible(),"DONT_RECORD feedback latched the curve");
            arm(false);
        }
        // An editor can send a different value while the preceding block's
        // native edit is still being restored. The plugin consumes incoming
        // events *after* it has reported its new value to the host.
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Continuous Latch fixture missing");
        struct Reset{unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        std::array<float,256> audio{};
        auto step=[&](unsigned flags){
            control(flags);plugin->render(audio.data(),128);
            check(!plugin->takeProcessingError(),"Consecutive Latch edits failed");
        };
        plugin->setParameterTouchGuard(latchGuardBit|3u);
        check(plugin->setAutomationParameter(0,0),"Latch curve missing");
        step(1024);step(32768|65536);step(0);
        near(plugin->parameters()[0].value,.8,1e-12,"Previous restore replaced the next native Latch edit");
        // An explicit user edit must remain authoritative.
        plugin->setParameterTouchGuard(latchGuardBit|4u);
        check(plugin->setAutomationParameter(0,0),"Second Latch curve missing");
        step(1024);
        check(plugin->setManualAutomationParameter(0,.375),"Manual Latch update rejected");
        step(0);step(0);
        near(plugin->parameters()[0].value,.375,1e-12,"Latch restore replaced a manual edit");
    });
    test("CLAP native Touch suspends curve reads without a GUI tick", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(8),0}}}};
        AudioEngine engine;engine.prepare(d,path,48000);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control,"Touch fixture missing");
        struct Reset{unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        check(engine.setNativeTouchReadGuard(0,true) && !engine.setNativeTouchReadGuard(99,true),"Native Touch guard target invalid");
        std::array<float,512> audio{};control(32768);engine.process(audio.data(),256);
        check(std::any_of(audio.begin()+128,audio.end(),[](float value){return std::abs(value)>.001f;}),"Automation overwrote active native gesture before GUI consumption");
        check(engine.instrument(0)->parameterGestureActive(0),"Long native gesture not active");
        PluginEditEvent event;bool saw=false;while(engine.instrument(0)->popPluginEdit(event)){if(event.kind==PluginEditKind::Value){saw=true;check(event.projectFrame>=16,"Engine omitted project event clock");}}
        check(saw && !engine.takePluginProcessingError(),"Native gesture event processing failed");
        control(65536|32768);engine.process(audio.data(),32);control(0);engine.process(audio.data(),256);engine.process(audio.data(),256);
        check(!engine.instrument(0)->parameterGestureActive(0) && std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Curve did not resume after native gesture release");
    });
    test("CLAP effect native Touch suspends reads without a GUI tick", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        const auto effectId=newId();d.mixer[0].effects.push_back({effectId,pathToUtf8(path),{},0,true});
        d.automation={{newId(),effectId,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(8),0}}}};
        AudioEngine engine;engine.prepare(d,path,48000);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control,"Touch fixture missing");
        struct Reset{unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        check(engine.effectInputLatencyFrames(0,0)==engine.instrument(0)->latencyFrames(),"Effect recording offset differs from upstream source");
        check(engine.setEffectNativeTouchReadGuard(0,0,true) && !engine.setEffectNativeTouchReadGuard(99,0,true) && !engine.setEffectNativeTouchReadGuard(0,8,true),"Native Touch guard target invalid");
        std::array<float,512> audio{};control(32768);engine.process(audio.data(),256);
        check(std::any_of(audio.begin()+128,audio.end(),[](float value){return std::abs(value)>.001f;}),"Automation overwrote active native gesture before GUI consumption");
        check(engine.effect(0,0)->parameterGestureActive(0),"Long native gesture not active");
        PluginEditEvent event;bool saw=false;while(engine.effect(0,0)->popPluginEdit(event)){if(event.kind==PluginEditKind::Value){saw=true;check(event.projectFrame>=16,"Engine omitted project event clock");}}
        check(saw && !engine.takePluginProcessingError(),"Native gesture event processing failed");
        control(65536|32768);engine.process(audio.data(),32);control(0);engine.process(audio.data(),256);engine.process(audio.data(),256);
        check(!engine.effect(0,0)->parameterGestureActive(0) && std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Curve did not resume after native gesture release");
    });
    test("Effect curves bind stable instances preserve format and follow reordered slots", [&] {
        const auto plugin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();const auto id=newId();d.mixer[0].effects={{id,pathToUtf8(plugin),{},0,true},{newId(),pathToUtf8(plugin),{},0,true}};
        d.automation={{newId(),id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(1),1}}}};
        validate(d);auto plan=compilePlayback(d,48000);check(plan.pluginAutomation.size()==1 && plan.pluginAutomation[0].isEffect() && plan.pluginAutomation[0].bus==0 && plan.pluginAutomation[0].slot==0,"Effect curve compiled as source channel");
        const auto file=out/"effect-curve.cwv";saveProject(d,file);check(loadProject(file)==d,"Effect curve format roundtrip failed");
        std::swap(d.mixer[0].effects[0],d.mixer[0].effects[1]);plan=compilePlayback(d,48000);check(plan.pluginAutomation[0].slot==1,"Reorder changed automation instance");
        d.mixer[2].effects.push_back(d.mixer[0].effects[1]);d.mixer[0].effects.pop_back();plan=compilePlayback(d,48000);check(plan.pluginAutomation[0].bus==2 && plan.pluginAutomation[0].slot==0,"Bus move lost effect target");
        auto invalid=d;invalid.mixer[2].effects[0].id=invalid.channels[0].id;rejects([&]{validate(invalid);});
        invalid=d;invalid.mixer[2].effects[0].id.clear();rejects([&]{validate(invalid);});
        invalid=d;invalid.automation[0].channelId="missing-effect";rejects([&]{validate(invalid);});
        invalid=d;invalid.automation[0].parameter="pan";rejects([&]{validate(invalid);});
        invalid=d;invalid.automation[0].points[0].value=1.1;rejects([&]{validate(invalid);});
        auto archive=[&](nlohmann::json json,const std::string &name){auto path=out/name;const auto text=json.dump();mz_zip_archive zip{};
            check(mz_zip_writer_init_file(&zip,path.string().c_str(),0),"Effect legacy archive init");check(mz_zip_writer_add_mem(&zip,"document.json",text.data(),text.size(),0),"Effect legacy JSON write");check(mz_zip_writer_finalize_archive(&zip),"Effect legacy archive finalize");mz_zip_writer_end(&zip);return path;};
        auto legacy=nlohmann::json::parse(documentJson(d));legacy["formatVersion"]=14;rejects([&]{loadProject(archive(legacy,"effect-invalid-v14.cwv"));});
        legacy["automation"]=nlohmann::json::array();legacy["mixer"][2]["effects"][0]["id"]="";
        const auto migrated=loadProject(archive(legacy,"effect-empty-id-v14.cwv"));check(!migrated.mixer[2].effects[0].id.empty(),"Legacy empty effect ID not migrated");
    });
    test("CLAP effect automation controls actual mixer audio and independent reading", [&] {
        const auto plugin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(plugin);const auto id=newId();
        d.mixer[0].effects={{id,pathToUtf8(plugin),{},0,true}};
        d.automation={{newId(),id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(8),0}}}};
        AudioEngine engine;engine.prepare(d,plugin,48000);std::vector<float> audio(8192);engine.process(audio.data(),4096);
        check(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Effect curve zero did not mute audio");
        engine.setParameterAutomationRead(0,0,false);engine.process(audio.data(),4096);check(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Source read switch changed effect automation");
        check(engine.setEffectParameterAutomationRead(0,0,0,false),"Effect read suspension failed");engine.effect(0,0)->setParameter(0,1);engine.process(audio.data(),4096);
        check(std::any_of(audio.begin(),audio.end(),[](float value){return std::abs(value)>.001f;}),"Manual effect parameter not heard");
        engine.setEffectParameterAutomationRead(0,0,0,true);engine.process(audio.data(),4096);engine.process(audio.data(),4096);
        check(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}) && !engine.takePluginProcessingError(),"Effect curve resume failed");
        check(!engine.setEffectParameterAutomationRead(99,0,0,false) && !engine.setEffectParameterAutomationRead(0,99,0,false) && !engine.setEffectParameterAutomationRead(0,0,999,false),"Invalid effect read target accepted");
        auto invalid=d;invalid.automation[0].parameter="plugin:999";rejects([&]{AudioEngine bad;bad.prepare(invalid,plugin,48000);});
        d.mixer[0].effects[0].enabled=false;AudioEngine bypass;bypass.prepare(d,plugin,48000);bypass.process(audio.data(),4096);
        check(std::any_of(audio.begin(),audio.end(),[](float value){return std::abs(value)>.001f;}),"Bypassed effect curve affected audio");
        d.mixer[0].effects[0].enabled=true;d.automation[0].points[1].value=1;
        AudioEngine a,b;a.prepare(d,plugin,48000);b.prepare(d,plugin,48000);std::vector<float> audioB(8192);a.process(audio.data(),4096);
        for(unsigned cursor=0;cursor<4096;){const auto frames=std::min(37u,4096-cursor);b.process(audioB.data()+cursor*2,frames);cursor+=frames;}
        for(std::size_t i=0;i<audio.size();++i)near(audio[i],audioB[i],1e-6,"Effect curve depends on device block size");
    });
    test("Stopped seek and reset clear direct CLAP insert tails and preserve pending edits", [&] {
        Document loop;
        loop.bpm=120;loop.loopRange=true;loop.loopEnd=Beat(1,4);
        auto &source=loop.channels[0];
        source.kind="sampler";source.asset=pathToUtf8(std::filesystem::absolute(wav));source.mixer=1;
        source.sampler.attack=source.sampler.decay=source.sampler.release=0;
        loop.patterns[0].notes={{newId(),Beat(1,64),Beat(1),Pitch{},.5,source.id}};
        for(unsigned bus:{1u,0u})loop.mixer[bus].effects.push_back({newId(),pathToUtf8(inputPlugin)});
        loop.automation={{newId(),loop.mixer[0].effects[0].id,"plugin:0",true,true,{{newId(),Beat{},.25}}}};
        auto removed=loop;removed.automation.clear();
        AudioEngine engine;
        engine.prepare(loop,out,48000);engine.setLoop(true);engine.setMidiLoopRecording(true);
        auto *strip=engine.effect(1,0),*master=engine.effect(0,0);
        check(strip && master && engine.effectInputLatencyFrames(0,0)==64 && engine.latencyFrames()==128,
              "Expected two direct 64-frame CLAP delay lines");
        engine.rememberEffectManualParameter(0,0,0,.625);
        constexpr unsigned boundary=6000,frames=1024;
        std::vector<float> first(2*boundary),replay(2*frames);
        engine.process(first.data(),boundary);
        check(std::any_of(first.end()-128,first.end(),[](float x){return std::abs(x)>.001f;}),
              "Direct inserts were silent before the loop");
        // Adopt the removal but stop before the delayed master can restore its manual gain.
        check(engine.queuePlaybackUpdate(loop,removed,true),"Cannot queue master lane removal");
        engine.process(replay.data(),1);
        engine.stopProcessing();
        check(!engine.hasUnappliedPlaybackUpdate() && engine.playbackUpdatePending() &&
              !engine.takePlanRejection() && !engine.takePluginProcessingError(),"Missing pending master gain restore");
        check(strip->setLiveParameter(0,.75),"Cannot queue stopped strip gain edit");
        // The note starts at frame 375, leaving a silent lead even after the nonzero seek.
        for(unsigned start:{97u,0u}){
            if(start)engine.seek(start);else engine.reset();
            engine.process(replay.data(),frames);
            engine.stopProcessing();
            check(engine.effect(1,0)==strip && engine.effect(0,0)==master && engine.latencyFrames()==128 &&
                  !engine.playbackUpdatePending() && !engine.takePluginProcessingError(),"Stopped restart changed the graph or failed");
            check(std::all_of(replay.begin(),replay.begin()+256,[](float x){return x==0;}),
                  start?"Stopped seek leaked an old CLAP insert tail":"Reset leaked an old CLAP insert tail");
            // The original strip/master gains were .5 and .25. Both edits must reach DSP.
            for(unsigned i=256;i<replay.size();++i)
                near(replay[i],first[2*start+i]*(.75*.625)/(.5*.25),2e-6,"Restart lost the strip edit or manual master gain");
        }
    });
    test("Effect automation follows upstream latency and survives live note updates", [&] {
        const auto plugin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto original=demoDocument();original.channels[0].kind="clap";original.channels[0].asset=pathToUtf8(plugin);
        const auto target=newId();original.automation={{newId(),target,"plugin:0",true,true,{{newId(),Beat{},0},{newId(),Beat(1,3000),.8},{newId(),Beat(1,2400),0}}}};
        for(const auto bus:{0u,2u})for(const auto preceding:{0u,1u}){
            auto d=original;d.channels[0].mixer=bus?int(bus):1;
            if(preceding)d.mixer[bus].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});
            d.mixer[bus].effects.push_back({target,pathToUtf8(plugin),{},0,true});
            AudioEngine a,b;a.prepare(d,plugin,48000);b.prepare(d,plugin,48000);std::array<float,1024> audioA{},audioB{};
            auto edited=d;edited.patterns[0].notes.back().velocity*=.9;
            check(a.queuePlaybackUpdate(d,edited),"Future note update rejected effect curve graph");
            a.process(audioA.data(),512);
            for(unsigned cursor=0;cursor<512;){auto frames=std::min(37u,512-cursor);b.process(audioB.data()+cursor*2,frames);cursor+=frames;}
            const auto latency=a.latencyFrames();bool heard=false;
            for(unsigned frame=0;frame<512;++frame){
                near(audioA[frame*2],audioB[frame*2],1e-6,"Live update lost effect curve latency alignment");
                if(std::abs(audioA[frame*2])>.001f){heard=true;check(frame>=latency+7 && frame<=latency+12,"Short effect curve changed the wrong musical samples");}
            }
            check(heard,"Short effect automation missed audio delayed by upstream plugins");
            check(!a.takePluginProcessingError() && !b.takePluginProcessingError(),"Aligned effect curve processing failed");
        }
        // Compare the effect with a unity-gain instance that retains exactly
        // the same DSP delay. The oracle applies gain to the originating frame.
        auto looping=original;
        looping.channels[0].kind="sampler";looping.channels[0].asset=pathToUtf8(wav);looping.channels[0].mixer=2;
        auto &settings=looping.channels[0].sampler;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        looping.bpm=120;looping.tempo.clear();looping.loopRange=true;looping.loopStart=Beat(1,4);looping.loopEnd=Beat(1);
        looping.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,looping.channels[0].id}};
        looping.clips[0].length=Beat(4);
        looping.mixer[2].limiterEnabled=true;looping.mixer[2].limiterLookaheadMs=10.0625;
        looping.mixer[0].effects={{target,pathToUtf8(plugin),{},0,true}};
        looping.automation[0].points={{newId(),Beat{},0},{newId(),Beat(1,4),.75},{newId(),Beat(23813,24000),.25}};
        auto unity=looping;
        for(auto &point:unity.automation[0].points)point.value=1;
        AudioEngine effectLoop,referenceLoop;
        effectLoop.prepare(looping,out,48000);referenceLoop.prepare(unity,out,48000);
        effectLoop.setLoop(true);referenceLoop.setLoop(true);
        const auto delay=effectLoop.latencyFrames();
        check(effectLoop.effectInputLatencyFrames(0,0)==483 && delay==547 && referenceLoop.latencyFrames()==delay,"Effect fixture lost its 483+64 frames of latency");
        constexpr unsigned length=64000;
        std::vector<float> wet(length*2),reference(length*2);
        effectLoop.process(wet.data(),length);
        for(unsigned at=0;at<length;){const auto count=std::min(37u,length-at);referenceLoop.process(reference.data()+at*2,count);at+=count;}
        double seamPeak=0;
        for(unsigned frame=0;frame<length;++frame){
            auto input=frame>delay?frame-delay:0;
            if(input>=24000)input=6000+(input-24000)%18000;
            const auto gain=input>=23813?.25:input>=6000?.75:0.;
            for(unsigned channel=0;channel<2;++channel){
                const auto sample=frame*2+channel;
                if(std::abs(wet[sample]-reference[sample]*gain)>2e-6)
                    std::cerr<<"Effect loop frame="<<frame<<" input="<<input<<" actual="<<wet[sample]<<" reference="<<reference[sample]<<" gain="<<gain<<'\n';
                near(wet[sample],reference[sample]*gain,2e-6,"Delayed effect automation differs at loop input clock");
            }
            if(frame>=24000 && frame<24000+delay)seamPeak=std::max(seamPeak,double(std::abs(reference[frame*2])));
        }
        check(seamPeak>1e-4 && !effectLoop.takePluginProcessingError() && !referenceLoop.takePluginProcessingError(),"Delayed effect seam was silent or failed");

        auto edited=looping;
        for(auto &point:edited.automation[0].points)point.value=.5;
        auto removed=looping;removed.automation.clear();
        effectLoop.prepare(looping,out,48000);referenceLoop.prepare(unity,out,48000);
        effectLoop.setLoop(true);referenceLoop.setLoop(true);
        effectLoop.setMidiLoopRecording(true);referenceLoop.setMidiLoopRecording(true);
        auto *instance=effectLoop.effect(0,0);
        const auto generation=effectLoop.playbackGeneration();
        constexpr unsigned boundary=24000,inputLatency=483;
        effectLoop.process(wet.data(),boundary);
        check(effectLoop.queuePlaybackUpdate(looping,edited,true),"Existing effect curve replacement was rejected");
        effectLoop.process(wet.data()+boundary*2,1);effectLoop.mainThreadTick();
        check(effectLoop.playbackUpdatePending(),"Effect plan retired before delayed input drained");
        effectLoop.process(wet.data()+(boundary+1)*2,inputLatency-1);effectLoop.mainThreadTick();
        check(!effectLoop.playbackUpdatePending(),"Effect plan did not retire after the input prefix");
        effectLoop.process(wet.data()+(boundary+inputLatency)*2,length-boundary-inputLatency);
        for(unsigned at=0;at<length;){const auto count=std::min(37u,length-at);referenceLoop.process(reference.data()+at*2,count);at+=count;}
        for(unsigned frame=0;frame<length;++frame){
            const auto input=frame>delay?frame-delay:0;
            const auto gain=input>=boundary?.5:input>=23813?.25:input>=6000?.75:0.;
            for(unsigned channel=0;channel<2;++channel)
                near(wet[frame*2+channel],reference[frame*2+channel]*gain,2e-6,"Effect replacement changed the delayed old prefix or new pass");
        }
        check(effectLoop.effect(0,0)==instance && effectLoop.playbackGeneration()==generation && !effectLoop.takePlanRejection() &&
              !effectLoop.takePluginProcessingError() && !referenceLoop.takePluginProcessingError(),"Effect curve replacement did not preserve the running instance");

        auto disabled=edited;disabled.automation[0].enabled=false;
        auto cleared=edited;cleared.automation[0].points.clear();
        for(const auto *variant:{&removed,&disabled,&cleared}){
            const auto &withdrawn=*variant;
            effectLoop.prepare(removed,out,48000);referenceLoop.prepare(unity,out,48000);
            effectLoop.setLoop(true);referenceLoop.setLoop(true);
            effectLoop.setMidiLoopRecording(true);referenceLoop.setMidiLoopRecording(true);
            auto *newTarget=effectLoop.effect(0,0);
            check(effectLoop.setEffectParameterAutomationRead(0,0,0,false),"Read could not be suspended before the first effect lane");
            check(newTarget->setLiveParameter(0,.8),"Initial effect manual gain could not be set");
            effectLoop.rememberEffectManualParameter(0,0,0,.8);
            effectLoop.process(wet.data(),boundary);
            auto unknown=edited;unknown.automation[0].parameter="plugin:999";
            check(!effectLoop.queuePlaybackUpdate(removed,unknown,true),"Unknown effect parameter received a loop binding");
            check(effectLoop.queuePlaybackUpdate(removed,edited,true),"First effect lane could not be added");
            constexpr unsigned resumeFrame=boundary+inputLatency+256;
            effectLoop.process(wet.data()+boundary*2,resumeFrame-boundary);effectLoop.mainThreadTick();
            check(!effectLoop.playbackUpdatePending() && effectLoop.effect(0,0)==newTarget,"First effect lane did not retire or replaced its effect");
            check(effectLoop.setEffectParameterAutomationRead(0,0,0,true),"First effect lane could not resume reading");
            const auto removal=boundary+unsigned((edited.loopEnd.value()-edited.loopStart.value())*24000);
            effectLoop.process(wet.data()+resumeFrame*2,removal-resumeFrame);
            check(effectLoop.queuePlaybackUpdate(edited,withdrawn,true),"Effect lane removal was rejected");
            effectLoop.process(wet.data()+removal*2,inputLatency);effectLoop.mainThreadTick();
            check(effectLoop.playbackUpdatePending(),"Effect lane removal retired before sending the manual value");
            effectLoop.process(wet.data()+(removal+inputLatency)*2,1);effectLoop.mainThreadTick();
            check(!effectLoop.playbackUpdatePending() && effectLoop.effect(0,0)==newTarget,"Effect lane removal did not retire or replaced its effect");
            effectLoop.process(wet.data()+(removal+inputLatency+1)*2,length-removal-inputLatency-1);
            for(unsigned at=0;at<length;){const auto count=std::min(37u,length-at);referenceLoop.process(reference.data()+at*2,count);at+=count;}
            for(unsigned frame=0;frame<length;++frame){
                const double gain=frame<resumeFrame+64 || frame>=removal+delay?.8:.5;
                for(unsigned channel=0;channel<2;++channel)
                    near(wet[frame*2+channel],reference[frame*2+channel]*gain,2e-6,"Effect lane add/remove lost the manual value or changed the delayed handoff");
            }
            check(!effectLoop.takePlanRejection() && !effectLoop.takePluginProcessingError(),"Effect lane transition processing failed");
        }
    });
#ifdef _WIN32
    test("Loop automation hands off serial effects and preserves the sidechain", [&] {
        const auto bin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path();
        const auto mainPlugin=bin/"CentweaveTestSynth.clap";
        const auto sidePlugin=bin.parent_path().parent_path()/"test-plugins"/bin.filename()/"Centweave-multiinput.clap";
        auto start=demoDocument();
        start.bpm=120;start.tempo.clear();start.masterGain=1;
        start.loopRange=true;start.loopStart=Beat(1,4);start.loopEnd=Beat(1);
        auto &source=start.channels[0];
        source.kind="sampler";source.asset=pathToUtf8(wav);source.mixer=2;
        source.sampler.loop=true;source.sampler.attack=source.sampler.decay=source.sampler.release=0;
        start.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},.6,source.id}};start.clips[0].length=Beat(4);
        start.mixer[2].limiterEnabled=true;start.mixer[2].limiterLookaheadMs=10.0625;
        const auto firstId=newId(),secondId=newId();
        start.mixer[0].effects={{firstId,pathToUtf8(mainPlugin),{},0,true},{secondId,pathToUtf8(sidePlugin),{},0,true}};
        start.mixer[0].effects[1].inputRoutes={{101,2,true}};
        auto lane=[](const std::string &id,double value){
            return AutomationLane{newId(),id,"plugin:0",true,true,{{newId(),Beat{},value}}};
        };
        start.automation={lane(firstId,.7),lane(secondId,.4)};
        start.automation[0].points.push_back({newId(),Beat(23813,24000),.2});
        start.automation[1].points.push_back({newId(),Beat(23931,24000),.1});
        auto next=start;next.automation[0].points.resize(1);next.automation[0].points[0].value=.5;next.automation.pop_back();
        auto last=next;last.automation.clear();last.automation.push_back(lane(secondId,.35));
        auto unity=start,auxOnly=start;
        unity.automation={lane(firstId,1),lane(secondId,1)};
        auxOnly.automation={lane(firstId,0),lane(secondId,1)};
        constexpr unsigned boundary=24000,following=42000,length=64000;
        for(bool isolated:{false,true}){
            const auto worker=isolated?bin/"Centweave.exe":std::filesystem::path{};
            const auto bridge=PluginRenderPipeline::latencyForDevice(512,512,48000,48000);
            std::uint32_t outputDelay=0;
            auto render=[&](const Document &d,bool update){
                auto engine=std::make_unique<AudioEngine>();
                engine->setLoop(true);engine->prepare(d,out,48000,false,worker,bridge);
                engine->setMidiLoopRecording(true);
                auto *first=engine->effect(0,0),*second=engine->effect(0,1);
                const auto firstInput=engine->effectInputLatencyFrames(0,0),secondInput=engine->effectInputLatencyFrames(0,1);
                const auto delay=engine->latencyFrames();
                check(first && second && firstInput==483 && secondInput==firstInput+first->latencyFrames() &&
                    delay==secondInput+second->latencyFrames(),"Serial effect fixture latency differs");
                if(update)outputDelay=delay;else check(delay==outputDelay,"Reference graph latency differs");
                std::vector<float> pcm(length*2);
                unsigned cursor=0;
                auto advance=[&](unsigned end){while(cursor<end){
                    const auto count=std::min(update?256u:193u,end-cursor);
                    engine->process(pcm.data()+cursor*2,count);engine->mainThreadTick();
                    check(!engine->takePluginProcessingError(),engine->processingErrorReason());
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    cursor+=count;
                }};
                if(update){
                    engine->rememberEffectManualParameter(0,0,0,.6);engine->rememberEffectManualParameter(0,1,0,.8);
                    advance(boundary);check(engine->queuePlaybackUpdate(start,next,true),"Serial replace and withdrawal rejected");
                    advance(boundary+firstInput);check(engine->playbackUpdatePending(),"First slot retired the second slot prematurely");
                    advance(boundary+secondInput);check(engine->playbackUpdatePending(),"Second slot retired before manual restore");
                    advance(boundary+secondInput+1);check(!engine->playbackUpdatePending(),"Serial update failed to retire");
                    advance(following);check(engine->queuePlaybackUpdate(next,last,true),"Serial withdrawal and addition rejected");
                }
                advance(length);engine->stopProcessing();
                check(engine->effect(0,0)==first && engine->effect(0,1)==second && !engine->playbackUpdatePending() &&
                    !engine->takePlanRejection(),"Serial effect update replaced a plugin or failed publication");
                return pcm;
            };
            const auto actual=render(start,true),full=render(unity,false),aux=render(auxOnly,false);
            double auxPeak=0,mainPeak=0,maxError=0;
            for(unsigned frame=outputDelay;frame<length;++frame){
                const auto input=frame-outputDelay;
                const double a=input>=following?.6:input>=boundary?.5:input>=23813?.2:.7;
                const double b=input>=following?.35:input>=boundary?.8:input>=23931?.1:.4;
                for(unsigned channel=0;channel<2;++channel){
                    const auto sample=2*frame+channel;
                    const auto main=full[sample]-aux[sample];
                    if((frame>=boundary+outputDelay-8 && frame<boundary+outputDelay+8) ||
                        (frame>=following+outputDelay-8 && frame<following+outputDelay+8)){
                        auxPeak=std::max(auxPeak,double(std::abs(aux[sample])));
                        mainPeak=std::max(mainPeak,double(std::abs(main)));
                    }
                    const auto expected=main*a*b+aux[sample];
                    maxError=std::max(maxError,std::abs(actual[sample]-expected));
                    near(actual[sample],expected,2e-6,"Serial curve handoff changed the main or sidechain PCM");
                }
            }
            check(auxPeak>1e-3 && mainPeak>1e-3,"Serial handoff reference was silent near a boundary");
            std::cout<<"SERIAL_EFFECT_EDGE isolated="<<isolated<<" delay="<<outputDelay
                <<" samples="<<2*(length-outputDelay)<<" maxError="<<maxError<<'\n';
        }
    });
#endif
    test("Instant grouped Touch survives save undo and sub-grid audio rendering", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.automation={{newId(),d.channels[0].id,"plugin:0",true,false,{{newId(),Beat{},0},{newId(),Beat(8),0}}}};
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,0}},48000);
        const double beat=8./24000;
        for(const auto kind:{PluginEditKind::GroupBegin,PluginEditKind::Begin,PluginEditKind::Value,PluginEditKind::End,PluginEditKind::GroupEnd}){
            PluginEditEvent event;event.kind=kind;event.parameter=0;event.value=.9;event.group=7;
            check(take.capture(event,beat),"Instant grouped Touch rejected");
        }
        const auto recorded=take.finish(d,1);check(recorded!=d && recorded.automation.front().id==d.automation.front().id,"Instant touch discarded or lane ID changed");
        near(automationValueAtBeat(recorded.automation.front(),Beat::fromDouble(beat).value(),0),.9,1e-12,"Instant value missing");
        History history;auto live=recorded;history.commit(d,live);history.undo(live);check(live==d,"Instant take undo failed");history.redo(live);check(live==recorded,"Instant take redo failed");
        const auto saved=out/"instant-touch.cwv";saveProject(recorded,saved);check(loadProject(saved)==recorded,"Instant take roundtrip failed");
        AudioEngine a,b;a.prepare(recorded,path,48000);b.prepare(recorded,path,48000);
        std::array<float,256> audioA{},audioB{};a.process(audioA.data(),128);
        for(unsigned cursor=0;cursor<128;){auto count=std::min(7u,128-cursor);b.process(audioB.data()+cursor*2,count);cursor+=count;}
        check(std::any_of(audioA.begin(),audioA.end(),[](float value){return std::abs(value)>.001f;}),"Sub-grid Touch was never heard");
        for(std::size_t i=0;i<audioA.size();++i)near(audioA[i],audioB[i],1e-6,"Point-boundary rendering depends on device buffer size");
        check(!a.takePluginProcessingError() && !b.takePluginProcessingError(),"Short plugin block failed");
        const auto plan=compilePlayback(recorded,48000);check(std::is_sorted(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end()) && std::adjacent_find(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end())==plan.pluginAutomationFrames.end(),"Plugin point boundaries not unique/sorted");
        PluginAutomationTake empty(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,0}});empty.capture({PluginEditKind::Begin,0},beat);empty.capture({PluginEditKind::End,0},beat);check(empty.finish(d,1)==d,"Instant untouched gesture modified project");
        for(const auto rate:{44100.,96000.,384000.})for(const auto bpm:{20.,120.}){
            auto timed=d;timed.bpm=bpm;const TempoMap tempo(timed);const double instant=tempo.beatAt(48/rate);
            PluginAutomationTake sampleTake(timed,timed.channels[0].id,AutomationWriteMode::Touch,0,{{0,0}},rate);
            sampleTake.capture({PluginEditKind::Begin,0},instant);sampleTake.capture({PluginEditKind::Value,0,.9},instant);sampleTake.capture({PluginEditKind::End,0},instant);
            const auto result=sampleTake.finish(timed,1);const auto &points=result.automation.front().points;
            const auto first=std::find_if(points.begin(),points.end(),[](const auto &point){return point.value==.9;});
            const auto last=std::find_if(points.rbegin(),points.rend(),[](const auto &point){return point.value==.9;});
            check(first!=points.end() && last!=points.rend(),"Rate-specific instantaneous value lost");
            const auto samples=(tempo.secondsAt(last->at.value())-tempo.secondsAt(first->at.value()))*rate;
            check(samples>=1-1e-8 && samples<=4,"Instant Touch span not bounded by sample rate");
        }
        bool refused=false;try{PluginAutomationTake invalid(d,d.channels[0].id,AutomationWriteMode::Touch,0,{{0,0}},NAN);}catch(...){refused=true;}check(refused,"Invalid recording rate accepted");
    });
    test("VST3 parameter changes preserve sample offsets and bounded points", [&] {
        ParamQueue queue;queue.reset(17);Steinberg::int32 index=-1,offset=-1;double value=-1;
        check(queue.getPointCount()==0 && queue.getPoint(0,offset,value)==Steinberg::kInvalidArgument,"Empty parameter queue exposed a point");
        check(queue.addPoint(64,.6,index)==Steinberg::kResultOk && queue.addPoint(0,.2,index)==Steinberg::kResultOk && queue.addPoint(32,.4,index)==Steinberg::kResultOk,"Parameter points rejected");
        check(queue.getPointCount()==3 && queue.getPoint(1,offset,value)==Steinberg::kResultOk && offset==32,"Parameter offsets not ordered");near(value,.4,0,"Parameter point value lost");
        queue.addPoint(32,.5,index);check(queue.getPointCount()==3 && index==1,"Same-offset update duplicated a point");
        near(queue.value,.6,0,"Latest feedback value did not follow latest sample position");
        check(queue.addPoint(-1,.5,index)==Steinberg::kInvalidArgument && queue.addPoint(256,.5,index)==Steinberg::kInvalidArgument && queue.addPoint(10,NAN,index)==Steinberg::kInvalidArgument && queue.getPoint(-1,offset,value)==Steinberg::kInvalidArgument,"Invalid parameter point accepted");
        queue.reset(19);for(int i=255;i>=0;--i)check(queue.addPoint(i,double(i)/255,index)==Steinberg::kResultOk,"Full-block point rejected");
        check(queue.getPointCount()==256,"Full-block automation points lost");
        for(int i=0;i<256;++i){check(queue.getPoint(i,offset,value)==Steinberg::kResultOk && offset==i,"Full-block offset changed");near(value,double(i)/255,0,"Full-block value changed");}
        auto changes=std::make_unique<Parameters>();auto *first=changes->addParameterData(2,index);check(first && first->getPointCount()==0,"New parameter queue retained stale points");first->addPoint(4,.3,index);
        check(changes->addParameterData(2,index)==first && changes->getParameterCount()==1,"Duplicate parameter queue allocated");
        changes->count=0;auto *reused=changes->addParameterData(99,index);check(reused==first && reused->getParameterId()==99 && reused->getPointCount()==0,"Reused queue retained prior block");
        for(unsigned id=0;id<127;++id)check(changes->addParameterData(100+id,index),"Bounded parameter queue rejected early");
        check(!changes->addParameterData(999,index),"Parameter container overflow accepted");
        changes->count=0;changes->maximumOffset=31;auto *shortBlock=changes->addParameterData(2,index);
        check(shortBlock->addPoint(31,.5,index)==Steinberg::kResultOk && shortBlock->addPoint(32,.6,index)==Steinberg::kInvalidArgument,"Short processing block accepted out-of-block offset");
        changes->count=0;changes->maximumOffset=0;auto *flush=changes->addParameterData(2,index);
        check(flush->addPoint(0,.4,index)==Steinberg::kResultOk && flush->addPoint(1,.5,index)==Steinberg::kInvalidArgument,"Zero-sample flush accepted future point");
        changes->reserve(512);check(changes->values.size()==512 && changes->count==1,"Parameter capacity preparation lost pending queues");
        auto *preserved=changes->getParameterData(0);check(preserved && preserved->getParameterId()==2 && preserved->getPoint(0,offset,value)==Steinberg::kResultOk && offset==0,"Parameter reserve lost sample offset");near(value,.4,0,"Parameter reserve changed pending value");
        for(unsigned id=100;id<611;++id)check(changes->addParameterData(id,index),"512-parameter batch rejected early");
        check(changes->count==512 && !changes->addParameterData(999,index),"512-parameter bound not enforced");
        bool oversized=false;try{changes->reserve(513);}catch(const std::exception &){oversized=true;}check(oversized && changes->values.size()==512 && changes->count==512,"Invalid reserve changed active parameter storage");
    });
    test("Parameter feedback coalesces safely and retries rejected controller updates", [&] {
        ParameterFeedback feedback;const std::array<std::uint32_t,3> ids{3,1,3};feedback.prepare(ids);
        check(!feedback.publish(9,.4) && !feedback.publish(1,NAN) && !feedback.publish(1,1.1),"Invalid feedback accepted");
        for(int i=0;i<10000;++i)check(feedback.publish(1,double(i)/10000),"Feedback queue filled");
        check(feedback.publish(3,.2),"Second feedback target unavailable");int count=0;
        check(feedback.drain([&](std::uint32_t id,double value){++count;near(value,id==1?.9999:.2,1e-12,"Feedback did not keep latest value");return true;}) && count==2,"Coalescing/duplicate target invalid");
        feedback.publish(1,.4);check(!feedback.drain([](auto,double){return false;}),"Controller refusal swallowed");
        feedback.publish(1,.8);count=0;check(feedback.drain([&](auto,double value){++count;near(value,.8,1e-12,"Retry restored stale value");return true;}) && count==1,"Rejected feedback not retried");
        feedback.publish(1,.6);feedback.clear();count=0;feedback.drain([&](auto,double){++count;return true;});check(count==0,"State restore retained stale feedback");
        std::atomic<bool> done{false};std::thread audio([&]{for(int i=0;i<10000;++i)feedback.publish(1,double(i)/10000);feedback.publish(1,1);done=true;});
        double latest=0;while(!done.load())feedback.drain([&](auto,double value){latest=value;return true;});audio.join();feedback.drain([&](auto,double value){latest=value;return true;});near(latest,1,0,"Concurrent feedback lost final value");
    });
    test("VST3 real automation feedback reaches controller and saved state", [&] {
        const auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP VST3 automation feedback: module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);
        plugin->publishUiEventClock(48000,480,48000,1000000000);
        check(plugin->uiEventFrameAt(1005000000)==48240,"Actual VST3 host did not publish UI event clock");
        const auto params=plugin->parameters();
        auto selected=std::find_if(params.begin(),params.end(),[&](const auto &p){return plugin->supportsParameterAutomation(p.id);});
        check(selected!=params.end(),"Real plugin has no automatable parameter");
        check(plugin->setAutomationParameter(selected->id,.8),"Real automation submission rejected");
        std::array<float,512> audio{};plugin->noteOn(1,440,.8);plugin->render(audio.data(),256);plugin->mainThreadTick();
        const auto changed=plugin->parameters();auto current=std::find_if(changed.begin(),changed.end(),[&](const auto &p){return p.id==selected->id;});
        check(current!=changed.end(),"Feedback parameter disappeared");near(current->value,.8,1e-6,"Controller did not follow audio automation");
        check(plugin->setAutomationParameter(selected->id,.2),"Second real automation rejected");plugin->render(audio.data(),256);
        const auto state=plugin->saveState();auto restored=makeVst3(path,48000,0);restored->loadState(state);
        const auto values=restored->parameters();auto actual=std::find_if(values.begin(),values.end(),[&](const auto &p){return p.id==selected->id;});
        near(actual->value,.2,1e-6,"Immediate save lost automation feedback");
        auto d=demoDocument();d.channels[0].kind="vst3";d.channels[0].asset=pathToUtf8(path);
        AudioEngine epoch;epoch.prepare(d,path.parent_path(),48000);
        epoch.instrument(0)->publishUiEventClock(48000,480,48000,1000000000);
        epoch.seek(12000);check(epoch.instrument(0)->uiEventFrameAt(1005000000)==-1,"Seek retained previous native editor clock");
        epoch.instrument(0)->publishUiEventClock(12000,480,48000,1000000000);
        epoch.reset();check(epoch.instrument(0)->uiEventFrameAt(1005000000)==-1,"Stop retained native editor clock");
        check(!plugin->takeProcessingError(),"Automation feedback caused processing error");
    });
    test("Plugin UI clock maps callback positions and rejects stale snapshots", [&] {
        PluginEventClock clock;check(clock.frameAt(1000000000)==-1,"Unpublished UI clock fabricated position");
        clock.publish(48000,480,48000,1000000000);
        check(clock.frameAt(1005000000)==48240 && clock.frameAt(1010000000)==48480,"UI timestamp sample mapping incorrect");
        check(clock.frameAt(1015000000)==48480 && clock.frameAt(1021000000)==-1 && clock.frameAt(999999999)==-1,"Stale or early timestamp accepted");
        clock.publish(12000,480,48000,1030000000);check(clock.frameAt(1035000000)==12240,"Seek retained old UI timeline");
        clock.publish(-1,480,48000,1040000000);check(clock.frameAt(1040000000)==-1,"Inactive clock accepted UI event");
        clock.publish(0,480,NAN,1050000000);check(clock.frameAt(1050000000)==-1,"Invalid rate accepted");
        std::atomic<bool> done{false};std::thread producer([&]{for(int i=0;i<20000;++i)clock.publish((i&1)?1000:2000,480,48000,1000000000);done=true;});
        while(!done.load()){const auto frame=clock.frameAt(1005000000);check(frame==-1 || frame==1240 || frame==2240,"Torn UI clock snapshot");}producer.join();
    });
    test("VST3 grouped events retain project position across clock updates", [&] {
        using namespace Steinberg;
        struct Context {std::int64_t frame=48000;bool active=false;} context;
        Vst3ComponentHandler handler;handler.context=&context;
        handler.parameterKnown=[](void *,Vst::ParamID id){return id==1;};
        handler.parameterEdit=[](void *,Vst::ParamID,double)->tresult{return kResultOk;};
        handler.eventProjectFrame=[](void *p,std::uint64_t){return static_cast<Context *>(p)->frame;};
        handler.gestureChanged=[](void *p,Vst::ParamID,bool active){static_cast<Context *>(p)->active=active;};
        check(handler.startGroupEdit()==kResultOk && handler.beginEdit(1)==kResultOk && context.active,"Group gesture start failed");
        context.frame=96000;handler.performEdit(1,.8);handler.endEdit(1);handler.finishGroupEdit();
        check(!context.active,"Gesture release did not publish read state");
        PluginEditEvent event;unsigned count=0;auto d=demoDocument();d.channels[0].kind="vst3";
        PluginAutomationTake take(d,d.channels[0].id,AutomationWriteMode::Write,0,{{1,.2}});
        while(handler.popEdit(event)){++count;check(event.projectFrame==48000,"Grouped edit project frame moved");check(take.capture(event,double(event.projectFrame)/24000),"Grouped event failed write capture");}
        check(count==5,"Group event count wrong");const auto result=take.finish(d,4);
        near(automationValueAtBeat(result.automation.back(),3,0),.8,1e-12,"Grouped VST3 value missing from recorded Write curve");
        handler.performEdit(1,.4);check(handler.popEdit(event) && event.projectFrame==96000 && !event.group,"Independent event retained grouped clock");
    });
    test("VST3 edit gestures retain grouped timestamp and report overflow", [&] {
        using namespace Steinberg;
        Vst3ComponentHandler handler;int changes=0;handler.context=&changes;
        handler.parameterKnown=[](void *,Vst::ParamID id){return id==1 || id==3;};
        handler.parameterEdit=[](void *owner,Vst::ParamID id,Vst::ParamValue value)->tresult {
            if((id!=1 && id!=3) || !std::isfinite(value) || value<0 || value>1)return kResultFalse;
            ++*static_cast<int *>(owner);return kResultOk;
        };
        check(handler.beginEdit(99)==kResultFalse && handler.endEdit(1)==kResultFalse,"Invalid gesture accepted");
        check(handler.startGroupEdit()==kResultOk && handler.startGroupEdit()==kResultFalse,"Nested edit group accepted");
        check(handler.beginEdit(1)==kResultOk && handler.beginEdit(3)==kResultOk && handler.beginEdit(1)==kResultFalse,"Gesture tracking invalid");
        check(handler.performEdit(1,.2)==kResultOk && handler.performEdit(3,.8)==kResultOk,"Grouped values rejected");
        check(handler.performEdit(99,.5)==kResultFalse,"Rejected parameter emitted edit");
        check(handler.endEdit(1)==kResultOk && handler.endEdit(3)==kResultOk && handler.finishGroupEdit()==kResultOk,"Grouped gestures did not finish");
        check(handler.finishGroupEdit()==kResultFalse,"Unmatched group end accepted");
        const std::array kinds{PluginEditKind::GroupBegin,PluginEditKind::Begin,PluginEditKind::Begin,PluginEditKind::Value,PluginEditKind::Value,PluginEditKind::End,PluginEditKind::End,PluginEditKind::GroupEnd};
        PluginEditEvent event;std::uint64_t stamp=0,group=0;
        for(auto kind:kinds){
            check(handler.popEdit(event) && event.kind==kind,"Gesture event order differs");
            if(!stamp){stamp=event.timestampNs;group=event.group;}
            check(event.timestampNs==stamp && event.group==group && group!=0,"Grouped gesture timestamps differ");
        }
        check(!handler.popEdit(event) && changes==2,"Rejected gesture emitted or changed parameter");
        tresult workerResult=kResultOk;std::thread worker([&]{workerResult=handler.beginEdit(1);});worker.join();
        check(workerResult==kResultFalse && !handler.popEdit(event),"Worker emitted UI gesture");
        check(handler.performEdit(1,.4)==kResultOk && handler.popEdit(event) && event.group==0,"Group scope leaked");
        for(int i=0;i<300;++i)check(handler.performEdit(1,.5)==kResultOk,"Observation overflow blocked valid parameter");
        check(handler.takeEditOverflow() && !handler.takeEditOverflow(),"Automation overflow not reported once");
        int count=0;while(handler.popEdit(event))++count;
        check(count==255,"Bounded edit event queue corrupted");
    });
    test("VST3 extended handler reports non-parameter dirty with stable identity", [&] {
        Vst3ComponentHandler handler;void *raw=nullptr;
        check(handler.queryInterface(Steinberg::Vst::IComponentHandler2_iid,&raw)==Steinberg::kResultOk && raw,"Handler2 interface unavailable");
        auto *extended=static_cast<Steinberg::Vst::IComponentHandler2 *>(raw);
        check(!handler.takeDirty() && extended->setDirty(true)==Steinberg::kResultOk,"Handler2 initial dirty invalid");
        extended->setDirty(false);check(handler.takeDirty() && !handler.takeDirty(),"Clean notice erased dirty or consumption repeated");
        extended->setDirty(false);check(!handler.takeDirty(),"Clean notice created dirty");
        void *identity=nullptr;check(extended->queryInterface(Steinberg::FUnknown_iid,&identity)==Steinberg::kResultOk,"Handler2 canonical identity unavailable");
        check(identity==static_cast<Steinberg::Vst::IComponentHandler *>(&handler),"Handler interfaces have different canonical identity");
        static_cast<Steinberg::Vst::IComponentHandler *>(identity)->release();extended->release();
        check(handler.addRef()==2 && handler.release()==1,"Handler reference count imbalance");
        check(!handler.takeEditorRequest(),"Unexpected initial editor request");
        check(extended->requestOpenEditor("other")==Steinberg::kInvalidArgument && !handler.takeEditorRequest(),"Unknown editor accepted");
        check(extended->requestOpenEditor("editor")==Steinberg::kResultOk && extended->requestOpenEditor(nullptr)==Steinberg::kResultOk,"Default editor request rejected");
        check(handler.takeEditorRequest() && !handler.takeEditorRequest(),"Editor requests not coalesced/consumed");
        check(extended->startGroupEdit()==Steinberg::kResultOk && extended->finishGroupEdit()==Steinberg::kResultOk,"Group request rejected");
        check(handler.performEdit(0,.5)==Steinberg::kResultFalse,"Unattached handler accepted edit");
    });
    test("VST3 unit handler invalidates program lists with canonical identity and UI ownership", [&] {
        using namespace Steinberg;using namespace Steinberg::Vst;
        Vst3ComponentHandler handler;void *raw=nullptr;
        check(handler.queryInterface(IUnitHandler_iid,&raw)==kResultOk && raw,"Unit handler unavailable");
        auto *units=static_cast<IUnitHandler *>(raw);void *identity=nullptr;
        check(units->queryInterface(FUnknown_iid,&identity)==kResultOk && identity==static_cast<IComponentHandler *>(&handler),"Unit canonical identity differs");
        static_cast<IComponentHandler *>(identity)->release();
        check(units->notifyProgramListChange(100,kAllProgramInvalid)==kResultFalse && !handler.takeDirty(),"Unattached program change accepted");
        int flags=0;handler.context=&flags;handler.restart=[](void *p,int32 value)->tresult{*static_cast<int *>(p)=value;return kResultOk;};
        check(units->notifyUnitSelection(2)==kResultOk && !handler.takeDirty(),"Selection changed preset state");
        for(auto index:{kAllProgramInvalid,0,7})check(units->notifyProgramListChange(100,index)==kResultOk && flags==kParamTitlesChanged && handler.takeDirty(),"Program list invalidation lost");
        check(units->notifyProgramListChange(100,-2)==kInvalidArgument && !handler.takeDirty(),"Invalid program index accepted");
        bool rejected=false;std::thread other([&]{rejected=units->notifyProgramListChange(100,0)!=kResultOk && units->notifyUnitSelection(2)!=kResultOk;});other.join();
        check(rejected,"Wrong-thread unit notification accepted");
        check(!handler.takeDirty(),"Wrong-thread notification dirtied state");
        units->release();check(handler.addRef()==2 && handler.release()==1,"Unit handler reference imbalance");
    });
    test("VST3 processing notifications permit the SDK default no-op but reject failures", [&] {
        check(vst3ProcessingNotificationAccepted(Steinberg::kResultOk),"Processing notification success rejected");
        check(vst3ProcessingNotificationAccepted(Steinberg::kNotImplemented),"SDK default processing notification rejected");
        for(auto result:{Steinberg::kResultFalse,Steinberg::kInternalError,Steinberg::kInvalidArgument,Steinberg::kNoInterface,Steinberg::kNotInitialized})
            check(!vst3ProcessingNotificationAccepted(result),"Processing notification failure accepted");
    });
    test("VST3 optional controller save distinguishes unsupported and failed states", [&] {
        checkVst3ControllerSave(Steinberg::kResultOk,false);
        checkVst3ControllerSave(Steinberg::kResultOk,true);
        checkVst3ControllerSave(Steinberg::kNotImplemented,false);
        for(auto result:{Steinberg::kResultFalse,Steinberg::kInternalError,Steinberg::kNotImplemented}) {
            bool failed=false;try{checkVst3ControllerSave(result,true);}catch(const std::exception &){failed=true;}
            check(failed,"Failed/partial controller state accepted");
        }
        bool failed=false;try{checkVst3ControllerSave(Steinberg::kResultFalse,false);}catch(const std::exception &){failed=true;}
        check(failed,"Empty failed controller state accepted");
    });
    test("VST3 component controller synchronization errors are explicit", [&] {
        checkVst3ComponentStateSync(Steinberg::kResultOk);
        checkVst3ComponentStateSync(Steinberg::kNotImplemented);
        for(auto result:{Steinberg::kResultFalse,Steinberg::kInternalError,Steinberg::kInvalidArgument}) {
            bool failed=false;try{checkVst3ComponentStateSync(result);}catch(const std::exception &e){failed=std::string(e.what()).find("synchronization failed")!=std::string::npos;}
            check(failed,"Controller synchronization error ignored");
        }
    });
    test("Plugin processing error is surfaced and aborts offline output", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"Error fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        control(64);std::array<float,512> audio{};plugin->render(audio.data(),256);
        check(plugin->takeProcessingError() && !plugin->takeProcessingError(),"Processing error not consumed once");
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.process(audio.data(),256);
        check(engine.takePluginProcessingError(),"Engine lost processing error");
        auto wav=out/"processing-error.wav";auto tmp=wav;tmp+=".tmp";std::filesystem::remove(wav);std::filesystem::remove(tmp);
        bool failed=false;try{exportWav(d,std::filesystem::path(CW_SOURCE_DIR),wav,48000,nullptr,0);}catch(const std::exception &e){failed=std::string(e.what()).find("processing failed")!=std::string::npos;}
        check(failed && !std::filesystem::exists(wav) && !std::filesystem::exists(tmp),"Failed processing published output");
    });
    test("CLAP refused processing start reports failure and can retry", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"Start failure fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        std::array<float,512> audio{};control(384);plugin->render(audio.data(),256);
        check(plugin->takeProcessingError() && !plugin->takeProcessingError() && plugin->takeRestartRequest(),"Start refusal or simultaneous restart lost");
        control(0);plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Start refusal retry failed");
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        const auto before=d;auto wav=out/"start-refusal.wav";auto tmp=wav;tmp+=".tmp";
        std::filesystem::remove(wav);std::filesystem::remove(tmp);control(128);
        bool failed=false;try{exportWav(d,std::filesystem::path(CW_SOURCE_DIR),wav,48000,nullptr,0);}catch(const std::exception &e){failed=std::string(e.what()).find("processing failed")!=std::string::npos;}
        check(failed && !std::filesystem::exists(wav) && !std::filesystem::exists(tmp) && d==before,"Start refusal export left partial file or changed project");
        control(0);exportWav(d,std::filesystem::path(CW_SOURCE_DIR),wav,48000,nullptr,0);
        check(std::filesystem::file_size(wav)>44 && !std::filesystem::exists(tmp) && d==before,"Export failed to recover after start refusal");
    });
    test("CLAP output gestures normalize values and preserve sample positions", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control,"Gesture fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        control(8192|4096);auto plugin=makeClap(path,48000,0);std::array<float,512> audio{};plugin->render(audio.data(),256);
        check(!plugin->takeProcessingError(),"Gesture fixture output rejected or invalid output accepted");
        PluginEditEvent begin,value,end;check(plugin->popPluginEdit(begin) && plugin->popPluginEdit(value) && plugin->popPluginEdit(end),"CLAP gesture events missing");
        check(begin.kind==PluginEditKind::Begin && value.kind==PluginEditKind::Value && end.kind==PluginEditKind::End,"CLAP gesture order lost");
        check(begin.parameter==0 && value.parameter==0 && end.parameter==0 && begin.sampleOffset==8 && value.sampleOffset==16 && end.sampleOffset==24,"CLAP sample offsets lost");
        check(begin.sampleFrame==8 && value.sampleFrame==16 && end.sampleFrame==24 && begin.timestampNs<value.timestampNs && value.timestampNs<end.timestampNs,"CLAP timestamps lost");
        check(begin.projectFrame==-1 && value.projectFrame==-1,"Detached plugin invented project position");
        near(value.value,.8,1e-12,"Native range not normalized");check(!plugin->popPluginEdit(value) && plugin->takeStateDirty(),"Rejected output recorded or dirty lost");
        plugin->render(audio.data(),256);check(plugin->popPluginEdit(begin) && begin.sampleFrame==264,"CLAP audio clock did not advance");while(plugin->popPluginEdit(value)){}
        plugin->setEventProjectFrame(48000);plugin->render(audio.data(),256);
        check(plugin->popPluginEdit(begin) && plugin->popPluginEdit(value) && plugin->popPluginEdit(end),"Project clock events missing");
        check(begin.projectFrame==48008 && value.projectFrame==48016 && end.projectFrame==48024 && begin.sampleFrame==520,"Project position confused with steady clock");
        plugin->setEventProjectFrame(12000);plugin->render(audio.data(),256);
        check(plugin->popPluginEdit(begin) && begin.projectFrame==12008 && begin.sampleFrame==776,"Seek did not update output project position");while(plugin->popPluginEdit(value)){}
        near(plugin->parameters()[0].value,.8,1e-12,"CLAP normalized parameter query differs from output");plugin->takeStateDirty();
        control(8192|4096|16384);plugin->render(audio.data(),256);check(!plugin->takeProcessingError() && !plugin->popPluginEdit(value),"DONT_RECORD emitted automation or failed processing");
        check(plugin->takeStateDirty(),"DONT_RECORD suppressed state dirty");
        control(8192|4096);for(int i=0;i<100;++i)plugin->render(audio.data(),256);
        check(!plugin->takeProcessingError() && plugin->takePluginEditOverflow() && !plugin->takePluginEditOverflow(),"CLAP edit overflow blocked processing or was not reported");
        unsigned count=0;while(plugin->popPluginEdit(value))++count;check(count==255,"CLAP edit queue capacity corrupted");
    });
    test("CLAP output parameters and explicit state dirty notify host", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto dirty=reinterpret_cast<bool (*)()>(GetProcAddress(module,"cw_test_dirty"));
        check(control && dirty,"Dirty fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        check(!plugin->takeStateDirty() && dirty() && plugin->takeStateDirty() && !plugin->takeStateDirty(),"Explicit dirty notification not consumed once");
        control(1024);std::array<float,512> audio{};plugin->render(audio.data(),256);
        check(!plugin->takeProcessingError() && plugin->takeStateDirty() && !plugin->takeStateDirty(),"Output event validation or dirty delivery failed");
        near(plugin->parameters()[0].value,.63,1e-12,"Plugin changed value missing");
        auto state=plugin->saveState();control(0);auto restored=makeClap(path,48000,0);restored->loadState(state);
        near(restored->parameters()[0].value,.63,1e-12,"Plugin output change not saved");
    });
    test("Engine consumes all source and effect plugin dirty notifications", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"Dirty engine fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};control(1024);
        std::array<float,512> audio{};engine.process(audio.data(),256);
        check(engine.takePluginStateDirty() && !engine.takePluginStateDirty(),"Dirty aggregation failed or skipped a plugin");
        check(!engine.instrument(0)->takeStateDirty() && !engine.effect(0,0)->takeStateDirty(),"Dirty flag left unconsumed");
    });
    test("Stopped remote editor hide preserves the queued gain until real audio resumes", [] {
        for(bool opening:{false,true}){
            auto remote=makeRemotePlugin(CW_APP_PATH,CW_EDITOR_LIFECYCLE_CLAP_PATH,48000,0);
            using Result=PluginEditorOpenResult;
            if(opening)check(remote->requestEditorOpen()==Result::Pending,"Cannot start asynchronous editor open");
            else check(remote->showEditor() && remoteEditorVisible(*remote),"Remote fixture editor did not open");
            check(remote->setLiveParameter(0,.25),"Remote gain edit rejected");
            check(hideStoppedRemoteEditor(*remote) && !remoteEditorVisible(*remote),"Stopped editor stayed open");
            if(opening)check(remote->pollEditorOpen()==Result::Failed,"Export left an editor request pending");

            const auto checkGain=[&](double native,bool pending){
                constexpr std::string_view prefix="cwv-plugin-state:";
                const auto state=captureSuspendedProjectPluginState(*remote);
                check(state.starts_with(prefix),"Missing remote project state");
                const auto saved=nlohmann::json::parse(state.substr(prefix.size()));
                const auto &gain=saved.at("parameters").at(0);
                check(gain.at("id")==0 && gain.at("value")==.25 && gain.value("pending",false)==pending,
                      "Remote edit was lost or acknowledged at the wrong time");
                // TestClap serializes the DSP gain as a single double.
                const auto bytes=decodePluginState(saved.at("native").get<std::string>());
                check(bytes.size()==sizeof(native) && std::memcmp(bytes.data(),&native,sizeof(native))==0,
                      "Native gain changed outside the first resumed audio block");
            };
            checkGain(.5,true);
            remote->setPlaybackPreparation(true);
            std::array<float,512> input{},audio{};
            input.fill(.5f);
            for(unsigned block=0;block<3;++block){
                remote->setAudioInput(input.data());
                remote->render(audio.data(),256);
                check(!remote->takeProcessingError(),"Remote audio failed after hiding the editor");
            }
            remote->setPlaybackPreparation(false);
            remote->stopProcessing();
            near(audio[2*64],.125,1e-6,"Queued gain missed the first sample after the bridge and plugin delay");
            checkGain(.25,false);
        }
    });
    test("CLAP immediate state save flushes queued parameters without rendering", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"Immediate save fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};
        plugin->setParameter(0,.23);plugin->setParameter(0,.81);
        check(plugin->noteOn(1,440,.7),"Pending note missing");auto state=plugin->saveState();
        near(plugin->parameters()[0].value,.81,1e-12,"Immediate save retained old value");
        check(plugin->logicalVoices()==1,"Parameter flush consumed pending note");
        auto restored=makeClap(path,48000,0);restored->loadState(state);near(restored->parameters()[0].value,.81,1e-12,"Immediate saved value lost on restore");
        control(2048);plugin->setParameter(0,.37);
        bool failed=false;try{plugin->saveState();}catch(const std::exception &e){failed=std::string(e.what()).find("requires audio processing")!=std::string::npos;}
        check(failed,"Requires-process pending value silently saved");
        control(0);std::array<float,512> audio{};plugin->render(audio.data(),256);state=plugin->saveState();
        restored->loadState(state);near(restored->parameters()[0].value,.37,1e-12,"Refused save lost pending parameter");

        // A private bounce may prime an ordinary knob, but an effect which
        // requires process() must consume the real lane's first event.
        auto snapshot=captureSuspendedProjectPluginState(*restored);
        const PluginAutomationOrigin origin{0,.42};
        attachPluginAutomationOrigins(snapshot,std::span{&origin,1});
        auto normal=makePlugin(path,48000,0,snapshot);
        near(normal->parameters()[0].value,.42,1e-12,"Bounce skipped a flushable origin");
        control(2048);
        // Emulate a plugin whose program state ignores automation while
        // get_value() still reports the last playback value at stop.
        const std::string prefix="cwv-plugin-state:";
        auto stopped=nlohmann::json::parse(snapshot.substr(prefix.size()));
        stopped["parameters"][0]["value"]=.76;
        auto restricted=makePlugin(path,48000,0,prefix+stopped.dump());
        near(restricted->parameters()[0].value,.37,1e-12,"Bounce flushed a process-only parameter");
        check(restricted->setAutomationParameter(0,.64),"Process-only first event rejected");
        restricted->render(audio.data(),256);
        near(restricted->parameters()[0].value,.64,1e-12,"Process-only first event lost");
    });
    test("CLAP requested parameter flush runs once on audio scope", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto query=reinterpret_cast<unsigned (*)(bool)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_flush"));
        check(query!=nullptr,"Flush fixture missing");const auto before=query(false);
        query(true);query(true);plugin->mainThreadTick();check(query(false)==before,"Activated plugin flushed on main thread");
        std::array<float,512> audio{};plugin->render(audio.data(),256);
        check(query(false)==before+1,"Flush request not serviced on audio scope");
        plugin->render(audio.data(),256);check(query(false)==before+1,"Flush repeated without request");
        query(true);plugin->render(audio.data(),256);check(query(false)==before+2,"Subsequent flush lost");
    });
    test("MIDI-only CLAP plays standard pitches without silently quantizing", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"MIDI fixture missing");
        struct Reset {unsigned (*control)(unsigned);~Reset(){control(0);}} reset{control};control(512);
        auto plugin=makeClap(path,48000,0);
        check(plugin->usesSharedMidiPitchBend() && plugin->supportsLivePitch(),"Shared MIDI pitch capability missing");
        check(plugin->noteOn(1,440,.8),"MIDI-only note refused");
        check(!plugin->noteOn(2,440.1,.8) && !plugin->noteOn(3,440,.8),"A conflicting bend or duplicate key was accepted");
        std::vector<float> audio(96000);for(int offset=0;offset<48000;offset+=256)plugin->render(audio.data()+2*offset,std::min(256,48000-offset));
        check(std::abs(1200*std::log2(frequency(audio)/440))<.1,"MIDI-only frequency incorrect");
        plugin->noteOff(1);check(plugin->logicalVoices()==0,"MIDI note-off lost");
        std::array<float,512> tail{};plugin->render(tail.data(),256);plugin->render(tail.data(),256);
        check(std::all_of(tail.begin(),tail.end(),[](float x){return x==0;}),"MIDI note-off left voice sounding");
    });
    test("Worker preparation validates layouts before replacing metadata", [&] {
        auto wire=std::make_unique<worker::Wire>();
        const std::vector<PluginOutputBus> original{{100,"Main",2,true,true},{101,"Aux",2,false,true}};
        check(writeWorkerOutputLayout(*wire,original),"Initial metadata rejected");
        const auto previous=wire->buses;
        for(auto invalid:{std::vector<PluginOutputBus>{},std::vector<PluginOutputBus>{{1,"Empty",0,true,true}},std::vector<PluginOutputBus>{{1,"Wide",9,true,true}},std::vector<PluginOutputBus>{{1,std::string(wire->buses.front().name.size(),'x'),2,true,true}},std::vector<PluginOutputBus>{{1,"A",2,true,true},{1,"B",2,false,true}},std::vector<PluginOutputBus>(worker::maxOutputBuses+1,{0,"Many",2,false,false})}){
            check(!writeWorkerOutputLayout(*wire,invalid),"Invalid preparation metadata accepted");
            check(wire->busCount==2 && std::memcmp(wire->buses.data(),previous.data(),sizeof(previous))==0,"Rejected layout partially changed metadata");
        }
        const std::vector<PluginOutputBus> restored{{100,"Main",2,true,true},{102,"New",2,false,true},{101,"Aux",2,false,true}};
        check(writeWorkerOutputLayout(*wire,restored) && wire->busCount==3 && wire->buses[2].id==101,"Prepared layout growth/reorder failed");
        std::vector<PluginOutputBus> wide;
        for(std::uint32_t bus=0;bus<worker::maxOutputBuses;++bus)
            wide.push_back({100+bus,"Output "+std::to_string(bus+1),2,bus==0,true});
        check(writeWorkerOutputLayout(*wire,wide) && matchesWorkerOutputLayout(*wire,wide),
              "Worker could not publish its full output capacity");
    });
    test("Worker input layouts validate and commit with output metadata", [&] {
        auto wire=std::make_unique<worker::Wire>();
        std::vector<PluginInputBus> inputs{{100,"Main",2,true,true},{101,"Sidechain",2,false,true}};
        const std::vector<PluginOutputBus> outputs{{200,"Out",2,true,true}};
        check(writeWorkerLayouts(*wire,inputs,outputs) && wire->inputBusCount==2 && wire->busCount==1,"Prepared I/O layout rejected");
        check(matchesWorkerInputLayout(*wire,inputs),"Input reference rejected");
        inputs[1].name="Renamed";check(matchesWorkerInputLayout(*wire,inputs),"Input name change invalidated routing");
        inputs[1].id=100;check(!writeWorkerLayouts(*wire,inputs,outputs),"Duplicate stable input ID accepted");
        check(wire->inputBusCount==2 && wire->inputBuses[1].id==101 && wire->busCount==1 && wire->buses[0].id==200,"Invalid input partially replaced metadata");
        inputs[1].id=102;check(!matchesWorkerInputLayout(*wire,inputs),"Changed input identity accepted");inputs[1].id=101;
        inputs[1].channels=1;check(!matchesWorkerInputLayout(*wire,inputs),"Changed input channels accepted");inputs[1].channels=2;
        std::swap(inputs[0],inputs[1]);check(!matchesWorkerInputLayout(*wire,inputs),"Reordered stable inputs accepted");
        check(writeWorkerLayouts(*wire,{},outputs) && wire->inputBusCount==0,"Zero-input instrument rejected");
    });
    test("Worker rejects same-count output identity and channel changes", [&] {
        auto wire=std::make_unique<worker::Wire>();wire->busCount=2;
        wire->buses[0]={20,2,1,1};wire->buses[1]={30,1,0,1};
        std::vector<PluginOutputBus> buses{{20,"Main",2,true,true},{30,"Aux",1,false,true}};
        check(matchesWorkerOutputLayout(*wire,buses),"Original output layout rejected");
        buses[1].name="Renamed";check(matchesWorkerOutputLayout(*wire,buses),"Name-only change broke routing");
        buses[1].id=31;check(!matchesWorkerOutputLayout(*wire,buses),"Replaced stable ID accepted");buses[1].id=30;
        buses[1].channels=2;check(!matchesWorkerOutputLayout(*wire,buses),"Changed channel count accepted");buses[1].channels=1;
        buses[1].main=true;check(!matchesWorkerOutputLayout(*wire,buses),"Changed main role accepted");buses[1].main=false;
        buses[1].stableId=false;check(!matchesWorkerOutputLayout(*wire,buses),"Changed identity contract accepted");buses[1].stableId=true;
        std::swap(buses[0],buses[1]);check(!matchesWorkerOutputLayout(*wire,buses),"Reordered stable ports accepted");
    });
    test("CLAP host reports dialects and protects active note port mappings", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto notify=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_note_rescan"));
        check(notify,"Host note ports fixture missing");
        const auto expected=CLAP_NOTE_DIALECT_CLAP|CLAP_NOTE_DIALECT_MIDI|CLAP_NOTE_DIALECT_MIDI_MPE|CLAP_NOTE_DIALECT_MIDI2;
        check(notify(0)==expected,"Host note dialect capabilities missing or overstated");
        notify(CLAP_NOTE_PORTS_RESCAN_NAMES);check(!plugin->takeRestartRequest(),"Name-only rescan interrupted playback");
        notify(CLAP_NOTE_PORTS_RESCAN_ALL);check(plugin->takeRestartRequest(),"Active full rescan was silently ignored");
        check(!plugin->takeRestartRequest(),"Rescan request not consumed");
    });
    test("CLAP selects supported nonzero note ports for native and MPE events", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Note port fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        for(unsigned dialect:{0u,131072u}){
            control(16777216u|dialect);auto plugin=makeClap(path,48000,0);
            check(plugin->noteOn(1,440*std::exp2(20./1200),.8),"Nonzero note port rejected");
            std::array<float,512> audio{};plugin->render(audio.data(),256);
            check(!plugin->takeProcessingError(),"Note or initial pitch sent to wrong port");
            plugin->setPitch(1,450);plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Pitch sent to wrong port");
            plugin->noteOff(1);plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Off sent to wrong port");
            plugin->silence();plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Panic sent to wrong port");
        }
    });
    test("CLAP MIDI 2.0 pitch uses negotiated input and independent note numbers", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto hz=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_mpe"));
        auto pressure=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_pressure"));
        auto pedal=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_brightness"));
        check(control && hz && pressure && pedal,"Missing CLAP event observers");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        const PluginPitchAdjustment midi2{1,1,false,true};
        const auto state=pluginStateWithPitchAdjustment(capturePluginState(*seed),midi2);
        rejects([&]{auto unsupported=makeClap(path,48000,0);restorePluginState(*unsupported,state);});
        control(16777216); // MIDI 2.0 on port 0, native on port 1
        auto plugin=makeClap(path,48000,0);
        check(std::string_view(plugin->pitchSupport()).find("CLAP per-note")!=std::string_view::npos,"Existing port changed");
        restorePluginState(*plugin,state);
        check(pluginPitchAdjustment(capturePluginState(*plugin))==midi2,"MIDI 2.0 routing was lost");
        check(!plugin->configureMpeOutput({false,15,48,true}),"MPE also enabled for fixed MIDI 2.0 routing");
        auto render=[&]{
            std::array<float,512> audio{};
            plugin->render(audio.data(),256);
            check(!plugin->takeProcessingError(),"Receiver rejected MIDI 2.0 port, encoding or ordering");
        };
        check(!plugin->noteOn(1,standardHz(-.1),.8) && !plugin->noteOn(1,standardHz(128),.8),"Invalid UMP pitch was clipped");
        check(plugin->noteOnMidiChannel(1,440,.8,4) && plugin->noteOnMidiChannel(2,441,.8,4),"Overlapping A notes rejected");
        check(!plugin->noteOn(2,442,.9),"Duplicate note ID accepted");
        render();
        near(hz(4),441,.00001,"Overlapping voice not independent");
        plugin->setPitch(1,440*1.5);
        plugin->setPitch(2,440*11./9);
        check(plugin->setPressure(2,.25),"MIDI 2.0 poly pressure rejected");
        check(plugin->sendMidiCC({4,64,127}) && !plugin->sendMidiCC({4,101,0}),"Invalid MIDI 2.0 controller scope");
        render();
        near(hz(4),440*11./9,.00001,"Held pitch quantized or channel lost");
        near(pressure(4),.25,1e-8,"Poly pressure not delivered");
        near(pedal(4),1,1e-8,"Pedal not delivered");
        plugin->noteOff(2);
        render();
        near(hz(4),660,.00001,"Overlapping voice bent or released its neighbour");
        plugin->noteOff(1);
        render();
        near(hz(4),0,0,"MIDI 2.0 stuck note");
    });
    test("CLAP MTS and Pitch 7.9 preserve independent attacks and held pitch", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto hz=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_mpe"));
        check(control && hz,"Missing CLAP observers");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        for(bool mtsMode:{false,true}){
            PluginPitchAdjustment route;
            route.mts=mtsMode;route.pitch79=route.clapMidi2=!mtsMode;
            const auto state=pluginStateWithPitchAdjustment(capturePluginState(*seed),route);
            control(mtsMode?512:16777216);
            auto plugin=makeClap(path,48000,0);
            restorePluginState(*plugin,state);
            check(pluginPitchAdjustment(capturePluginState(*plugin))==route,"Tuning route lost");
            const auto render=[&]{
                std::array<float,512> audio{};
                plugin->render(audio.data(),256);
                check(!plugin->takeProcessingError(),"Invalid tuning event");
            };
            check(plugin->noteOnMidiChannel(1,standardHz(69.25),.8,4) &&
                  plugin->noteOnMidiChannel(2,standardHz(68.75),.8,4),"Overlap rejected");
            render();
            near(hz(4),standardHz(68.75),.00001,"Second attack mistuned");
            plugin->setPitch(1,660);
            plugin->setPitch(2,440*11./9);
            render();
            near(hz(4),440*11./9,.002,"Held pitch incorrect");
            plugin->noteOff(2);render();
            near(hz(4),660,.002,"Overlap retuned other note");
            plugin->noteOff(1);render();
            near(hz(4),0,0,"Stuck note");
            pitchTest::Progress progress;
            const auto measured=pitchTest::probeResponse(*plugin,progress);
            check(measured.matched(),"Receiver did not play both onset and sustained pitch");
            auto report=pitchTest::makeTest(440,TuningScale{},12);
            pitchTest::run(*plugin,report,progress);
            check(pitchTest::verifiedChords(report) && report.summary.rms<.2,
                  "Rendered CLAP microtonal cadences failed verification");
            std::cout<<(mtsMode?"MTS":"Pitch 7.9")<<" measured "<<report.summary.valid
                     <<" RMS "<<report.summary.rms<<" cents"<<std::endl;
            plugin->stopProcessing();
        }
    });
    test("Calibrated MPE bends follow each held member through a reversal", [&] {
        PluginPitchAdjustment trim;
        trim.centreLossCents=.96;
        trim.up=1.01;trim.down=.99;
        auto high=MpeBendMotion::attack(.43,8267),low=MpeBendMotion::attack(-.31,8137);
        auto fresh=MpeBendMotion::attack(0,8192);
        check(!fresh.advance(.00018,48) && fresh.direction==0,"Fresh key inherited a trim");
        auto move=[&](MpeBendMotion &member,double target) {
            check(member.advance(target,48),"Member ignored a new pitch");
            return trim.offsetForMotion(target,member.direction);
        };
        near(move(high,.17),.17*1.01-.0096,1.e-12,"Falling bend above the key");
        near(move(low,-.17),-.17*.99+.0096,1.e-12,"Rising bend below the key");
        near(move(high,0),-.0096,1.e-12,"Return from above");
        near(move(low,0),.0096,1.e-12,"Return from below");
        check(!high.advance(1.e-8,48) && !low.advance(0,48),"Hold reset the correction");
        check(!high.advance(.001,48) && !high.advance(.002,48),"Tiny jitter reversed the trim");
        near(move(high,.003),.003*1.01+.0096,1.e-12,"Small steps did not accumulate");
        check(low.target==0 && low.direction==1,"Another voice changed the bend history");
        check(low.advance(-.001,2),"Ignored a resolvable step at a narrower wheel range");
        trim.centreLossCents=0;
        near(trim.offsetForMotion(-.15,1),-.15*.99,1.e-12,"Uncalibrated bend acquired a trim");
    });
    test("Serum velocity follows the sounding chord without scaling modulated patches", [&] {
        SerumVelocityGain gain;
        auto level=[&](unsigned members,bool unmodulated,int frames=64){
            std::array<float,64> left,right;
            left.fill(1.f);right.fill(1.f);
            float *outputs[]={left.data(),right.data()};
            gain.update(members,unmodulated);
            gain.apply(outputs,2,frames);
            check(left==right,"Velocity changed stereo balance");
            return left[frames-1];
        };
        gain.noteOn(1,.075);
        near(level(2,true,1),.1,1e-6,"Soft attack started at full gain");
        gain.noteOn(2,.375);
        near(level(6,true),.3,1e-6,"Chord ignored the held member");
        near(level(4,false,32),.4,1e-6,"Release gain changed abruptly");
        near(level(0,false,32),.5,1e-6,"Tail lost its level across blocks");
        gain.noteOn(1,.75);
        near(level(2,true),1.,1e-6,"Default note changed level");
        gain.noteOn(2,.1);
        near(level(4,false),1.,1e-6,"Doubled patch modulation");
        gain={};
        gain.noteOn(3,1.);
        near(level(8,true,1),1./.75,1e-6,"Restart retained the old ramp");
    });
    test("VST2 member rotation avoids same-sample bend resets and held notes", [&] {
        Vst2MpeMembers members;
        MpeOutputConfig zone{false,3,48,true};
        check(members.acquire(zone,0)==1 && members.acquire(zone,0)==2,"Reused the just-released voice");
        check(members.acquire(zone,1u<<3)==1,"Reused a pedal-held channel");
        check(!members.acquire(zone,0b1110),"Stole a held voice");
        check(members.acquire(zone,0b1100)==1,"Failed to reuse the only free member");
        members={};
        check(members.acquire(zone,0)==1,"Reset did not restart member allocation");
        zone.members=1;
        check(members.acquire(zone,0)==1 && !members.acquire(zone,2),"Single member zone escaped its bounds");
    });
    test("CLAP MPE isolates same-key microtones and pitch slides", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        auto hz=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_mpe"));
        check(control && hz,"MPE fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(131072);
        auto plugin=makeClap(path,48000,0);check(std::string(plugin->pitchSupport()).find("CLAP MPE")!=std::string::npos,"MPE dialect missing");
        const double first=440*std::exp2(20./1200),second=440*std::exp2(-30./1200);
        check(plugin->noteOn(1,first,.8) && plugin->noteOn(2,second,.7),"MPE same key refused");
        std::array<float,512> audio{};plugin->render(audio.data(),256);
        check(std::abs(1200*std::log2(hz(1)/first))<.36 && std::abs(1200*std::log2(hz(2)/second))<.36,"MPE bend/range/order incorrect");
        plugin->setPitch(1,first*std::exp2(2./12));plugin->render(audio.data(),256);
        check(std::abs(1200*std::log2(hz(1)/(first*std::exp2(2./12))))<.36 && std::abs(1200*std::log2(hz(2)/second))<.36,"MPE slide affected other voice");
        plugin->noteOff(1);plugin->render(audio.data(),256);check(hz(1)==0 && hz(2)>0,"MPE note off affected other voice");
        plugin->silence();
        for(unsigned id=1;id<=15;++id){check(plugin->noteOn(id,first,.5),"MPE member allocation failed");plugin->render(audio.data(),256);}
        check(!plugin->noteOn(16,first,.5),"MPE member overflow accepted");
        plugin->noteOff(7);plugin->render(audio.data(),256);check(plugin->noteOn(16,second,.5),"MPE member not reusable");plugin->render(audio.data(),256);
        check(std::abs(1200*std::log2(hz(7)/second))<.36,"MPE reused channel retained old pitch");
    });
    test("CLAP MPE zone is initialized once and queue failures are explicit", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        auto zones=reinterpret_cast<unsigned (*)()>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_mpe_zone"));
        check(control && zones,"MPE zone fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(131072);
        auto plugin=makeClap(path,48000,0);const auto before=zones();std::array<float,512> audio{};
        check(!plugin->noteOn(99,std::numeric_limits<double>::denorm_min(),.5),"Subnormal key accepted");
        check(plugin->noteOn(1,440.1,.8) && plugin->noteOn(2,440.2,.8),"MPE notes rejected");plugin->render(audio.data(),256);
        check(zones()==before+1,"MPE zone reconfigured per note");
        plugin->silence();check(plugin->noteOn(3,440.3,.8),"MPE reset note rejected");plugin->render(audio.data(),256);
        check(zones()==before+2,"MPE zone not restored after reset");
        for(unsigned n=0;n<1025;++n)plugin->setPitch(3,440.3);
        check(plugin->takeProcessingError(),"MPE pitch queue overflow silently lost");
        plugin->noteOff(3);check(plugin->takeProcessingError(),"MPE Note Off queue overflow silently lost");
        plugin->silence();check(plugin->logicalVoices()==0,"MPE panic retained voices");
    });
    test("CLAP transport carries signed tempo ramp increments without step bleed", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        Document d;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.patterns[0].notes={{newId(),Beat{},Beat(8),Pitch{},1,d.channels[0].id}};
        d.tempo={{newId(),Beat{},120,true},{newId(),Beat(4),240}};
        AudioEngine engine;engine.prepare(d,out,48000);
        auto query=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_transport"));check(query!=nullptr,"Transport fixture missing");
        std::array<float,512> audio{};
        auto verify=[&](bool rising){engine.process(audio.data(),256);const auto bpm=query(0),inc=query(1),beat=query(2),frames=query(3);TempoMap map(d);
            near(bpm,map.bpmAt(beat),1e-6,"CLAP ramp start BPM wrong");check(rising?inc>0:inc<0,"CLAP ramp increment sign wrong");
            const auto lastBeat=map.beatAt(map.secondsAt(beat)+(frames-1)/48000);
            near(bpm+inc*(frames-1),map.bpmAt(lastBeat),1e-6,"CLAP ramp end BPM wrong");};
        verify(true);d.tempo[0].bpm=240;d.tempo[1].bpm=120;engine.prepare(d,out,48000);verify(false);
        d.tempo[0].linearToNext=false;engine.prepare(d,out,48000);engine.process(audio.data(),256);near(query(1),0,0,"Step tempo incorrectly has ramp increment");
    });
    test("Export trims partial-block latency without shifting CLAP transport", [&] {
        const auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        Document d;
        d.channels[0].kind="clap";
        d.channels[0].asset=pathToUtf8(path);
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},.5,d.channels[0].id}};
        d.mixer[0].limiterEnabled=true;
        AudioEngine live;
        live.prepare(d,out,48000);
        const auto query=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_transport"));
        check(query && live.latencyFrames()%256!=0,"Partial-block latency fixture missing");
        // Stop within a held note so no Note Off splits the last processing block.
        constexpr unsigned frames=1000;
        std::array<float,512> block{};
        for(unsigned left=frames+live.latencyFrames();left;){
            const auto count=std::min(left,256u);
            live.process(block.data(),count);
            left-=count;
        }
        const auto beat=query(2),size=query(3);
        live.stopProcessing();
        const auto file=out/("latency-blocks-"+newId()+".wav");
        exportWav(d,out,file,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,{},0,frames/24000.);
        check(SampleAsset::load(file).frames()==frames,"Latency trim changed the export length");
        near(query(3),size,0,"Latency trim changed the last plugin block length");
        near(query(2),beat,1.e-9,"Latency trim shifted the plugin transport position");
    });
    test("CLAP output buses are individually readable without reprocessing", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"Bus fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(262144);
        auto plugin=makeClap(path,48000,0);check(plugin->outputBusCount()==2,"CLAP bus count lost");
        std::array<float,512> sum{},first{},second{},again{};check(!plugin->copyOutputBus(0,first.data(),256),"Stale bus before render");
        plugin->noteOn(1,440,.8);plugin->render(sum.data(),256);
        check(plugin->copyOutputBus(0,first.data(),256) && plugin->copyOutputBus(1,second.data(),256),"Individual buses unavailable");
        for(unsigned n=0;n<512;++n){near(sum[n],first[n]+second[n],1e-7,"Bus copy differs from sum");near(second[n],n%2?-.25:.125,0,"Bus stereo separation lost");}
        check(plugin->copyOutputBus(1,again.data(),256) && again==second,"Copy advanced plugin process");
        check(!plugin->copyOutputBus(2,again.data(),256) && !plugin->copyOutputBus(0,again.data(),257) && !plugin->copyOutputBus(0,nullptr,256),"Invalid bus request accepted");
        control(262144|64);plugin->render(sum.data(),256);check(plugin->takeProcessingError() && !plugin->copyOutputBus(0,again.data(),256),"Failed process exposed stale bus");
    });
    test("Plugin output routes independently mix persist and export", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"Routing fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(262144);
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes={1,2};
        d.mixer[1].muted=true;d.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(2);
        AudioEngine engine;engine.prepare(d,out,48000);std::vector<float> audio(48000*2);engine.process(audio.data(),48000);
        near(audio[4000],.125*Note::velocityPlaybackGain,1e-7,"Aux bus left route lost");near(audio[4001],-.25*Note::velocityPlaybackGain,1e-7,"Aux bus right route lost");
        saveProject(d,out/"multiout.cwv");check(loadProject(out/"multiout.cwv")==d,"Output routing persistence lost");
        const auto rendered=out/"multiout.wav";std::filesystem::remove(rendered);exportWav(d,out,rendered,48000,nullptr,0);auto asset=SampleAsset::load(rendered);
        for(std::size_t n=0;n<audio.size();++n)near(asset.stereo[n],audio[n],1e-6,"Multi-output WAV differs");
        d.channels[0].pluginOutputRoutes[1]=-1;engine.prepare(d,out,48000);engine.process(audio.data(),48000);check(std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),"Disabled output still audible");
        d.channels[0].pluginOutputRoutes={1};rejects([&]{engine.prepare(d,out,48000);});d.channels[0].pluginOutputRoutes={1,99};rejects([&]{validate(d);});
    });
    test("Output reconciliation retains missing routes and adds silent ports", [&] {
        Channel c;c.kind="clap";c.pluginOutputIds={100,999};c.pluginOutputRoutes={1,2};
        const std::vector<PluginOutputBus> ports={{101,"Aux",2,false,true},{100,"Main",2,true,true}};
        const auto result=reconcileOutputPorts(c,ports);
        check(result.pluginOutputIds==std::vector<std::uint32_t>({100,999,101}) && result.pluginOutputRoutes==std::vector<int>({1,2,-1}),"Reconcile destroyed routes or enabled new port");
        check(reconcileOutputPorts(result,ports)==result,"Repeated refresh changed routes");
        rejects([&]{reconcileOutputPorts(c,{{100,"",2,true,false}});});
        rejects([&]{reconcileOutputPorts(c,{{100,"",2,true,true},{100,"",2,false,true}});});
        c.pluginOutputIds.clear();for(unsigned id=1;id<=32;++id)c.pluginOutputIds.push_back(id);c.pluginOutputRoutes.assign(32,1);const auto before=c;
        rejects([&]{reconcileOutputPorts(c,ports);});check(c==before,"Failed reconciliation changed source");
        const auto compact=reconcileOutputPorts(c,ports,true);check(compact.pluginOutputIds==std::vector<std::uint32_t>({101,100}) && compact.pluginOutputRoutes==std::vector<int>({-1,-1}),"Cleanup failed to free route capacity");
        Channel retained;retained.kind="clap";retained.pluginOutputIds={100,999,101};retained.pluginOutputRoutes={3,2,4};
        const auto clean=reconcileOutputPorts(retained,ports,true);check(clean.pluginOutputIds==std::vector<std::uint32_t>({100,101}) && clean.pluginOutputRoutes==std::vector<int>({3,4}),"Cleanup changed surviving destinations");
        check(reconcileOutputPorts(clean,ports,true)==clean,"Cleanup not idempotent");
        const std::vector<PluginOutputBus> oldOrdinal={{0,"Main",2,true,false},{1,"Aux",2,false,false}};
        const std::vector<PluginOutputBus> newOrdinal={{0,"Main",2,true,false},{1,"New",2,false,false},{2,"Aux",2,false,false}};
        check(reconcileVst3OrdinalOutputs({3,4},oldOrdinal,newOrdinal)==std::vector<int>({3,-1,4}),
            "VST3 added output inherited an existing ordinal route");
        auto reordered=oldOrdinal;std::swap(reordered[0],reordered[1]);
        check(reconcileVst3OrdinalOutputs({3,4},oldOrdinal,reordered)==std::vector<int>({4,3}),
            "VST3 equal-count reordering changed the routed bus");
        check(reconcileVst3OrdinalOutputs({3,-1},oldOrdinal,{oldOrdinal[0]})==std::vector<int>({3}),
            "A removed unrouted VST3 output blocked preset selection");
        rejects([&]{reconcileVst3OrdinalOutputs({3,4},oldOrdinal,{oldOrdinal[0]});});
        auto duplicate=newOrdinal;duplicate[1]=duplicate[2];
        rejects([&]{reconcileVst3OrdinalOutputs({3,4},oldOrdinal,duplicate);});
        auto changedWidth=oldOrdinal;changedWidth[1].channels=1;
        rejects([&]{reconcileVst3OrdinalOutputs({3,4},oldOrdinal,changedWidth);});
    });
    test("Stable output IDs route across reordered and missing ports", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(262144);
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes={2,1};d.channels[0].pluginOutputIds={101,100};d.mixer[1].muted=true;
        AudioEngine engine;engine.prepare(d,out,48000);std::array<float,512> audio{};engine.process(audio.data(),256);near(audio[0],.125*Note::velocityPlaybackGain,1e-7,"Stable auxiliary ID lost route");near(audio[1],-.25*Note::velocityPlaybackGain,1e-7,"Stable stereo route lost");
        saveProject(d,out/"stable-output.cwv");check(loadProject(out/"stable-output.cwv")==d,"Stable route persistence lost");
        control(0);engine.prepare(d,out,48000);engine.process(audio.data(),256);check(std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),"Missing output reassigned to different port");
        d.channels[0].pluginOutputIds={999,998};control(262144);engine.prepare(d,out,48000);engine.process(audio.data(),256);check(std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),"New ports inherited unknown routes");
        d.channels[0].pluginOutputIds={100,100};rejects([&]{validate(d);});
    });
    test("CLAP native and MPE pressure target independent same-key notes", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));auto pressure=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_pressure"));
        auto brightness=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_brightness"));
        check(control && pressure && brightness,"Expression fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        for(unsigned dialect:{0u,131072u}){
            control(dialect);auto plugin=makeClap(path,48000,0);std::array<float,512> audio{};
            check(plugin->supportsPressure() && plugin->supportsBrightness(),"Native/MPE expression capability missing");
            check(plugin->noteOn(1,440,.8) && plugin->noteOn(2,441,.8),"Pressure notes rejected");
            check(plugin->setPressure(1,.25) && plugin->setPressure(2,.75),"Pressure rejected");
            check(plugin->setBrightness(1,.2) && plugin->setBrightness(2,.8),"Brightness rejected");plugin->render(audio.data(),256);
            const double tolerance=dialect?1./127:1e-12;near(pressure(1),.25,tolerance,"First pressure wrong");near(pressure(2),.75,tolerance,"Second pressure wrong");
            near(brightness(1),.2,tolerance,"First brightness wrong");near(brightness(2),.8,tolerance,"Second brightness wrong");
            const auto otherBrightness=brightness(2);check(plugin->setBrightness(1,.4),"Brightness update rejected");
            const auto other=pressure(2);check(plugin->setPressure(1,.4),"Pressure update rejected");plugin->render(audio.data(),256);near(pressure(2),other,0,"Pressure changed other voice");
            near(brightness(2),otherBrightness,0,"Brightness changed other voice");
            check(!plugin->setBrightness(99,.5) && !plugin->setBrightness(1,-.1),"Invalid brightness accepted");
            check(!plugin->setPressure(99,.5) && !plugin->setPressure(1,1.1),"Invalid pressure accepted");
            if(dialect){
                plugin->noteOff(1);check(plugin->noteOn(3,442,.8),"Reused member channel rejected");plugin->render(audio.data(),256);
                near(brightness(1),64./127,1e-12,"Reused member CC74 not centered");near(brightness(2),otherBrightness,0,"CC74 reset changed other member");
                near(pressure(1),0,0,"New note inherited old channel pressure");near(pressure(2),other,0,"Member reset changed other note pressure");
            }
            check(!plugin->takeProcessingError(),"Pressure SDK processing failed");plugin->stopProcessing();
        }
    });
    test("MIDI expressions reach CLAP and MPE through the audio preview queue", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto pressure=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_pressure"));
        auto brightness=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_brightness"));
        check(control && pressure && brightness,"MIDI expression fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        for(unsigned dialect:{0u,131072u}){
            control(dialect);auto document=demoDocument();document.patterns.front().notes.clear();document.channels.front().kind="clap";document.channels.front().asset=pathToUtf8(path);
            AudioEngine engine;engine.prepare(document,path,48000);engine.setAuditionOnly(true);MidiPerformance performance;
            auto note=[&](MidiAction action){check(engine.previewNote(action.id,0,standardHz(action.key),action.velocity,action.on),"MIDI note preview queue rejected");};
            auto expr=[&](MidiExpression event){if(event.pitch)check(engine.previewPitch(event.id,0,standardHz(event.key)*std::exp2(event.pitchCents/1200)),"MIDI bend queue rejected");else check(engine.previewExpression(event.id,0,event.value,event.brightness),"MIDI expression queue rejected");};
            auto send=[&](unsigned status,unsigned key,unsigned value){const auto decoded=decodeMidi(status|(key<<8)|(value<<16));check(decoded.has_value(),"MIDI expression decode rejected");performance.dispatch(*decoded,note,expr);};
            send(145,69,100);send(146,69,100);send(209,32,0);send(210,96,0);send(177,74,25);send(178,74,100);
            std::array<float,512> audio{};engine.process(audio.data(),256);check(!engine.takePluginProcessingError(),"MIDI expression processing failed");
            const double tolerance=dialect?1./127:1e-12;
            near(pressure(1),32./127,tolerance,"Queued first member pressure");near(pressure(2),96./127,tolerance,"Queued second member pressure");
            near(brightness(1),25./127,tolerance,"Queued first member brightness");near(brightness(2),100./127,tolerance,"Queued second member brightness");
            send(177,121,0);engine.process(audio.data(),256);
            near(pressure(1),0,tolerance,"Queued controller reset pressure");near(brightness(1),64./127,tolerance,"Queued controller reset brightness");
            near(pressure(2),96./127,tolerance,"Controller reset crossed member pressure");near(brightness(2),100./127,tolerance,"Controller reset crossed member brightness");
            const auto other=pressure(2);send(161,69,64);engine.process(audio.data(),256);
            near(pressure(1),64./127,tolerance,"Queued poly key pressure");near(pressure(2),other,0,"Poly pressure changed other member");
            if(dialect){auto hz=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_mpe"));check(hz,"MPE frequency observer missing");send(225,0,0);engine.process(audio.data(),256);check(std::abs(1200*std::log2(hz(1)/standardHz(67)))<=.3,"MPE bent member pitch exceeds half-step quantization");near(hz(2),440,.01,"MPE bend changed another member");}
            check(!engine.previewExpression(0,0,.5,false) && !engine.previewExpression(1,0,2,true),"Invalid preview expression accepted");
            performance.panic(note);engine.process(audio.data(),256);engine.stopProcessing();
        }
    });
    test("CLAP expression capability follows restored note dialect", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        check(control,"Dialect control missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};
        control(512u|134217728u);auto plugin=makeClap(path,48000,0);
        check(!plugin->supportsPressure() && !plugin->supportsBrightness(),"Plain MIDI falsely advertised per-note expression");
        const auto plain=plugin->saveState();plugin->setParameter(0,.25);const auto mpe=plugin->saveState();
        plugin->loadState(mpe);check(plugin->supportsPressure() && plugin->supportsBrightness(),"Restored MPE capability not refreshed");
        plugin->loadState(plain);check(!plugin->supportsPressure() && !plugin->supportsBrightness(),"Restored plain MIDI retained MPE capabilities");
        check(plugin->noteOn(1,440,.8) && !plugin->setPressure(1,.5) && !plugin->setBrightness(1,.5),"Plain MIDI accepted per-note expression");
    });
    test("Real VST3 processing can stop and resume repeatedly", [&] {
        const auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP VST3 stop resume: module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);std::array<float,512> audio{};
        for(int round=0;round<3;++round){
            plugin->stopProcessing();plugin->stopProcessing();check(!plugin->takeProcessingError(),"VST3 stop failed");
            check(plugin->noteOn(900+round,440,.8),"VST3 resumed note rejected");
            bool audible=false;for(int block=0;block<4;++block){plugin->render(audio.data(),256);for(float v:audio){check(std::isfinite(v),"Resumed output invalid");audible=audible || std::abs(v)>1e-5f;}}
            check(!plugin->takeProcessingError() && audible,"VST3 resume did not process audio");plugin->noteOff(900+round);plugin->render(audio.data(),256);
        }
        plugin->stopProcessing();check(!plugin->saveState().empty(),"Stopped VST3 state missing");
    });
    test("CLAP failed native state restore cannot process inactive instance", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);const auto valid=plugin->saveState();
        check(plugin->noteOn(890,440,.8),"Pending note rejected");
        check(plugin->setAutomationParameter(0,.8),"Pending automation rejected");
        rejects([&]{plugin->loadState(std::vector<std::uint8_t>{1});});
        std::array<float,512> audio{};audio.fill(1);plugin->render(audio.data(),256);
        check(plugin->takeProcessingError(),"Inactive processing not reported");for(float value:audio)near(value,0,0,"Inactive instance emitted audio");
        plugin->loadState(valid);check(plugin->logicalVoices()==0,"Old voice survived state replacement");
        plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Valid retry failed processing");for(float value:audio)near(value,0,0,"Pending old note played after retry");
        near(plugin->parameters()[0].value,.5,1e-12,"Old automation overwrote restored state");
        check(plugin->noteOn(891,440,.8),"Recovered instance rejected note");plugin->render(audio.data(),256);
        check(!plugin->takeProcessingError(),"Valid retry did not reactivate");check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5f;}),"Valid retry silent");plugin->stopProcessing();
    });
    test("CLAP rejects misplaced main input port", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Main port fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(536870912u|2147483648u);
        rejects([&]{makeClap(path,48000,0);});
    });
    test("CLAP native state removes and restores input buses", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Input state fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(1073741824);
        auto source=makeClap(path,48000,0);auto plugin=makeClap(path,48000,0);std::array<float,512> main{},aux{},audio{};main.fill(.2f);aux.fill(.3f);
        check(plugin->inputBusCount()==2 && plugin->setAudioInputBus(1,aux.data()),"Initial auxiliary input absent");
        source->setParameter(0,.25);plugin->loadState(source->saveState());
        check(plugin->inputBusCount()==0 && plugin->inputBusInfo().empty() && !plugin->setAudioInputBus(0,main.data()),"Removed input metadata survived");
        plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"No-input layout processing failed");for(float value:audio)near(value,0,1e-7,"Removed input remained audible");plugin->stopProcessing();
        source->setParameter(0,.75);plugin->loadState(source->saveState());
        check(plugin->inputBusCount()==2 && plugin->inputBusInfo().size()==2,"Input metadata not restored");
        plugin->setAudioInputBus(0,main.data());plugin->setAudioInputBus(1,aux.data());plugin->render(audio.data(),256);
        check(!plugin->takeProcessingError(),"Restored inputs failed processing");for(int i=64;i<256;++i)near(audio[2*i],.45,1e-7,"Restored input buffer mapping wrong");plugin->stopProcessing();
    });
    test("CLAP independently receives two audio input buses", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Input routing fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(536870912);
        auto plugin=makeClap(path,48000,0);check(plugin->inputBusCount()==2,"Aux input not exposed");
        const auto inputs=plugin->inputBusInfo();check(inputs.size()==2 && inputs[0].id==100 && inputs[0].main && inputs[1].id==101 && !inputs[1].main && inputs[1].stableId && inputs[1].channels==2,"Input identity metadata incorrect");
        std::array<float,512> main{},aux{},audio{};main.fill(.2f);aux.fill(.3f);
        check(plugin->setAudioInputBus(0,main.data()) && plugin->setAudioInputBus(1,aux.data()),"Input buses rejected");
        check(!plugin->setAudioInputBus(2,aux.data()),"Missing input bus accepted");plugin->render(audio.data(),256);
        for(int i=64;i<256;++i)near(audio[2*i],.4,1e-7,"Auxiliary input not independently processed");
        plugin->render(audio.data(),256);for(int i=64;i<256;++i)near(audio[2*i],0,1e-7,"Input pointer leaked into next block");plugin->stopProcessing();
    });
    test("Restored CLAP mono input mixes both stereo channels", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"Mono input fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(33554432);
        auto source=makeClap(path,48000,0);source->setParameter(0,.25);auto plugin=makeClap(path,48000,0);plugin->loadState(source->saveState());
        std::array<float,512> input{},audio{};for(int i=0;i<256;++i){input[2*i]=.2f;input[2*i+1]=.6f;}
        plugin->setAudioInput(input.data());plugin->render(audio.data(),256);check(!plugin->takeProcessingError(),"Mono effect processing failed");
        for(int i=64;i<256;++i){near(audio[2*i],.1,1e-7,"Mono input discarded right channel");near(audio[2*i+1],.1,1e-7,"Mono output mapping incorrect");}plugin->stopProcessing();
    });
    test("CLAP state restore refreshes automation ranges and permissions", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control,"State parameter fixture missing");struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(268435456);
        auto source=makeClap(path,48000,0);auto restored=makeClap(path,48000,0);
        source->setParameter(0,.25);restored->loadState(source->saveState());
        check(restored->setAutomationParameter(0,.01),"Restored writable parameter rejected");std::array<float,512> audio{};restored->render(audio.data(),256);
        near(restored->parameters()[0].value,.01,1e-12,"Automation used old native range");restored->stopProcessing();
        source=makeClap(path,48000,0);source->setParameter(0,.75);restored->loadState(source->saveState());
        check(!restored->supportsParameterAutomation(0),"Restored readonly parameter advertised automation");
        check(!restored->setAutomationParameter(0,.2),"Restored readonly parameter accepted automation");
    });
    test("CLAP state restore switches native and MPE event dialects", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        auto zones=reinterpret_cast<unsigned (*)()>(GetProcAddress(module,"cw_test_mpe_zone"));
        auto frequency=reinterpret_cast<double (*)(unsigned)>(GetProcAddress(module,"cw_test_mpe"));
        check(control && zones && frequency,"State dialect fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(134217728);
        auto source=makeClap(path,48000,0);auto restored=makeClap(path,48000,0);std::array<float,512> audio{};
        for(double gain:{.25,.75,.25}){
            source->setParameter(0,gain);restored->loadState(source->saveState());const auto before=zones();
            check(restored->noteOn(821,431,.8),"Restored dialect rejected pitch");restored->render(audio.data(),256);
            check(!restored->takeProcessingError(),"Restored dialect emitted stale event format");
            check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5f;}),"Restored dialect silent");
            check(zones()==before+(gain<.5?1:0),"Restored MPE zone initialization incorrect");
            restored->setPitch(821,451);restored->render(audio.data(),256);check(!restored->takeProcessingError(),"Restored dialect slide failed");
            if(gain<.5)near(frequency(1),451,.2,"Restored MPE slide frequency wrong");
            restored->noteOff(821);restored->render(audio.data(),256);check(!restored->takeProcessingError(),"Restored dialect Off failed");restored->stopProcessing();
        }
    });
    test("CLAP state restore follows changed native note input port", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"State note fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(67108864);
        auto source=makeClap(path,48000,0);auto restored=makeClap(path,48000,0);
        std::array<float,512> audio{};
        for(double gain:{.25,.75}){
            source->setParameter(0,gain);restored->loadState(source->saveState());
            check(restored->noteOn(811,431,.8),"Restored port note rejected");restored->render(audio.data(),256);
            check(!restored->takeProcessingError(),"Note On sent to stale port");
            check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5f;}),"Restored note port silent");
            restored->setPitch(811,451);restored->render(audio.data(),256);check(!restored->takeProcessingError(),"Pitch sent to stale port");
            restored->noteOff(811);restored->render(audio.data(),256);check(!restored->takeProcessingError(),"Note Off sent to stale port");
            restored->stopProcessing();
        }
    });
    test("CLAP state restore scans actual output identity and channels", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));
        check(control!=nullptr,"State layout fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(33554432);
        auto source=makeClap(path,48000,0);
        source->setParameter(0,.25);const auto changed=source->saveState();
        auto restored=makeClap(path,48000,0);
        auto ports=restored->outputBusInfo();check(ports.size()==1 && ports[0].id==100 && ports[0].channels==2,"Initial layout mismatch");
        restored->loadState(changed);
        ports=restored->outputBusInfo();check(ports.size()==1 && ports[0].id==200 && ports[0].channels==1,"Restored native layout remained cached");
        std::array<float,512> audio{};
        restored->noteOn(901,440,.8);restored->render(audio.data(),256);
        check(!restored->takeProcessingError(),"Restored mono buffer rejected by SDK");
        check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5f;}),"Restored mono output silent");
        for(int i=0;i<256;++i)near(audio[2*i],audio[2*i+1],1e-7,"Mono main output not duplicated to stereo");
        rejects([&]{restored->loadState(changed);});
        restored->stopProcessing();
        source->setParameter(0,.75);restored->loadState(source->saveState());
        ports=restored->outputBusInfo();check(ports.size()==1 && ports[0].id==100 && ports[0].channels==2,"Repeated restore did not rebuild layout");
        restored->render(audio.data(),256);
        check(!restored->takeProcessingError(),"Restored stereo buffer rejected by SDK");
        for(float value:audio)check(std::isfinite(value),"Restored output not finite");
        restored->stopProcessing();
    });
    test("Actual CLAP auxiliary output reorder preserves identity routes", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(262144|2097152);
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputIds={100,101,102};d.channels[0].pluginOutputRoutes={-1,2,1};d.mixer[1].muted=true;
        AudioEngine engine;engine.prepare(d,out,48000);std::array<float,512> before{},after{};engine.process(before.data(),256);
        near(before[0],.125*Note::velocityPlaybackGain,1e-7,"Initial aux route incorrect");near(before[1],-.25*Note::velocityPlaybackGain,1e-7,"Initial stereo route incorrect");
        control(262144|2097152|1048576);
        auto rescan=reinterpret_cast<bool (*)(unsigned,bool)>(GetProcAddress(module,"cw_test_audio_rescan"));check(rescan(32,true) && engine.takePluginRestartRequest(),"Reorder notification lost");
        engine.prepare(d,out,48000);const auto info=engine.instrument(0)->outputBusInfo();check(info.size()==3 && info[0].id==100 && info[1].id==102 && info[2].id==101,"Fixture did not reorder auxiliary ports");
        engine.process(after.data(),256);for(std::size_t n=0;n<after.size();++n)near(after[n],before[n],1e-7,"Reordered output routed by index");
        auto legacy=d;legacy.channels[0].pluginOutputIds.clear();engine.prepare(legacy,out,48000);engine.process(after.data(),256);near(after[0],.3*Note::velocityPlaybackGain,1e-7,"Fixture swap did not change index signal");near(after[1],.4*Note::velocityPlaybackGain,1e-7,"Fixture index stereo unchanged");
        saveProject(d,out/"reordered-ports.cwv");engine.prepare(loadProject(out/"reordered-ports.cwv"),out,48000);engine.process(after.data(),256);for(std::size_t n=0;n<after.size();++n)near(after[n],before[n],1e-7,"Reopened reordered route differs");
    });
    test("Owned history snapshots preserve undo redo and no-op semantics", [&] {
        History history;auto original=demoDocument();auto next=original;next.patterns[0].notes[0].start=Beat(2);auto owned=original;
        history.commit(std::move(owned),next);auto document=next;check(history.undo(document) && document==original,"Owned commit undo lost source");check(history.redo(document) && document==next,"Owned commit redo lost result");
        auto noop=next;history.commit(std::move(noop),next);check(history.undo(document) && document==original,"Owned no-op added history");
        auto branch=original;branch.bpm=111;auto previous=original;history.commit(std::move(previous),branch);check(!history.redo(branch),"Owned commit retained redo branch");check(history.undo(branch) && branch==original,"Owned branch undo failed");
    });
    test("Recovery writer persists latest snapshot and reports failures", [&] {
        const auto path=out/"background-recovery.cwv";Document last;
        {RecoveryWriter writer;for(int i=0;i<20;++i){last.bpm=100+i;writer.submit(last,path);}writer.flush();check(writer.takeError().empty(),"Recovery save error");check(loadProject(path)==last,"Recovery latest snapshot lost");}
        {RecoveryWriter writer;last.bpm=141;writer.submit(last,path);}check(loadProject(path)==last,"Recovery destructor did not drain");
        const auto parent=out/"recovery-parent-file";{std::ofstream file(parent);file<<"not directory";}
        RecoveryWriter writer;writer.submit(last,parent/"bad.cwv");writer.flush();check(!writer.takeError().empty() && writer.takeError().empty(),"Recovery failure not reported once");writer.submit(last,path);writer.flush();check(writer.takeError().empty() && loadProject(path)==last,"Recovery writer did not recover after failure");
        // Fail only the allocation that formats the diagnostic on the caller.
        writer.submit(last,parent/"bad.cwv");writer.flush();
        probe::Allocations fault;fault.failAt=0;
        std::string diagnostic;
        probe::enter(&fault);
        try{diagnostic=writer.takeError();}catch(...){probe::leave();throw;}
        probe::leave();
        check(fault.allocations>0 && !diagnostic.empty() && writer.takeError().empty(),"Recovery diagnostic allocation failure lost or repeated the error");
        writer.submit(last,path);writer.flush();check(writer.takeError().empty() && loadProject(path)==last,"Recovery failed after diagnostic allocation failure");
    });
    test("Sixteenth plugin output independently routes persists and disables", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(4194304);
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes.assign(16,-1);d.channels[0].pluginOutputRoutes[15]=2;
        for(unsigned id=100;id<116;++id)d.channels[0].pluginOutputIds.push_back(id);
        AudioEngine engine;engine.prepare(d,out,48000);std::array<float,512> audio{};engine.process(audio.data(),256);near(audio[0],.15*Note::velocityPlaybackGain,1e-7,"Output 16 not routed");near(audio[1],-.3*Note::velocityPlaybackGain,1e-7,"Output 16 stereo lost");
        saveProject(d,out/"sixteen-outputs.cwv");check(loadProject(out/"sixteen-outputs.cwv")==d,"Expanded route save lost");
        d.mixer[2].muted=true;engine.prepare(d,out,48000);engine.process(audio.data(),256);check(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Output 16 bypassed mute");
        d.channels[0].pluginOutputRoutes.assign(33,-1);d.channels[0].pluginOutputIds.clear();rejects([&]{validate(d);});
    });
    test("Background CLAP export pumps plugin lifecycle on owner thread", [&] {
        MainThreadTasks tasks;auto d=demoDocument();
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.patterns[0].notes={{newId(),Beat{},Beat(1,4),Pitch{PitchBinding::AbsoluteHz,440,std::nullopt},.8,d.channels[0].id}};
        d.clips[0].length=Beat(1,4);
        const auto target=out/"main-thread-clap-export.wav";std::filesystem::remove(target);
        ExportOptions options{48000,0,WavEncoding::Float32,false,-100,.5,&tasks};
        std::atomic<bool> cancel=false;bool timedOut=false;
        auto render=std::async(std::launch::async,[&]{return exportProject(d,out,target,&cancel,options);});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        std::size_t calls=0;
        while(render.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
            calls+=tasks.pump();if(std::chrono::steady_clock::now()>deadline){timedOut=true;cancel=true;}
        }
        const auto limitReached=render.get();
        check(!timedOut && !limitReached && calls>=3,"Background lifecycle tasks not dispatched");
        check(std::filesystem::file_size(target)>44,"Background plugin WAV missing");
        auto holder=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        check(control!=nullptr,"Dynamic background fixture missing");control(8388608);
        struct ResetBackgroundTail {unsigned (*control)(unsigned);~ResetBackgroundTail(){control(0);}} reset{control};
        const auto dynamic=out/"main-thread-dynamic-tail.wav";std::filesystem::remove(dynamic);
        options.automaticTail=true;
        auto dynamicWork=std::async(std::launch::async,[&]{return exportProject(d,out,dynamic,&cancel,options);});
        const auto dynamicDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(dynamicWork.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
            tasks.pump();if(std::chrono::steady_clock::now()>dynamicDeadline){cancel=true;timedOut=true;}
        }
        check(!dynamicWork.get() && !timedOut,"Batched dynamic tail export failed");
        SF_INFO info{};auto *file=sf_open(dynamic.string().c_str(),SFM_READ,&info);
        check(file!=nullptr,"Batched dynamic tail WAV missing");sf_close(file);
        const auto end=compilePlayback(d,48000).length;
        check(info.frames>=sf_count_t(end+336000) && info.frames<sf_count_t(end+336256),"Batched maintenance truncated growing tail");
    });
    test("Background plugin cancellation and processing failure destroy on owner", [&] {
        MainThreadTasks tasks;auto d=demoDocument();
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto holder=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto count=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_lifecycle"));
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        check(count && control,"Lifecycle exports missing");
        const auto baseline=count(0),destroyed=count(1),wrong=count(2),wrongStops=count(3);
        d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        ExportOptions options{48000,1,WavEncoding::Float32,false,-100,.5,&tasks};
        std::atomic<bool> cancel=false;
        auto run=[&](const std::filesystem::path &target,bool cancelDuringRender){
            std::filesystem::remove(target);auto temporary=target;temporary+=".tmp";std::filesystem::remove(temporary);
            auto work=std::async(std::launch::async,[&]{try{exportProject(d,out,target,&cancel,options);return std::string();}catch(const std::exception &e){return std::string(e.what());}});
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            std::size_t calls=0;bool timedOut=false;
            while(work.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
                calls+=tasks.pump();if(cancelDuringRender && calls>=4)cancel=true;
                if(std::chrono::steady_clock::now()>deadline){cancel=true;timedOut=true;}
            }
            const auto result=work.get();
            check(!timedOut,"Cancellation task timeout");
            check(count(0)==baseline && count(2)==wrong,"Plugin leaked or destroyed off owner thread");
            check(count(3)==wrongStops,"CLAP stop_processing ran off processing thread");
            check(!std::filesystem::exists(temporary),"Failed export temporary retained");
            return result;
        };
        cancel=true;const auto preCancelled=out/"main-thread-pre-cancelled.wav";
        check(run(preCancelled,false)=="Export cancelled" && !std::filesystem::exists(preCancelled),"Queued cancellation not propagated");
        check(count(1)==destroyed,"Cancelled queued prepare still created plugin");cancel=false;
        const auto cancelled=out/"main-thread-cancelled.wav";
        check(run(cancelled,true)=="Export cancelled" && !std::filesystem::exists(cancelled),"Cancellation not propagated/cleaned");
        cancel=false;control(64);
        struct ResetFailurePolicy {unsigned (*control)(unsigned);~ResetFailurePolicy(){control(0);}} reset{control};
        const auto failed=out/"main-thread-failed.wav";
        check(run(failed,false).find("Plugin processing failed")!=std::string::npos && !std::filesystem::exists(failed),"Processing failure not propagated/cleaned");
        control(0);const auto recovered=out/"main-thread-recovered.wav";
        check(run(recovered,false).empty() && std::filesystem::file_size(recovered)>44,"Queue did not recover after failure");
        check(count(1)==destroyed+3,"Owner-thread destruction count wrong");
    });
    test("Automatic export honors declared CLAP tail after silent note end", [&] {
        auto d=demoDocument();
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);
        d.patterns[0].notes={{newId(),Beat{},Beat(1,4),Pitch{PitchBinding::AbsoluteHz,440,std::nullopt},.8,d.channels[0].id}};
        d.clips[0].length=Beat(1,4);
        const auto target=out/"declared-clap-tail.wav";std::filesystem::remove(target);
        check(!exportWav(d,out,target,48000,nullptr,0,WavEncoding::Float32,true),"Declared finite tail falsely hit cap");
        SF_INFO info{};auto *file=sf_open(target.string().c_str(),SFM_READ,&info);
        check(file!=nullptr,"Declared tail WAV missing");sf_close(file);
        const auto end=compilePlayback(d,48000).length;
        check(info.frames>=sf_count_t(end+240000) && info.frames<sf_count_t(end+240256),"Silent window truncated declared five-second tail");
        auto plugin=makeClap(path,48000,0);
        auto module=GetModuleHandleW(path.c_str());
        auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(module,"cw_test_render"));
        check(control!=nullptr,"Tail policy export missing");control(8388608);
        struct ResetTailPolicy {unsigned (*control)(unsigned);~ResetTailPolicy(){control(0);}} reset{control};
        std::array<float,512> block{};
        check(!plugin->takeTailChange(),"Spurious initial tail change");
        for(int i=0;i<100;++i)plugin->render(block.data(),256);
        check(plugin->tailFrames()==336000 && plugin->takeTailChange() && !plugin->takeTailChange(),"Dynamic tail notification/value not consumed once");
        const auto verifyPlaybackTail=[&](const Document &score,std::uint64_t tail){
            auto live=std::make_unique<AudioEngine>();
            live->prepare(score,out,48000,false);
            live->setLoop(false);
            const auto deadline=end+tail+live->latencyFrames();
            for(std::uint64_t rendered=0;rendered<deadline+512;rendered+=256){
                live->process(block.data(),256);
                live->mainThreadTick();
                if(rendered==48128)live->updateMix(score);
                if(rendered+256<=deadline)check(!live->finished(),"Playback stopped at the initial five-second CLAP tail");
            }
            check(live->finished(),"Playback continued past the refreshed finite CLAP tail");
        };
        verifyPlaybackTail(d,336000);
        auto wet=d;
        wet.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        verifyPlaybackTail(wet,2*336000);
        const auto dynamic=out/"dynamic-clap-tail.wav";std::filesystem::remove(dynamic);
        check(!exportWav(d,out,dynamic,48000,nullptr,0,WavEncoding::Float32,true),"Dynamic finite tail hit cap");
        SF_INFO changed{};file=sf_open(dynamic.string().c_str(),SFM_READ,&changed);
        check(file!=nullptr,"Dynamic tail WAV missing");sf_close(file);
        check(changed.frames>=sf_count_t(end+336000) && changed.frames<sf_count_t(end+336256),"Export failed to extend dynamically declared tail");
    });
    test("Automatic export tail waits for release and delay echoes", [&] {
        Document d;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(wav);d.channels[0].sampler.release=.2;
        d.patterns[0].notes={{newId(),Beat{},Beat(1,4),Pitch{PitchBinding::AbsoluteHz,440,std::nullopt},.8,d.channels[0].id}};
        d.clips[0].length=Beat(1,4);
        auto length=[&](const std::filesystem::path &path){SF_INFO info{};auto *f=sf_open(path.string().c_str(),SFM_READ,&info);check(f!=nullptr,"Tail WAV unreadable");sf_close(f);return info.frames;};
        const auto dry=out/"auto-tail-dry.wav",delayed=out/"auto-tail-delay.wav";std::filesystem::remove(dry);std::filesystem::remove(delayed);
        check(!exportWav(d,out,dry,48000,nullptr,0,WavEncoding::Float32,true),"Natural tail falsely reported limit");
        const auto end=compilePlayback(d,48000).length;check(length(dry)>sf_count_t(end+24000) && length(dry)<sf_count_t(end+48000*3),"Automatic tail failed release or bounded silence");
        const auto shortWindow=out/"auto-tail-short-window.wav";std::filesystem::remove(shortWindow);
        check(!exportProject(d,out,shortWindow,nullptr,{48000,0,WavEncoding::Float32,true,-100,.1}),"Custom window falsely hit cap");
        check(length(dry)-length(shortWindow)>=48000*.39,"Custom silence window not propagated");
        for(const auto invalid : {-145.,-19.,std::numeric_limits<double>::quiet_NaN()}){bool rejected=false;try{exportWav(d,out,out/"invalid-tail-options.wav",48000,nullptr,0,WavEncoding::Float32,true,invalid,.5);}catch(const std::invalid_argument &){rejected=true;}check(rejected,"Invalid tail threshold accepted");}
        d.mixer[0].delayEnabled=true;d.mixer[0].delayMs=1000;d.mixer[0].delayFeedback=.5;d.mixer[0].delayMix=.5;
        exportWav(d,out,delayed,48000,nullptr,0,WavEncoding::Float32,true);
        check(length(delayed)>length(dry)+48000*3 && length(delayed)<sf_count_t(end+48000*120),"Automatic tail cut delayed echoes or failed stopping");
        const auto capped=out/"auto-tail-capped.wav";std::filesystem::remove(capped);d.mixer[0].delayMs=2000;d.mixer[0].delayFeedback=.95;
        check(exportProject(d,out,capped,nullptr,{48000,0,WavEncoding::Float32,true}),"Long tail cap not propagated by project export");
        check(length(capped)==sf_count_t(end+48000*120),"Tail cap exported incorrect duration");
    });
    test("Real Melodyne effect project save restores edited parameter and audio", [&] {
        const std::filesystem::path path=L"C:/Program Files/Common Files/VST3/Celemony/Melodyne/Melodyne.vst3";
        if(!std::filesystem::exists(path)){std::cout<<"SKIP local Melodyne effect project roundtrip\n";return;}
        Document document;document.masterGain=1;document.channels[0].kind="sampler";document.channels[0].asset=pathToUtf8(wav);
        document.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440,std::nullopt},.8,document.channels[0].id}};
        document.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine original;original.prepare(document,out,48000,true);
        original.effect(0,0)->setParameter(2,.25);std::array<float,512> settle{};original.process(settle.data(),256);original.mainThreadTick();
        original.captureStates(document);check(document.mixer[0].effects[0].state.starts_with("cwv-plugin-state:"),"Effect snapshot not captured");
        saveProject(document,out/"melodyne-effect-project.cwv");const auto reopened=loadProject(out/"melodyne-effect-project.cwv");check(reopened==document,"Melodyne project musical data changed");
        AudioEngine restored;restored.prepare(reopened,out,48000,true);
        const auto parameters=restored.effect(0,0)->parameters();const auto volume=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.id==2;});check(volume!=parameters.end(),"Melodyne Volume missing");near(volume->value,.25,1e-5,"Melodyne effect Volume lost through project reopen");
        original.seek(0);std::vector<float> reference(8192),result(8192);original.process(reference.data(),4096);restored.process(result.data(),4096);
        double peak=0;for(std::size_t i=0;i<result.size();++i){check(std::isfinite(result[i]),"Melodyne effect nonfinite audio");near(result[i],reference[i],1e-6,"Melodyne reopened effect audio differs");peak=std::max(peak,std::abs(double(result[i])));}check(peak>1e-5,"Melodyne project effect audio silent");
        check(!original.takePluginProcessingError() && !restored.takePluginProcessingError(),"Melodyne effect processing failed");
    });
    test("Real Melodyne effect automation keeps the running instance across loop edits", [&] {
        const std::filesystem::path path=L"C:/Program Files/Common Files/VST3/Celemony/Melodyne/Melodyne.vst3";
        if(!std::filesystem::exists(path)){std::cout<<"SKIP local Melodyne loop automation\n";return;}
        Document baseline;baseline.bpm=120;baseline.tempo.clear();baseline.masterGain=1;
        baseline.loopRange=true;baseline.loopStart=Beat(1,4);baseline.loopEnd=Beat(2);
        auto &source=baseline.channels[0];
        source.kind="sampler";source.asset=pathToUtf8(wav);source.mixer=2;
        source.sampler.loop=true;source.sampler.attack=source.sampler.decay=source.sampler.release=0;
        baseline.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},.6,source.id}};
        baseline.clips[0].length=Beat(4);
        baseline.mixer[2].limiterEnabled=true;baseline.mixer[2].limiterLookaheadMs=10.0625;
        const auto id=newId();
        baseline.mixer[0].effects={{id,pathToUtf8(path),{},0,true}};
        baseline.automation={{newId(),id,"plugin:2",true,true,{{newId(),Beat{},.25}}}};
        auto updated=baseline;updated.automation[0].points[0].value=.8;
        auto removed=baseline;removed.automation.clear();
        constexpr unsigned boundary=48000,period=42000,length=boundary+2*period;
        const auto bin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path();
        for(bool isolated:{false,true}){
            const auto worker=isolated?bin/"Centweave.exe":std::filesystem::path{};
            const auto bridge=PluginRenderPipeline::latencyForDevice(512,512,48000,48000);
            auto render=[&](const Document &d,unsigned end,bool change){
                auto engine=std::make_unique<AudioEngine>();
                engine->setLoop(true);engine->prepare(d,out,48000,false,worker,bridge);engine->setMidiLoopRecording(true);
                auto *fx=engine->effect(0,0);
                check(fx && fx->supportsParameterAutomation(2) && engine->effectInputLatencyFrames(0,0)==483,"Melodyne Volume or delayed graph unavailable");
                check(engine->latencyFrames()<period/4,"Melodyne latency exceeds the reference window");
                engine->rememberEffectManualParameter(0,0,2,.25);
                std::vector<float> pcm(end*2);unsigned cursor=0;
                auto advance=[&](unsigned limit){while(cursor<limit){
                    const auto count=std::min(256u,limit-cursor);
                    engine->process(pcm.data()+cursor*2,count);engine->mainThreadTick();
                    check(!engine->takePluginProcessingError(),engine->processingErrorReason());
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    cursor+=count;
                }};
                if(change){
                    advance(boundary);check(engine->queuePlaybackUpdate(baseline,updated,true),"Melodyne Volume replacement rejected");
                    advance(boundary+period);check(!engine->playbackUpdatePending(),"Melodyne replacement did not retire");
                    check(engine->queuePlaybackUpdate(updated,removed,true),"Melodyne Volume withdrawal rejected");
                }
                advance(end);engine->stopProcessing();
                check(engine->effect(0,0)==fx && !engine->playbackUpdatePending() && !engine->takePlanRejection(),"Melodyne loop update failed or changed instance");
                return pcm;
            };
            const auto actual=render(baseline,length,true);
            const auto low=render(baseline,length,false),high=render(updated,boundary+period,false);
            double maxError=0,contrast=0;
            // Vendor smoothing and state can span the seam. Compare settled
            // regions against independent fixed-curve instances.
            for(unsigned pass=0;pass<3;++pass){
                const auto begin=(pass?boundary+(pass-1)*period:0)+period/2;
                const auto &expected=pass==1?high:low;
                for(unsigned frame=begin;frame<begin+4096;++frame)for(unsigned channel=0;channel<2;++channel){
                    const auto sample=frame*2+channel;
                    check(std::isfinite(actual[sample]) && std::isfinite(expected[sample]),"Melodyne produced nonfinite audio");
                    const auto error=std::abs(double(actual[sample])-expected[sample]);maxError=std::max(maxError,error);
                    near(actual[sample],expected[sample],2e-5,"Melodyne loop Volume differs from settled reference");
                    if(pass==1)contrast=std::max(contrast,std::abs(double(high[sample])-low[sample]));
                }
            }
            double seamPeak=0;
            for(const auto edge:{boundary,boundary+period})for(unsigned frame=edge;frame<edge+4096;++frame)
                for(unsigned channel=0;channel<2;++channel){
                    const auto value=actual[frame*2+channel];
                    check(std::isfinite(value),"Melodyne loop seam produced nonfinite audio");
                    seamPeak=std::max(seamPeak,double(std::abs(value)));
                    if(contrast<=1e-3)near(value,low[frame*2+channel],2e-5,"Melodyne pass-through changed at a loop seam");
                }
            check(seamPeak>1e-3,"Melodyne loop seam was silent");
            std::cout<<"MELODYNE_LOOP isolated="<<isolated<<" samples="<<3*4096*2<<" maxError="<<maxError<<" contrast="<<contrast<<" audibleVolume="<<(contrast>1e-3)<<" seamPeak="<<seamPeak<<'\n';
        }
    });
    test("Real GB DrumBox sixteen outputs route audio to selected insert", [&] {
        const std::filesystem::path path=L"C:/Program Files/Common Files/VST3/GB DrumBox/GB DrumBox.vst3";
        if(!std::filesystem::exists(path)){std::cout<<"SKIP local GB DrumBox sixteen-output audio\n";return;}
        Document d;d.masterGain=1;d.channels[0].kind="vst3";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes.assign(16,-1);d.channels[0].pluginOutputRoutes[0]=2;
        d.patterns[0].notes={{newId(),Beat{},Beat(1),Pitch{PitchBinding::AbsoluteHz,standardHz(36),std::nullopt},.8,d.channels[0].id}};
        AudioEngine engine;engine.prepare(d,out,48000);std::vector<float> audio(65536);engine.process(audio.data(),32768);double peak=0;for(float value:audio){check(std::isfinite(value),"DrumBox nonfinite audio");peak=std::max(peak,std::abs(double(value)));}check(peak>1e-5,"DrumBox routed drum silent");
        saveProject(d,out/"drumbox-sixteen.cwv");check(loadProject(out/"drumbox-sixteen.cwv")==d,"DrumBox routes persistence lost");
        for(int key: {36,38,40,42,44,46,47,37,39}){
            d.patterns[0].notes[0].pitch.value=standardHz(key);engine.prepare(d,out,48000);engine.process(audio.data(),32768);
            double keyPeak=0;for(float value:audio){check(std::isfinite(value),"DrumBox key matrix nonfinite");keyPeak=std::max(keyPeak,std::abs(double(value)));}
            const bool mapped=key!=37 && key!=39;check(mapped?keyPeak>1e-5:keyPeak==0,"DrumBox default note matrix differs");
        }
        d.patterns[0].notes[0].pitch.value=standardHz(36);
        d.mixer[2].muted=true;engine.prepare(d,out,48000);engine.process(audio.data(),32768);check(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"DrumBox independent insert mute failed");
    });
    test("Multi-output plugin latency compensation aligns distinct insert chains", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto seed=makeClap(path,48000,0);auto control=reinterpret_cast<unsigned (*)(unsigned)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_render"));check(control!=nullptr,"Multi-output PDC fixture missing");
        struct Reset{unsigned (*f)(unsigned);~Reset(){f(0);}}reset{control};control(262144|524288);
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginOutputRoutes={1,2};
        d.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{},1,d.channels[0].id}};
        d.mixer[2].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine a,b;a.prepare(d,out,48000);b.prepare(d,out,48000);check(a.latencyFrames()==128,"Multi-output chain latency wrong");
        std::array<float,4096> x{},y{};a.process(x.data(),2048);
        for(int at=0;at<2048;at+=37)b.process(y.data()+2*at,std::min(37,2048-at));
        for(int n=0;n<2048;++n){const double expected=n<128?0:.1375*Note::velocityPlaybackGain*std::sin(2*std::numbers::pi*440*(n-128)/48000);
            near(x[2*n],expected,1e-6,"Output paths not latency aligned");near(x[2*n+1],expected,1e-6,"Output PDC stereo mismatch");near(x[2*n],y[2*n],1e-6,"Output PDC depends on callback size");}
        d.channels[0].pluginOutputRoutes={0,2};a.prepare(d,out,48000);a.process(y.data(),2048);
        for(std::size_t n=0;n<x.size();++n)near(x[n],y[n],1e-6,"Direct Master output bypassed PDC");
    });
    test("CLAP thread-check distinguishes main worker and processing scopes", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto plugin=makeClap(path,48000,0);
        auto query=reinterpret_cast<unsigned (*)()>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_threads"));
        check(query && query()==1,"CLAP main thread query failed");
        unsigned workerStatus=99;std::thread worker([&]{workerStatus=query();});worker.join();
        check(workerStatus==0,"CLAP unrelated worker marked audio/main");
        std::array<float,512> audio{};std::thread renderer([&]{plugin->render(audio.data(),256);workerStatus=query();});renderer.join();
        check(workerStatus==4 && query()==5,"CLAP processing scope or cleanup failed");
        plugin->render(audio.data(),256);check(query()==5,"CLAP main-thread offline processing scope failed");
    });
    test("Effect-chain restart notification preserves state through rebuild", [&] {
        auto path=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto d=demoDocument();d.mixer[0].effects.push_back({newId(),pathToUtf8(path),{},0,true});
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);
        auto request=reinterpret_cast<bool (*)(bool)>(GetProcAddress(GetModuleHandleW(path.c_str()),"cw_test_restart"));
        check(request!=nullptr && !engine.takePluginRestartRequest(),"Effect fixture invalid");
        engine.effect(0,0)->setParameter(0,.73);std::array<float,512> audio{};engine.process(audio.data(),256);
        check(request(false) && engine.takePluginRestartRequest() && !engine.takePluginRestartRequest(),"Effect restart not forwarded");
        engine.captureStates(d);check(!d.mixer[0].effects[0].state.empty(),"Effect state missing");
        engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);
        near(engine.effect(0,0)->parameters()[0].value,.73,1e-12,"Effect state lost on rebuild");
        check(engine.latencyFrames()==64 && !engine.takePluginRestartRequest(),"Effect rebuild latency or restart loop");
    });
    test("CLAP actual module microtonal expression params state and effect audio", [&] {
        auto path = std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path() /
                    "CentweaveTestSynth.clap";
        auto plugin = makeClap(path, 48000, 0);
        check(plugin->noteOn(1, 564.707394927678, .8), "CLAP note on");
        std::vector<float> audio(96000);
        for (int offset = 0; offset < 48000; offset += 256)
            plugin->render(audio.data() + offset * 2, std::min(256, 48000 - offset));
        check(std::abs(1200 * std::log2(frequency(audio) / 564.707394927678)) < .1,
              "CLAP per note tuning");
        check(plugin->noteOn(2, 560, .8) && plugin->logicalVoices() == 2, "CLAP same-key voices");
        plugin->noteOff(1);
        check(plugin->logicalVoices() == 1, "CLAP independent off");
        plugin->silence();
        plugin->setParameter(0, .25);
        std::array<float, 512> input, output;
        input.fill(.8f);
        plugin->setAudioInput(input.data());
        plugin->render(output.data(), 256);
        near(output.back(), .2, 1e-6, "CLAP effect input and param event");
        auto state = plugin->saveState();
        check(!state.empty(), "CLAP state missing");
        auto restored = makePlugin(path, 48000, 0, encodePluginState(state));
        near(restored->parameters()[0].value, .25, 1e-12, "CLAP state restore");
        auto d = demoDocument();
        d.channels[0].kind = "clap";
        d.channels[0].asset = pathToUtf8(path);
        d.channels[0].pluginState = encodePluginState(state);
        d.mixer[1].effects.push_back(
            {newId(), pathToUtf8(path), encodePluginState(state), 0, true});
        saveProject(d, out / "plugin.cwv");
        check(loadProject(out / "plugin.cwv") == d, "Plugin opaque states roundtrip");
        AudioEngine engine;
        engine.prepare(d, std::filesystem::path(CW_SOURCE_DIR), 48000);
        engine.process(output.data(), 256);
        check(engine.peak() > 1e-5, "Hosted plugin engine output");
        engine.captureStates(d);
    });
    test("VST3 real parameter changes report dirty and reject invalid edits", [&] {
        auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP VST3 dirty integration: module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);auto params=plugin->parameters();check(!params.empty(),"VST3 dirty parameters missing");
        plugin->takeStateDirty();auto before=plugin->saveState();
        plugin->setParameter(params[0].id,std::numeric_limits<double>::quiet_NaN());plugin->setParameter(0xffffffff,.5);plugin->setParameter(params[0].id,1.5);
        check(!plugin->takeStateDirty() && plugin->saveState()==before,"Invalid edit changed state or dirty flag");
        plugin->setParameter(params[0].id,.8);
        check(plugin->takeStateDirty() && !plugin->takeStateDirty(),"VST3 dirty notification missing or repeated");
        auto state=plugin->saveState();auto restored=makeVst3(path,48000,0);restored->loadState(state);
        near(restored->parameters()[0].value,plugin->parameters()[0].value,1e-6,"Dirty VST3 state lost on save");
    });
    test("VST3 local RasterTone immediate parameter save preserves pending notes", [&] {
        auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP VST3 immediate save: module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);auto params=plugin->parameters();check(!params.empty(),"VST3 immediate save parameters missing");
        const auto before=plugin->saveState();
        const auto id=params.front().id;plugin->setParameter(id,.2);plugin->setParameter(id,.8);
        check(plugin->noteOn(1,440,.8),"VST3 pending note refused");
        auto state=plugin->saveState();check(plugin->logicalVoices()==1,"VST3 save consumed pending note");
        auto component=[](const std::vector<std::uint8_t> &blob) {
            check(blob.size()>=4,"VST3 state header truncated");std::uint32_t size=0;
            for(int i=0;i<4;++i)size|=std::uint32_t(blob[i])<<(8*i);
            check(size<=blob.size()-4,"VST3 component state truncated");
            return std::vector<std::uint8_t>(blob.begin()+4,blob.begin()+4+size);
        };
        check(component(before)!=component(state),"VST3 processor component retained stale state");
        auto restored=makeVst3(path,48000,0);restored->loadState(state);
        const auto actual=plugin->parameters().front().value;
        near(restored->parameters().front().value,actual,1e-6,"VST3 restored stale parameter");
        check(actual>.5,"VST3 queued latest parameter not applied");
        std::array<float,512> audio{};float peak=0;
        for(int i=0;i<16;++i){plugin->render(audio.data(),256);for(float x:audio){check(std::isfinite(x),"VST3 immediate-save nonfinite audio");peak=std::max(peak,std::abs(x));}}
        check(peak>1e-5,"VST3 save lost pending note audio");
    });
    test("VST3 local RasterTone offline render and return to realtime", [&] {
        auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP VST3 offline integration: module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);auto params=plugin->parameters();
        plugin->setOfflineRender(true);
        check(plugin->noteOn(1,440,.8),"Offline VST3 note rejected");
        std::array<float,512> audio{};float peak=0;
        for(int i=0;i<32;++i){plugin->render(audio.data(),256);for(float x:audio){check(std::isfinite(x),"Offline VST3 nonfinite audio");peak=std::max(peak,std::abs(x));}}
        check(peak>1e-5,"Offline VST3 silent");plugin->silence();plugin->setOfflineRender(false);
        auto restored=plugin->parameters();check(restored.size()==params.size(),"Render switch lost parameters");
        for(std::size_t i=0;i<params.size();++i) near(restored[i].value,params[i].value,1e-12,"Render switch changed parameter");
        check(plugin->noteOn(2,440,.8),"Realtime return note rejected");peak=0;
        for(int i=0;i<32;++i){plugin->render(audio.data(),256);for(float x:audio)peak=std::max(peak,std::abs(x));}
        check(peak>1e-5,"Realtime return silent");
        auto d=demoDocument();d.channels[0].kind="vst3";d.channels[0].asset=pathToUtf8(path);
        std::filesystem::remove(out/"vst3-offline.wav");
        exportWav(d,std::filesystem::path(CW_SOURCE_DIR),out/"vst3-offline.wav",48000,nullptr,0);
        check(std::filesystem::file_size(out/"vst3-offline.wav")>44,"VST3 offline WAV missing");
    });
    test("Real RasterTone VST3 background export matches synchronous audio", [&] {
        auto path=cw::raster_fixture::externalInstrument();
        if(!std::filesystem::exists(path)){std::cout<<"SKIP real VST3 background export: module unavailable\n";return;}
        auto d=demoDocument();d.channels[0].kind="vst3";d.channels[0].asset=pathToUtf8(path);
        d.patterns[0].notes={{newId(),Beat{},Beat(1,4),Pitch{PitchBinding::AbsoluteHz,440,std::nullopt},.8,d.channels[0].id}};
        d.clips[0].length=Beat(1,4);
        const auto sync=out/"raster-vst3-sync.wav",background=out/"raster-vst3-background.wav";
        std::filesystem::remove(sync);std::filesystem::remove(background);
        ExportOptions options{48000,0,WavEncoding::Float32};
        exportProject(d,out,sync,nullptr,options);
        MainThreadTasks tasks;options.mainThreadTasks=&tasks;
        std::atomic<bool> cancel=false;bool timedOut=false;
        auto work=std::async(std::launch::async,[&]{return exportProject(d,out,background,&cancel,options);});
        const auto started=std::chrono::steady_clock::now(),deadline=started+std::chrono::seconds(10);
        std::size_t calls=0;
        while(work.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready){
            calls+=tasks.pump();if(std::chrono::steady_clock::now()>deadline){cancel=true;timedOut=true;}
        }
        check(!work.get() && !timedOut && calls>=3,"Real VST3 background lifecycle failed");
        auto read=[&](const std::filesystem::path &file){
            SF_INFO info{};auto *handle=sf_open(file.string().c_str(),SFM_READ,&info);check(handle!=nullptr,"Real VST3 output unreadable");
            std::vector<float> audio(std::size_t(info.frames)*info.channels);
            const auto frames=sf_readf_float(handle,audio.data(),info.frames);sf_close(handle);
            check(frames==info.frames && info.channels==2,"Real VST3 output incomplete");return audio;
        };
        const auto reference=read(sync),actual=read(background);
        check(reference.size()==actual.size(),"Real VST3 background duration changed");
        double error=0,peak=0;
        for(std::size_t i=0;i<actual.size();++i){check(std::isfinite(actual[i]) && std::isfinite(reference[i]),"Real VST3 nonfinite output");error=std::max(error,std::abs(double(actual[i])-reference[i]));peak=std::max(peak,std::abs(double(actual[i])));}
        nlohmann::json report{{"plugin",pathToUtf8(path)},{"sampleRate",48000},{"frames",actual.size()/2},{"peak",peak},{"maxAudioError",error},{"mainTasks",calls},{"elapsedMs",std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count()}};
        std::ofstream(out/"raster-background-export.json")<<report.dump(2);
        check(peak>1e-5 && error<=1e-6,"Real VST3 background audio differs");
        check(calls<=7,"Short VST3 export still dispatches per audio block");
    });
    test("Mapped VST3 wheels can bend held voices independently after centered attacks", [&] {
        const std::filesystem::path installed="C:/Program Files/Common Files/VST3";
        for(const auto &path:{installed/"RasterTone.vst3",installed/"Magical8bitPlug2/Magical8bitPlug2.vst3"}){
            if(!std::filesystem::exists(path)){std::cout<<"SKIP held pitch probe: "<<path<<'\n';continue;}
            auto plugin=makePlugin(path,48000,0,{});
            plugin->setOfflineRender(true);
            // Playing on each source in turn must not exhaust the wheel pool.
            std::array<float,512> scratch{};
            for(unsigned ch=1;ch<16;++ch){
                check(plugin->noteOnMidiChannel(ch,330,.6,ch),"VST3 source note rejected");
                plugin->render(scratch.data(),256);
                check(plugin->sendMidiCC({ch,64,127}),"VST3 sustain rejected");
                plugin->noteOff(ch);
                plugin->render(scratch.data(),256);
                check(plugin->sendMidiCC({ch,64,0}),"VST3 sustain release rejected");
                plugin->render(scratch.data(),256);
            }
            plugin->silence();
            for(int i=0;i<250;++i)plugin->render(scratch.data(),256);
            // Imported tracks may use any MIDI source channel, not just channel 1.
            const auto report=probePluginPitch(*plugin,3);
            check(report.at("observedResponse")=="independent","VST3 tuning lost on MIDI channel 4");
            std::ofstream(out/(path.stem().string()+"-held.json"))<<report.dump(2);
            check(report.at("heldResponse")=="independent","Held VST3 voices did not follow opposite bends");
            check(!plugin->logicalVoices(),"Held pitch probe retained notes after release");
        }
    });
    pluginPitchTests();
    pluginDirectPlaybackTests();
    test("Real plugin chords keep independent tuning in either attack order", [&] {
        const std::filesystem::path installed="C:/Program Files/Common Files/VST3";
        for(const auto &path:{
            std::filesystem::path(CW_SOURCE_DIR)/"bin/resources/preset-plugins/windows-x64/ChiptuneSynth.clap",
            installed/"FAMISYNTH-II/into VST3 folder/FAMISYNTH-II/FAMISYNTH-II.vst3",
            installed/"Magical8bitPlug2/Magical8bitPlug2.dll"}){
            if(!std::filesystem::exists(path)){std::cout<<"SKIP chord probe: "<<path<<'\n';continue;}
            auto plugin=makePlugin(path,48000,0,{});
            plugin->setOfflineRender(true);
            const auto report=probePluginPitch(*plugin);
            std::ofstream(out/(path.stem().string()+"-chords.json"))<<report.dump(2);
            check(report.at("observedResponse")=="independent","Chord tuning changed with attack order");
            const auto &cases=report.at("measurements");
            for(int i=0;i<4;++i)for(int j=0;j<3;++j){
                const auto &et=cases.at(i+5).at("voices").at(j);
                const auto &ji=cases.at(i+9).at("voices").at(j);
                const double measured=ji.at("measuredCents").get<double>()-et.at("measuredCents").get<double>();
                near(measured,ji.at("targetCents").get<double>(),path.extension()==".vst3"?1.6:.25,
                     "JI chord offset differs from the 12-EDO reference");
            }
            check(!plugin->logicalVoices(),"Tuning parts retained held notes after release");
        }
    });
    test("VST3 performance bends stay out of export snapshots", [&] {
        const auto path=std::filesystem::path(L"C:/Program Files/Common Files/VST3/FAMISYNTH-II/into VST3 folder/FAMISYNTH-II/FAMISYNTH-II.vst3");
        if(!std::filesystem::exists(path)){std::cout<<"SKIP FAMISYNTH-II wheel snapshot: installed module unavailable\n";return;}
        auto plugin=makePlugin(path,48000,0,{});
        // In this version parameter 3 is the preset's range, 10129 its MIDI pitch wheel.
        const auto savedValue=[&](unsigned id){
            constexpr std::string_view prefix="cwv-plugin-state:";
            const auto state=captureSuspendedProjectPluginState(*plugin);
            check(state.starts_with(prefix),"Missing VST3 project snapshot");
            const auto saved=nlohmann::json::parse(state.substr(prefix.size()));
            for(const auto &p:saved.at("parameters"))
                if(p.at("id")==id)return p.at("value").get<double>();
            throw std::runtime_error("Missing FAMISYNTH-II pitch parameter");
        };
        const auto initialWheel=savedValue(10129);
        const auto range=plugin->applyProjectParameter(3,2./12);
        check(range.has_value(),"VST3 bend range edit rejected");
        plugin->flushRestoredParameterEdits();
        std::array<float,512> audio{};
        check(plugin->noteOn(1,440,.75),"VST3 snapshot probe rejected");
        plugin->render(audio.data(),256);
        plugin->setPitch(1,440*std::exp2(-50./1200));
        plugin->render(audio.data(),256);
        plugin->noteOff(1);
        plugin->render(audio.data(),256);
        plugin->stopProcessing();
        plugin->mainThreadTick();
        check(!plugin->takeProcessingError(),"VST3 wheel snapshot processing failed");
        near(savedValue(3),*range,1e-6,"Export lost the authored bend range");
        near(savedValue(10129),initialWheel,1e-6,"Export captured a performance pitch wheel as part of the preset");
    });
    test("Real FAMISYNTH-II processing lifecycle and restored audio", [&] {
        const auto path=std::filesystem::path(L"C:/Program Files/Common Files/VST3/FAMISYNTH-II/into VST3 folder/FAMISYNTH-II/FAMISYNTH-II.vst3");
        if(!std::filesystem::exists(path)){std::cout<<"SKIP FAMISYNTH-II lifecycle: installed module unavailable\n";return;}
        auto plugin=makeVst3(path,48000,0);
        nlohmann::json stages=nlohmann::json::array();std::uint64_t note=0;
        auto verifyAudio=[&](const char *stage){
            plugin->silence();plugin->stopProcessing();
            check(!plugin->takeProcessingError(),"FAMISYNTH-II stop notification failed");
            check(plugin->noteOn(++note,440,.8),"FAMISYNTH-II note rejected");
            std::array<float,512> audio{};double peak=0;
            for(int block=0;block<64;++block){
                plugin->render(audio.data(),256);
                check(!plugin->takeProcessingError(),"FAMISYNTH-II resume/process failed");
                for(auto value:audio){check(std::isfinite(value),"FAMISYNTH-II nonfinite audio");peak=std::max(peak,std::abs(double(value)));}
            }
            check(peak>1e-5,"FAMISYNTH-II lifecycle stage silent");
            stages.push_back({{"stage",stage},{"peak",peak}});
        };
        verifyAudio("realtime stop/resume");
        plugin->setOfflineRender(true);verifyAudio("offline stop/resume");
        plugin->setOfflineRender(false);verifyAudio("return to realtime");
        const auto saved=plugin->saveState();check(!saved.empty(),"FAMISYNTH-II state empty");
        plugin->loadState(saved);verifyAudio("state restore then stop/resume");
        std::ofstream(out/"famisynth-processing-lifecycle.json")<<nlohmann::json({{"plugin",pathToUtf8(path)},{"sampleRate",48000},{"framesPerStage",16384},{"stages",stages}}).dump(2);
    });
#ifdef _WIN32
    test("VST3 bundle lookup ignores directories and accepts mixed-case extensions", [&] {
        const auto bundle=out/(newId()+".vst3");
        const auto folder=bundle/"Contents/x86_64-win";
        std::filesystem::create_directories(folder/"a.vst3");
        rejects([&]{vst3ModuleBinary(bundle);});
        const auto module=folder/"different.VsT3";
        std::ofstream(module).put('x');
        check(vst3ModuleBinary(bundle)==module,"Mixed-case VST3 module missing");
        const auto named=folder/bundle.filename();
        std::ofstream(named).put('y');
        check(vst3ModuleBinary(bundle)==named,"Named module not preferred");
    });
#endif
    test("VST3 local RasterTone module audio and state", [&] {
        auto path = cw::raster_fixture::externalInstrument();
        if (!std::filesystem::exists(path)) {
            std::cout << "SKIP local VST3 integration: source module unavailable\n";
            return;
        }
        auto bundle = out / "RasterBundle.vst3";
        std::filesystem::create_directories(bundle / "Contents/x86_64-win");
        std::filesystem::copy_file(path, bundle / "Contents/x86_64-win/RasterTone.vst3",
                                   std::filesystem::copy_options::overwrite_existing);
        auto bundled = makeVst3(bundle, 48000, 0);
        bundled->setOfflineRender(true);
        check(!bundled->showEditor(),"Offline VST3 instance opened native editor");
        bundled->mainThreadTick();
        bundled->setOfflineRender(false);
        check(!bundled->parameters().empty(), "VST3 bundle loading");
        bundled.reset();
        auto plugin = makeVst3(path, 48000, 0);
        check(plugin->noteOn(1, 440, .8), "VST3 note on");
        std::array<float, 512> block{};
        float peak = 0;
        for (int i = 0; i < 100; ++i) {
            plugin->render(block.data(), 256);
            for (auto x : block)
                peak = std::max(peak, std::abs(x));
        }
        check(peak > 1e-5, "VST3 real instrument silent");
        check(!plugin->parameters().empty(), "VST3 controller parameters unavailable");
        auto state = plugin->saveState();
        check(!state.empty(), "VST3 state save");
        plugin->loadState(state);
        plugin->noteOff(1);
        plugin->render(block.data(), 256);
    });
    test("Arrangement clips mute loop hold and sample phase seek", [&] {
        auto d = demoDocument();
        d.clips.push_back({newId(), d.patterns[0].id, Beat(8), Beat(8), 2, false});
        auto plan = compilePlayback(d, 48000);
        check(plan.length == 384000 && plan.events.size() == 24, "Two arranged pattern instances");
        d.clips[1].muted = true;
        check(compilePlayback(d, 48000).events.size() == 12, "Muted clip still scheduled");
        d.loopRange = true;
        d.loopStart = Beat(1, 2);
        d.loopEnd = Beat(3, 2);
        plan = compilePlayback(d, 48000);
        check(plan.loopStart == 12000 && plan.loopEnd == 36000 && !plan.loopHeld.empty(),
              "Loop held voices not precompiled");
        saveProject(d, out / "arrangement.cwv");
        check(loadProject(out / "arrangement.cwv") == d, "Arrangement loop/row/mute roundtrip");
        AudioEngine engine;
        engine.prepare(d, std::filesystem::path(CW_SOURCE_DIR), 48000);
        engine.setLoop(true);
        std::vector<float> block(96000);
        engine.process(block.data(), 48000);
        check(engine.position() >= 12000 && engine.position() < 36000, "Loop range position");
        SamplerSettings settings;
        settings.attack = settings.decay = settings.release = 0;
        SamplerInstrument sampler(wav, 48000, settings);
        check(sampler.seekNote(1, 440, .8, .125), "Sample offset seek");
        std::array<float, 512> segment;
        sampler.render(segment.data(), 256);
        auto asset = SampleAsset::load(wav);
        double error = 0;
        for (int i = 0; i < 256; ++i)
            error = std::max(error,
                             double(std::abs(segment[2 * i] - .8f * asset.stereo[2 * (6000 + i)])));
        check(error < 1e-6, "Audio clip seek restarts beginning");
    });
    test("Stereo delay timing feedback persistence and export cancellation", [&] {
        BusEffects effects;
        effects.prepare(48000);
        MixerStrip strip;
        strip.delayEnabled = true;
        strip.delayMs = 100;
        strip.delayFeedback = .5;
        strip.delayMix = .2;
        effects.update(strip);
        std::vector<float> audio(24000);
        audio[0] = audio[1] = 1;
        effects.delay(audio.data(), 12000);
        near(audio[0], .8, 1e-6, "Delay dry signal");
        near(audio[9600], .2, 1e-6, "100ms echo");
        near(audio[19200], .1, 1e-6, "Feedback repeat");
        auto d = demoDocument();
        d.mixer[1] = strip;
        saveProject(d, out / "delay.cwv");
        check(loadProject(out / "delay.cwv") == d, "Delay state roundtrip");
        std::atomic<bool> cancel{true};
        auto target = out / "cancel.wav";
        std::filesystem::remove(target);
        rejects(
            [&] { exportWav(d, std::filesystem::path(CW_SOURCE_DIR), target, 48000, &cancel); });
        check(!std::filesystem::exists(target) &&
                  !std::filesystem::exists(target.string() + ".tmp"),
              "Cancelled export leaves partial output");
    });
    test("Plugin latency compensation aligns parallel insert paths", [&] {
        LatencyDelay delay;
        delay.prepare(64);
        std::array<float, 256> pulse{};
        pulse[0] = pulse[1] = 1;
        delay.process(pulse.data(), 128);
        near(pulse[0], 0, 0, "PDC early output");
        near(pulse[128], 1, 0, "PDC sample delay");
        auto pluginPath = std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path() /
                          "CentweaveTestSynth.clap";
        auto d = Document{};
        d.masterGain = 1;
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(wav);
        d.channels[0].sampler.attack = d.channels[0].sampler.decay = 0;
        d.channels[0].mixer = 1;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(1), Pitch{}, 1, d.channels[0].id}};
        auto other = d.channels[0];
        other.id = newId();
        other.mixer = 2;
        d.channels.push_back(other);
        auto note = d.patterns[0].notes[0];
        note.id = newId();
        note.channelId = other.id;
        d.patterns[0].notes.push_back(note);
        d.mixer[2].effects.push_back({newId(), pathToUtf8(pluginPath), {}, 0, true});
        AudioEngine engine;
        engine.prepare(d, std::filesystem::path(CW_SOURCE_DIR), 48000);
        check(engine.latencyFrames() == 64, "CLAP reported latency not used");
        std::array<float, 512> audio;
        engine.process(audio.data(), 256);
        auto sample = SampleAsset::load(wav);
        double error = 0;
        for (int i = 0; i < 256; ++i) {
            double expected = i < 64 ? 0 : sample.stereo[2 * (i - 64)] * 1.5 * Note::velocityPlaybackGain;
            error = std::max(error, std::abs(audio[2 * i] - expected));
        }
        check(error < 1e-6, "Parallel inserts not latency aligned");
    });

    test("Automation interpolation validation and versioned roundtrip", [&] {
        auto d = demoDocument();
        d.automation = {{newId(),
                         d.channels[0].id,
                         "gainDb",
                         true,
                         false,
                         {{newId(), Beat{}, 0}, {newId(), Beat(2), -24}}}};
        auto curve = compilePlayback(d, 48000).automation[0][0];
        near(curve.valueAt(-1, 123), 0, 0, "Automation pre-roll hold");
        near(curve.valueAt(24000, 123), -12, 1e-12, "dB-linear automation");
        near(curve.valueAt(60000, 123), -24, 0, "Automation post-roll hold");
        d.automation[0].step = true;
        curve = compilePlayback(d, 48000).automation[0][0];
        near(curve.valueAt(47999, 123), 0, 0, "Step changed early");
        near(curve.valueAt(48000, 123), -24, 0, "Step breakpoint inaccurate");
        saveProject(d, out / "automation.cwv");
        check(loadProject(out / "automation.cwv") == d, "Automation roundtrip loss");
        auto invalid = d;
        invalid.automation[0].points[1].at = Beat{};
        rejects([&] { validate(invalid); });
        invalid = d;
        invalid.automation[0].channelId = "missing";
        rejects([&] { validate(invalid); });
        invalid = d;
        invalid.automation[0].points[0].value = std::numeric_limits<double>::infinity();
        rejects([&] { validate(invalid); });
        invalid = d;
        auto copy = d.automation[0];
        copy.id = newId();
        invalid.automation.push_back(copy);
        rejects([&] { validate(invalid); });
        d.automation[0].enabled = false;
        check(compilePlayback(d, 48000).automation[0][0].points.empty(), "Disabled lane compiled");
    });
    test("Automation sample-level gain pan seek loop and offline equivalence", [&] {
        auto path = out / "automation-constant.wav";
        SF_INFO info{};
        info.samplerate = 48000;
        info.channels = 1;
        info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
        auto *file = sf_open(path.string().c_str(), SFM_WRITE, &info);
        check(file != nullptr, "Constant fixture open");
        std::vector<float> constant(48000, .25f);
        check(sf_writef_float(file, constant.data(), 48000) == 48000, "Constant fixture write");
        sf_close(file);
        Document d;
        d.masterGain = 1;
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(path);
        auto &settings = d.channels[0].sampler;
        settings.loop = true;
        settings.attack = settings.decay = settings.release = 0;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(4), Pitch{}, 1, d.channels[0].id}};
        d.clips[0].length = Beat(4);
        d.automation = {{newId(),
                         d.channels[0].id,
                         "gainDb",
                         true,
                         false,
                         {{newId(), Beat{}, 0}, {newId(), Beat(2), -24}}},
                        {newId(),
                         d.channels[0].id,
                         "pan",
                         true,
                         false,
                         {{newId(), Beat{}, -1}, {newId(), Beat(2), 1}}}};
        AudioEngine engine;
        engine.prepare(d, out, 48000);
        std::vector<float> audio(96000 * 2);
        engine.process(audio.data(), 96000);
        near(audio[24000], Note::velocityPlaybackGain * .25 * std::pow(10., -6. / 20), 1e-7, "Fade gain at sample 12000");
        near(audio[24001], Note::velocityPlaybackGain * .125 * std::pow(10., -6. / 20), 1e-7, "Pan at sample 12000");
        near(audio[96000], 0, 0, "Right pan left output");
        near(audio[96001], Note::velocityPlaybackGain * .25 * std::pow(10., -24. / 20), 1e-7, "End fade right output");
        engine.prepare(d, out, 48000);
        engine.seek(12000);
        std::array<float, 512> block{};
        engine.process(block.data(), 256);
        near(block[0], audio[24000], 1e-7, "Seek automation position");
        engine.prepare(d, out, 48000);
        d.channels[0].muted = true;
        engine.updateMix(d);
        engine.process(block.data(), 256);
        for (auto sample : block)
            near(sample, 0, 0, "Automation overrode mute");
        d.channels[0].muted = false;
        d.loopRange = true;
        d.loopStart = Beat{};
        d.loopEnd = Beat(2);
        engine.prepare(d, out, 48000);
        engine.setLoop(true);
        std::vector<float> loop(48008 * 2);
        engine.process(loop.data(), 48008);
        near(loop[96000], Note::velocityPlaybackGain * .25, 1e-7, "Loop failed to reset fade");
        near(loop[96001], 0, 0, "Loop failed to reset pan");
        d.loopRange = false;
        auto rendered = out / "automation-render.wav";
        std::filesystem::remove(rendered);
        exportWav(d, out, rendered);
        auto exported = SampleAsset::load(rendered);
        double error = 0;
        for (std::size_t i = 0; i < audio.size(); ++i)
            error = std::max(error, double(std::abs(audio[i] - exported.stereo[i])));
        check(error < 1e-6, "Offline automation differs from realtime");
        engine.prepare(d, out, 48000);
        std::vector<float> partitioned(audio.size());
        for (int at = 0; at < 96000;) {
            int n = std::min(137, 96000 - at);
            engine.process(partitioned.data() + at * 2, n);
            at += n;
        }
        error = 0;
        for (std::size_t i = 0; i < audio.size(); ++i)
            error = std::max(error, double(std::abs(audio[i] - partitioned[i])));
        check(error < 1e-6, "Automation depends on callback block size");
    });

    test("Master automation audio seek loop bypass persistence and offline equivalence", [&] {
        auto path=out/"master-constant.wav";
        SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(path.string().c_str(),SFM_WRITE,&info);check(file!=nullptr,"Master fixture open");
        std::vector<float> constant(48000,.25f);check(sf_writef_float(file,constant.data(),48000)==48000,"Master fixture write");sf_close(file);
        Document d;d.masterGain=.5;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(path);
        auto &settings=d.channels[0].sampler;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        d.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(4);
        d.automation={{newId(),"","gainDb",true,false,{{newId(),Beat{},0},{newId(),Beat(2),-24}}}};
        validate(d);auto curve=compilePlayback(d,48000).masterAutomation;
        near(curve.valueAt(12000,9),-6,1e-12,"Master dB interpolation");
        AudioEngine engine;engine.prepare(d,out,48000);std::vector<float> audio(96000*2);engine.process(audio.data(),96000);
        near(audio[24000],Note::velocityPlaybackGain*.25*std::pow(10.,-6./20),1e-7,"Master fade did not replace static gain");
        near(audio[96000],Note::velocityPlaybackGain*.25*std::pow(10.,-24./20),1e-7,"Master endpoint hold");
        engine.prepare(d,out,48000);engine.seek(12000);std::array<float,512> block{};engine.process(block.data(),256);
        near(block[0],audio[24000],1e-7,"Master seek");
        d.mixer[0].muted=true;engine.prepare(d,out,48000);engine.process(block.data(),256);for(auto v:block) near(v,0,0,"Master automation overrode mute");d.mixer[0].muted=false;
        d.loopRange=true;d.loopEnd=Beat(2);engine.prepare(d,out,48000);engine.setLoop(true);std::vector<float> loop(48008*2);engine.process(loop.data(),48008);near(loop[96000],Note::velocityPlaybackGain*.25,1e-7,"Master loop reset");d.loopRange=false;
        auto rendered=out/"master-render.wav";std::filesystem::remove(rendered);exportWav(d,out,rendered);auto exported=SampleAsset::load(rendered);
        double error=0;for(size_t i=0;i<audio.size();++i) error=std::max(error,double(std::abs(audio[i]-exported.stereo[i])));check(error<1e-6,"Master offline mismatch");
        engine.prepare(d,out,48000);std::vector<float> partitioned(audio.size());for(int at=0;at<96000;){int n=std::min(137,96000-at);engine.process(partitioned.data()+at*2,n);at+=n;}
        for(size_t i=0;i<audio.size();++i) near(partitioned[i],audio[i],1e-7,"Master block dependency");
        saveProject(d,out/"master-automation.cwv");check(loadProject(out/"master-automation.cwv")==d,"Master project roundtrip");
        d.automation[0].step=true;curve=compilePlayback(d,48000).masterAutomation;near(curve.valueAt(12000,9),0,0,"Master step curve");
        d.automation[0].enabled=false;engine.prepare(d,out,48000);engine.process(block.data(),256);near(block[0],.125*Note::velocityPlaybackGain,1e-7,"Master disabled fallback");
        d.automation[0].enabled=true;d.automation[0].step=false;
        auto pluginPath=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        d.mixer[0].effects.push_back({newId(),pathToUtf8(pluginPath),{},0,true});
        engine.prepare(d,out,48000);check(engine.latencyFrames()==64,"Master latency fixture");
        std::vector<float> delayed(24064*2);engine.process(delayed.data(),24064);
        for(int i=0;i<64;++i) near(delayed[2*i],0,0,"Master PDC early audio");
        near(delayed[2*(12000+64)],audio[24000]*.5,1e-7,"Master automation not aligned to plugin latency");
        d.mixer[0].effects.clear();
        auto invalid=d;invalid.automation[0].parameter="pan";rejects([&]{validate(invalid);});
        invalid=d;auto duplicate=d.automation[0];duplicate.id=newId();for(auto &p:duplicate.points)p.id=newId();invalid.automation.push_back(duplicate);rejects([&]{validate(invalid);});
    });

    test("Clip source window repeat identities glide and persistence", [&] {
        Document d;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(2), Pitch{}, 1, d.channels[0].id, 100, 2},
                               {newId(), Beat(2), Beat(1), Pitch{}, .5, d.channels[0].id}};
        auto originals = d.patterns;
        auto &clip = d.clips[0];
        clip.sourceOffset = Beat(1);
        clip.loopLength = Beat(2);
        clip.length = Beat(5);
        clip.repeat = true;
        auto notes = clipNotes(clip, d.patterns[0]);
        check(notes.size() == 5, "Repeat/truncated final cycle count");
        check(notes[0].start == 0 && notes[0].end == 1 && notes[0].elapsed == 1,
              "Source crop held note");
        check(notes[4].start == 4 && notes[4].end == 5, "Partial last cycle");
        auto plan = compilePlayback(d, 48000);
        std::unordered_set<std::uint64_t> identities;
        int count = 0;
        for (auto &e : plan.events)
            if (e.on) {
                ++count;
                check(identities.insert(e.id).second, "Repeat voice collision");
                if (e.frame == 0) {
                    near(e.hz, 440 * std::exp2(50. / 1200), 1e-10, "Cropped glide pitch");
                    near(e.elapsedSeconds, .5, 1e-12, "Cropped source age");
                }
            }
        check(count == 5 && d.patterns == originals, "Repeating changed original notes");
        saveProject(d, out / "repeated-part.cwv");
        check(loadProject(out / "repeated-part.cwv") == d, "Source/repeat roundtrip loss");
        clip.repeat = false;
        check(clipNotes(clip, d.patterns[0]).size() == 2, "Nonrepeat source crop");
        clip.sourceOffset = Beat(-1);
        rejects([&] { validate(d); });
        clip.sourceOffset = Beat{};
        clip.repeat = true;
        clip.loopLength = Beat(1, 10000);
        rejects([&] { validate(d); });
    });
    test("Sampler source crop and repeat audio follow source positions", [&] {
        Document d;
        d.masterGain = 1;
        d.channels[0].kind = "sampler";
        auto wav = out / "sampler-sine.wav";
        d.channels[0].asset = pathToUtf8(wav);
        auto &settings = d.channels[0].sampler;
        settings.attack = settings.decay = settings.release = 0;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(2), Pitch{}, 1, d.channels[0].id}};
        d.clips[0].sourceOffset = Beat(1, 4);
        d.clips[0].loopLength = Beat(1, 2);
        d.clips[0].repeat = true;
        d.clips[0].length = Beat(2);
        AudioEngine engine;
        engine.prepare(d, out, 48000);
        std::vector<float> audio(48000 * 2);
        engine.process(audio.data(), 48000);
        auto sample = SampleAsset::load(wav);
        double error = 0;
        for (int i = 0; i < 48000; ++i) {
            int source = 6000 + i % 12000;
            error = std::max(error, double(std::abs(audio[2 * i] - Note::velocityPlaybackGain * sample.stereo[2 * source])));
        }
        check(error < 1e-6, "Cropped sample restarted at zero or repeat phase wrong");
        engine.prepare(d, out, 48000);
        engine.seek(18000);
        std::array<float, 512> block{};
        engine.process(block.data(), 256);
        near(block[0], Note::velocityPlaybackGain * sample.stereo[24000], 1e-6,
             "Seeking cropped repeated part lost source offset");
        auto rendered = out / "repeated-part.wav";
        std::filesystem::remove(rendered);
        exportWav(d, out, rendered);
        auto exported = SampleAsset::load(rendered);
        error = 0;
        for (std::size_t i = 0; i < audio.size(); ++i)
            error = std::max(error, double(std::abs(audio[i] - exported.stereo[i])));
        check(error < 1e-6, "Repeat/crop export differs from realtime");
    });

    test("Tempo map inverses schedule automation glide and persistence", [&] {
        Document d;
        d.tempo = {{newId(), Beat(4), 60}, {newId(), Beat(8), 180}};
        TempoMap map(d);
        near(map.secondsAt(4), 2, 1e-12, "Tempo boundary time");
        near(map.secondsAt(8), 6, 1e-12, "Slow section duration");
        near(map.secondsAt(11), 7, 1e-12, "Fast section duration");
        for (int i = -100; i <= 12000; ++i) {
            double beat = i / 100.;
            near(map.beatAt(map.secondsAt(beat)), beat, 1e-10, "Tempo forward inverse");
        }
        near(map.bpmAt(4), 60, 0, "Exact tempo boundary");
        auto notes = d.patterns;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(2), Pitch{}, 1, d.channels[0].id, 120, 2}};
        d.clips[0].start = Beat(3);
        d.clips[0].length = Beat(2);
        d.automation = {{newId(),
                         d.channels[0].id,
                         "gainDb",
                         true,
                         false,
                         {{newId(), Beat{}, 0}, {newId(), Beat(8), -24}}}};
        auto plan = compilePlayback(d, 48000);
        auto on =
            std::find_if(plan.events.begin(), plan.events.end(), [](auto &e) { return e.on; });
        auto off = std::find_if(plan.events.begin(), plan.events.end(),
                                [](auto &e) { return !e.on && !e.pitch; });
        check(on->frame == 72000 && off->frame == 144000, "Variable tempo note timing");
        near(plan.automation[0][0].valueAt(144000, 0), -15, 1e-12,
             "Automation not linear in musical beats");
        auto glide =
            std::find_if(plan.events.rbegin(), plan.events.rend(), [](auto &e) { return e.pitch; });
        near(glide->hz,
             440 * std::exp2(120 * (map.beatAt(double(glide->frame) / 48000) - 3) / 2 / 1200),
             1e-10, "Tempo-aware glide");
        saveProject(d, out / "tempo.cwv");
        check(loadProject(out / "tempo.cwv") == d, "Tempo roundtrip loss");
        auto invalid = d;
        invalid.tempo[1].at = Beat(4);
        rejects([&] { validate(invalid); });
        invalid = d;
        invalid.tempo[0].bpm = 0;
        rejects([&] { validate(invalid); });
        auto original = d.patterns;
        d.tempo[0].bpm = 90;
        check(d.patterns == original, "Tempo changed source notes");
    });
    test("Variable tempo realtime export MIDI and transport seek", [&] {
        Document d;
        d.masterGain = 1;
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(out / "automation-constant.wav");
        auto &settings = d.channels[0].sampler;
        settings.loop = true;
        settings.attack = settings.decay = settings.release = 0;
        d.patterns[0].notes = {{newId(), Beat{}, Beat(8), Pitch{}, 1, d.channels[0].id}};
        d.tempo = {{newId(), Beat(4), 60}};
        d.automation = {{newId(),
                         d.channels[0].id,
                         "gainDb",
                         true,
                         false,
                         {{newId(), Beat{}, 0}, {newId(), Beat(8), -24}}}};
        AudioEngine engine;
        engine.prepare(d, out, 48000);
        std::vector<float> audio(288000 * 2);
        engine.process(audio.data(), 288000);
        near(audio[288000], Note::velocityPlaybackGain * .25 * std::pow(10., -15. / 20), 1e-7,
             "Tempo-aware audible fade at beat five");
        engine.prepare(d, out, 48000);
        engine.seek(144000);
        std::array<float, 512> block{};
        engine.process(block.data(), 256);
        near(block[0], audio[288000], 1e-7, "Tempo seek position");
        d.loopRange = true;
        d.loopStart = Beat(4);
        d.loopEnd = Beat(6);
        auto plan = compilePlayback(d, 48000);
        check(plan.loopStart == 96000 && plan.loopEnd == 192000, "Tempo loop range mapping");
        engine.prepare(d, out, 48000);
        engine.setLoop(true);
        std::vector<float> loop(192008 * 2);
        engine.process(loop.data(), 192008);
        near(loop[384000], audio[192000], 1e-7, "Loop tempo/automation reset");
        d.loopRange = false;
        auto wav = out / "tempo-render.wav";
        std::filesystem::remove(wav);
        exportWav(d, out, wav);
        auto exported = SampleAsset::load(wav);
        double error = 0;
        for (std::size_t i = 0; i < audio.size(); ++i)
            error = std::max(error, double(std::abs(audio[i] - exported.stereo[i])));
        check(error < 1e-6, "Variable tempo offline differs");
        auto midi = out / "tempo.mid";
        std::filesystem::remove(midi);
        exportMidi(d, midi);
        std::ifstream file(midi, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(file)), {});
        std::string event{char(0xff), char(0x51), char(3), char(0x0f), char(0x42), char(0x40)};
        auto found = bytes.find(event);
        check(found != std::string::npos, "60 BPM MIDI tempo meta missing");
        check(found >= 2 && static_cast<unsigned char>(bytes[found - 2]) == 0x9e &&
                  static_cast<unsigned char>(bytes[found - 1]) == 0,
              "MIDI tempo event not at beat four");
    });
    test("Linear tempo realtime WAV seek loop and MIDI elapsed time", [&] {
        Document d;d.masterGain=1;d.channels[0].kind="sampler";
        d.channels[0].asset=pathToUtf8(out/"automation-constant.wav");
        auto &settings=d.channels[0].sampler;settings.loop=true;settings.attack=settings.decay=settings.release=0;
        d.patterns[0].notes={{newId(),Beat{},Beat(8),Pitch{},1,d.channels[0].id}};d.clips[0].length=Beat(8);
        d.tempo={{newId(),Beat{},120,true},{newId(),Beat(4),240}};
        d.automation={{newId(),d.channels[0].id,"gainDb",true,false,{{newId(),Beat{},0},{newId(),Beat(4),-12}}}};
        const auto plan=compilePlayback(d,48000);AudioEngine a,b;a.prepare(d,out,48000);b.prepare(d,out,48000);
        std::vector<float> x(plan.length*2),y(x.size());a.process(x.data(),int(plan.length));
        for(std::uint64_t at=0;at<plan.length;){const auto n=int(std::min<std::uint64_t>(37,plan.length-at));b.process(y.data()+2*at,n);at+=n;}
        for(std::size_t n=0;n<x.size();++n)near(x[n],y[n],1e-6,"Ramp audio depends on block size");
        const auto at=std::uint64_t(std::llround(plan.tempo.secondsAt(2)*48000));
        near(x[2*at],Note::velocityPlaybackGain*.25*std::pow(10.,-3*plan.tempo.beatAt(double(at)/48000)/20),1e-6,"Ramp audible automation incorrect");
        b.prepare(d,out,48000);b.seek(at);std::array<float,512> block{};b.process(block.data(),256);near(block[0],x[2*at],1e-6,"Ramp seek audible mismatch");
        const auto wavPath=out/"linear-tempo-audio.wav";std::filesystem::remove(wavPath);exportWav(d,out,wavPath,48000,nullptr,0);
        const auto asset=SampleAsset::load(wavPath);check(asset.stereo.size()==x.size(),"Ramp WAV duration incorrect");
        for(std::size_t n=0;n<x.size();++n)near(asset.stereo[n],x[n],1e-6,"Ramp WAV differs from realtime");
        auto loop=d;loop.loopRange=true;loop.loopStart=Beat(1);loop.loopEnd=Beat(3);
        const auto loopPlan=compilePlayback(loop,48000);b.prepare(loop,out,48000);b.setLoop(true);b.seek(loopPlan.loopStart);
        const auto span=loopPlan.loopEnd-loopPlan.loopStart;std::vector<float> repeat((span+256)*2);b.process(repeat.data(),int(span+256));
        for(unsigned n=0;n<256;++n)near(repeat[2*(span+n)],repeat[2*n],1e-5,"Ramp loop automation not restored");
        const auto midi=out/"linear-tempo-timing.mid";std::filesystem::remove(midi);exportMidi(d,midi);
        std::ifstream file(midi,std::ios::binary);std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)),{});
        auto be32=[&](std::size_t p){return (std::uint32_t(bytes.at(p))<<24)|(std::uint32_t(bytes.at(p+1))<<16)|(std::uint32_t(bytes.at(p+2))<<8)|bytes.at(p+3);};
        const std::size_t end=22+be32(18);std::size_t pos=22;std::uint64_t ticks=0;double seconds=0,mpq=500000,error=0;unsigned tempos=0;
        auto vlq=[&]{unsigned v=0;unsigned char c;do{c=bytes.at(pos++);v=(v<<7)|(c&127);}while(c&128);return v;};
        while(pos<end){const auto delta=vlq();seconds+=delta*mpq/960000000.;ticks+=delta;
            check(bytes.at(pos++)==0xff,"Unexpected MIDI timing event");const auto type=bytes.at(pos++);const auto size=vlq();
            if(type==0x51){check(size==3,"Bad tempo meta size");mpq=(bytes.at(pos)<<16)|(bytes.at(pos+1)<<8)|bytes.at(pos+2);++tempos;error=std::max(error,std::abs(seconds-plan.tempo.secondsAt(double(ticks)/960)));}
            pos+=size;
        }
        check(tempos>=3840 && ticks==3840 && error<.002,"MIDI ramp cumulative elapsed time mismatch");
    });
    test("Tempo ramp format gate preserves old step projects", [&] {
        Document d;d.tempo={{newId(),Beat{},120,true},{newId(),Beat(4),240}};
        auto write=[&](const Document &doc,const std::filesystem::path &path){auto json=documentJson(doc);const auto at=json.find("\"formatVersion\": 27");check(at!=std::string::npos,"Ramp format missing");json.replace(at,19,"\"formatVersion\": 16");
            mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,path.string().c_str(),0),"Old tempo ZIP init");mz_zip_writer_add_mem(&zip,"document.json",json.data(),json.size(),0);mz_zip_writer_finalize_archive(&zip);mz_zip_writer_end(&zip);};
        write(d,out/"old-ramp.cwv");rejects([&]{loadProject(out/"old-ramp.cwv");});
        d.tempo[0].linearToNext=false;write(d,out/"old-step.cwv");check(loadProject(out/"old-step.cwv")==d,"Old step format changed");
    });
    test("Resource audit and bounded ambiguous search", [&] {
        const auto folder=std::filesystem::absolute(out/("resource-search-"+newId()));std::filesystem::create_directories(folder/"a");std::filesystem::create_directories(folder/"b");
        auto d=demoDocument();d.channels[0].asset="\u94a2\u7434.wav";d.channels[0].kind="sampler";
        auto empty=d.channels[0];empty.id=newId();empty.asset.clear();d.channels.push_back(empty);
        auto builtin=empty;builtin.id=newId();builtin.kind="raster";d.channels.push_back(builtin);
        d.mixer[0].effects.push_back({newId(),"old/plugin-without-extension",{},0,false});
        const auto refs=projectResourceReferences(d,folder);check(refs.size()==2 && refs[0].resolved==folder/pathFromUtf8("\u94a2\u7434.wav") && refs[1].kind=="unknown","Resource inventory changed reference semantics");
        const auto audited=auditProjectResources(refs);check(audited[0].status==ResourceStatus::Missing && audited[1].status==ResourceStatus::Missing,"Missing files not reported");
        std::ofstream(folder/pathFromUtf8("a/\u94a2\u7434.wav"))<<"not audio";std::ofstream(folder/pathFromUtf8("b/\u94a2\u7434.WAV"))<<"not audio";
        auto found=findResourceCandidates(refs[0],folder);check(found.candidates.size()==2,"Ambiguous case-insensitive candidates lost");
        check(found.candidates[0].is_absolute() && d.channels[0].asset=="\u94a2\u7434.wav","Search changed project");
        auto limited=findResourceCandidates(refs[0],folder,nullptr,1);check(limited.truncated && limited.visited==1,"Search entry cap failed");
        std::atomic<bool> cancel{true};rejects([&]{findResourceCandidates(refs[0],folder,&cancel);});rejects([&]{auditProjectResources(refs,&cancel);});
        auto candidate=planResourceRelink(d,refs[0],found.candidates[0]);rejects([&]{validateResourceRelink(candidate);});
    });
    test("Resource relocation validates crops and atomically preserves musical state", [&] {
        auto d=demoDocument();d.channels[0].kind="sampler";d.channels[0].asset="missing/audio.wav";
        d.channels[0].sampler.startSeconds=.001;d.channels[0].sampler.endSeconds=.01;d.channels[0].sampler.rootHz=431;d.channels[0].sampler.reverse=true;
        auto second=d.channels[0];second.id=newId();d.channels.push_back(second);
        const auto original=d;const auto refs=projectResourceReferences(d,CW_SOURCE_DIR);
        const auto replacement=std::filesystem::absolute(out/"automation-constant.wav");
        std::vector<ResourceRelinkPlan> plans;for(const auto &r:refs){plans.push_back(planResourceRelink(d,r,replacement));validateResourceRelink(plans.back());}
        auto invalid=plans;std::get<Channel>(invalid.back().expected).sampler.rootHz=432;
        rejects([&]{applyResourceRelinks(d,invalid);});check(d==original,"Stale batch partially changed project");
        auto wrongCrop=plans[0];std::get<Channel>(wrongCrop.expected).sampler.endSeconds=10000;rejects([&]{validateResourceRelink(wrongCrop);});
        auto expected=original;for(auto &channel:expected.channels)channel.asset=pathToUtf8(replacement);
        History history;applyResourceRelinks(d,plans);check(d==expected,"Relocation changed notes, expression, sampler or routing");history.commit(original,d);
        check(history.undo(d) && d==original && history.redo(d) && d==expected,"Relocation history lost state");
        const auto saved=out/("relinked-"+newId()+".cwv");saveProject(d,saved);check(loadProject(saved)==d,"Relocated save lost state");
        AudioEngine engine;engine.prepare(d,std::filesystem::absolute(out),48000);std::vector<float> audio(24000);engine.process(audio.data(),12000);
        check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5;}),"Relocated sampler silent");
        auto gainEdit=original;gainEdit.channels[0].gain=.4;applyResourceRelinks(gainEdit,{plans[0]});check(gainEdit.channels[0].gain==.4,"Relink overwrote unrelated edit");
        auto presetEdit=original;presetEdit.channels[0].sampler.rootHz=442;rejects([&]{applyResourceRelinks(presetEdit,{plans[0]});});
        rejects([&]{applyResourceRelinks(d,{plans[0],plans[0]});});
    });
    test("SF2 relocation retains preset and rejects invalid SoundFonts", [&] {
        auto d=demoDocument();d.channels[0].asset="missing/piano.sf2";const auto r=projectResourceReferences(d,CW_SOURCE_DIR)[0];
        auto plan=planResourceRelink(d,r,std::filesystem::absolute(sine));validateResourceRelink(plan);auto original=d;applyResourceRelinks(d,{plan});original.channels[0].asset=pathToUtf8(plan.replacement);check(d==original,"SF2 relink changed musical data");
        auto invalid=plan;std::get<Channel>(invalid.expected).bank=127;std::get<Channel>(invalid.expected).preset=127;rejects([&]{validateResourceRelink(invalid);});
        invalid.replacement=std::filesystem::absolute(out/"automation-constant.wav");rejects([&]{validateResourceRelink(invalid);});
    });
    test("Plugin relocation validates saved state and outputs in isolation", [&] {
        const auto plugin=std::filesystem::absolute(std::filesystem::path(argv[0])).parent_path()/"CentweaveTestSynth.clap";
        auto source=makeClap(plugin,48000,0);auto state=capturePluginState(*source);const auto ports=source->outputBusInfo();source.reset();
        auto d=demoDocument();d.channels[0].kind="clap";d.channels[0].asset="missing/original.clap";d.channels[0].pluginState=state;
        const auto r=projectResourceReferences(d,CW_SOURCE_DIR)[0];auto plan=planResourceRelink(d,r,plugin);
        validateResourceRelink(plan,CW_APP_PATH);auto original=d;applyResourceRelinks(d,{plan});original.channels[0].asset=pathToUtf8(plugin);check(d==original,"Plugin relocation lost state");
        auto invalid=plan;std::get<Channel>(invalid.expected).pluginState="cwv-plugin-state:broken";rejects([&]{validateResourceRelink(invalid,CW_APP_PATH);});
        invalid=plan;auto &owner=std::get<Channel>(invalid.expected);owner.pluginOutputIds={0xfffffffe};owner.pluginOutputRoutes={1};rejects([&]{validateResourceRelink(invalid,CW_APP_PATH);});owner.pluginOutputRoutes.clear();rejects([&]{validateResourceRelink(invalid,CW_APP_PATH);});
        d.mixer[1].effects.push_back({newId(),"missing/effect.clap",state,0,true});const auto effect=projectResourceReferences(d,CW_SOURCE_DIR).back();auto effectPlan=planResourceRelink(d,effect,plugin);validateResourceRelink(effectPlan,CW_APP_PATH);auto expected=d;expected.mixer[1].effects[0].asset=pathToUtf8(plugin);applyResourceRelinks(d,{effectPlan});check(d==expected,"Effect relocation lost state");
    });
    test("Collected project relocation playback and relative resave", [&] {
        auto d = demoDocument();
        d.channels[0].asset = pathToUtf8(sine);
        auto sampler = d.channels[0];
        sampler.id = newId();
        sampler.kind = "sampler";
        sampler.asset = pathToUtf8(out / "automation-constant.wav");
        d.channels.push_back(sampler);
        auto duplicate = sampler;
        duplicate.id = newId();
        d.channels.push_back(duplicate);
        auto original = d;
        auto folder = out / ("collected-" + newId());
        auto file = collectProject(d, folder, std::filesystem::path(CW_SOURCE_DIR));
        check(d == original, "Collection modified document");
        check(std::distance(std::filesystem::directory_iterator(folder / "project-assets"),
                            std::filesystem::directory_iterator{}) == 2,
              "Duplicate source copied twice");
        auto moved = out / pathFromUtf8("移动工程-" + newId());
        std::filesystem::rename(folder, moved);
        auto loaded = loadProject(moved / "Project.cwv");
        for (auto &c : loaded.channels)
            check(std::filesystem::exists(pathFromUtf8(c.asset)), "Moved asset missing");
        auto expected = original;
        expected.channels = loaded.channels;
        check(loaded == expected, "Collected project changed musical data or plugin state");
        AudioEngine engine;
        engine.prepare(loaded, moved, 48000);
        std::vector<float> audio(24000);
        engine.process(audio.data(), 12000);
        check(std::any_of(audio.begin(), audio.end(), [](float v) { return std::abs(v) > 1e-5; }),
              "Moved project silent");
        saveProject(loaded, moved / "Project.cwv");
        auto movedAgain = out / ("moved-again-" + newId());
        std::filesystem::rename(moved, movedAgain);
        auto twice = loadProject(movedAgain / "Project.cwv");
        for (auto &c : twice.channels)
            check(std::filesystem::exists(pathFromUtf8(c.asset)),
                  "Resave lost relative asset reference");
        check(std::filesystem::exists(movedAgain / "resources.json"), "Resource manifest missing");
        check(std::filesystem::exists(movedAgain / "CC0-1.0.txt"), "Bundled CC0 notice missing");
    });
    test("Resource collection missing files cancellation and destination preservation", [&] {
        auto d = demoDocument();
        d.channels[0].asset = pathToUtf8(sine);
        auto parent = out / ("collection-check-" + newId());
        std::filesystem::create_directory(parent);
        auto existing = parent / "existing";
        std::filesystem::create_directory(existing);
        std::ofstream(existing / "keep.txt") << "Keep this user file";
        rejects([&] { collectProject(d, existing, std::filesystem::path(CW_SOURCE_DIR)); });
        check(std::filesystem::exists(existing / "keep.txt"), "Existing folder damaged");
        std::atomic<bool> cancel{true};
        rejects([&] {
            collectProject(d, parent / "cancelled", std::filesystem::path(CW_SOURCE_DIR), &cancel);
        });
        d.channels[0].asset = pathToUtf8(parent / "absent.sf2");
        rejects(
            [&] { collectProject(d, parent / "missing", std::filesystem::path(CW_SOURCE_DIR)); });
        check(!std::filesystem::exists(parent / "missing"),
              "Failed collection left finished folder");
        check(std::distance(std::filesystem::directory_iterator(parent),
                            std::filesystem::directory_iterator{}) == 1,
              "Failed collection left staging assets");
        d.channels[0].asset = "project-assets/../outside.sf2";
        auto malicious = parent / "unsafe.cwv";
        saveProject(d, malicious);
        rejects([&] { loadProject(malicious); });
    });
    test("Export settings preserve sample rate duration effect tails and MIDI", [&] {
        Document d;
        d.channels[0].kind = "sampler";
        d.channels[0].asset = pathToUtf8(out / "automation-constant.wav");
        d.channels[0].sampler.loop = true;
        d.channels[0].sampler.attack = d.channels[0].sampler.decay = d.channels[0].sampler.release =
            0;
        d.channels[0].sampler.sustain = 1;
        d.patterns[0].notes.push_back({newId(), Beat(0), Beat(1), Pitch{}, 1, d.channels[0].id});
        d.clips[0].length = Beat(1);
        d.mixer[1].delayEnabled = true;
        d.mixer[1].delayMs = 100;
        d.mixer[1].delayFeedback = .5;
        d.mixer[1].delayMix = .5;
        auto path = out / ("export-options-" + newId() + ".wav");
        exportProject(d, out, path, nullptr, {44100, .25});
        auto audio = SampleAsset::load(path);
        check(audio.sampleRate == 44100 && audio.frames() == 33075,
              "Export rate/duration incorrect");
        check(std::any_of(audio.stereo.begin() + 2 * 22050, audio.stereo.end(),
                          [](float v) { return std::abs(v) > 1e-5; }),
              "Delay tail was not rendered");
        auto dry = out / ("no-tail-" + newId() + ".wav");
        exportProject(d, out, dry, nullptr, {96000, 0});
        auto shortAudio = SampleAsset::load(dry);
        check(shortAudio.sampleRate == 96000 && shortAudio.frames() == 48000,
              "Zero tail duration incorrect");
        auto invalid = out / ("invalid-export-" + newId() + ".wav");
        for (double tail : {-1., 121., double(NAN)})
            rejects([&] { exportWav(d, out, invalid, 48000, nullptr, tail); });
        rejects([&] { exportWav(d, out, invalid, 48000.5); });
        check(!std::filesystem::exists(invalid) &&
                  !std::filesystem::exists(pathToUtf8(invalid) + ".tmp"),
              "Invalid settings created output");
        auto mp3 = out / ("high-rate-options-" + newId() + ".mp3");
        exportProject(d, out, mp3, nullptr, {96000, .25});
        std::ifstream encoded(mp3, std::ios::binary);
        std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(encoded)), {});
        std::size_t header = 0;
        for (; header + 4 < bytes.size(); ++header) {
            const auto b = bytes[header + 1], c = bytes[header + 2];
            if (bytes[header] == 0xff && (b & 0xe0) == 0xe0 && (b & 0x18) == 0x18 && (b & 6) == 2 &&
                (c >> 4) > 0 && (c >> 4) < 15 && ((c >> 2) & 3) != 3)
                break;
        }
        check(header + 4 < bytes.size() && ((bytes[header + 2] >> 2) & 3) == 1,
              "96kHz render did not encode MP3 at 48kHz");
        auto a = out / ("midi-options-a-" + newId() + ".mid");
        auto b = out / ("midi-options-b-" + newId() + ".mid");
        exportProject(d, out, a, nullptr, {44100, 0});
        exportProject(d, out, b, nullptr, {192000, 120});
        std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
        check(std::string((std::istreambuf_iterator<char>(fa)), {}) ==
                  std::string((std::istreambuf_iterator<char>(fb)), {}),
              "Audio settings changed MIDI events");
    });
    test("recording stereo writer and exact frame data", [&] {
        auto path = out / ("recording-stereo-" + newId() + ".wav");
        std::vector<float> input(9600 * 2);
        for (std::size_t i = 0; i < 9600; ++i) {
            input[2 * i] = float(.5 * std::sin(2 * std::numbers::pi * 431 * i / 48000));
            input[2 * i + 1] = -input[2 * i];
        }
        AudioRecorder recorder(path, 48000, 2, 20000, 1024);
        for (unsigned offset = 0; offset < 9600; offset += 113) {
            auto count = std::min(113u, 9600 - offset);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (recorder.queuedFrames() + count > 1024) {
                check(recorder.accepting() && std::chrono::steady_clock::now() < deadline,
                      "Recording writer stalled");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            recorder.push(input.data() + offset * 2, count);
        }
        recorder.finish();
        recorder.finish();
        auto sample = SampleAsset::load(path);
        check(sample.sampleRate == 48000 && sample.frames() == 9600, "Recorded WAV metadata wrong");
        check(sample.stereo == input, "Ring wrap or stereo recording samples changed");
        check(recorder.frames() == 9600 && recorder.droppedFrames() == 0,
              "Recording frame counters wrong");
    });
    test("recording mono silence nonfinite and automatic limit", [&] {
        auto path = out / ("recording-mono-" + newId() + ".wav");
        AudioRecorder recorder(path, 44100, 1, 17, 64);
        recorder.push(nullptr, 8);
        float values[16];
        std::fill_n(values, 16, .25f);
        values[0] = std::numeric_limits<float>::infinity();
        recorder.push(values, 16);
        check(!recorder.accepting() && recorder.frames() == 17, "Recording limit was not exact");
        recorder.push(values, 16);
        recorder.finish();
        auto sample = SampleAsset::load(path);
        check(sample.frames() == 17 && sample.sampleRate == 44100, "Mono recording metadata wrong");
        for (unsigned i = 0; i < 17; ++i) {
            auto expected = i <= 8 ? 0.f : .25f;
            check(sample.stereo[2 * i] == expected && sample.stereo[2 * i + 1] == expected,
                  "Mono duplication/silence/nonfinite handling wrong");
        }
    });
    test("recording overflow rejection and file protection", [&] {
        auto path = out / ("recording-overflow-" + newId() + ".wav");
        AudioRecorder recorder(path, 48000, 1, 100, 2);
        float input[4] = {.1f, .2f, .3f, .4f};
        recorder.push(input, 4);
        check(!recorder.accepting() && recorder.droppedFrames() == 4,
              "Overflow silently lost recording frames");
        rejects([&] { recorder.finish(); });
        check(std::filesystem::exists(path), "Partial recording was lost");
        auto existing = out / ("recording-existing-" + newId() + ".wav");
        {
            std::ofstream file(existing);
            file << "keep";
        }
        rejects([&] { AudioRecorder invalid(existing, 48000, 1); });
        std::ifstream file(existing);
        std::string text;
        file >> text;
        check(text == "keep", "Recorder overwrote existing file");
        rejects([&] { AudioRecorder invalid(out / "invalid-recording.wav", 0, 1); });
        rejects([&] { AudioRecorder invalid(out / "invalid-recording.wav", 48000, 3); });
        rejects([&] {
            AudioRecorder invalid(out / "missing-recording-parent" / "test.wav", 48000, 1);
        });
    });
    test("KBM linear mapping absolute reference and project preservation", [&] {
        auto d = demoDocument();
        auto notes = d.patterns;
        std::string scl = "12 equal\n12\n";
        for (int i = 1; i <= 12; ++i)
            scl += std::to_string(i * 100) + ".0\n";
        d.tuning = parseScala(scl);
        importKeyboardMapping(d, "! linear mapping\n0\n0\n127\n60\n69\n442.0\n12\n");
        check(d.patterns == notes, "KBM import changed notes");
        near(*mappedKeyHz(d.tuning, 69), 442, 0, "KBM reference");
        near(*mappedKeyHz(d.tuning, 60), 442 * std::exp2(-9. / 12), 1e-10, "KBM middle frequency");
        near(*mappedKeyHz(d.tuning, 59), 442 * std::exp2(-10. / 12), 1e-10,
             "Negative degree floor division");
        near(tuningSnap(441, d), 442, 1e-10, "KBM nearest snap");
        d.referenceHz = 432;
        near(tuningSnap(441, d), 442, 1e-10, "Project A4 changed absolute KBM reference");
        saveProject(d, out / "kbm-linear.cwv");
        check(loadProject(out / "kbm-linear.cwv") == d, "KBM project roundtrip");
        auto fixture = [&](nlohmann::json json, const std::string &name) {
            auto path = out / name;
            auto text = json.dump();
            mz_zip_archive zip{};
            check(mz_zip_writer_init_file(&zip, path.string().c_str(), 0), "KBM fixture ZIP init");
            check(mz_zip_writer_add_mem(&zip, "document.json", text.data(), text.size(), 0),
                  "KBM fixture ZIP write");
            check(mz_zip_writer_finalize_archive(&zip), "KBM fixture ZIP finish");
            mz_zip_writer_end(&zip);
            return path;
        };
        auto encoded = nlohmann::json::parse(documentJson(d));
        auto legacy = encoded;
        legacy["formatVersion"] = 11;
        legacy["tuning"].erase("keyboardMapping");
        auto old = loadProject(fixture(legacy, "kbm-legacy11.cwv"));
        check(!old.tuning.keyboardMapping && old.patterns == d.patterns,
              "Version 11 added or lost note data");
        encoded["tuning"]["keyboardMapping"]["size"] = 0.5;
        rejects([&] { loadProject(fixture(encoded, "kbm-corrupt-integer.cwv")); });
    });
    test("KBM nonoctave formal period negative and extended degrees", [&] {
        auto d = demoDocument();
        d.tuning = parseScala("Non octave\n3\n3/2\n2/1\n3/1\n");
        importKeyboardMapping(d, "2\n0\n127\n60\n60\n110.0\n3\n0\n2\n");
        near(*mappedKeyHz(d.tuning, 61), 220, 1e-10, "Mapping size differs from scale size");
        near(*mappedKeyHz(d.tuning, 62), 330, 1e-10, "Formal scale degree determines key cycle");
        near(*mappedKeyHz(d.tuning, 59), 110. * 2 / 3, 1e-10, "Below middle mapping");
        near(*mappedKeyHz(d.tuning, 58), 110. / 3, 1e-10, "Negative nonoctave repeat");
        importKeyboardMapping(d, "2\n0\n127\n60\n60\n110.0\n-3\n0\n2\n");
        near(*mappedKeyHz(d.tuning, 62), 110. / 3, 1e-10, "Negative formal octave permitted");
        importKeyboardMapping(d, "2\n0\n127\n60\n60\n110.0\n5\n-1\n4\n");
        near(*mappedKeyHz(d.tuning, 61), 742.5, 1e-9, "Extended and negative degrees");
    });
    test("KBM gaps trailing entries range and invalid mappings", [&] {
        auto d = demoDocument();
        d.tuning = justScale();
        importKeyboardMapping(
            d, "\xef\xbb\xbf! comment\r\n4\r\n60\n65\n60\n60\n440.0 ! frequency\n0\n0\nx\n2\n");
        check(!mappedKeyHz(d.tuning, 61) && !mappedKeyHz(d.tuning, 63),
              "x or omitted trailing entry sounded");
        check(!mappedKeyHz(d.tuning, 59) && !mappedKeyHz(d.tuning, 66), "Out of KBM range sounded");
        near(*mappedKeyHz(d.tuning, 64), 440, 0, "Zero formal period duplicate keys");
        auto grid = tuningGrid(d, 400, 600);
        check(grid.size() == 2, "KBM duplicate grid targets not deduplicated");
        near(tuningSnap(450, d), 440, 1e-10, "Snap picked an unmapped scale degree");
        auto before = d;
        rejects([&] { importKeyboardMapping(d, "2\n0\n127\n60\n61\n440\n12\n0\nx\n"); });
        check(d == before, "Invalid import changed project");
        rejects([] { parseKeyboardMapping("1\n0\n127\n60\n60\nNaN\n12\n0\n"); });
        rejects([] { parseKeyboardMapping("1\n0\n127\n60\n60\n0\n12\n0\n"); });
        rejects([] { parseKeyboardMapping("1\n0\n127\n60\n60\n440\n12\n0\n1\n"); });
        rejects([] { parseKeyboardMapping("0\n127\n0\n60\n69\n440\n12\n"); });
        rejects([] { parseKeyboardMapping("1\n0\n127\n60\n60\n440oops\n12\n0\n"); });
        auto edo = demoDocument();
        rejects([&] { importKeyboardMapping(edo, "0\n0\n127\n60\n69\n440\n12\n"); });
    });
    test("KBM calibrated SF2 playback and same-key independent tuning", [&] {
        auto d = demoDocument();
        d.tuning = justScale();
        importKeyboardMapping(d, "0\n0\n127\n60\n69\n442.0\n12\n");
        auto hz = *mappedKeyHz(d.tuning, 69);
        Sf2Instrument instrument(sine, 48000);
        instrument.noteOn(1, hz, .7);
        auto samples = sound(instrument);
        auto actual = frequency(samples);
        std::cout << "  KBM target " << hz << " actual " << actual << " error "
                  << hzToCents(actual, hz) << " cents\n";
        check(std::abs(hzToCents(actual, hz)) <= .1, "KBM reference pitch error exceeds 0.1 cent");
        instrument.noteOn(2, hz * std::exp2(32. / 1200), .7);
        instrument.noteOff(1);
        auto second = sound(instrument);
        check(std::abs(hzToCents(frequency(second), hz * std::exp2(32. / 1200))) <= .1,
              "KBM note-off affected separate microtonal voice");
    });
    test("Future note plan exchange preserves cursor and held voices", [&] {
        auto d = demoDocument();
        AudioEngine e;
        e.prepare(d, sine, 48000);
        std::array<float, 512> block{};
        e.process(block.data(), 256);
        auto changed = d;
        auto note = changed.patterns[0].notes[0];
        note.id = newId();
        note.start = Beat{6};
        changed.patterns[0].notes.push_back(note);
        check(e.queuePlaybackUpdate(d, changed), "Future edit rejected");
        check(!e.queuePlaybackUpdate(d, changed), "Second pending update accepted");
        e.process(block.data(), 256);
        check(e.position() == 512 && !e.takePlanRejection(), "Live update reset cursor");
        check(e.peak() > 0, "Held sound lost during update");
        e.mainThreadTick();
        auto current = changed;
        current.patterns[0].notes[0].duration = Beat{7};
        check(e.queuePlaybackUpdate(changed, current), "Active duration edit rejected");
        e.process(block.data(),256);check(e.position()==768 && !e.takePlanRejection(),"Active duration edit stopped playback");
        auto graph = changed;
        graph.mixer[0].limiterLookaheadMs += 1;
        check(!e.queuePlaybackUpdate(changed, graph), "Instrument rebuild accepted while live");
        e.reset();
        check(e.position() == 0, "Reset failed after exchange");
    });
    test("Live future edit matches rebuilt audio through note off", [&] {
        auto original = demoDocument();
        original.patterns[0].notes.resize(1);
        original.patterns[0].notes[0].duration = Beat{1};
        auto edited = original;
        auto note = edited.patterns[0].notes[0];
        note.id = newId();
        note.start = Beat{2};
        note.duration = Beat{1};
        note.pitch = Pitch{PitchBinding::AbsoluteHz, 431.123456, {}};
        edited.patterns[0].notes.push_back(note);
        AudioEngine live, rebuilt;
        live.prepare(original, sine, 48000);
        rebuilt.prepare(edited, sine, 48000);
        std::array<float, 512> a{}, b{};
        live.process(a.data(), 256);
        rebuilt.process(b.data(), 256);
        check(live.queuePlaybackUpdate(original, edited), "Future audio edit rejected");
        double difference = 0, futurePeak = 0, endingPeak = 0;
        for (int block = 0; block < 500; ++block) {
            live.process(a.data(), 256);
            rebuilt.process(b.data(), 256);
            for (std::size_t i = 0; i < a.size(); ++i) {
                difference = std::max(difference, double(std::abs(a[i] - b[i])));
                if (block >= 200 && block <= 250) futurePeak = std::max(futurePeak, double(std::abs(a[i])));
                if (block >= 490) endingPeak = std::max(endingPeak, double(std::abs(a[i])));
            }
        }
        check(difference <= 1e-6, "Hot plan audio differs from rebuilt project");
        check(futurePeak > .001, "Inserted future note did not sound");
        check(endingPeak < 1e-6, "Inserted note remained stuck after note off");
        check(live.position() == rebuilt.position(), "Playback cursor diverged");
        live.mainThreadTick();
    });
    test("MIDI decoder queue wrap and overflow", [&] {
        check(decodeMidi(0x00643c90).has_value(),"MIDI note decoder failed");
        check(!decodeMidi(0x00803c90) && !decodeMidi(0x00648090) && !decodeMidi(0x000080c0),"Invalid MIDI accepted");
        MidiMessageQueue queue;
        for(unsigned i=0;i<255;++i) check(queue.push(i),"Queue filled early");
        check(!queue.push(255) && queue.takeFailure() && !queue.takeFailure(),"Overflow not signaled");
        for(unsigned i=0;i<255;++i) check(queue.pop()==i,"Queue order corrupted");
        check(!queue.pop(),"Empty queue returned data");
        for(unsigned i=0;i<1000;++i) { check(queue.push(i),"Wrap push failed"); check(queue.pop()==i,"Wrap read failed"); }
        queue.fail(); check(queue.takeFailure(),"Driver failure missing");
    });
    test("MIDI performance channels sustain velocity repeated keys and panic", [&] {
        MidiPerformance performance;
        std::vector<MidiAction> actions;
        auto sink=[&](MidiAction a){actions.push_back(a);};
        performance.dispatch({144,60,64},sink);
        performance.dispatch({145,60,127},sink);
        check(actions.size()==2 && actions[0].id!=actions[1].id,"Input channels shared voice identity");
        near(actions[0].velocity,64./127,1e-12,"MIDI velocity inaccurate");
        performance.dispatch({176,64,127},sink);
        performance.dispatch({128,60,0},sink);
        check(actions.size()==2 && performance.voices()==2,"Sustain note off not deferred");
        performance.dispatch({145,60,0},sink);
        check(!actions.back().on && performance.voices()==1,"Zero velocity note on not off");
        performance.dispatch({176,64,0},sink);
        check(performance.voices()==0 && !actions.back().on,"Pedal release failed");
        performance.dispatch({144,61,90},sink);
        auto previous=actions.back().id;
        performance.dispatch({144,61,100},sink);
        check(actions[actions.size()-2].id==previous && !actions[actions.size()-2].on && actions.back().id!=previous,"Repeated key not released");
        performance.dispatch({176,64,127},sink);
        performance.dispatch({176,123,0},sink);
        check(performance.voices()==1,"All notes off ignored sustain");
        performance.dispatch({176,121,0},sink);
        check(performance.voices()==0,"Reset controllers failed");
        for(unsigned key=0;key<128;++key) performance.dispatch({144,key,100},sink);
        const auto rejected=performance.rejectedNoteOns();
        performance.dispatch({145,0,100},sink);
        check(performance.voices()==128 && performance.rejectedNoteOns()==rejected+1,"MIDI voice cap failed");
        performance.dispatch({176,120,0},sink);
        check(performance.voices()==0,"All sound off failed");
        performance.dispatch({145,62,100},sink); performance.panic(sink);
        check(performance.voices()==0 && !actions.back().on,"Panic failed");
    });
    test("MIDI take overlapping voices absolute pitch pedal and closing held notes", [&] {
        MidiTakeRecorder take("track",3);
        MidiPerformance keys;
        double beat=3;
        auto sink=[&](MidiAction a){take.capture(a,beat,a.on?std::optional<double>(431):std::nullopt);};
        keys.dispatch({144,69,96},sink);
        beat=3.5; keys.dispatch({145,69,127},sink);
        beat=4; keys.dispatch({176,64,127},sink); keys.dispatch({128,69,0},sink);
        beat=4.5; keys.dispatch({176,64,0},sink);
        const auto &notes=take.finish(5);
        check(notes.size()==2 && notes[0].id!=notes[1].id,"Overlapping notes lost identity");
        near(notes[0].start.value(),0,1e-12,"Take origin incorrect");
        near(notes[1].start.value(),.5,1e-12,"Second note start incorrect");
        near(notes[0].duration.value(),1.5,1e-12,"Sustain not recorded in length");
        near(notes[1].duration.value(),1.5,1e-12,"Held note not closed at stop");
        near(notes[0].velocity,96./127,1e-12,"Recorded velocity inaccurate");
        check(notes[0].pitch.binding==PitchBinding::AbsoluteHz && notes[0].pitch.value==431 && notes[0].channelId=="track","Recorded pitch or track changed");
    });
    test("MIDI take rejects invalid events and bounds memory", [&] {
        MidiTakeRecorder take("track",0);
        take.capture({1,60,.5,true},0); // unmapped key
        take.capture({9,60,0,false},0);
        check(take.size()==0,"Silent key or unknown off created note");
        take.capture({1,60,.5,true},0,442);
        bool rejected=false;
        try { take.capture({1,60,.5,true},0,442); } catch(const std::invalid_argument &) { rejected=true; }
        check(rejected,"Duplicate held identity accepted");
        take.capture({1,60,0,false},0);
        near(take.finish(0)[0].duration.value(),1./480,1e-12,"Zero-length note not bounded");
        rejected=false;
        try { take.finish(-1); } catch(const std::invalid_argument &) { rejected=true; }
        check(rejected,"Backwards transport accepted");
        rejected=false;
        try { take.capture({2,60,.5,true},0,-1); } catch(const std::invalid_argument &) { rejected=true; }
        check(rejected,"Invalid frequency accepted");
        for(unsigned id=2;id<=8192;++id) {take.capture({id,60,.5,true},0,440); take.capture({id,60,0,false},0);}
        rejected=false;
        try {take.capture({8193,60,.5,true},0,440);} catch(const std::runtime_error &) {rejected=true;}
        check(rejected && take.size()==8192,"Take capacity not bounded");
    });
    test("Click track follows tempo meter changes accents and seek", [&] {
        auto d=demoDocument();d.bpm=120;
        d.tempo={{newId(),Beat{2},60}};
        d.markers.clear();
        d.markers.push_back({newId(),"meter","",Beat{5,2},3,8});
        d.markers.push_back({newId(),"meter","",Beat{13,4},4,4});
        ClickTrack click;click.prepare(d,48000);
        std::vector<float> samples(160001);
        for(std::uint64_t i=0;i<samples.size();++i) samples[i]=click.sample(i);
        for(auto frame:{0,24000,48000,72000,96000,108000,156000}) {
            check(std::abs(samples[frame+1])>.001,"Click onset missing or mistimed");
            if(frame) check(std::abs(samples[frame-1000])<1e-8,"Click persisted outside envelope");
        }
        check(std::abs(samples[1])>std::abs(samples[24001]),"Bar accent not stronger");
        click.seek(72000);near(click.sample(72000),0,1e-12,"Seek onset phase incorrect");
        near(click.sample(72001),samples[72001],1e-7,"Seek changed click timing");
        d.tempo.clear();d.markers={{newId(),"meter","",Beat{0},6,8}};click.prepare(d,48000);
        float first=0,group=0;
        for(unsigned i=0;i<=36001;++i) {auto x=click.sample(i);if(i==1) first=x;if(i==36001) group=x;}
        near(first,group,1e-7,"6/8 compound accent not grouped 3+3");
    });
    test("Count-in freezes transport crosses callback boundary and resets", [&] {
        auto d=demoDocument();d.patterns[0].notes.clear();
        AudioEngine engine;engine.prepare(d,sine,48000);engine.beginCountIn(1,3,8);
        std::vector<float> samples(40000);
        engine.process(samples.data(),20000);
        check(engine.position()==0 && engine.countInRemaining()==16000,"Count-in advanced transport");
        check(std::abs(samples[2])>.001 && std::abs(samples[24002])>.001,"Count-in had no beat audio");
        engine.process(samples.data(),20000);
        check(engine.position()==4000 && !engine.countInRemaining(),"Count-in boundary lost music frames");
        check(std::all_of(samples.begin()+32000,samples.end(),[](float x){return x==0;}),"Count-in leaked into music");
        engine.beginCountIn(2,4,4);engine.reset();check(!engine.countInRemaining(),"Reset retained countdown");
        engine.setMetronome(true);engine.process(samples.data(),20000);
        check(std::abs(samples[2])>.001,"Monitor metronome not mixed");
        engine.setMetronome(false);engine.reset();engine.process(samples.data(),20000);
        check(std::all_of(samples.begin(),samples.end(),[](float x){return x==0;}),"Disabled metronome leaked into output");
        bool rejected=false;try {engine.beginCountIn(3,4,4);}catch(const std::invalid_argument &){rejected=true;}
        check(rejected,"Invalid count-in accepted");
    });
    test("Audio callback split preserves MIDI pre-roll wall-clock offset", [&] {
        auto document=demoDocument();document.patterns.front().notes.clear();AudioEngine engine;engine.prepare(document,sine,48000);
        engine.beginCountIn(1,3,8);std::vector<float> samples(36480*2);engine.process(samples.data(),36480);
        const auto start=engine.midiEventFirstTimestamp();check(start!=0 && engine.position()==480,"Split callback setup");
        check(engine.midiEventFrameAt(start+749999999)==-2,"Pre-roll timestamp accepted as music");
        check(engine.midiEventFrameAt(start+750000000)==0,"Music wall-clock boundary shifted");
        check(engine.midiEventFrameAt(start+755000000)==240,"Split callback dropped sample offset");
        engine.seek(1000);check(engine.midiEventFirstTimestamp()==0 && engine.midiEventFrameAt(start+755000000)==-1,"Seek retained pre-roll history");
    });
    test("Quantize selection preserves microtonal data and other tracks", [&] {
        auto d=demoDocument();auto &p=d.patterns[0];auto &a=p.notes[0];
        a.start=Beat::fromDouble(.13);a.duration=Beat::fromDouble(.37);
        a.pitch={PitchBinding::AbsoluteHz,431.123456,Ratio{"3","2"}};a.glideCents=32;a.glideBeats=.4;
        auto other=a;other.id=newId();other.channelId="other";p.notes.push_back(other);
        auto before=p;
        check(quantizeNotes(p,{before.notes[0].id,other.id},before.notes[0].channelId,{16,1,0,true,false})==1,"Quantize ignored track scope");
        near(p.notes[0].start.value(),.25,1e-12,"Nearest grid incorrect");
        auto expected=before.notes[0];expected.start=Beat{1,4};
        check(p.notes[0]==expected && p.notes.back()==before.notes.back(),"Quantize altered pitch velocity glide or other track");
        for(std::size_t n=1;n+1<p.notes.size();++n) check(p.notes[n]==before.notes[n],"Unselected note changed");
        auto id=p.notes[0].id;quantizeNotes(p,{id},p.notes[0].channelId,{12,1,0,true,true});
        check(p.notes[0].start==Beat{1,3} && p.notes[0].duration==Beat{1,3},"Triplet grid not exact rational");
        before=p;
        check(!quantizeNotes(p,{id},p.notes[0].channelId,{12,.5,0,true,true}) && p==before,"Partial strength shifted already-aligned exact triplets");
    });
    test("Quantize swing partial strength positive length and atomic rejection", [&] {
        Pattern p;Note n{newId(),Beat::fromDouble(1.36),Beat::fromDouble(.41),Pitch{},.7,"track"};p.notes={n};
        quantizeNotes(p,{n.id},"track",{16,.5,.2,true,true});
        near(p.notes[0].start.value(),1.33,1e-9,"Swing strength incorrect");
        near(p.notes[0].duration.value(),.455,1e-9,"Length strength incorrect");
        auto before=p;check(!quantizeNotes(p,{n.id},"track",{16,0,0,true,true}) && p==before,"Zero strength modified notes");
        quantizeNotes(p,{n.id},"track",{16,1,0,false,true});near(p.notes[0].start.value(),1.33,1e-9,"Length-only moved onset");
        p.notes[0].duration=Beat{1,1000000000};quantizeNotes(p,{n.id},"track",{16,1e-9,0,false,true});
        check(p.notes[0].duration.value()>0,"Short note collapsed to zero");
        before=p;bool rejected=false;try{quantizeNotes(p,{n.id},"track",{0,1,0,true,true});}catch(const std::invalid_argument &){rejected=true;}
        check(rejected && p==before,"Invalid settings modified source");
        auto bad=p.notes[0];bad.id=newId();bad.start=Beat{-1};p.notes.push_back(bad);before=p;rejected=false;
        try{quantizeNotes(p,{n.id,bad.id},"track",{16,1,0,true,true});}catch(const std::invalid_argument &){rejected=true;}
        check(rejected && p==before,"Invalid event left partial edits");
    });
    test("WAV PCM bit depths preserve frames and bound quantization error", [&] {
        auto d=demoDocument();d.channels[0].asset=pathToUtf8(sine);
        auto reference=out/("float-reference-"+newId()+".wav");
        exportProject(d,out,reference,nullptr,{48000,0});
        auto audio=SampleAsset::load(reference);
        for(auto encoding : {WavEncoding::Pcm16,WavEncoding::Pcm24}) {
            auto path=out/("pcm-"+newId()+".wav");exportProject(d,out,path,nullptr,{48000,0,encoding});
            SF_INFO info{};auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);
            check(file!=nullptr,"PCM output unreadable");
            auto subtype=info.format & SF_FORMAT_SUBMASK;sf_close(file);
            check(subtype==(encoding==WavEncoding::Pcm16?SF_FORMAT_PCM_16:SF_FORMAT_PCM_24),"Wrong PCM subtype");
            auto pcm=SampleAsset::load(path);check(pcm.frames()==audio.frames() && pcm.sampleRate==48000,"PCM timing changed");
            double lsb=encoding==WavEncoding::Pcm16?1./32768:1./8388608;
            for(size_t i=0;i<audio.stereo.size();++i)
                check(std::abs(pcm.stereo[i]-std::clamp(double(audio.stereo[i]),-1.,1.-lsb))<=lsb*2,"PCM quantization or clipping incorrect");
        }
        auto invalid=out/("bad-encoding-"+newId()+".wav");
        rejects([&]{exportWav(d,out,invalid,48000,nullptr,0,static_cast<WavEncoding>(99));});
        check(!std::filesystem::exists(invalid),"Invalid encoding created output");
    });
    test("Historical and world tuning presets validate and preserve notes through save", [&] {
        // 8 just, 12 historical, 16 Arabic, 10 Thaat and 6 Makam presets.
        check(tuningPresets().size()==52,"Preset catalogue count changed");
        std::vector<std::string> names;
        for (const auto &preset:tuningPresets()) names.push_back(preset.name);
        std::ranges::sort(names);
        check(std::adjacent_find(names.begin(),names.end())==names.end(),"Duplicate tuning preset");
        for(auto &preset:tuningPresets()) {
            auto values=scaleCents(preset.scale);
            check(values.front()==0 && std::abs(values.back()-1200)<1e-10,"Preset period incorrect");
            check(std::is_sorted(values.begin(),values.end()),"Preset not ascending");
            auto d=demoDocument();auto notes=d.patterns;d.tuning=preset.scale;validate(d);
            auto path=out/("preset-"+newId()+".cwv");saveProject(d,path);auto loaded=loadProject(path);
            check(loaded==d && loaded.patterns==notes,"Preset save changed music");
            auto hz=d.referenceHz*std::exp2(d.tuning.rootCents/1200);
            near(tuningSnap(hz,d),hz,1e-8,"Preset root did not snap");
        }
        auto find=[](const std::string &name) ->const TuningScale & {for(auto &p:tuningPresets()) if(p.name==name)return p.scale;throw std::runtime_error("Missing preset");};
        auto q=scaleCents(find("Quarter-comma meantone (Eb-G#)"));near(q[4],1200*std::log2(1.25),1e-9,"Meantone major third not pure");
        auto r=scaleCents(find("Jins Rast (24-EDO)"));near(r[2],350,1e-10,"Rast neutral third wrong");
        auto t=scaleCents(find("Cargah (53-koma)"));near(t[1],1200.*9/53,1e-9,"Cargah koma mapping wrong");
    });
    test("Scala export roundtrips presets exact ratios EDO and sanitized names", [&] {
        Document d;
        for(auto &p:tuningPresets()) {d.tuning=p.scale;auto restored=parseScala(serializeScala(d));check(restored.intervals==p.scale.intervals,"Export changed interval tokens");}
        for(int edo:{1,12,31,53,4096}) {
            d.tuning.mode="edo";d.edo=edo;auto values=scaleCents(parseScala(serializeScala(d)));
            check(values.size()==std::size_t(edo+1),"EDO export lost degrees");
            for(int k=0;k<=edo;++k)near(values[k],1200.*k/edo,1e-10,"EDO export precision changed");
        }
        d.edo=0;rejects([&]{serializeScala(d);});d.tuning=justScale();d.tuning.name="! name\nline\rtest";
        auto restored=parseScala(serializeScala(d));check(restored.intervals==d.tuning.intervals && restored.name=="Centweave: ! name line test","Scale name escaped into file structure");
    });
    test("Scala KBM export preserves silent gaps reference and negative degrees", [&] {
        auto m=parseKeyboardMapping("2\n48\n84\n60\n60\n431.1234567890123\n3\n0\nx\n");
        auto copy=parseKeyboardMapping(serializeKeyboardMapping(m));check(copy==m,"KBM export precision or silent gap changed");
        auto scale=parseScala("Non-octave\n3\n3/2\n2/1\n3/1\n");scale.keyboardMapping=m;auto restored=scale;restored.keyboardMapping=copy;
        for(int key=0;key<128;++key) check(mappedKeyHz(scale,key)==mappedKeyHz(restored,key),"KBM export changed frequency mapping");
        m.degrees={-2,3};m.formalOctave=-3;check(parseKeyboardMapping(serializeKeyboardMapping(m))==m,"Signed KBM degrees changed");
        m.size=0;m.degrees.clear();check(parseKeyboardMapping(serializeKeyboardMapping(m))==m,"Zero-sized KBM changed");
        m.referenceHz=double(NAN);rejects([&]{serializeKeyboardMapping(m);});
    });
    test("Automation musical cursor preview linear step fallback and endpoints", [&] {
        AutomationLane lane{newId(),"","gainDb",true,false,{{newId(),Beat{},0},{newId(),Beat(8),-24}}};
        near(automationValueAtBeat(lane,4,9),-12,1e-12,"Cursor linear value");
        near(automationValueAtBeat(lane,-2,9),0,0,"Cursor first hold");
        near(automationValueAtBeat(lane,20,9),-24,0,"Cursor last hold");
        lane.step=true;near(automationValueAtBeat(lane,4,9),0,0,"Cursor step hold");
        near(automationValueAtBeat(lane,8,9),-24,0,"Cursor step boundary");
        lane.enabled=false;near(automationValueAtBeat(lane,4,-6),-6,0,"Disabled preview fallback");
        lane.enabled=true;near(automationValueAtBeat(lane,double(NAN),3),3,0,"Nonfinite cursor fallback");
        lane.points.clear();near(automationValueAtBeat(lane,4,3),3,0,"Empty preview fallback");
    });
    test("Automation curve paste independence replacement and atomic validation", [&] {
        Document d;AutomationLane source{newId(),"","gainDb",false,true,{{newId(),Beat{},-3},{newId(),Beat(8),-24}}};
        d.automation={source};const auto notes=d.patterns;
        pasteAutomation(d,source,d.channels[0].id,"gainDb");const auto &copy=d.automation.back();
        check(copy.id!=source.id && copy.points[0].id!=source.points[0].id,"Pasted curve shares IDs");
        check(copy.points[1].at==Beat(8) && copy.points[1].value==-24 && !copy.enabled && copy.step,"Pasted curve lost settings");
        check(d.automation.front()==source && d.patterns==notes,"Paste modified source or notes");
        const auto targetId=copy.id,pointId=copy.points[0].id;
        pasteAutomation(d,source,d.channels[0].id,"gainDb");check(d.automation.size()==2 && d.automation.back().id==targetId && d.automation.back().points[0].id!=pointId,"Replace changed lane ID or reused point IDs");
        auto original=d;rejects([&]{pasteAutomation(d,source,"missing","gainDb");});check(d==original,"Invalid target partially applied");
        rejects([&]{pasteAutomation(d,source,d.channels[0].id,"pan");});check(d==original,"Mismatch partially applied");
        auto invalid=source;invalid.points[1].at=Beat{};rejects([&]{pasteAutomation(d,invalid,d.channels[0].id,"gainDb");});check(d==original,"Invalid points partially applied");
        saveProject(d,out/"copied-curves.cwv");check(loadProject(out/"copied-curves.cwv")==d,"Copied curves persistence");
    });
    test("Automation cursor paste preserves rational spacing and rejects range overflow", [&] {
        Document d;AutomationLane source{newId(),"","gainDb",true,false,{{newId(),Beat(2,3),-3},{newId(),Beat(5,3),-24}}};d.automation={source};
        pasteAutomation(d,source,d.channels[0].id,"gainDb",Beat(4));
        check(d.automation.back().points[0].at==Beat(4) && d.automation.back().points[1].at==Beat(5),"Cursor alignment lost relative timing");
        check(d.automation.front()==source,"Cursor paste changed source");
        pasteAutomation(d,source,d.channels[0].id,"gainDb",Beat(1,7));
        check(d.automation.back().points[0].at==Beat(1,7) && d.automation.back().points[1].at==Beat(8,7),"Cursor paste rounded rational time");
        auto original=d;rejects([&]{pasteAutomation(d,source,d.channels[0].id,"gainDb",Beat(1000000));});check(d==original,"Range overflow partially applied");
        rejects([&]{pasteAutomation(d,source,d.channels[0].id,"gainDb",Beat(-1));});check(d==original,"Negative cursor partially applied");
        rejects([&]{combineAutomationBeat(Beat(1,536870912),Beat(-17179869184LL),-1);});
        auto empty=source;empty.points.clear();rejects([&]{pasteAutomation(d,empty,d.channels[0].id,"gainDb",Beat(4));});check(d==original,"Empty cursor paste partially applied");
        saveProject(d,out/"offset-curves.cwv");check(loadProject(out/"offset-curves.cwv")==d,"Cursor paste persistence");
    });
    test("Automation time transform preserves rational timing identities and atomic failure", [&] {
        Document d;AutomationLane lane{newId(),"","gainDb",false,true,{{newId(),Beat(2,3),-3},{newId(),Beat(5,3),-24}}};d.automation={lane};
        const auto original=d;transformAutomation(d,lane.id,Beat(1,7),Beat(3,2));
        check(d.automation[0].points[0].at==Beat(1,7) && d.automation[0].points[1].at==Beat(23,14),"Transform lost rational spacing");
        check(d.automation[0].id==lane.id && d.automation[0].points[0].id==lane.points[0].id && d.automation[0].points[1].value==-24 && !d.automation[0].enabled && d.automation[0].step,"Transform changed identities or values");
        check(d.patterns==original.patterns,"Transform changed notes");
        auto transformed=d;rejects([&]{transformAutomation(d,lane.id,Beat(-1),Beat(1));});check(d==transformed,"Negative transform partially applied");
        rejects([&]{transformAutomation(d,lane.id,Beat(0),Beat(0));});check(d==transformed,"Zero scale partially applied");
        rejects([&]{transformAutomation(d,lane.id,Beat(1000000),Beat(2));});check(d==transformed,"Transform range overflow partially applied");
        rejects([&]{transformAutomation(d,"missing",Beat(0),Beat(1));});check(d==transformed,"Missing transform partially applied");
        rejects([&]{combineAutomationBeat(Beat(0),Beat(1),2);});
        saveProject(d,out/"transformed-curve.cwv");check(loadProject(out/"transformed-curve.cwv")==d,"Transform persistence");
    });
    test("Selected transpose preserves continuous pitch bindings timing and track scope", [&] {
        Pattern p;Note a{newId(),Beat(1,3),Beat(2,3),Pitch{PitchBinding::AbsoluteHz,standardHz(73),Ratio{"5","4"}},.7,"one",35,2};
        auto b=a;b.id=newId();b.pitch=Pitch::relative(432);auto ghost=a;ghost.id=newId();ghost.channelId="other";p.notes={a,b,ghost};
        auto original=p;std::unordered_set<std::string> selection{a.id,b.id,ghost.id};
        check(transposeNotes(p,selection,"one",32,440)==2,"Transpose track scope");
        near(p.notes[0].pitch.hz(440),564.707394928,1e-8,"Transpose C sharp +32 cents");
        near(p.notes[1].pitch.value,b.pitch.value+32./1200,1e-15,"Relative transpose binding");
        check(p.notes[1].pitch.binding==PitchBinding::RelativeToReference && !p.notes[0].pitch.exactRatio,"Transpose ratio or binding");
        auto expected=original;expected.notes[0].pitch=p.notes[0].pitch;expected.notes[1].pitch=p.notes[1].pitch;check(p==expected,"Transpose changed timing glide velocity or ghost notes");
        auto shifted=p;rejects([&]{transposeNotes(p,selection,"one",double(NAN),440);});check(p==shifted,"Invalid transpose partially applied");
        rejects([&]{transposeNotes(p,selection,"one",12001,440);});check(p==shifted,"Out of range transpose partially applied");
        check(transposeNotes(p,selection,"one",0,440)==0 && p==shifted,"Zero transpose changed data");
        Document d;d.patterns[0]=p;d.channels[0].id="one";auto other=d.channels[0];other.id="other";d.channels.push_back(other);d.clips[0].patternId=p.id;
        saveProject(d,out/"transposed-notes.cwv");check(loadProject(out/"transposed-notes.cwv")==d,"Transpose persistence");
    });
    test("Selected velocity adjustment preserves pitch timing and scope with atomic rejection", [&] {
        Pattern p;Note a{newId(),Beat(1,3),Beat(2,3),Pitch::relative(432),.4,"one",35,2};auto b=a;b.id=newId();b.velocity=.8;auto ghost=a;ghost.id=newId();ghost.channelId="other";p.notes={a,b,ghost};
        auto original=p;std::unordered_set<std::string> selected{a.id,b.id,ghost.id};
        check(adjustNoteVelocities(p,selected,"one",true,200)==2,"Velocity change count");
        near(p.notes[0].velocity,.8,1e-12,"Velocity scale");near(p.notes[1].velocity,1,0,"Velocity ceiling");
        auto expected=original;expected.notes[0].velocity=.8;expected.notes[1].velocity=1;check(p==expected,"Velocity changed other note data or ghost");
        check(adjustNoteVelocities(p,selected,"one",false,25)==2,"Uniform velocity count");near(p.notes[0].velocity,.25,0,"Uniform velocity");near(p.notes[1].velocity,.25,0,"Uniform second velocity");
        auto before=p;check(adjustNoteVelocities(p,selected,"one",true,100)==0 && p==before,"Neutral scaling changed notes");
        rejects([&]{adjustNoteVelocities(p,selected,"one",false,101);});check(p==before,"Invalid adjustment partially applied");
        auto invalid=p;invalid.notes[1].velocity=double(NAN);auto prior=invalid;rejects([&]{adjustNoteVelocities(invalid,selected,"one",false,50);});
        check(invalid.notes[0]==prior.notes[0] && std::isnan(invalid.notes[1].velocity),"Invalid source partially applied");
        Document d;d.patterns[0]=p;d.channels[0].id="one";auto other=d.channels[0];other.id="other";d.channels.push_back(other);d.clips[0].patternId=p.id;
        saveProject(d,out/"velocity-notes.cwv");check(loadProject(out/"velocity-notes.cwv")==d,"Velocity persistence");
    });
    test("Selected repetition preserves rational spacing properties and atomic failure", [&] {
        Pattern p;Note a{newId(),Beat(1,7),Beat(2,7),Pitch{PitchBinding::RelativeToReference,.3,Ratio{"5","4"}},.42,"one",31,2};
        auto b=a;b.id=newId();b.start=Beat(6,7);b.duration=Beat(3,7);auto ghost=a;ghost.id=newId();ghost.channelId="other";ghost.duration=Beat(100);p.notes={a,b,ghost};auto original=p;
        auto ids=duplicateNotes(p,{a.id,b.id,ghost.id},"one");check(ids.size()==2 && p.notes.size()==5,"Repeat track scope");
        auto expectedA=a;expectedA.id=ids[0];expectedA.start=Beat(9,7);auto expectedB=b;expectedB.id=ids[1];expectedB.start=Beat(2);
        check(p.notes[3]==expectedA && p.notes[4]==expectedB,"Repeat rounded timing or changed expressive pitch data");
        check(p.notes[0]==a && p.notes[1]==b && p.notes[2]==ghost && ids[0]!=a.id && ids[1]!=b.id && ids[0]!=ids[1],"Repeat changed original or reused IDs");
        auto second=duplicateNotes(p,{ids[0],ids[1]},"one");check(second.size()==2 && p.notes[5].start==Beat(17,7) && p.notes[6].start==Beat(22,7),"Repeated selection did not chain");
        auto before=p;check(duplicateNotes(p,{},"one").empty() && p==before,"Empty repeat changed data");
        auto invalid=original;invalid.notes[1].start=Beat(1000000);before=invalid;rejects([&]{duplicateNotes(invalid,{a.id,b.id},"one");});check(invalid==before,"Invalid repeat partially applied");
        rejects([&]{combineBeat(Beat(0),Beat(1),0);});rejects([&]{combineBeat(Beat(1,536870912),Beat(-17179869184LL),-1);});
        Document d;d.patterns[0]=p;d.channels[0].id="one";auto other=d.channels[0];other.id="other";d.channels.push_back(other);d.clips[0].patternId=p.id;
        saveProject(d,out/"repeated-notes.cwv");check(loadProject(out/"repeated-notes.cwv")==d,"Repeat persistence");
    });
    test("Selected time transform preserves rational pitch data and rejects edits atomically", [&] {
        Pattern p;Note a{newId(),Beat(1,7),Beat(2,7),Pitch{PitchBinding::RelativeToReference,.3,Ratio{"5","4"}},.42,"one",31,2};
        auto b=a;b.id=newId();b.start=Beat(6,7);b.duration=Beat(3,7);auto ghost=a;ghost.id=newId();ghost.channelId="other";p.notes={a,b,ghost};auto original=p;
        std::unordered_set<std::string> selection{a.id,b.id,ghost.id};
        check(selectedNoteTimeOrigin(p,selection,"one")==Beat(1,7),"Time origin lost fractions");
        check(transformNoteTimes(p,selection,"one",Beat(1,3),Beat(3,2),true)==2,"Time transform scope/count");
        auto expected=original;expected.notes[0].start=Beat(1,3);expected.notes[0].duration=Beat(3,7);expected.notes[0].glideBeats=3;
        expected.notes[1].start=Beat(59,42);expected.notes[1].duration=Beat(9,14);expected.notes[1].glideBeats=3;
        check(p==expected,"Time transform rounded fractions or changed pitch velocity IDs/ghost");
        auto neutral=p;check(transformNoteTimes(p,selection,"one",Beat(1,3),Beat(1),true)==0 && p==neutral,"Neutral transform changed notes");
        auto noGlide=original;transformNoteTimes(noGlide,selection,"one",Beat(1,7),Beat(1,2),false);check(noGlide.notes[0].glideBeats==2,"Unchecked glide scaling changed glide");
        auto before=p;rejects([&]{transformNoteTimes(p,selection,"one",Beat(-1),Beat(1),true);});check(p==before,"Negative target partially applied");
        rejects([&]{transformNoteTimes(p,selection,"one",Beat(0),Beat(0),true);});check(p==before,"Zero scale partially applied");
        rejects([&]{transformNoteTimes(p,selection,"one",Beat(1000000),Beat(2),true);});check(p==before,"Range overflow partially applied");
        auto invalid=original;invalid.notes[1].glideBeats=100000;before=invalid;rejects([&]{transformNoteTimes(invalid,selection,"one",Beat(0),Beat(2),true);});check(invalid==before,"Late glide failure partially applied");
        check(transformNoteTimes(p,{},"one",Beat(0),Beat(1),true)==0,"Empty transform created changes");
        Document d;d.patterns[0]=p;d.channels[0].id="one";auto other=d.channels[0];other.id="other";d.channels.push_back(other);d.clips[0].patternId=p.id;
        saveProject(d,out/"time-transformed-notes.cwv");check(loadProject(out/"time-transformed-notes.cwv")==d,"Time transform persistence");
    });
    test("Note paste preserves rational timing expression and rejects atomically", [&] {
        Pattern p;Note a{newId(),Beat(1,7),Beat(2,7),Pitch{PitchBinding::RelativeToReference,.3,Ratio{"5","4"}},.42,"old",31,2};
        auto b=a;b.id=newId();b.start=Beat(6,7);const std::vector<Note> source{b,a};
        auto ids=pasteNotes(p,source,"piano",Beat(1,3));check(ids.size()==2,"Paste count");
        auto expectedB=b;expectedB.id=ids[0];expectedB.channelId="piano";expectedB.start=Beat(22,21);
        auto expectedA=a;expectedA.id=ids[1];expectedA.channelId="piano";expectedA.start=Beat(1,3);
        check(p.notes==std::vector<Note>{expectedB,expectedA},"Paste rounded timing or changed properties");
        check(source==std::vector<Note>{b,a} && ids[0]!=b.id && ids[1]!=a.id,"Paste modified clipboard or reused IDs");
        auto before=p;rejects([&]{pasteNotes(p,source,"piano",Beat(1000000));});check(p==before,"Overflow paste partially applied");
        rejects([&]{pasteNotes(p,source,"piano",Beat(-1));});check(p==before,"Negative paste partially applied");
        Document d;d.patterns[0]=p;saveProject(d,out/"pasted-notes.cwv");check(loadProject(out/"pasted-notes.cwv")==d,"Paste roundtrip");
    });
    if(!selectedCase.empty() && selectedMatches!=1){std::cerr<<"Expected exactly one named case, matched "<<selectedMatches<<"\n";return 2;}
    std::cout << (failures ? "FAILED " : "ALL PASSED ") << failures << " failing cases\n";
    return failures ? 1 : 0;
}
