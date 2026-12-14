// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/PluginPitchResponse.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"

namespace cw::pitchTest {
enum class Repair { None, Scale, Centre, Range, Vst2Channels, MidiMpe, Midi2, MappedVst3 };
struct Calibration {
    BendResponse current,verified;
    Repair repair=Repair::None;
    bool shared=false,collapsed=false;
    PluginPitchAdjustment previous,proposed;
    std::string proposal;
    std::optional<Test> comparison;
};

struct RangeEdit {
    std::uint32_t id=0;
    double target=0;
};

// Only consider empty, writable, unambiguous bend range controls. Do not
// touch ordinary tuning, modulation depth or a user's non-zero range.
inline std::optional<RangeEdit> disabledBendRange(std::span<const PluginParameter> parameters,
                                                  std::string_view kind) {
    std::optional<RangeEdit> edit;
    for (const auto &p:parameters) {
        if (p.hidden || p.readOnly || p.programSelector)continue;
        std::string name;
        for(char c:p.name) {
            if(c==' ' || c=='-' || c=='_')continue;
            name.push_back(c>='A' && c<='Z'?char('a'+c-'A'):c);
        }
        if(name!="bendrange" && name!="pitchbendrange" && name!="pitchbendrangest" &&
           name!="pitchbendrange(semitones)")continue;
        if(edit || p.value!=0)return {};
        // 2/12 for FAMISYNTH-II, 2/24 for Magical8bitPlug2. For other
        // controls prefer their declared default. This is a trial value on
        // an isolated receiver only, never a claim about its unit or range.
        double v=kind=="vst3" && p.id==3 ? 2./12 : 2./24;
        if(p.defaultValue && *p.defaultValue>0 && *p.defaultValue<=1)v=*p.defaultValue;
        edit=RangeEdit{p.id,v};
    }
    return edit;
}

inline bool centresPreserved(const BendResponse &before,const BendResponse &after) {
    for(std::size_t i=0;i<before.probes.size();++i) {
        const double ratio=after.probes[i].centreHz/before.probes[i].centreHz;
        if(!(std::abs(1200*std::log2(ratio))<=1.75))return false;
    }
    return true;
}

// A per-note transport change must also pass all four simultaneous JI
// chords. A global patch offset cancels in each chord's interval comparison.
inline bool verifiedCadence(const Test &test,const Cadence &cadence) {
    const auto group=std::ranges::find(test.groups,cadence.justGroup,&Group::name);
    if(group==test.groups.end() || group->summary.valid!=12)return false;
    const auto &r=test.readings;
    for(std::size_t i=group->first;i<group->first+12;i+=3)
        for(std::size_t j=1;j<=2;++j)
            if(!(std::abs(r[i+j].cents()-r[i].cents())<=3))return false;
    return true;
}

inline bool verifiedChords(const Test &test) {
    return std::ranges::all_of(cadences,[&](const auto &c){return verifiedCadence(test,c);});
}

// A plugin can advertise per-note tuning and still apply the latest bend
// to the whole chord. Compare the same two keys in each tuning so a patch's
// global detuning or stretched scale does not resemble this failure.
inline bool collapsedCadence(const Test &test,const Cadence &cadence) {
    const auto equal=std::ranges::find(test.groups,cadence.equalGroup,&Group::name);
    const auto just=std::ranges::find(test.groups,cadence.justGroup,&Group::name);
    if(equal==test.groups.end() || just==test.groups.end() || equal->count!=12 || just->count!=12)return false;
    unsigned flat=0;
    for(std::size_t i=0;i<12;i+=3) {
        const auto &root=test.readings[equal->first+i],&third=test.readings[equal->first+i+1];
        const auto &jiRoot=test.readings[just->first+i],&jiThird=test.readings[just->first+i+1];
        if(root.status!=Reading::Status::Measured || third.status!=Reading::Status::Measured ||
           jiRoot.status!=Reading::Status::Measured || jiThird.status!=Reading::Status::Measured)continue;
        // The major third should shrink from 400 to about 386.31 cents.
        const double delta=1200*std::log2((jiThird.measuredHz/jiRoot.measuredHz)/(third.measuredHz/root.measuredHz));
        if(std::abs(delta)<2)++flat;
    }
    return flat>=3;
}

inline bool collapsedChordBends(const Test &test) {
    return std::ranges::any_of(cadences,[&](const auto &c){return collapsedCadence(test,c);});
}

inline bool preservesNotes(const Test &before,const Test &after) {
    if(before.readings.size()!=after.readings.size())return false;
    for(std::size_t i=0;i<before.readings.size();++i) {
        const auto &old=before.readings[i],&now=after.readings[i];
        if(old.status!=Reading::Status::Measured)continue;
        if(now.status!=Reading::Status::Measured)return false;
        // An unbent key must not move when selecting a different transport.
        const double midi=69+12*std::log2(old.targetHz/440);
        if(std::abs(midi-std::round(midi))<1e-8 && std::abs(now.cents()-old.cents())>2)return false;
    }
    // Some split patches use a different bend range on other keys. Matching
    // two probes and even reducing the overall RMS can make those notes worse.
    // Compare the intervals so the patch's own master tuning cancels out.
    const auto sweep=std::ranges::find(before.groups,"24 EDO",&Group::name);
    if(sweep!=before.groups.end()) {
        for(std::size_t i=sweep->first+1;i<sweep->first+sweep->count;++i) {
            const auto &a=before.readings[i-1],&b=before.readings[i];
            if(a.status!=Reading::Status::Measured || b.status!=Reading::Status::Measured)continue;
            const double oldError=std::abs(b.cents()-a.cents());
            const double newError=std::abs(after.readings[i].cents()-after.readings[i-1].cents());
            if(!(newError<=oldError+3.))return false;
        }
    }
    return true;
}

// Use the same acceptance criteria when a changing native chunk requires
// rechecking the current sound at Apply time.
inline std::optional<Test> verifyPitchRepair(IInstrument &plugin,const Test &baseline,Progress &progress,
                                             Repair repair,const BendResponse &measured,bool count=false) {
    if(!measured.matched())return {};
    if(repair==Repair::Centre && (!verifiesSmallBends(plugin,measured,progress) ||
       measured.centreLoss()!=0))return {};
    auto compare=baseline;
    for(auto &note:compare.readings) {
        note.status=Reading::Status::Missing;
        note.measuredHz=0;
        note.modulated=false;
    }
    run(plugin,compare,progress,count);
    plugin.stopProcessing();
    if(!preservesNotes(baseline,compare))return {};
    if(repair==Repair::Centre && compare.summary.rms+.25>=baseline.summary.rms)return {};
    if((repair==Repair::Vst2Channels || repair==Repair::MidiMpe || repair==Repair::Midi2 || repair==Repair::MappedVst3 ||
        verifiedChords(baseline)) && !verifiedChords(compare))return {};
    return compare;
}

// Test copies use the same factories and project snapshots as offline export.
// No active editor, live receiver, project note or MIDI exporter is mutated.
inline void findPitchRepair(Calibration &result,const Test &baseline,Progress &progress,
                            const std::filesystem::path &worker,const std::filesystem::path &path,
                            int index,const std::string &state,std::optional<RangeEdit> range) {
    using Kind=ResponseKind;
    const auto kind=pluginFileKind(path);
    const auto response=result.current.kind;
    result.collapsed=collapsedChordBends(baseline);
    if(worker.empty() || response==Kind::Inconclusive)return;
    const bool tryIndependent=result.collapsed || (result.shared && !verifiedChords(baseline));
    const double loss=result.current.centreLoss();
    if(response==Kind::Matched && !tryIndependent && !loss)return;
    const auto trial=[&](Repair repair,std::string candidate) {
        try {
            // At most one measured refinement per route. A plugin can ignore
            // MPE range messages even if its individual channels work.
            for(int step=0;step<2;++step) {
                if(progress.cancel.load())throw Cancelled{};
                auto plugin=makeRemotePlugin(worker,path,sampleRate,index,candidate);
                plugin->setOfflineRender(true);
                if(repair==Repair::Range) {
                    const auto values=plugin->parameters();
                    const auto param=std::ranges::find(values,range->id,&PluginParameter::id);
                    if(param==values.end() || param->readOnly || !(param->value>0))return false;
                }
                const auto measured=probeResponse(*plugin,progress);
                if(!centresPreserved(result.current,measured))return false;
                if(step==0 && repair!=Repair::Scale && repair!=Repair::Midi2 && measured.kind==Kind::Scaled) {
                    auto trim=pluginPitchAdjustment(candidate);
                    trim.up=measured.up;
                    trim.down=measured.down;
                    candidate=pluginStateWithPitchAdjustment(candidate,trim);
                    plugin->stopProcessing();
                    continue;
                }
                auto comparison=verifyPitchRepair(*plugin,baseline,progress,repair,measured);
                if(!comparison)return false;
                result.proposed=pluginPitchAdjustment(candidate);
                result.verified=measured;
                result.repair=repair;
                result.proposal=std::move(candidate);
                result.comparison=std::move(comparison);
                return true;
            }
        } catch(const Cancelled &) {throw;}
          catch(const std::exception &) {
            // Some hosts reject an unavailable dialect at activation. A failed
            // experiment must not hide the measurements of the original sound.
        }
        return false;
    };
    if(response==Kind::Matched && loss>0 && !result.previous.centreLossCents && !result.previous.clapMidi2) {
        auto trim=result.previous;
        trim.centreLossCents=loss;
        trial(Repair::Centre,pluginStateWithPitchAdjustment(state,trim));
    }
    if(response==Kind::Matched && !tryIndependent)return;
    if(kind=="vst2" && result.shared && tryIndependent && !pluginMpeOutputState(state)) {
        PluginPitchAdjustment route;
        route.originalMpe=MpeOutputConfig{};
        const auto channels=pluginStateWithMpeOutput(state,{false,15,2,true});
        if(trial(Repair::Vst2Channels,pluginStateWithPitchAdjustment(channels,route)))return;
    }
    if(response==Kind::Scaled) {
        auto trim=result.previous;
        trim.up*=result.current.up;
        trim.down*=result.current.down;
        if(trim.valid() && trial(Repair::Scale,pluginStateWithPitchAdjustment(state,trim)) &&
           (!tryIndependent || verifiedChords(*result.comparison)))return;
    }
    if(range && response==Kind::Unresponsive &&
       trial(Repair::Range,pluginStateWithBendRange(state,range->id,range->target)))return;
    if(kind=="clap") {
        auto config=pluginMpeOutputState(state).value_or(MpeOutputConfig{});
        PluginPitchAdjustment route;
        route.originalMpe=result.previous.originalMpe.value_or(config);
        config.useMidiMpe=!config.useMidiMpe;
        const auto alternate=pluginStateWithMpeOutput(state,config);
        if(trial(Repair::MidiMpe,pluginStateWithPitchAdjustment(alternate,route)))return;
        // The receiver rejects this snapshot before processing any event
        // unless the selected input explicitly accepts the MIDI 2.0 dialect.
        if(!result.previous.clapMidi2) {
            const auto plain=pluginStateWithoutMpeOutput(state);
            route.clapMidi2=true;
            trial(Repair::Midi2,pluginStateWithPitchAdjustment(plain,route));
        }
    } else if(kind=="vst3" && !result.previous.mappedVst3) {
        trial(Repair::MappedVst3,pluginStateWithPitchAdjustment(state,{1,1,true}));
    }
}
} // namespace cw::pitchTest
