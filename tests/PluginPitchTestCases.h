// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "app/PluginPitchCalibration.h"
#include "plugins/ClapMidi2.h"
#include "plugins/Vst3PianoWheels.h"
#include "engine/PianoPitchReserve.h"
#include "instruments/BuiltinFactory.h"

static void pluginPitchTests() {
    test("Pitch cache separates binaries patches and tuning targets", [] {
        using namespace pitchTest;
        const auto dir=std::filesystem::temp_directory_path()/("cw-cal-"+newId());
        std::filesystem::create_directories(dir);
        const auto path=dir/"synth.dll";
        std::ofstream(path,std::ios::binary)<<"build1";
        const auto time=std::filesystem::last_write_time(path);
        const std::string state=R"(cwv-plugin-state:{"native":"abcdeffe","parameters":[{"id":7,"value":0.5}],"version":1})";
        auto test=makeTest(440,TuningScale{},12);
        Progress progress;
        PluginPitchAdjustment trim;
        trim.keyCents[69]=-.34;
        auto proposal=pluginStateWithPitchAdjustment(state,trim);
        auto record=cacheRecord(Repair::PerKey,proposal);
        check(record.find("abcdeffe")==std::string::npos && record.find("\"id\":7")==std::string::npos,"Patch leaked into cache");
        auto restored=cachedProposal(record,state,true);
        check(restored && restored->second==proposal && !cachedProposal(record,state,false),"Key trim round trip");
        check(cacheRecord(Repair::Range,proposal).empty(),"Plugin parameter edits must never be cached");
        auto route=pluginStateWithMpeOutput(state,{false,15,2,true});
        auto channels=cachedProposal(cacheRecord(Repair::Vst2Channels,route),state,false);
        check(channels && channels->second==route,"Lost MPE settings");
#ifdef _WIN32
        const PitchCache entry(dir,path,0,state,test,true,progress);
        entry.write(record);
        auto lookup=[&](const std::string &patch,int slot=0,bool keys=true){
            return PitchCache(dir,path,slot,patch,test,keys,progress).read();
        };
        check(lookup(state)==record,"Independent session failed to read exact match");
        auto patch=state;
        patch[patch.find("abcdeffe")]='1';
        check(lookup(patch).empty(),"Reused a different native state");
        patch=state;
        patch[patch.find("0.5")+2]='6';
        check(lookup(patch).empty() && lookup(state,1).empty() && lookup(state,0,false).empty(),"Wrong parameter, preset or purpose");
        test.readings.front().targetHz+=.1;
        check(lookup(state).empty(),"Reused a different tuning");
        test=makeTest(440,TuningScale{},12);
        std::ofstream(path,std::ios::binary)<<"build2";
        std::filesystem::last_write_time(path,time);
        check(lookup(state).empty(),"Different build with same file size and timestamp");
        for(auto &file:std::filesystem::directory_iterator(dir/"pitch-v1"))
            std::ofstream(file.path(),std::ios::app)<<"!";
        check(entry.read().empty(),"Corrupt calibration accepted");
        entry.write(record);
        check(entry.read()==record,"Failed to replace corrupt cache");
#endif
        std::filesystem::remove_all(dir);
    });
    test("MIDI 2.0 UMP pitch boundaries and control scaling", [] {
        using namespace clapMidi2;
        check(!pitchValue(NAN) && !pitchValue(INFINITY) && !pitchValue(-.1) && !pitchValue(128),"Invalid MIDI 2.0 pitch");
        check(pitchValue(0)==0u && pitchValue(127.999999999)==UINT32_MAX,"Pitch overflow at end of MIDI range");
        check(!pitch79(-.1) && !pitch79(NAN) && !pitch79(128) && pitch79(127.9999)==65535,"Pitch 7.9 bounds");
        const auto attack=note79(4,68,.5,*pitch79(69.5));
        check(attack.first==0x40944403 && attack.second==0x80008b00,"Note On attribute 3 encoding");
        check(!bend(0,64,49,48) && bend(0,64,-24,48)->second==0x40000000,"Relative 32-bit bend");
        const auto p=pitch(15,69,pitchValue(69.5).value());
        check(p.first==0x400f4503 && p.second==0x8b000000,"Wrong MIDI 2.0 PNCC #3 or 7.25 format");
        check(note(0,60,.5,true).second==0x80000000 && note(0,60,1,true).second==0xffff0000,"Velocity packing");
        check(control(0,7,0).second==0 && control(4,10,64).second==0x80000000 &&
              control(0,64,127).second==UINT32_MAX && control(0,84,127).second==0xfe000000,"Wrong UMP CC scaling");
        check(!supportsControl(6) && !supportsControl(100) && supportsControl(64),"RPN exposed as a MIDI 2.0 switch");
        check(program(3,41).first==0x40c30000 && program(3,41).second==0x29000000,"Program encoding");
        check(!PluginPitchAdjustment{2,1,false,true}.valid() && !PluginPitchAdjustment{1,1,true,true}.valid(),
              "MIDI 2.0 mixed with a wheel correction");
    });
    test("Pitch transport selection ranks measured accuracy without sacrificing coverage", [] {
        const auto measured=[](double delta){
            auto t=pitchTest::makeTest(440,TuningScale{},12);
            for(auto &r:t.readings){
                r.status=pitchTest::Reading::Status::Measured;
                const double midi=69+12*std::log2(r.targetHz/440.);
                r.measuredHz=r.targetHz*std::exp2(std::abs(midi-std::round(midi))<1e-8 ? 0 : delta/1200);
            }
            t.finish();
            return t;
        };
        const auto poor=measured(8),best=measured(.05),close=measured(.08),good=measured(1);
        check(pitchTest::preferMeasuredRoute(poor,good,false) && pitchTest::preferMeasuredRoute(good,best,true),
              "Stopped at first usable result");
        check(!pitchTest::preferMeasuredRoute(best,good,true) && !pitchTest::preferMeasuredRoute(close,best,true),
              "Changed route for noise or less accurate measurements");
        auto missing=best;
        missing.readings.front().status=pitchTest::Reading::Status::Missing;
        missing.finish();
        check(!pitchTest::preferMeasuredRoute(poor,missing,false),"Preferred a route with dropped measurements");
    });
    test("Independent tuning rejects missing or flattened JI chords", [] {
        auto source=pitchTest::makeTest(440,TuningScale{},12);
        for(auto &r:source.readings){
            r.status=pitchTest::Reading::Status::Measured;
            r.measuredHz=r.targetHz*std::exp2(18./1200);
        }
        source.finish();
        check(pitchTest::verifiedChords(source) && !pitchTest::collapsedChordBends(source),
              "A uniform patch offset was mistaken for a shared wheel");
        const auto &chords=*std::ranges::find(source.groups,"JI · I IV V I",&pitchTest::Group::name);
        auto stretched=source;
        for(auto &r:stretched.readings){
            const double key=std::round(69+12*std::log2(r.targetHz/440));
            r.measuredHz=r.targetHz*std::exp2((key-69)*.6/1200);
        }
        stretched.finish();
        check(!pitchTest::verifiedChords(stretched) && pitchTest::maximumCadenceResponseError(stretched).value_or(10)<1.e-6,
              "Keyboard stretch must remain visible without being mistaken for ignored JI shifts");
        auto missingFlat=source;
        missingFlat.readings.back().status=pitchTest::Reading::Status::Rejected;
        missingFlat.finish();
        check(!pitchTest::maximumCadenceResponseError(missingFlat),"Incomplete comparison reported");
        check(!pitchTest::verifiedChords(missingFlat),"Missing Gb voice escaped calibration checks");
        auto flattened=source;
        for(std::size_t i=chords.first;i<chords.first+chords.count;++i){
            auto &note=flattened.readings[i];
            const auto key=std::round(69+12*std::log2(note.targetHz/440));
            note.measuredHz=standardHz(key+.18);
        }
        flattened.finish();
        check(pitchTest::maximumCadenceResponseError(flattened).value_or(0)>13,"Flattened thirds missed");
        check(!pitchTest::verifiedChords(flattened) && pitchTest::collapsedChordBends(flattened),
              "12 EDO chord passed as independently tuned JI");
        auto missing=source;
        missing.readings[chords.first+1].status=pitchTest::Reading::Status::Rejected;
        missing.finish();
        check(!pitchTest::verifiedChords(missing) && !pitchTest::collapsedChordBends(missing) &&
              !pitchTest::preservesNotes(source,missing),
              "A dropped voice passed route verification");
        const std::string state=R"(cwv-plugin-state:{"native":"ABCD","parameters":[],"version":1})";
        const MpeOutputConfig zone{false,15,2,true};
        PluginPitchAdjustment route{.5,.5};
        route.originalMpe=MpeOutputConfig{};
        const auto split=pluginStateWithPitchAdjustment(pluginStateWithMpeOutput(state,zone),route);
        check(pluginMpeOutputState(split)==zone && pluginPitchAdjustment(split)==route &&
              pluginStateWithoutPitchAdjustment(split)==state,"VST2 channel split or reset lost its route");
    });
    test("Measured controls guard plugin pitch route selection", [] {
        pitchTest::ControlResponse baseline;
        baseline.change={12.,8.,-20.,18.};
        check(baseline.preserves(baseline),"Identical controls rejected");
        for(std::size_t i=0;i<4;++i){
            auto lost=baseline;
            lost.change[i].reset();
            check(!lost.preserves(baseline),"Missing controller accepted");
            lost.change[i]=-*baseline.change[i];
            check(!lost.preserves(baseline),"Reversed controller accepted");
            lost.change[i]=.1;
            check(!lost.preserves(baseline),"Lost controller accepted");
        }
        check(baseline.preserves({}),"Previously untested controls blocked");
        std::vector<PluginParameter> params={{3,"Bend range",0.}};
        const auto a=pitchTest::disabledBendRange(params,"vst3");
        params.front().id=73;
        const auto b=pitchTest::disabledBendRange(params,"vst2");
        check(a && b && a->target==b->target,"Parameter ID inferred a range");
        params.front().defaultValue=.35;
        check(pitchTest::disabledBendRange(params,"clap")->target==.35,"Declared default ignored");
    });
    test("Bend range repair targets only an unambiguous inactive parameter", [] {
        std::vector<PluginParameter> parameters={{1,"Pitch",0.},{2,"Bend range",0.}};
        const auto trial=[&]{return pitchTest::disabledBendRange(parameters,"vst2");};
        check(trial() && trial()->id==2,"Wrong range parameter");
        parameters[1].value=.25;
        check(!trial(),"A user's existing bend range was overwritten");
        parameters[1].value=0.;
        parameters[1].readOnly=true;
        check(!trial(),"A meter qualified as a range control");
        parameters[1].readOnly=false;
        parameters.push_back({3,"Pitch Bend Range",0.});
        check(!trial(),"Ambiguous bend ranges were edited");
    });
    test("Pitch calibration measures both signs on held notes and new attacks", [] {
        // Simulate a receiver whose fixed range is twice the host range going
        // up, and half the host range going down. Its preset is 18 cents sharp.
        struct Synth final : IInstrument {
            double key=0,hz=0,phase=0;
            PluginPitchAdjustment adjustment;
            bool ignores=false;
            bool noteOn(std::uint64_t id,double target,double) override {
                key=std::round(69+12*std::log2(target/440));
                setPitch(id,target);
                return true;
            }
            void setPitch(std::uint64_t,double target) override {
                const double offset=adjustment.offset(69+12*std::log2(target/440)-key);
                hz=standardHz(key+.18+(ignores ? 0 : offset*(offset<0?.5:2)));
            }
            void noteOff(std::uint64_t) override {hz=0;}
            void releaseAllNotes(std::uint64_t) override {hz=0;}
            void silence() override {hz=0;}
            std::size_t logicalVoices() const override {return hz>0;}
            void render(float *output,int frames) override {
                for(int n=0;n<frames;++n) {
                    phase+=hz/pitchTest::sampleRate;
                    output[2*n]=output[2*n+1]=hz>0 ? float(.2*std::sin(2*std::numbers::pi*phase)) : 0;
                }
            }
        } synth;
        pitchTest::Progress progress;
        auto measured=pitchTest::probeResponse(synth,progress);
        using Kind=pitchTest::ResponseKind;
        check(measured.kind==Kind::Scaled,"Linear range error was not detected");
        near(measured.mean(0).value(),100,.02,"+50c response not measured");
        near(measured.mean(1).value(),-25,.02,"-50c response not measured");
        near(measured.up,.5,.0001,"Upward scale factor");
        near(measured.down,2,.0001,"Downward scale factor");
        synth.adjustment={measured.up,measured.down};
        auto fixed=pitchTest::probeResponse(synth,progress);
        check(fixed.matched(),"Compensation did not restore both directions");
        near(fixed.probes[0].centreHz,standardHz(69.18),.01,"Preset detuning was overwritten");
        // A repeatable 2% slope error is smaller than the coarse 1.75c
        // tolerance. Exercise the rendered audio, including unequal directions.
        synth.adjustment={.49,2.04};
        const auto slight=pitchTest::probeResponse(synth,progress);
        check(slight.matched(),"Fine tilt should retain the native route");
        const auto factors=slight.fineScales();
        near(factors[0],1/.98,.0001,"Fine upward bend gain");
        near(factors[1],1/1.02,.0001,"Fine downward bend gain");
        synth.adjustment.up*=factors[0];
        synth.adjustment.down*=factors[1];
        const auto tuned=pitchTest::probeResponse(synth,progress);
        for(std::size_t i=0;i<pitchTest::offsets.size();++i)
            near(tuned.mean(i).value(),pitchTest::offsets[i],.02,"Fine trim missed target");
        near(tuned.probes[0].centreHz,standardHz(69.18),.01,"Fine trim moved the preset centre");
        check(tuned.fineScales()==std::array{1.,1.},"Clean bend must not be corrected again");
        auto unstable=slight;
        unstable.probes[1].cents[4]=25.;
        check(unstable.fineScales()[0]==1 && unstable.fineScales()[1]!=1,"Attack drift changed the wrong direction");
        synth.adjustment={measured.up,measured.down};
        auto deadZone=fixed;
        for(auto &probe:deadZone.probes)
            for(auto &value:probe.cents)*value-=std::copysign(.96,*value);
        deadZone.classify();
        near(deadZone.centreLoss(),.96,.02,"Fixed centre loss not detected");
        check(deadZone.fineScales()==std::array{1.,1.},"Centre loss misidentified as gain");
        deadZone.probes[1].cents[4]=25.;
        check(!deadZone.centreLoss(),"Unstable centre loss mistaken for dead zone");
        check(pitchTest::verifiesSmallBends(synth,fixed,progress),"Small inversions failed after gain correction");
        auto narrow=fixed;
        for(auto &probe:narrow.probes)
            for(std::size_t i=0;i<pitchTest::offsets.size();++i)
                probe.cents[i]=100*std::round(pitchTest::offsets[i]*8192/4800)/8192;
        narrow.classify();
        check(narrow.kind==Kind::Scaled,"A fixed one-semitone MPE receiver was mistaken for silence");
        near(narrow.up,48,.001,"Narrow positive MPE response");
        near(narrow.down,48,.001,"Narrow negative MPE response");
        narrow.probes[1].cents[5]=.5;
        narrow.classify();
        check(narrow.kind==Kind::Unresponsive,"Small random drift was amplified as a real bend");
        synth.ignores=true;
        check(pitchTest::probeResponse(synth,progress).kind==Kind::Unresponsive,"Unresponsive bend was calibrated");
        for(auto &probe:fixed.probes)for(unsigned i=0;i<4;++i)probe.cents[i]=0;
        fixed.classify();
        check(fixed.kind==Kind::OnsetOnly,"Onset-only tuning was reported live");
        measured.probes[1].cents[1]=-150;
        measured.classify();
        check(measured.kind==Kind::Inconsistent,"Nonlinear bend was calibrated");
        measured.probes[1].cents[1].reset();
        measured.classify();
        check(measured.kind==Kind::Inconclusive && !measured.mean(1),"Missing pitch was treated as silence");
        progress.cancel=true;
        bool cancelled=false;
        try {pitchTest::probeResponse(synth,progress);}catch(const pitchTest::Cancelled &){cancelled=true;}
        check(cancelled,"Cancelled pitch probe continued");
    });
    test("Bend repair preserves quarter tones across the keyboard", [] {
        auto before=pitchTest::makeTest(432.,TuningScale{},12);
        for(auto &row:before.readings){
            row.measuredHz=row.targetHz*std::exp2(.18/12);
            row.status=pitchTest::Reading::Status::Measured;
        }
        const auto sweep=std::ranges::find(before.groups,"24 EDO",&pitchTest::Group::name);
        check(sweep!=before.groups.end(),"Missing 24 EDO sweep");
        const auto a=sweep->first+1;
        auto good=before;
        before.readings[a].measuredHz*=std::exp2(.5/12);
        before.finish();
        good.finish();
        check(pitchTest::preservesNotes(before,good),"Repair with unchanged master tuning rejected");
        auto bad=good;
        bad.readings[a+4].measuredHz*=std::exp2(-.25/12);
        bad.finish();
        check(bad.summary.rms<before.summary.rms && !pitchTest::preservesNotes(before,bad),
              "Lower RMS hid an incorrect quarter tone on a different key");
    });
    test("A sustained piano only reuses unprotected wheels without moving their pitch", [] {
        struct Wheel { unsigned value=8192; };
        std::array<Wheel,16> wheels{};
        wheels[9].value=7500;
        wheels[10].value=7550;
        wheels[12].value=7551;
        wheels[13].value=7551;
        Vst3PianoWheels use;
        use.observe(9,0,true);
        use.observe(10,0,true);
        use.observe(12,0,false); // live key
        use.observe(13,2,true);  // different owner
        check(use.canRestrike(9) && use.canRestrike(10) && !use.canRestrike(12) &&
              !use.canRestrike(13) && !use.canRestrike(1),"Invalid damper re-strike");
        check(use.nearestHeld(7551,wheels)==10,"Took a live or foreign wheel");
        use.observe(10,0,true);
        check(!use.canRestrike(10),"Released a wheel shared by two keys");
        use.protectedChannels|=1u<<10;
        check(use.nearestHeld(7551,wheels)==9,"Selected a protected channel");
        check(!use.nearestHeld(8190,wheels),"Used a worse pitch than the source wheel");
        use.observe(4,9,false);
        check(!use.canRestrike(9) && !use.nearestHeld(7551,wheels),"Took an explicit MIDI source");
    });
    test("Piano fixed pitch sharing preserves expressive notes and pedal ownership", [] {
        struct Wheel {unsigned value=8192;};
        std::array<Wheel,16> wheels{};
        wheels[4].value=7872;
        wheels[5].value=7873;
        Vst3PianoWheels use;
        use.observe(4,0,false,true);
        use.observe(5,0,false);
        check(use.matching(7872,wheels)==4 && !use.matching(7873,wheels),"A moving voice was treated as fixed");
        check(!use.nearestHeld(7872,wheels) && !use.canRestrike(4),"Borrowed an active key for a different pitch");
        use.observe(4,0,true);
        check(use.canShare(4) && !use.canRestrike(4),"A fixed companion lost its channel");
        use.observe(7,4,true);
        check(!use.matching(7872,wheels),"Shared a wheel with a different MIDI source");
        use.observe(0,0,true);
        check(use.matching(8192,wheels)==0 && !use.matching(8193,wheels),"Source channel or one-unit difference ignored");
        use.protectedChannels|=1;
        check(!use.matching(8192,wheels),"Borrowed a captured or reserved channel");
    });
    test("Piano pedal reserve counts exact calibrated wheels across key releases", [] {
        RenderPlan plan;
        PluginPitchAdjustment trim;
        for(unsigned i=0;i<18;++i){
            const auto key=40+i;
            // Initially 18 different keys all need the same bend.
            const double hz=440*std::exp2((double(key)-69)/12);
            PlaybackEvent note{4*i,i+1,hz,.75,true};
            note.fixedPitch=true;
            plan.events.push_back(note);
            note.frame+=3;note.on=false;
            plan.events.push_back(note);
        }
        RenderPlan::MidiEvent pedal{};
        pedal.controller=64;pedal.value=95;
        pedal.frame=1; // The first key is already down.
        plan.midiEvents.push_back(pedal);
        check(!needsPedalPitchReserve(plan,0,trim),"Shared unisons started a second piano");
        for(unsigned i=0;i<15;++i)trim.keyCents[i+40]=(i+1)/40.96;
        check(!needsPedalPitchReserve(plan,0,trim),"16 bend codes overflowed");
        trim.keyCents[55]=16/40.96;
        check(needsPedalPitchReserve(plan,0,trim),"17th wheel under the damper was missed");
        trim.keyCents[56]=17/40.96;
        check(needsPedalPitchReserve(plan,0,trim),"18th calibrated wheel was missed");
        check(!needsPedalPitchReserve(plan,1,trim),"Different instrument inherited the pedal");
        pedal.frame=25;pedal.value=98;
        plan.midiEvents.push_back(pedal);
        check(needsPedalPitchReserve(plan,0,trim),"Continuous pedal pressure split a stroke");
        plan.midiEvents.back().value=0;
        check(!needsPedalPitchReserve(plan,0,trim),"Pedal up failed to release old keys");
        plan.midiEvents.clear();
        check(!needsPedalPitchReserve(plan,0,trim),"Unpedalled notes allocated an extra processor");
    });
    test("Piano reserve ignores foreign pedals moving notes and tuning messages", [] {
        RenderPlan plan;
        for(unsigned i=0;i<17;++i){
            PlaybackEvent note{i,i+1,440*std::exp2(double(i)/1200),.75,true};
            note.fixedPitch=true;
            plan.events.push_back(note);
        }
        auto &pedal=plan.midiEvents.emplace_back();
        pedal.controller=64;pedal.value=127;
        check(needsPedalPitchReserve(plan,0,{}),"Damper on the first frame was ignored");
        pedal.address.channel=1;
        check(!needsPedalPitchReserve(plan,0,{}),"Off-channel pedal triggered a reserve");
        pedal.address.channel=0;pedal.value=63;
        check(!needsPedalPitchReserve(plan,0,{}),"Half-open pedal counted as sustain");
        pedal.value=64;
        plan.events.edit().back().fixedPitch=false;
        check(!needsPedalPitchReserve(plan,0,{}),"Moving attack counted as a fixed note");
        plan.events.edit().back().fixedPitch=true;
        PluginPitchAdjustment mts; mts.mts=true;
        check(!needsPedalPitchReserve(plan,0,mts),"MTS allocated a pitch-bend reserve");
        check(Vst3PianoWheels::nearestKey(72.5)==72 &&
              Vst3PianoWheels::wheel(-.5,2)==6144 && !Vst3PianoWheels::wheel(2.1,2),
              "Wheel forecast differed from the host at a key boundary");
    });
    test("Only stationary VST3 onsets request fixed pitch sharing", [] {
        auto d=demoDocument();
        auto &p=d.patterns.front();
        auto &c=d.channels.front();
        c.kind="vst3";c.asset="test.vst3";
        p.notes={{"fixed",Beat{},Beat(1),{PitchBinding::AbsoluteHz,440},.75,c.id}};
        auto &n=p.notes.front();
        const auto fixed=[&](){
            const auto compiled=compilePlayback(d,48000);
            const auto onset=std::ranges::find_if(compiled.events,[](const auto &e){return e.on;});
            check(onset!=compiled.events.end(),"No VST3 attack compiled");
            return onset->fixedPitch;
        };
        check(fixed(),"Fixed VST3 pitch missed");
        n.glideCents=4;
        check(!fixed(),"Glide may not share a fixed wheel");
        n.glideCents=0;
        n.pitchCurve={{Beat{},0},{Beat(1,2),-1.5}};
        check(!fixed(),"Bent note may not share a fixed wheel");
        n.pitchCurve.clear();n.midiChannel=2;
        check(!fixed(),"Explicit channel treated as the default piano source");
    });
    test("Treble stretch needs stable neighbours and a verified shifted attack", [] {
        using namespace pitchTest;
        const auto reading=[](unsigned key,double cents) {
            const double hz=standardHz(key);
            return Reading{"",hz,Reading::Status::Measured,hz*std::exp2(cents/1200)};
        };
        KeyReadings up{},down{};
        for(unsigned k=firstTrimKey;k<=lastTrimKey;++k)
            up[k-firstTrimKey]=down[k-firstTrimKey]=reading(k,1.5*(int(k)-82));
        auto proposed=trimProposal({},up,down);
        near(proposed.keyCents[102],-30,1e-7,"Missed the rising stretch at F#7");
        near(proposed.keyCents[108],-39,1e-7,"C8 omitted at the edge of the sweep");
        check(proposed.keyCents[69]==0,"Large trim allowed below C6");
        check(!trimImproves(reading(102,3.1),-30) && trimImproves(reading(102,-1.1),-30),
              "Large trim did not require a close match on the receiver");
        auto unstable=down;
        unstable[102-firstTrimKey].modulated=true;
        check(trimProposal({},up,unstable).keyCents[102]==0,"Inferred a missing trim from neighbouring tones");
        unstable[102-firstTrimKey]=reading(102,28);
        check(trimProposal({},up,unstable).keyCents[102]==0,"History-dependent stretch accepted");
        for(unsigned k=firstTrimKey;k<=lastTrimKey;++k)
            up[k-firstTrimKey]=down[k-firstTrimKey]=reading(k,25);
        check(!trimProposal({},up,down).hasKeyTrim(),"Constant transposition mistaken for stretch");
        up={};down={};
        up[102-firstTrimKey]=down[102-firstTrimKey]=reading(102,25);
        check(!trimProposal({},up,down).hasKeyTrim(),"Isolated high outlier accepted");
        check(!stableTrim(reading(102,49),reading(102,49),102),"Compensation above the treble limit");
    });
    test("Treble verification keeps the same strike order after discarding a trim", [] {
        using namespace pitchTest;
        struct Piano final : IInstrument {
            std::vector<double> attacks;
            double hz=0,phase=0;
            bool noteOn(std::uint64_t,double target,double) override {
                attacks.push_back(target);
                // One key responds at centre but ignores the fractional bend.
                hz=std::abs(target/standardHz(101)-1)<.02 ? standardHz(101) : target;
                phase=0;
                return true;
            }
            void noteOff(std::uint64_t) override {hz=0;}
            void releaseAllNotes(std::uint64_t) override {hz=0;}
            void silence() override {hz=0;}
            std::size_t logicalVoices() const override {return hz>0;}
            void render(float *out,int frames) override {
                for(int i=0;i<frames;++i){
                    phase+=hz/pitchTest::sampleRate;
                    out[2*i]=out[2*i+1]=hz ? float(.2*std::sin(2*std::numbers::pi*phase)) : 0.f;
                }
            }
        } piano;
        Progress progress;
        PluginPitchAdjustment proposal;
        proposal.keyCents[101]=-26;
        proposal.keyCents[102]=-29;
        const auto checked=verifiedTrims(piano,progress,proposal);
        check(checked.keyCents[101]==0 && checked.keyCents[102]==-29,"Shifted verification missed a failed bend");
        check(progress.completed.load()==keyCalibrationCount && piano.attacks.size()==keyVerificationCount,
              "Incomplete sweep progress");
        const auto order=piano.attacks;
        piano.attacks.clear();
        check(verifiedTrims(piano,progress,checked,0)==checked && piano.attacks==order &&
              progress.completed.load()==keyVerificationCount,"A cache or Apply check changed the attack sequence");
    });
    test("Treble attack measures a decaying fundamental and rejects competing peaks", [] {
        using namespace pitchTest;
        SampleAsset s;
        s.sampleRate=pitchTest::sampleRate;
        const auto layout=probeLayout(ProbeWindow::TrebleAttack);
        s.stereo.resize((layout.fft+2*layout.hop)*2);
        const double actual=2970*std::exp2(30./1200);
        auto probe=[&](double unison){
            for(std::size_t i=0;i<s.frames();++i){
                const double t=double(i)/s.sampleRate,phase=2*std::numbers::pi*t;
                const float x=float(.3*std::exp(-9*t)*(std::sin(actual*phase)+unison*std::sin(2970*phase)));
                s.stereo[2*i]=x;
                s.stereo[2*i+1]=-x;
            }
            std::array<Reading,1> hits{{{"F#7",2970}}};
            measure(s,hits,{true},ProbeWindow::TrebleAttack);
            return hits[0];
        };
        auto simple=probe(0);
        check(simple.status==Reading::Status::Measured,"Missed short treble note");
        near(simple.cents(),30,.2,"Biased treble measurement");
        check(probe(1).status!=Reading::Status::Measured,"Chose a side of a split tone");
    });
    test("Extended key trims preserve the native sound and an older host fallback", [] {
        using namespace pitchTest;
        const std::string state=R"(cwv-plugin-state:{"native":"abcdeffe","parameters":[],"version":1})";
        PluginPitchAdjustment trim;
        trim.keyCents[60]=1.75;
        trim.keyCents[102]=-30.471;
        trim.keyCents[108]=43.;
        auto stored=pluginStateWithPitchAdjustment(state,trim);
        check(pluginPitchAdjustment(stored)==trim && pluginStateWithoutPitchAdjustment(stored)==state,
              "Treble correction lost the original patch");
        const auto cache=cachedProposal(cacheRecord(Repair::PerKey,stored),state,true);
        check(cache && cache->second==stored,"Cached correction lost extended trims");
        const std::string prefix="cwv-plugin-state:";
        auto doc=nlohmann::json::parse(stored.substr(prefix.size()));
        auto &settings=doc.at("pitchAdjustment");
        auto original=settings.at("trebleKeyCents");
        settings.erase("trebleKeyCents");
        auto fallback=pluginPitchAdjustment(prefix+doc.dump());
        check(fallback.keyCents[102]==-8 && fallback.keyCents[108]==8 && fallback.keyCents[60]==1.75,
              "Invalid legacy table");
        auto &high=settings["trebleKeyCents"];
        high=original;
        high[18]=8;
        rejects([&]{pluginPitchAdjustment(prefix+doc.dump());});
        high[18]=-49;
        rejects([&]{pluginPitchAdjustment(prefix+doc.dump());});
        high=nlohmann::json::array();
        rejects([&]{pluginPitchAdjustment(prefix+doc.dump());});
        high=original;
        settings.erase("keyCents");
        rejects([&]{pluginPitchAdjustment(prefix+doc.dump());});
        trim.keyCents[83]=9;
        rejects([&]{pluginStateWithPitchAdjustment(state,trim);});
        trim.keyCents[83]=0;
        trim.keyCents[109]=9;
        rejects([&]{pluginStateWithPitchAdjustment(state,trim);});
    });
    test("Per-key pitch compensation rejects unstable keys and regressing chords", [] {
        using namespace pitchTest;
        Reading a{"A4",440,Reading::Status::Measured,440*std::exp2(2./1200)};
        auto b=a;
        check(std::abs(stableTrim(a,b)+2)<1e-8,"Wrong trim sign");
        b.modulated=true;
        check(stableTrim(a,b)==0,"Vibrato accepted");
        b=a;b.measuredHz*=std::exp2(.8/1200);
        check(stableTrim(a,b)==0,"Unstable key accepted");
        b.status=Reading::Status::Missing;
        check(stableTrim(a,b)==0,"Missing key accepted");
        auto before=makeTest(440,TuningScale{},12);
        for(auto &r:before.readings){
            r.status=Reading::Status::Measured;
            r.measuredHz=r.targetHz*std::exp2(3./1200);
        }
        before.finish();
        auto corrected=before;
        for(auto &r:corrected.readings)r.measuredHz=r.targetHz;
        corrected.finish();
        check(verifiedKeyTrim(before,corrected),"Verified improvement rejected");
        auto mild=before;
        mild.summary.p95=1.44;
        mild.summary.rms=.81;
        mild.summary.worst=-2.6;
        check(warrantsKeySweep(mild),"Repeatable moderate errors should qualify for verification");
        mild.summary.p95=.3;
        check(!warrantsKeySweep(mild),"An isolated outlier should not trigger a sweep");
        corrected.readings.back().measuredHz*=std::exp2(4./1200);
        corrected.finish();
        check(!verifiedKeyTrim(before,corrected),"Lower RMS hid a mistuned chord");
    });
    test("Pitch calibration preserves patch state and rejects invalid gains", [] {
        const std::string state=R"(cwv-plugin-state:{"audioConfiguration":12,"native":"ABCD","parameters":[{"id":13,"value":0.0}],"version":3})";
        PluginPitchAdjustment eventRoute;
        for(bool reverse:{false,true}){
            eventRoute.reverseBendOrder=reverse;
            eventRoute.preferNoteTuning=!reverse;
            const auto adjusted=pluginStateWithPitchAdjustment(state,eventRoute);
            check(pluginPitchAdjustment(adjusted)==eventRoute && pluginStateWithoutPitchAdjustment(adjusted)==state,
                  "Attack route changed native patch");
        }
        eventRoute.mts=true;
        rejects([&]{pluginStateWithPitchAdjustment(state,eventRoute);});
        PluginPitchAdjustment table;
        table.keyCents[60]=1.75;
        table.keyCents[72]=-2;
        const auto saved=pluginStateWithPitchAdjustment(state,table);
        check(pluginPitchAdjustment(saved)==table && pluginStateWithoutPitchAdjustment(saved)==state,
              "Key correction changed native patch");
        check(table.keyOffset(60)==.0175 && table.keyOffset(72)==-.02 &&
              table.keyOffset(59)==0 && table.keyOffset(128)==0,"Incorrect key lookup");
        table.keyCents[45]=8.01;
        rejects([&]{pluginStateWithPitchAdjustment(state,table);});
        table.keyCents[45]=NAN;
        rejects([&]{pluginStateWithPitchAdjustment(state,table);});
        const PluginPitchAdjustment correction{.5,2};
        const auto edited=pluginStateWithPitchAdjustment(state,correction);
        auto fresh=state;
        fresh.replace(fresh.find("ABCD"),4,"1234ABCD");
        check(pitchCandidateForPatch(state,fresh,edited)==pluginStateWithPitchAdjustment(fresh,correction),
              "Rechecking an opaque state change lost the live native chunk");
        check(!pitchCandidateForPatch(state,pluginStateWithBendRange(fresh,13,.5),edited) &&
              !pitchCandidateForPatch(state,pluginStateWithMpeOutput(fresh,{false,15,48,true}),edited) &&
              !pitchCandidateForPatch(state,fresh,pluginStateWithPitchAdjustment(fresh,correction)),
              "Pitch recheck accepted changed controls, routing or an unrelated patch");
        check(pluginPitchAdjustment(state)==PluginPitchAdjustment{},"Legacy patch has a pitch adjustment");
        check(pluginPitchAdjustment(edited)==correction,"Lost pitch adjustment in snapshot");
        check(pluginStateWithPitchAdjustment(edited,{})==state,"Reset changed unrelated plugin state");
        check(correction.wheel(8192)==8192 && correction.wheel(10240)==9216 &&
              correction.wheel(7168)==6144 && correction.wheel(0)==0,"Asymmetric wheel handling");
        const auto range=pluginStateWithBendRange(edited,13,2./24);
        check(pluginPitchAdjustment(range)==PluginPitchAdjustment{} && range.find("\"pending\":true")!=range.npos,
              "Changing native range retained old adjustment");
        const auto mpe=pluginStateWithMpeOutput(edited,{false,15,48,true});
        check(pluginMpeOutputState(mpe)==MpeOutputConfig{false,15,48,true} &&
              pluginPitchAdjustment(mpe)==PluginPitchAdjustment{} && pluginStateWithoutMpeOutput(mpe)==state,
              "Changing MPE retained old correction or broke audio configuration");
        PluginPitchAdjustment trim;
        trim.centreLossCents=.96;
        const auto trimmed=pluginStateWithPitchAdjustment(state,trim);
        check(pluginPitchAdjustment(trimmed)==trim && pluginStateWithoutPitchAdjustment(trimmed)==state,
              "Lost wheel centre compensation");
        near(trim.offset(0),0,1.e-12,"Wheel centre shifted");
        const double rounded=69.+12.*std::log2(587.329536/440.)-74.;
        near(trim.offset(rounded),rounded,1.e-12,"Rounded Hz triggered a whole centre trim");
        near(trim.offset(-rounded),-rounded,1.e-12,"Rounded Hz below centre triggered a trim");
        near(trim.offset(.5),.5096,1.e-12,"Upward centre loss");
        near(trim.offset(-.5),-.5096,1.e-12,"Downward centre loss");
        check(trim.wheel(8192)==8192 && trim.wheel(10240)==10279,"Wrong wheel units for centre loss");
        trim.centreLossCents=NAN;
        rejects([&]{pluginStateWithPitchAdjustment(state,trim);});
        PluginPitchAdjustment route;
        route.originalMpe=MpeOutputConfig{};
        const auto selected=pluginStateWithPitchAdjustment(mpe,route);
        check(pluginStateWithoutPitchAdjustment(selected)==state,"Clearing a calibration retained the MPE override");
        route.originalMpe=pluginMpeOutputState(mpe);
        route.clapMidi2=true;
        const auto ump=pluginStateWithPitchAdjustment(state,route);
        check(pluginStateWithoutPitchAdjustment(ump)==mpe,"Clearing MIDI 2.0 did not restore the original MPE zone");
        route.pitch79=true;
        const auto clip=pluginStateWithPitchAdjustment(state,route);
        check(pluginPitchAdjustment(clip)==route && pluginStateWithoutPitchAdjustment(clip)==mpe,"Pitch 7.9 reset lost MPE");
        route.mts=true;
        rejects([&]{pluginStateWithPitchAdjustment(state,route);});
        route.clapMidi2=false;
        rejects([&]{pluginStateWithPitchAdjustment(state,route);});
        route.pitch79=false;
        const auto mts=pluginStateWithPitchAdjustment(state,route);
        check(pluginPitchAdjustment(mts)==route && pluginStateWithoutPitchAdjustment(mts)==mpe,"MTS reset lost MPE");
        rejects([&]{pluginStateWithPitchAdjustment(state,{0,1});});
        rejects([&]{pluginStateWithPitchAdjustment(state,{1,NAN});});
        rejects([&]{pluginStateWithBendRange(state,12,.5);});
        rejects([&]{pluginStateWithBendRange(state,13,1.1);});
    });
    test("SoundFont pitch test uses the selected program and tone controls", [] {
        const auto root=std::filesystem::path(CW_SOURCE_DIR);
        Channel source;
        source.asset="tests/fixtures/calibrated-sine.sf2";
        auto create=[&] { return makeBuiltinInstrument(source,root,pitchTest::sampleRate,true); };
        const auto sample=[&] {
            auto receiver=create();
            pitchTest::Renderer renderer(*receiver);
            const auto &audio=renderer.capture(std::array{440.},0,false,{},true);
            check(renderer.accepted[0],"Calibrated SF2 rejected A4");
            return audio;
        };
        auto plain=sample();
        std::array<pitchTest::Reading,1> note{{{"A4",440.}}};
        pitchTest::measure(plain,note,{true});
        check(note[0].status==pitchTest::Reading::Status::Measured,"Calibrated SF2 was not measured");
        near(note[0].measuredHz,frequency(plain.stereo),.01,"Pitch estimate disagrees with waveform crossings");
        near(note[0].measuredHz,440,.3,"Unexpected calibrated SF2 pitch");
        source.sf2Tone.values={300,-200,1.5,1000,-12000,38,300,-2400,1.5,8,5};
        const auto edited=sample();
        Sf2Instrument expected(root/source.asset,pitchTest::sampleRate,source.bank,source.preset,source.sf2Tone);
        pitchTest::Renderer renderer(expected);
        const auto &direct=renderer.capture(std::array{440.},0,false,{},true);
        check(edited.stereo!=plain.stereo,"Edited SF2 parameters were ignored");
        check(edited.stereo==direct.stereo,"Pitch test and playback used different SF2 settings");
        source.bank=16383;
        source.preset=127;
        rejects([&]{ create(); });
    });
    test("Pitch test covers independent references and active scales", [] {
        const auto plan=pitchTest::makeTest(432.,TuningScale{},12);
        check(plan.groups.size()==9 && plan.readings.size()==127,"Incomplete or duplicated test set");
        for (int edo : {12,24,19}) {
            const auto group=std::ranges::find(plan.groups,std::to_string(edo)+" EDO",&pitchTest::Group::name);
            check(group!=plan.groups.end() && group->count==std::size_t(edo),"Incomplete equal division");
            for (int n=0; n<edo; ++n)
                near(plan.readings[group->first+n].targetHz,432.*std::exp2(-.75+double(n)/edo),1e-9,
                     "Reference was forced to A440");
        }
        near(plan.readings[9].targetHz,432.,1e-9,"A4 not in reference sweep");
        const auto first=plan.groups.back().first;
        const double c4=432.*std::exp2(-.75);
        near(plan.readings[first-24].targetHz,c4*std::sqrt(2.),1e-9,"Equal F# root");
        near(plan.readings[first-12].targetHz,c4*45/32,1e-9,"JI F# root");
        near(plan.readings[first].targetHz,c4*64/45,1e-9,"JI Gb root");
        check(plan.readings[first-12+7].label.ends_with("E#5") &&
              plan.readings[first+3].label.ends_with("Cb5"),"Enharmonic spelling lost");
        near(plan.readings[first+1].targetHz/plan.readings[first].targetHz,1.25,1e-9,"JI third tempered");
        near(plan.readings[first+3].targetHz/plan.readings[first].targetHz,4./3,1e-9,"IV root incorrect");
        near(plan.readings[first+6].targetHz/plan.readings[first].targetHz,1.5,1e-9,"V root incorrect");

        TuningScale scale;
        scale.equalPeriod="11/9";
        const auto custom=pitchTest::makeTest(440.,scale,7);
        check(custom.groups.back().count==7,"Duplicated period boundary");
        near(custom.readings.back().targetHz/standardHz(60),std::pow(11./9,6./7),1e-9,"Custom period ignored");
        scale=justScale();
        scale.structure=ScaleStructure::Finite;
        scale.intervals={"5/4","3/2"};scale.pitchIds={4,5,6};scale.partialIds=true;
        const auto finite=pitchTest::makeTest(440.,scale,12);
        check(finite.groups.back().count==3 && finite.readings.back().label=="H6","Finite last pitch lost");
        near(finite.readings.back().targetHz,standardHz(60)*1.5,1e-9,"Finite pitch folded");
        scale=justScale();scale.keyboardMapping.emplace();
        auto &map=*scale.keyboardMapping;
        map.firstKey=60;map.lastKey=71;map.referenceHz=433;
        const auto mapped=pitchTest::makeTest(440.,scale,12);
        check(mapped.groups.back().count==12,"KBM range ignored");
        near(mapped.readings[mapped.groups.back().first+9].targetHz,433,1e-9,"KBM reference ignored");
        scale=TuningScale{};
        const auto sampled=pitchTest::makeTest(440.,scale,8192);
        check(sampled.groups.back().count==48 && sampled.readings.back().label=="#8191","Large grid sampling lost endpoints");
    });
    test("Chord measurement follows a moving vibrato envelope without inventing a middle pitch", [] {
        SampleAsset audio;
        audio.sampleRate=pitchTest::sampleRate;
        audio.stereo.resize(65536*2);
        const auto read=[&](bool unison){
            for(std::size_t i=0;i<audio.frames();++i){
                const auto t=2*std::numbers::pi*i/audio.sampleRate;
                const auto tone=unison ? std::sin(682*t)+std::sin(698*t) :
                    std::sin(690*t+(1.4+1.8*i/audio.frames())*std::sin(8*t));
                audio.stereo[2*i]=audio.stereo[2*i+1]=float(.15*(tone+std::sin(552*t)+std::sin(828*t)));
            }
            std::array<pitchTest::Reading,3> notes{{{"root",552},{"third",688},{"fifth",828}}};
            pitchTest::measure(audio,notes,{true,true,true});
            return notes[1];
        };
        const auto v=read(false);
        check(v.status==pitchTest::Reading::Status::Measured && v.modulated,"Modulated chord member missing");
        near(v.measuredHz,690,.12,"Detector followed target or vibrato sideband");
        check(read(true).status!=pitchTest::Reading::Status::Measured,"Unison mistaken for carrier");
    });
    test("Pitch test distinguishes a modulated carrier from detuned unison", [] {
        using Status=pitchTest::Reading::Status;
        SampleAsset samples;
        samples.sampleRate=pitchTest::sampleRate;
        samples.stereo.resize(65536*2);
        const auto read=[&](auto oscillator) {
            for (std::size_t i=0;i<samples.frames();++i) {
                const auto t=double(i)*2*std::numbers::pi/samples.sampleRate;
                samples.stereo[2*i]=samples.stereo[2*i+1]=float(oscillator(t)*.2);
            }
            std::array<pitchTest::Reading,1> rows{{{"A4",440.}}};
            pitchTest::measure(samples,rows,{true});
            return rows[0];
        };
        // Sidebands are louder than the actual carrier. The estimate must
        // follow the detuned patch, not snap to A440 or either sideband.
        const auto vibrato=read([](double t){return std::sin(445*t+1.8*std::sin(8*t));});
        check(vibrato.status==Status::Measured && vibrato.modulated,"Missing observed vibrato carrier");
        near(vibrato.measuredHz,445,.04,"Wrong vibrato centre");
        // A weak carrier can drift within its FFT bin as vibrato grows.
        std::array<SpectralPeak,5> peaks{{{572.77,-25.21},{580.74,-23.83},{588.00,-32.43},
                                          {596.75,-23.52},{604.75,-25.32}}};
        check(pitchTest::modulationCentre(peaks,peaks[3],48000./32768)==&peaks[2],
              "Symmetric sidebands rejected due to carrier-bin drift");
        peaks.back().hz+=2;
        check(!pitchTest::modulationCentre(peaks,peaks[3],48000./32768),"Unrelated spectral peaks treated as vibrato");
        // A stretched piano fourth partial can exceed the fundamental in
        // level, while quiet remnants lie closer to exact integer multiples.
        const std::vector<SpectralPeak> piano{{439.03,-62.93},{446.29,-36.11},{893.73,-39.4},
            {1343.40,-42},{1772.97,-51},{1788.73,-80},{1795.73,-35.6},{2236.63,-88},
            {2251.09,-50},{2679.47,-70},{2712.16,-51},{3134.49,-86},{3178.30,-60}};
        const auto detected=pitchTest::fundamental(piano,analyzeHarmonics(piano,{}),440.,false,48000./32768);
        check(detected && !detected->modulated,"Stretched piano note was rejected");
        near(detected->hz,446.29,.01,"Strong fourth partial displaced a piano fundamental");
        const auto unison=read([](double t){return std::sin(436*t)+std::sin(444*t);});
        check(unison.status!=Status::Measured,"Unison reported a nonexistent A440");
        const auto glide=read([](double t){return std::sin(440*t+3*t*t);});
        check(glide.status!=Status::Measured,"Pitch sweep reported as stable");
    });
    test("Pitch test measures absolute detuning and separates invalid notes", [] {
        using Status=pitchTest::Reading::Status;
        SampleAsset samples;
        samples.sampleRate=48000;
        samples.stereo.resize(65536*2);
        auto checkTone=[&](double cents, double target=440.) {
            const double frequency=target*std::exp2(cents/1200.);
            for (std::size_t i=0; i<65536; ++i) {
                const float sample=float(.2*std::sin(2*std::numbers::pi*frequency*double(i)/48000));
                samples.stereo[2*i]=sample;
                samples.stereo[2*i+1]=-sample; // A mono sum would incorrectly report silence.
            }
            std::array<pitchTest::Reading,1> row{{{"A",target}}};
            pitchTest::measure(samples,row,{true});
            check(row[0].status==Status::Measured,"Stable tone was dismissed");
            near(row[0].cents(),cents,.01,"Absolute pitch error was normalized or biased");
            return row[0];
        };
        checkTone(0,standardHz(60));
        checkTone(100);
        checkTone(-50,standardHz(64));
        auto low=checkTone(-12),high=checkTone(12);
        std::ranges::fill(samples.stereo,0.f);
        std::array<pitchTest::Reading,2> missing{{{"silent",261.6},{"rejected",440.}}};
        pitchTest::measure(samples,missing,{true,false});
        check(missing[0].status==Status::Missing && missing[1].status==Status::Rejected,"Silent or rejected note treated as in tune");
        const auto stats=pitchTest::summarize(std::array{low,high,missing[0],missing[1]});
        check(stats.valid==2 && stats.total==4,"Missing notes counted");
        near(stats.minimum,-12,.01,"Flat sign lost");
        near(stats.maximum,12,.01,"Sharp sign lost");
        near(stats.rms,12,.01,"Equal opposite errors cancelled");
        near(stats.bias,0,.01,"Signed mean incorrect");
        near(stats.p95,12,.01,"Absolute percentile incorrect");
        check(!pitchTest::summarize(missing).valid,"No measurements must not be a pass");
    });
}
