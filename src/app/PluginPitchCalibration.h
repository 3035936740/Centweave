// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/PluginPitchResponse.h"
#include "app/PluginPitchCache.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"

namespace cw::pitchTest {
// Run on the owner of a disposable measurement receiver. A mono or duo
// performance limit must not steal a note from the three-note probes.
inline void prepareMeasurementReceiver(IInstrument &instrument) {
    instrument.setOfflineRender(true);
    if(const auto cfg=activeHostPitch(instrument); cfg && cfg->voices<tonic.size())
        prepareHostPitchOffline(instrument,static_cast<unsigned>(tonic.size()));
}

// Preserve the old cache ordinals. Range, MidiMpe, Pitch79 and Mts are
// legacy values, never new calibration trials or eligible cached proposals.
enum class Repair { None, Scale, Centre, Range, Vst2Channels, MidiMpe, Midi2, Pitch79, Mts, MappedVst3, PerKey, BendOrder, NoteTuning, Host };

struct ControlResponse {
    // Measured change in dB. A missing value means there was no valid pair.
    std::array<std::optional<double>,4> change{};
    bool preserves(const ControlResponse &before) const {
        for(std::size_t i=0;i<change.size();++i){
            const auto prior=before.change[i];
            if(prior && std::abs(*prior)>=3 && (!change[i] || *prior * *change[i]<=0 ||
                std::abs(*change[i])<1.5))return false;
        }
        return true;
    }
};

inline ControlResponse probeControls(IInstrument &plugin,Progress &progress) {
    Renderer audio(plugin,&progress.cancel);
    ControlResponse response;
    constexpr unsigned controls[]{0,7,10,64};
    for(std::size_t i=0;i<response.change.size();++i){
        const unsigned cc=controls[i];
        std::optional<double> prior;
        for(int key:probeKeys){
            const double hz=standardHz(key);
            auto a=audio.controlLevels(hz,cc?.75:.25,cc,cc==64 ? 0 : 24);
            auto b=audio.controlLevels(hz,cc?.75:.95,cc,cc==10 ? 103 : 127);
            if(!a || !b || std::max(a->left+a->right,b->left+b->right)<1e-6)break;
            const auto db=[](double energy){return 10*std::log10(std::max(1e-10,energy));};
            const auto level=[&](Renderer::Levels v){return cc==10 ? db(v.right)-db(v.left) : db(v.right+v.left);};
            const auto delta=level(*b)-level(*a);
            // Only report the weaker effect observed on both keys.
            if(prior)response.change[i]=delta * *prior<=0 ? 0 :
                (std::abs(delta)<std::abs(*prior) ? delta : *prior);
            prior=delta;
        }
    }
    return response;
}

struct Calibration {
    BendResponse current,verified;
    ControlResponse controls,verifiedControls;
    Repair repair=Repair::None;
    bool cacheVerified=false;
    bool shared=false,collapsed=false,orderSensitive=false;
    bool dynamicConflict=false,hostAttempted=false;
    std::optional<HostPitchConfig> hostProposal;
    std::uint32_t latency=0;
    std::string hostError;
    PluginPitchAdjustment previous,proposed;
    std::string proposal;
    std::optional<Test> comparison;
};

struct RangeEdit {
    std::uint32_t id=0;
    double target=0;
};

// Read-only diagnostic. A zero bend range is not permission to change it.
inline std::optional<RangeEdit> disabledBendRange(std::span<const PluginParameter> parameters,
                                                  std::string_view /*kind*/) {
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
        // Parameter numbers are local to a plugin. Start with its advertised
        // default and verify alternative normalized values on disposable copies.
        const double v=p.defaultValue && *p.defaultValue>0 && *p.defaultValue<=1 ? *p.defaultValue : 2./24;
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

// Compare the same keys in the same voicing before and after retuning.
// This measures the response to JI offsets independently of keyboard stretch.
// Do not subtract these offsets from the displayed pitches or calibration score.
inline std::optional<double> maximumCadenceResponseError(const Test &test) {
    double worst=0;
    for(const auto &cadence:cadences){
        const auto equal=std::ranges::find(test.groups,cadence.equalGroup,&Group::name);
        const auto just=std::ranges::find(test.groups,cadence.justGroup,&Group::name);
        if(equal==test.groups.end() || just==test.groups.end() || equal->count!=12 || just->count!=12)return {};
        for(std::size_t i=0;i<12;++i){
            const auto &a=test.readings[equal->first+i],&b=test.readings[just->first+i];
            if(a.status!=Reading::Status::Measured || b.status!=Reading::Status::Measured)return {};
            const double error=std::abs(b.cents()-a.cents());
            if(!std::isfinite(error))return {};
            worst=std::max(worst,error);
        }
    }
    return worst;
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

// The last wheel can win on a shared receiver. Reversing attack order
// must leave the relative pitches of each simultaneous chord intact.
inline bool reverseCadences(IInstrument &plugin,const Test &test,Progress &progress) {
    Renderer renderer(plugin,&progress.cancel);
    for(const auto &c:cadences){
        const auto group=std::ranges::find(test.groups,c.justGroup,&Group::name);
        if(group==test.groups.end() || group->count!=12)return false;
        for(std::size_t i=group->first;i<group->first+12;i+=3){
            std::array<Reading,3> voices;
            std::array<double,3> hz;
            for(std::size_t j=0;j<3;++j)hz[j]=voices[j].targetHz=test.readings.at(i+j).targetHz;
            const auto &sound=renderer.capture(hz,0,true,{},true);
            measure(sound,voices,renderer.accepted);
            for(const auto &v:voices)
                if(v.status!=Reading::Status::Measured || !(std::abs(v.cents()-voices[0].cents())<=3))return false;
        }
    }
    return true;
}

// A successful sequence of attacks can hide a channel-wide wheel. Move
// just the middle voice while the two neighbours remain held. Repeat with
// reverse event order and the opposite bend, using the actual audio.
inline bool independentHeld(IInstrument &plugin,Progress &progress){
    if(!plugin.supportsLivePitch())return false;
    Renderer renderer(plugin,&progress.cancel);
    const Frequencies start{standardHz(60),standardHz(64),standardHz(67)};
    for(const auto reverse:{false,true}){
        auto held=start;
        held[1]*=std::exp2((reverse?-35.:35.)/1200.);
        std::array<Reading,3> readings{};
        for(unsigned i=0;i<3;++i)readings[i].targetHz=held[i];
        const auto &sound=renderer.capture(start,0,reverse,held,true);
        measure(sound,readings,renderer.accepted);
        for(const auto &v:readings)
            if(v.status!=Reading::Status::Measured || !(std::abs(v.cents()-readings[0].cents())<=3))return false;
    }
    return true;
}

// Keep the three simultaneous cadence checks independent of the calibration
// sweep. Compare absolute errors against the original project frequencies.
inline bool verifiedKeyTrim(const Test &before,const Test &after) {
    if(!verifiedChords(after) || before.readings.size()!=after.readings.size() ||
       after.summary.valid<before.summary.valid || after.summary.rms+.05>=before.summary.rms ||
       after.summary.p95>before.summary.p95+.1)return false;
    for(std::size_t i=0;i<before.readings.size();++i){
        const auto &a=before.readings[i], &b=after.readings[i];
        if(a.status!=Reading::Status::Measured)continue;
        if(b.status!=Reading::Status::Measured || std::abs(b.cents())>std::abs(a.cents())+1.5)return false;
    }
    return true;
}

// Use the same acceptance criteria when a changing native chunk requires
// rechecking the current sound at Apply time.
inline std::optional<Test> verifyPitchRepair(IInstrument &plugin,const Test &baseline,Progress &progress,
                                             Repair repair,const BendResponse &measured,bool count=false,std::size_t completedBefore=0,
                                             const ControlResponse *before=nullptr,ControlResponse *controls=nullptr) {
    if(!measured.matched())return {};
    if(repair==Repair::Centre && (!verifiesSmallBends(plugin,measured,progress) ||
       measured.centreLoss()!=0))return {};
    auto compare=baseline;
    for(auto &note:compare.readings) {
        note.status=Reading::Status::Missing;
        note.measuredHz=0;
        note.modulated=false;
    }
    run(plugin,compare,progress,count,completedBefore);
    if(!verifiedChords(compare) || !reverseCadences(plugin,compare,progress) || !independentHeld(plugin,progress)){
        plugin.stopProcessing();
        return {};
    }
    if(before){
        auto observed=probeControls(plugin,progress);
        if(!observed.preserves(*before)){
            plugin.stopProcessing();
            return {};
        }
        if(controls)*controls=observed;
    }
    plugin.stopProcessing();
    if(repair==Repair::Host){
        // Relative intervals can pass even when an entire keyboard zone is
        // flat. Require absolute accuracy as well as retaining coverage.
        if(compare.summary.valid<baseline.summary.valid || !(compare.summary.p95<=1.75) ||
           !(std::abs(compare.summary.worst)<=3.))return {};
        for(std::size_t i=0;i<baseline.readings.size();++i)if(baseline.readings[i].status==Reading::Status::Measured &&
           compare.readings[i].status!=Reading::Status::Measured)return {};
        const auto stats=hostPitchStats(plugin);
        if(!stats.starts || stats.faults || stats.stolen || stats.rejected)return {};
        return compare;
    }
    if(repair==Repair::PerKey){
        if(!verifiedKeyTrim(baseline,compare))return {};
        return compare;
    }
    if(!preservesNotes(baseline,compare))return {};
    if(repair==Repair::Centre && compare.summary.rms+.25>=baseline.summary.rms)return {};

    return compare;
}

// Compare like-for-like measurements. Prefer a proven polyphonic route,
// then lower RMS and tail errors. Preserve the current route on near ties.
inline bool preferMeasuredRoute(const Test &before,const Test &after,bool matched) {
    if(!after.summary.valid || !preservesNotes(before,after))return false;
    const bool poly=verifiedChords(after);
    if(!poly && verifiedChords(before))return false;
    const auto score=[](const Summary &s) {
        return .65*s.rms+.25*s.p95+.10*std::abs(s.worst);
    };
    const auto oldScore=score(before.summary),newScore=score(after.summary);
    if(after.summary.rms>before.summary.rms+.01 || after.summary.p95>before.summary.p95+.1)return false;
    if(!matched || (poly && !verifiedChords(before)))return newScore<=oldScore+.1;
    return newScore+.1<oldScore;
}

inline constexpr int firstTrimKey=36,lastTrimKey=PluginPitchAdjustment::lastTrebleKey;
inline constexpr std::size_t trimKeyCount=lastTrimKey-firstTrimKey+1;
inline constexpr std::size_t keyVerificationCount=trimKeyCount+(lastTrimKey-PluginPitchAdjustment::firstTrebleKey+1);
inline constexpr std::size_t keyCalibrationCount=2*trimKeyCount+keyVerificationCount;
using KeyReadings=std::array<Reading,trimKeyCount>;

inline Reading readTrimKey(Renderer &renderer,unsigned key,double shift=1.) {
    // Halve the window one octave at a time. At higher frequencies we
    // retain comparable resolution in cents before the strings die out.
    const auto window=key>=PluginPitchAdjustment::firstTrebleKey ? ProbeWindow::TrebleAttack :
                      key>=72 ? ProbeWindow::UpperAttack : ProbeWindow::Sustain;
    const std::array hz{standardHz(key)*shift};
    std::array<Reading,1> reading{{{"",hz[0]}}};
    const auto &audio=renderer.capture(hz,0,false,{},true,window);
    measure(audio,reading,renderer.accepted,window);
    return reading[0];
}

inline KeyReadings keySweep(IInstrument &receiver,Progress &progress,bool descending=false) {
    Renderer audio(receiver,&progress.cancel);
    KeyReadings readings;
    for(std::size_t i=0;i<trimKeyCount;++i){
        const auto index=descending ? trimKeyCount-1-i : i;
        readings[index]=readTrimKey(audio,firstTrimKey+unsigned(index));
        const auto completed=(descending?trimKeyCount:0)+i+1;
        progress.completed.store(completed,std::memory_order_relaxed);
        progress.report(67+unsigned(17*completed/keyCalibrationCount));
    }
    return readings;
}

inline double stableTrim(const Reading &a,const Reading &b,unsigned key=0) {
    if(a.status!=Reading::Status::Measured || b.status!=Reading::Status::Measured ||
       a.modulated || b.modulated || a.targetHz!=b.targetHz)return 0;
    const auto x=a.cents(),y=b.cents();
    const double limit=PluginPitchAdjustment::keyLimit(key);
    // The short treble window has slightly coarser resolution. Large trims
    // also require a stretch curve and a fresh, independently shifted attack.
    const double tolerance=std::max(std::abs(x),std::abs(y))>PluginPitchAdjustment::normalLimit ? 1.2 : .6;
    if(!(std::abs(x)<=limit && std::abs(y)<=limit && std::abs(x-y)<=tolerance && x*y>0))return 0;
    return std::abs(x+y)<.2 ? 0 : -.5*(x+y);
}

// A single outlier, a split at one note, and a constant master offset
// are not evidence of stretch. Never interpolate a missing measurement.
inline bool supportedStretch(const PluginPitchAdjustment &measured,unsigned key) {
    if(key<PluginPitchAdjustment::firstTrebleKey || key>PluginPitchAdjustment::lastTrebleKey)return false;
    const double value=measured.keyCents[key];
    unsigned nearby=0,lower=0;
    for(unsigned other=key-12;other<=std::min(key+3,PluginPitchAdjustment::lastTrebleKey);++other){
        const double c=measured.keyCents[other];
        if(other==key || c*value<=0)continue;
        const int distance=std::abs(int(key)-int(other));
        if(std::abs(value-c)>5*distance)continue;
        if(distance<=3)++nearby;
        if(other<key && std::abs(c)+2<std::abs(value))++lower;
    }
    return nearby>=2 && lower>=2;
}

inline PluginPitchAdjustment trimProposal(PluginPitchAdjustment base,const KeyReadings &up,const KeyReadings &down) {
    for(unsigned k=firstTrimKey;k<=lastTrimKey;++k)
        base.keyCents[k]=stableTrim(up[k-firstTrimKey],down[k-firstTrimKey],k);
    const auto measured=base;
    for(unsigned k=PluginPitchAdjustment::firstTrebleKey;k<=lastTrimKey;++k)
        if(std::abs(measured.keyCents[k])>PluginPitchAdjustment::normalLimit && !supportedStretch(measured,k))
            base.keyCents[k]=0;
    return base;
}

inline bool trimImproves(const Reading &r,double c) {
    return r.status==Reading::Status::Measured && !r.modulated && std::abs(r.cents())<std::abs(c) &&
           (std::abs(c)<=PluginPitchAdjustment::normalLimit || std::abs(r.cents())<=3.);
}

// Check the actual corrected receiver. For larger corrections, include a
// different frequency on the very same key so a failed bend cannot pass.
inline PluginPitchAdjustment verifiedTrims(IInstrument &receiver,Progress &progress,PluginPitchAdjustment trim,
                                           std::size_t completedBefore=2*trimKeyCount) {
    Renderer audio(receiver,&progress.cancel);
    // Replay the same sequence for fresh, cached and Apply checks. Skipping
    // rejected keys or alternating with shifted probes changes the resonance
    // history of later attacks on a physical-model piano.
    const auto verify=[&](unsigned first,double shift,bool extendedOnly){
        for(unsigned k=first;k<=lastTrimKey;++k){
            const auto reading=readTrimKey(audio,k,shift);
            auto &c=trim.keyCents[k];
            if(c && (!extendedOnly || std::abs(c)>PluginPitchAdjustment::normalLimit) &&
               !trimImproves(reading,c))c=0;
            progress.completed.store(++completedBefore,std::memory_order_relaxed);
            progress.report(67+unsigned(17*completedBefore/keyCalibrationCount));
        }
    };
    verify(firstTrimKey,1.,false);
    verify(PluginPitchAdjustment::firstTrebleKey,std::exp2(4./12)/1.25,true);
    return trim;
}

// Encode only host settings with the same validation as project snapshots.
inline std::string cacheRecord(Repair repair,const std::string &proposal) {
    if(repair==Repair::Range || repair==Repair::MidiMpe || repair==Repair::Pitch79 ||
       repair==Repair::Mts || repair==Repair::Host || proposal.empty() || hasHostPitch(proposal))return {};
    auto empty=pluginStateWithPitchAdjustment("",{});
    if(auto mpe=pluginMpeOutputState(proposal))empty=pluginStateWithMpeOutput(empty,*mpe);
    return char('A'+int(repair))+pluginStateWithPitchAdjustment(empty,pluginPitchAdjustment(proposal));
}

inline std::optional<std::pair<Repair,std::string>> cachedProposal(const std::string &record,
                                                                 const std::string &state,bool keys) {
    if(record.empty() || record.front()<'A' || record.front()>'A'+int(Repair::NoteTuning))return {};
    const auto repair=Repair(record.front()-'A');
    if(repair==Repair::Range || repair==Repair::MidiMpe || repair==Repair::Pitch79 ||
       repair==Repair::Mts || keys!=(repair==Repair::PerKey) || hasHostPitch(state))return {};
    try {
        const auto data=record.substr(1);
        if(!pluginStateHasParameterSnapshot(data))return {};
        auto trim=pluginPitchAdjustment(data);
        if(trim.hasKeyTrim()!=keys || trim.mts || trim.pitch79)return {};
        auto mpe=pluginMpeOutputState(data);
        if(keys){
            auto base=trim;
            base.keyCents={};
            if(base!=pluginPitchAdjustment(state) || mpe!=pluginMpeOutputState(state))return {};
        }
        auto candidate=mpe ? pluginStateWithMpeOutput(state,*mpe) : pluginStateWithoutMpeOutput(state);
        return std::pair{repair,pluginStateWithPitchAdjustment(candidate,trim)};
    }catch(const std::exception &){return {};}
}

// Only the disposable command-line probe constructs and services local SDK
// instances itself. Manual tests still use the normal isolated workers or
// copies supplied by the GUI owner.
inline std::unique_ptr<IInstrument> measurementCopy(const std::filesystem::path &worker,
        const std::filesystem::path &path,int index,const std::string &state) {
    return worker.empty() ? makePlaybackPlugin(path,sampleRate,index,state,512) :
                            makeRemotePlugin(worker,path,sampleRate,index,state);
}

inline Test measureKeyTrim(Calibration &cal,const Test &baseline,Progress &progress,
                           const std::filesystem::path &worker,const std::filesystem::path &path,
                           int preset,const std::string &state,const std::filesystem::path &root={},
                           bool disposableProcess=false) {
    cal.cacheVerified=false;
    if((worker.empty() && !disposableProcess) || cal.shared || !cal.current.matched() || cal.previous.hasKeyTrim())return {};
    auto open=[&](const std::string &snapshot){
        if(progress.cancel.load())throw Cancelled{};
        auto plugin=measurementCopy(worker,path,preset,snapshot);
        plugin->setOfflineRender(true);
        return plugin;
    };
    auto trim=cal.previous;
    const PitchCache cache(root,path,preset,state,baseline,true,progress);
    // Start the chord test on a clean receiver in both cases. The last
    // high-key attack can leave resonances even after an all-notes-off.
    const auto compare=[&](std::string snapshot,const PluginPitchAdjustment &table,bool cached){
        auto plugin=open(snapshot);
        const auto response=probeResponse(*plugin,progress);
        progress.beginSweep(84,94);
        auto verified=verifyPitchRepair(*plugin,baseline,progress,Repair::PerKey,response,true,
                                        keyCalibrationCount,&cal.controls,&cal.verifiedControls);
        if(verified){
            cal.proposal=std::move(snapshot);
            cal.proposed=table;
            cal.repair=Repair::PerKey;
            cal.verified=response;
            cal.cacheVerified=cached;
            if(!cached && !progress.cancel.load())cache.write(cacheRecord(cal.repair,cal.proposal));
        }
        return verified;
    };
    if(auto hit=cachedProposal(cache.read(),state,true)){
        try {
            const auto cached=pluginPitchAdjustment(hit->second);
            auto check=open(hit->second);
            if(!check->usesSharedMidiPitchBend() && !check->usesGlobalPitchBendOnly() &&
               verifiedTrims(*check,progress,cached)==cached){
                check->stopProcessing();
                check.reset();
                if(auto result=compare(std::move(hit->second),cached,true))return std::move(*result);
            }
        }catch(const Cancelled &){throw;}
         catch(const std::exception &){/* Fall through to full calibration. */}
    }
    {
        auto source=open(state);
        cal.shared=source->usesSharedMidiPitchBend() || source->usesGlobalPitchBendOnly();
        if(cal.shared)return {};
        const auto sweep=keySweep(*source,progress);
        // Reverse the second sweep to detect drift and history dependence.
        const auto repeat=keySweep(*source,progress,true);
        source->stopProcessing();
        trim=trimProposal(trim,sweep,repeat);
    }
    if(!trim.hasKeyTrim())return {};
    // Confirm each proposed key through the actual adapter before testing
    // the whole table on fresh chords. Do not extrapolate into other keys.
    {
        auto check=open(pluginStateWithPitchAdjustment(state,trim));
        trim=verifiedTrims(*check,progress,trim);
        check->stopProcessing();
    }
    if(!trim.hasKeyTrim())return {};
    auto result=compare(pluginStateWithPitchAdjustment(state,trim),trim,false);
    return result ? std::move(*result) : Test{};
}

// Do not infer the base frequency from a detuned target or a requested
// bend. Only accept consistent unbent measurements on two different keys.
inline std::optional<double> hostCentre(const BendResponse &measured) {
    std::array<double,probeKeys.size()> cents{};
    for(unsigned k=0;k<cents.size();++k){
        cents[k]=1200*std::log2(measured.probes[k].centreHz/standardHz(probeKeys[k]));
        if(!(std::abs(cents[k])<=100) || std::abs(cents[k]-cents[0])>1.75)return {};
    }
    const auto average=(cents[0]+cents[1])*.5;
    return std::abs(average)<.25?0.:average;
}

inline bool needsHostPitch(const Calibration &c,const Test &baseline) {
    if(!baseline.summary.valid || c.current.kind==ResponseKind::Inconclusive)return false;
    if(!c.current.matched() || c.orderSensitive || c.dynamicConflict || !verifiedChords(baseline))return true;
    // A preset change can move both reference keys by the same amount.
    // All relative bends and even the chord checks still pass in that case.
    const auto centre=hostCentre(c.current);
    return centre && std::abs(*centre)>1.75 && baseline.summary.p95>1.75;
}

inline void checkHostPitch(Calibration &result,const Test &baseline,Progress &progress,
                           const std::filesystem::path &worker,const std::filesystem::path &path,
                           int index,const std::string &state,HostPitchConfig cfg,IInstrument *direct=nullptr) {
    result.hostAttempted=true;
    progress.report(76);
    if(progress.cancel.load())throw Cancelled{};
    if(!baseline.summary.valid || result.current.kind==ResponseKind::Inconclusive)return;
    if(!direct && worker.empty() && path.empty())return;
    auto candidate=pluginStateWithHostPitch(state,cfg);
    auto remote=direct ? nullptr : measurementCopy(worker,path,index,candidate);
    auto *copy=direct ? direct : remote.get();
    if(activeHostPitch(*copy)!=cfg)return;
    if(remote)prepareMeasurementReceiver(*copy);
    // The native receiver might compensate the centre itself, or may have
    // an old pitch correction. Measure the *actual* unbent host route. On
    // workerless platforms, keep the UI-owned sacrificial instance.
    BendResponse raw;
    {
        Renderer renderer(*copy,&progress.cancel);
        for(std::size_t i=0;i<probeKeys.size();++i)
            raw.probes[i].centreHz=measureProbe(renderer,standardHz(probeKeys[i]),0,true);
    }
    const auto residual=hostCentre(raw);
    progress.report(78);
    if(!residual){copy->stopProcessing();return;}
    if(*residual!=0){
        copy->stopProcessing();
        cfg.centre+=*residual;
        if(!cfg.valid())return;
        candidate=pluginStateWithHostPitch(state,cfg);
        if(direct){
            if(!setOfflineHostPitchCentre(*direct,cfg.centre))return;
        }else{
            remote.reset();
            remote=measurementCopy(worker,path,index,candidate);
            prepareMeasurementReceiver(*remote);
            copy=remote.get();
        }
        if(activeHostPitch(*copy)!=cfg)return;
    }
    auto &plugin=*copy;
    result.latency=plugin.latencyFrames();
    const auto measured=probeResponse(plugin,progress);
    const auto finalCentre=hostCentre(measured);
    if(!finalCentre || std::abs(*finalCentre)>1.75){plugin.stopProcessing();return;}
    ControlResponse controls;
    progress.beginSweep(80,96);
    auto checked=verifyPitchRepair(plugin,baseline,progress,Repair::Host,measured,
        true,baseline.readings.size(),&result.controls,&controls);
    if(!checked)return;
    result.proposal=std::move(candidate);
    result.proposed=pluginPitchAdjustment(state);
    result.hostProposal=cfg;
    result.repair=Repair::Host;
    result.verified=measured;
    result.verifiedControls=controls;
    result.comparison=std::move(checked);
}

// Test copies use the same factories and project snapshots as offline export.
// No active editor, live receiver, project note or MIDI exporter is mutated.
inline void findPitchRepair(Calibration &result,const Test &baseline,Progress &progress,
                            const std::filesystem::path &worker,const std::filesystem::path &path,
                            int index,const std::string &state,
                            const std::filesystem::path &root={}) {
    using Kind=ResponseKind;
    const auto kind=pluginFileKind(path);
    const auto response=result.current.kind;
    result.collapsed=collapsedChordBends(baseline);
    if(response==Kind::Inconclusive || hasHostPitch(state))return;
    const bool tryIndependent=result.collapsed || result.orderSensitive || result.dynamicConflict ||
        (result.shared && (!verifiedChords(baseline) || !result.current.matched()));
    const double loss=result.current.centreLoss();
    const auto fine=result.current.fineScales();
    const bool fineTrial=(fine[0]!=1 || fine[1]!=1) && !tryIndependent &&
        !result.previous.centreLossCents && !result.previous.clapMidi2 && !result.previous.mts &&
        !std::ranges::any_of(baseline.readings,[](const auto &r){return r.modulated;});
    const bool needsRepair=response!=Kind::Matched || tryIndependent || loss>0;
    // Keep the established route if both attack orders and relative pitch
    // shifts work. A piano's native stretch is handled by the optional sweep.
    if(!needsRepair && !fineTrial && verifiedChords(baseline) &&
       (baseline.summary.p95<=.25 || maximumCadenceResponseError(baseline).value_or(1.)<.1))return;
    unsigned nextTrial=60;
    const auto trial=[&](Repair repair,std::string candidate) {
        try {
            // At most one measured refinement per route. A plugin can ignore
            // MPE range messages even if its individual channels work.
            for(int step=0;step<2;++step) {
                if(progress.cancel.load())throw Cancelled{};
                // The number of usable MIDI dialects depends on the plugin.
                // Reserve the remaining quarter for an optional host check.
                const auto first=nextTrial;
                nextTrial+=std::max(1u,(75-first)/3);
                nextTrial=std::min(nextTrial,75u);
                progress.beginSweep(first,nextTrial);
                auto plugin=measurementCopy(worker,path,index,candidate);
                plugin->setOfflineRender(true);
                const auto measured=probeResponse(*plugin,progress);
                if(!centresPreserved(result.current,measured))return false;
                if(step==0 && repair!=Repair::Scale && repair!=Repair::Midi2 && repair!=Repair::Pitch79 &&
                   repair!=Repair::Mts && measured.kind==Kind::Scaled) {
                    auto trim=pluginPitchAdjustment(candidate);
                    trim.up=measured.up;
                    trim.down=measured.down;
                    candidate=pluginStateWithPitchAdjustment(candidate,trim);
                    plugin->stopProcessing();
                    continue;
                }
                if(fineTrial && repair==Repair::Scale){
                    if(!measured.matched())return false;
                    for(const auto &probe:measured.probes)
                        for(unsigned i=0;i<offsets.size();++i)
                            if(fine[i%2]!=1 && std::abs(*probe.cents[i]-offsets[i])>.3)return false;
                    if(!verifiesSmallBends(*plugin,measured,progress))return false;
                }
                ControlResponse controls;
                auto comparison=verifyPitchRepair(*plugin,baseline,progress,repair,measured,false,0,
                                                  &result.controls,&controls);
                if(fineTrial && repair==Repair::Scale && comparison &&
                   (comparison->summary.rms>=baseline.summary.rms ||
                    std::abs(comparison->summary.worst)>std::abs(baseline.summary.worst)+.1))return false;
                if(!comparison || !preferMeasuredRoute(result.comparison ? *result.comparison : baseline,
                                                        *comparison,result.comparison || (result.current.matched() && !result.orderSensitive)))return false;
                result.proposed=pluginPitchAdjustment(candidate);
                result.verified=measured;
                result.verifiedControls=controls;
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
    const PitchCache cache(root,path,index,state,baseline,false,progress);
    if(auto hit=cachedProposal(cache.read(),state,false);hit && trial(hit->first,std::move(hit->second))){
        result.cacheVerified=true;
        return;
    }
    if(fineTrial){
        auto trim=result.previous;
        trim.up*=fine[0];
        trim.down*=fine[1];
        if(trim.valid() && trial(Repair::Scale,pluginStateWithPitchAdjustment(state,trim))){
            cache.write(cacheRecord(result.repair,result.proposal));
            return;
        }
        if(verifiedChords(baseline) && !needsRepair)return;
    }
    if(response==Kind::Matched && loss>0 && !result.previous.centreLossCents && !result.previous.clapMidi2 && !result.previous.mts) {
        auto trim=result.previous;
        trim.centreLossCents=loss;
        trial(Repair::Centre,pluginStateWithPitchAdjustment(state,trim));
    }
    if(kind=="vst2" && result.shared && tryIndependent && !pluginMpeOutputState(state)) {
        PluginPitchAdjustment route;
        route.originalMpe=MpeOutputConfig{};
        const auto channels=pluginStateWithMpeOutput(state,{false,15,2,true});
        if(!trial(Repair::Vst2Channels,pluginStateWithPitchAdjustment(channels,route))){
            route.reverseBendOrder=true;
            trial(Repair::Vst2Channels,pluginStateWithPitchAdjustment(channels,route));
        }
    }
    if(response==Kind::Scaled) {
        auto trim=result.previous;
        trim.up*=result.current.up;
        trim.down*=result.current.down;
        if(trim.valid())trial(Repair::Scale,pluginStateWithPitchAdjustment(state,trim));
    }
    if(needsRepair && !result.previous.mts && !result.previous.clapMidi2 && !result.previous.mappedVst3){
        auto route=result.previous;
        if(kind=="vst3"){
            route.preferNoteTuning=!route.preferNoteTuning;
            trial(Repair::NoteTuning,pluginStateWithPitchAdjustment(state,route));
        }else if((kind=="vst2" || kind=="clap") && !result.shared){
            route.reverseBendOrder=!route.reverseBendOrder;
            trial(Repair::BendOrder,pluginStateWithPitchAdjustment(state,route));
        }
    }
    const auto plain=pluginStateWithoutMpeOutput(state);
    if(kind=="clap") {
        auto config=pluginMpeOutputState(state).value_or(MpeOutputConfig{});
        PluginPitchAdjustment route;
        route.originalMpe=result.previous.originalMpe.value_or(config);
        // The receiver rejects this snapshot before processing any event
        // unless the selected input explicitly accepts the MIDI 2.0 dialect.
        route.clapMidi2=true;
        if(!result.previous.clapMidi2 || result.previous.pitch79)
            trial(Repair::Midi2,pluginStateWithPitchAdjustment(plain,route));
    } else if(kind=="vst3" && !result.previous.mappedVst3) {
        trial(Repair::MappedVst3,pluginStateWithPitchAdjustment(plain,{1,1,true}));
    }
    // An old adjustment may itself be the reason the current patch is off.
    if(result.previous!=PluginPitchAdjustment{})
        trial(Repair::None,pluginStateWithoutPitchAdjustment(state));
    if(result.comparison && !progress.cancel.load())cache.write(cacheRecord(result.repair,result.proposal));
}

// Channel settings and the standalone acceptance probe share this exact
// selection path. Never experiment on the receiver that is making sound.
// Limit automatic key sweeps to stable, independently bendable patches.
// A split keyboard, deliberate vibrato or a collapsed bend is not stretch.
inline bool warrantsKeySweep(const Test &baseline) {
    const auto &s=baseline.summary;
    return s.p95>1.75 || (s.p95>1.2 && std::abs(s.worst)>2. && s.rms>.65);
}
inline bool needsAutomaticKeyTrim(const Calibration &c,const Test &baseline) {
    if(c.shared || c.orderSensitive || c.dynamicConflict || c.collapsed || !c.current.matched() ||
       c.previous.hasKeyTrim() || c.comparison || baseline.summary.valid!=baseline.readings.size() ||
       !(warrantsKeySweep(baseline) && std::abs(baseline.summary.worst)<=PluginPitchAdjustment::normalLimit) ||
       std::ranges::any_of(baseline.readings,[](const auto &r){return r.modulated;}))return false;
    const auto response=maximumCadenceResponseError(baseline);
    if(!response || *response>3.)return false;
    // A uniform centre error should use the ordinary route.
    const auto octave=std::ranges::find(baseline.groups,"12 EDO",&Group::name);
    if(octave==baseline.groups.end() || octave->count!=12)return false;
    const auto first=baseline.readings.begin()+octave->first;
    const auto [low,high]=std::minmax_element(first,first+12,
        [](const auto &a,const auto &b){return a.cents()<b.cents();});
    return high->cents()-low->cents()>1.75;
}

inline Test calibrate(Test test, Calibration &calibration, Progress &progress,
                      const std::filesystem::path &worker,const std::filesystem::path &path,
                      int index,const std::string &state,const std::filesystem::path &root,
                      HostPitchConfig wanted,bool requestHost,
                      IInstrument *direct=nullptr,IInstrument *host=nullptr,bool automaticKeys=false) {
    if (progress.cancel.load()) throw Cancelled{};
    std::unique_ptr<IInstrument> remote;
    if (!direct) {
        remote=measurementCopy(worker,path,index,state);
        prepareMeasurementReceiver(*remote);
    }
    auto *receiver=direct ? direct : remote.get();
    calibration.previous=pluginPitchAdjustment(state);
    calibration.shared=receiver->usesSharedMidiPitchBend() || receiver->usesGlobalPitchBendOnly();
    try {
        // A verified native route can finish immediately after the held
        // notes. Give the sweep and chord checks their share of the first
        // 60% even when there is no separate controller or repair pass.
        progress.beginSweep(3,50);
        run(*receiver,test,progress);
        if (test.summary.valid) {
            calibration.current=probeResponse(*receiver,progress);
            progress.report(54);
            calibration.orderSensitive=verifiedChords(test) &&
                !reverseCadences(*receiver,test,progress);
            progress.report(57);
            calibration.dynamicConflict=calibration.current.matched() &&
                !independentHeld(*receiver,progress);
            progress.report(59);
            if(remote){
                try {calibration.controls=probeControls(*receiver,progress);}
                catch(const Cancelled &){throw;}
                catch(const std::exception &){/* Optional CC probes must not discard the pitch report. */}
            }
        }
    } catch (...) {
        receiver->stopProcessing();
        throw;
    }
    receiver->stopProcessing();
    remote.reset();
    progress.report(60);
    try {
        if(!requestHost && !direct && !hasHostPitch(state) && !calibration.previous.hasKeyTrim()){
            findPitchRepair(calibration,test,progress,worker,path,index,state,root);
            if(automaticKeys && needsAutomaticKeyTrim(calibration,test)){
                auto candidate=calibration;
                auto verified=measureKeyTrim(candidate,test,progress,worker,path,index,state,{},true);
                // For an already usable native route require a clear gain across the distribution.
                const bool improved=test.summary.p95>1.75 ||
                    (verified.summary.rms<test.summary.rms*.8 && verified.summary.p95+.1<test.summary.p95 &&
                     std::abs(verified.summary.worst)<=std::abs(test.summary.worst));
                if(improved && verified.summary.valid==test.readings.size() && verified.summary.p95<=1.75 &&
                   std::abs(verified.summary.worst)<=3. && verifiedChords(verified)){
                    candidate.comparison=std::move(verified);
                    calibration=std::move(candidate);
                }
            }
        }
    } catch (const Cancelled &) {throw;}
      catch (const std::exception &) {
          // The original reading remains valid if a fallback cannot be prepared.
      }
    const auto active=pluginHostPitch(state);
    if(requestHost || (!calibration.comparison && (!direct || active) && needsHostPitch(calibration,test))){
        // A normal retest on an already enabled channel must retain its
        // algorithm and capacity. Only touch the stopped measurement copy.
        if(!requestHost && active){
            wanted=*active;
            if(direct)host=direct;
        }
        try{checkHostPitch(calibration,test,progress,worker,path,index,state,wanted,host);}
        catch(const Cancelled &){throw;}
        catch(const std::exception &e){calibration.hostError=e.what();}
    }
    progress.report(97);
    return test;
}
} // namespace cw::pitchTest
