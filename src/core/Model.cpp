#include "core/AdditiveSettings.h"
#include "core/RasterSettings.h"
#include "core/EqAutomationTarget.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Model.h"
#include "core/MidiSysExData.h"
#include "core/PluginAutomationTarget.h"
#include <algorithm>
#include <iomanip>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <unordered_set>
namespace cw {
double automationValueAtBeat(const AutomationLane &lane, double beat, double fallback) noexcept {
    if (!lane.enabled || lane.points.empty() || !std::isfinite(beat)) return fallback;
    if (beat <= lane.points.front().at.value()) return lane.points.front().value;
    auto next=std::upper_bound(lane.points.begin(),lane.points.end(),beat,
        [](double b,const AutomationPoint &p){return b<p.at.value();});
    if(next==lane.points.end()) return lane.points.back().value;
    const auto &previous=*(next-1);
    if(lane.step) return previous.value;
    return previous.value+(next->value-previous.value)*(beat-previous.at.value())/(next->at.value()-previous.at.value());
}

PitchLabel describePitch(double hz, double reference, bool flats) {
    if (!std::isfinite(hz) || hz <= 0 || !std::isfinite(reference) || reference <= 0)
        throw std::invalid_argument("Invalid pitch label frequency");
    auto midi = 69 + 12 * std::log2(hz / reference);
    auto note = int(std::floor(midi + .5 - 1e-10));
    int pc = (note % 12 + 12) % 12, octave = int(std::floor(double(note) / 12)) - 1;
    static const char *sharp[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char *flat[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    double cents = (midi - note) * 100;
    if (std::abs(cents) < .005)
        cents = 0;
    char name[80], frequency[80];
    if (cents == 0)
        std::snprintf(name, sizeof(name), "%s%d", (flats ? flat : sharp)[pc], octave);
    else
        std::snprintf(name, sizeof(name), "%s%d %+.2f cent", (flats ? flat : sharp)[pc], octave,
                      cents);
    std::snprintf(frequency, sizeof(frequency), "%.2f Hz", hz);
    return {frequency, name, cents};
}

Beat::Beat(std::int64_t n, std::int64_t d) {
    if (d <= 0 || d > 1000000000LL || n > 1000000000000LL || n < -1000000000000LL)
        throw std::invalid_argument("Invalid musical time");
    auto divisor = std::gcd(n, d);
    numerator = n / divisor;
    denominator = d / divisor;
}
Beat Beat::fromDouble(double x) {
    if (!std::isfinite(x) || std::abs(x) > 1000000)
        throw std::invalid_argument("Invalid beat");
    return Beat(std::llround(x * 1000000), 1000000);
}
double Pitch::hz(double referenceHz) const {
    if (!std::isfinite(value) || !std::isfinite(referenceHz) || referenceHz <= 0)
        throw std::invalid_argument("Invalid pitch");
    auto result = binding == PitchBinding::AbsoluteHz ? value : referenceHz * std::exp2(value);
    if (!std::isfinite(result) || result <= 0)
        throw std::invalid_argument("Pitch must resolve to positive finite Hz");
    return result;
}
Pitch Pitch::relative(double cents) {
    return {PitchBinding::RelativeToReference, cents / 1200, std::nullopt};
}
double standardHz(double midi) {
    return 440 * std::exp2((midi - 69) / 12);
}
double hzToCents(double hz, double referenceHz) {
    if (!std::isfinite(hz) || hz <= 0 || !std::isfinite(referenceHz) || referenceHz <= 0)
        throw std::invalid_argument("Invalid frequency");
    return 1200 * std::log2(hz / referenceHz);
}
double edoSnap(double hz, int divisions, double rootHz) {
    if (divisions < 1 || divisions > 4096)
        throw std::invalid_argument("EDO must be 1..4096");
    return rootHz * std::exp2(std::round(hzToCents(hz, rootHz) * divisions / 1200) / divisions);
}
std::string newId() {
    static thread_local std::mt19937_64 rng(std::random_device{}());
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << rng() << std::setw(16) << rng();
    return out.str();
}
Document demoDocument() {
    Document d;
    auto &notes = d.patterns[0].notes;
    const double pitches[] = {standardHz(60),
                              standardHz(64),
                              standardHz(64.5),
                              standardHz(73) * std::exp2(32.0 / 1200),
                              440,
                              440 * std::exp2(32.0 / 1200)};
    for (int i = 0; i < 6; ++i)
        notes.push_back({newId(), Beat(i), Beat(3, 4),
                         Pitch{PitchBinding::AbsoluteHz, pitches[i], std::nullopt}, .72, "piano"});
    notes[4].start = Beat(4);
    notes[5].start = Beat(4);
    notes[4].duration = Beat(2);
    notes[5].duration = Beat(2);
    d.markers.push_back({newId(), "meter", "4/4", Beat(0), 4, 4, {1, 1, 1, 1}});
    return d;
}
void validateSampler(const SamplerSettings &s) {
    if (!std::isfinite(s.rootHz) || s.rootHz <= 0 || !std::isfinite(s.fineCents) ||
        std::abs(s.fineCents) > 9600 || !std::isfinite(s.startSeconds) || s.startSeconds < 0 ||
        !std::isfinite(s.endSeconds) || s.endSeconds < 0 ||
        (s.endSeconds != 0 && s.endSeconds <= s.startSeconds) || !std::isfinite(s.attack) ||
        s.attack < 0 || s.attack > 60 || !std::isfinite(s.decay) || s.decay < 0 || s.decay > 60 ||
        !std::isfinite(s.release) || s.release < 0 || s.release > 60 || !std::isfinite(s.sustain) ||
        s.sustain < 0 || s.sustain > 1 || s.resamplingQuality<0 || s.resamplingQuality>1 || !std::isfinite(s.sourceBpm) || s.sourceBpm<20 || s.sourceBpm>999 || s.tempoVoices<1 || s.tempoVoices>32)
        throw std::invalid_argument("Invalid sampler settings");
}
void validateRecordedAudioTakes(const RecordedAudioTakes &g){
    if(g.id.empty() || g.patternId.empty() || g.noteId.empty() || g.id.size()>128 || g.patternId.size()>128 || g.noteId.size()>128 ||
       g.rate<8000 || g.rate>384000 || g.sourceFrames<2 || g.sourceFrames>33554432 || g.regions.empty() || g.regions.size()>512 ||
       g.selected>=g.regions.size() || g.at.value()<0 || g.length.value()<=0 || g.at.value()+g.length.value()>1000000)
        throw std::invalid_argument("Invalid recorded audio takes");
    std::unordered_set<std::string> ids;
    std::uint64_t end=0,previousPass=0;bool first=true;
    for(const auto &r:g.regions){
        if(r.id.empty() || r.id.size()>128 || !ids.insert(r.id).second || r.frames<2 || r.firstFrame>g.sourceFrames ||
           r.frames>g.sourceFrames-r.firstFrame || r.pass>=512 || r.offset.value()<0 || r.length.value()<=0 ||
           r.offset.value()+r.length.value()>g.length.value()+1e-6 || (!first && (r.firstFrame<end || r.pass<=previousPass)))
            throw std::invalid_argument("Invalid recorded audio take region");
        end=r.firstFrame+r.frames;previousPass=r.pass;first=false;
    }
}
std::uint64_t compTakeFrames(const CompTake &take,unsigned rate){
    if(take.rate<8000 || take.rate>384000 || rate<8000 || rate>384000 || take.frames<2 || take.frames>1000000000000ull || take.firstFrame>1000000000000ull-take.frames)
        throw std::invalid_argument("Invalid comp take range");
    const auto frames=static_cast<long double>(take.frames)*rate/take.rate;
    if(frames<2 || frames>1000000000000.L)throw std::invalid_argument("Invalid comp take duration");return std::uint64_t(std::floor(frames));
}
void validateAudioComp(const AudioComp &c){
    auto validId=[](const auto &id){return !id.empty() && id.size()<=128;};
    if(!validId(c.id) || !validId(c.channelId) || !validId(c.patternId) || !validId(c.noteId) || c.name.size()>512 || c.at.value()<0 || c.at.value()>1000000 || c.frames<2 || c.frames>33554432 || c.takes.empty() || c.takes.size()>512 || c.sections.empty() || c.sections.size()>512 || c.muteChannels.size()>128 || !std::isfinite(c.fadeMs) || c.fadeMs<0 || c.fadeMs>200)
        throw std::invalid_argument("Invalid audio comp");
    std::unordered_set<std::string> ids;ids.insert(c.id);
    for(const auto &take:c.takes){compTakeFrames(take,c.rate);if(!validId(take.id) || !ids.insert(take.id).second || take.name.size()>512 || take.asset.empty() || take.asset.size()>32768 || !std::isfinite(take.timelineSeconds) || std::abs(take.timelineSeconds)>1000000)throw std::invalid_argument("Invalid comp source");}
    std::uint64_t end=0;
    for(const auto &section:c.sections){
        const auto take=std::find_if(c.takes.begin(),c.takes.end(),[&](const auto &t){return t.id==section.takeId;});
        if(!validId(section.id) || !ids.insert(section.id).second || take==c.takes.end() || section.first!=end || section.end<=section.first || section.end>c.frames || section.end-section.first<2 || !std::isfinite(section.gain) || section.gain<0 || section.gain>4)throw std::invalid_argument("Invalid comp section");
        const auto capacity=compTakeFrames(*take,c.rate);if(section.source>capacity || section.end-section.first>capacity-section.source)throw std::invalid_argument("Comp section exceeds its take");end=section.end;
    }
    if(end!=c.frames)throw std::invalid_argument("Comp sections must cover the output");
}
void copyBuiltinEffects(const MixerStrip &source,MixerStrip &destination){
    destination.reverbEnabled=source.reverbEnabled;destination.limiterEnabled=source.limiterEnabled;
    destination.reverbMix=source.reverbMix;
    destination.reverbRoomMs=source.reverbRoomMs;
    destination.reverbRt60=source.reverbRt60;
    destination.reverbPreDelayMs=source.reverbPreDelayMs;
    destination.reverbLowCutHz=source.reverbLowCutHz;
    destination.reverbHighCutHz=source.reverbHighCutHz;
    destination.reverbDamping=source.reverbDamping;
    destination.reverbDetune=source.reverbDetune;
    destination.reverbEarly=source.reverbEarly;
    destination.limiterCeilingDb=source.limiterCeilingDb;
    destination.limiterLookaheadMs=source.limiterLookaheadMs;
    destination.limiterReleaseMs=source.limiterReleaseMs;
    destination.limiterDriveDb=source.limiterDriveDb;
}
static void validateTuningScale(const TuningScale &scale) {
    if (!std::isfinite(scale.rootCents) || std::abs(scale.rootCents) > 120000)
        throw std::runtime_error("Invalid tuning root");
    if (scale.mode != "edo")
        scaleCents(scale);
    if (scale.keyboardMapping) {
        if (scale.mode == "edo")
            throw std::runtime_error("Keyboard mapping requires a ratio scale");
        if (mappedKeyFrequencies(scale).empty())
            throw std::runtime_error("Keyboard mapping has no playable keys");
    }
}
void validate(const Document &d) {
    if (d.loopStart.value() < 0 || d.loopEnd.value() <= d.loopStart.value() ||
        d.loopEnd.value() > 1000000)
        throw std::invalid_argument("Invalid loop range");
    validateTuningScale(d.tuning);
    if (!std::isfinite(d.bpm) || d.bpm < 10 || d.bpm > 1000 || !std::isfinite(d.referenceHz) ||
        d.referenceHz < 1 || d.referenceHz > 100000 || !std::isfinite(d.masterGain) ||
        d.masterGain < 0 || d.masterGain > 2 || d.edo < 1 || d.edo > 4096)
        throw std::invalid_argument("Invalid project settings");
    if (d.channels.empty() || d.channels.size() > 128 || d.patterns.empty())
        throw std::invalid_argument("Unsupported channel or pattern count");
    std::unordered_set<std::string> ids, channels, patterns, effectIds;
    auto id = [&](const std::string &s) {
        if (s.empty() || !ids.insert(s).second)
            throw std::invalid_argument("Missing or duplicate ID");
    };
    if(d.audioComps.size()>64)throw std::invalid_argument("Audio comp limit exceeded");
    if(d.spectralMasks.size()>8)throw std::invalid_argument("At most 8 spectral masks are supported per project");
    for(const auto &mask:d.spectralMasks){validateSpectralMaskEdit(mask);id(mask.id);}
    std::unordered_set<std::string> compChannels;
    for(const auto &comp:d.audioComps){validateAudioComp(comp);id(comp.id);for(const auto &take:comp.takes)id(take.id);for(const auto &section:comp.sections)id(section.id);if(!compChannels.insert(comp.channelId).second)throw std::invalid_argument("Comp output tracks share an identity");}
    if (d.mixer.empty() || d.mixer.size() > 33)
        throw std::invalid_argument("Invalid mixer strip count");
    for (auto &strip : d.mixer)
        if (!std::isfinite(strip.gain) || strip.gain < 0 || strip.gain > 2 ||
            !std::isfinite(strip.pan) || std::abs(strip.pan) > 1)
            throw std::invalid_argument("Invalid mixer controls");
    for (auto &m : d.mixer) {
        if (!std::isfinite(m.delayMs) || m.delayMs < 1 || m.delayMs > 2000 ||
            !std::isfinite(m.delayFeedback) || m.delayFeedback < 0 || m.delayFeedback > .95 ||
            !std::isfinite(m.delayMix) || m.delayMix < 0 || m.delayMix > 1)
            throw std::invalid_argument("Invalid delay settings");
        auto range=[](double value,double low,double high){return std::isfinite(value) && value>=low && value<=high;};
        if(!range(m.reverbMix,0,1) || !range(m.reverbRoomMs,10,200) || !range(m.reverbRt60,.03,60) || !range(m.reverbPreDelayMs,0,500) || !range(m.reverbLowCutHz,10,500) || !range(m.reverbHighCutHz,1000,20000) || !range(m.reverbDamping,1,10) || !range(m.reverbDetune,0,50) || !range(m.reverbEarly,0,2.5))throw std::invalid_argument("Invalid reverb settings");
        if(!range(m.limiterCeilingDb,-24,0) || !range(m.limiterLookaheadMs,1,20) || !range(m.limiterReleaseMs,1,1000) || !range(m.limiterDriveDb,-12,24))throw std::invalid_argument("Invalid limiter settings");
        if (m.effects.size() > 8)
            throw std::runtime_error("At most 8 plugin effects per insert");
        for (auto &fx : m.effects){
            id(fx.id);effectIds.insert(fx.id);
            if (fx.asset.empty() || fx.index < 0 || fx.index > 127 ||
                fx.state.size() > 128 * 1024 * 1024)
                throw std::runtime_error("Invalid plugin effect");
            if(fx.inputRoutes.size()>31)throw std::runtime_error("Too many plugin auxiliary input routes");
            std::unordered_set<std::uint64_t> routed;
            for(const auto &route:fx.inputRoutes){
                const auto key=(std::uint64_t(route.stableId)<<32)|route.input;
                if(route.source<1 || route.source>=int(d.mixer.size()) || route.input==UINT32_MAX || (!route.stableId && (route.input==0 || route.input>=32)) || !routed.insert(key).second)
                    throw std::runtime_error("Invalid plugin auxiliary input route");
            }
        }
        for (auto &b : m.eq)
            if (!std::isfinite(b.hz) || b.hz < 20 || b.hz > 20000 || !std::isfinite(b.gainDb) ||
                std::abs(b.gainDb) > 24 || !std::isfinite(b.q) || b.q < .1 || b.q > 10)
                throw std::runtime_error("Invalid EQ settings");
        if (!std::isfinite(m.thresholdDb) || m.thresholdDb < -60 || m.thresholdDb > 0 ||
            !std::isfinite(m.ratio) || m.ratio < 1 || m.ratio > 20 || !std::isfinite(m.attackMs) ||
            m.attackMs < .1 || m.attackMs > 1000 || !std::isfinite(m.releaseMs) ||
            m.releaseMs < 1 || m.releaseMs > 5000 || m.sidechain < -1 || m.sidechain == 0 ||
            m.sidechain >= int(d.mixer.size()))
            throw std::runtime_error("Invalid compressor/sidechain settings");
    }
    for (auto &c : d.channels) {
        id(c.id);
        channels.insert(c.id);
        validateSampler(c.sampler);
        if(c.sampler.tempoSync && c.kind!="sampler")throw std::invalid_argument("Tempo synchronization requires a sampler channel");
        if(c.recordedTakes){
            const auto &g=*c.recordedTakes;validateRecordedAudioTakes(g);
            if(c.kind!="sampler")throw std::invalid_argument("Recorded audio takes require a sampler");
            id(g.id);for(const auto &region:g.regions)id(region.id);
            for(const auto &other:d.channels)if(&other!=&c && other.recordedTakes &&
                (other.recordedTakes->patternId==g.patternId || other.recordedTakes->noteId==g.noteId))
                throw std::invalid_argument("Recorded takes share an editing identity");
            for(const auto &pattern:d.patterns)for(const auto &note:pattern.notes)if(note.id==g.noteId &&
                (pattern.id!=g.patternId || note.channelId!=c.id))throw std::invalid_argument("Recorded take note belongs to another track");
        }
        if(c.kind=="additive"){readAdditiveSettings(c.pluginState);if(!c.asset.empty() || c.bank || c.preset)throw std::invalid_argument("Additive instrument has no external asset or MIDI preset");}
        if(c.kind=="raster"){const auto settings=readRasterSettings(c.pluginState);if(c.preset>18 || (c.preset>=15 && !settings.customTones))throw std::invalid_argument("RasterTone custom oscillator requires a tone bank");}
        if (c.kind != "sf2" && c.kind != "sampler" && c.kind != "raster" && c.kind != "clap" &&
            c.kind != "vst3" && c.kind != "additive")
            throw std::invalid_argument("Unsupported instrument kind");
        if (c.mixer < 0 || std::size_t(c.mixer) >= d.mixer.size())
            throw std::invalid_argument("Invalid mixer route");
        if(c.pluginOutputRoutes.size()>32 || (!c.pluginOutputRoutes.empty() && c.kind!="clap" && c.kind!="vst3"))throw std::invalid_argument("Invalid plugin output routes");
        if(!c.pluginOutputIds.empty()){
            if(c.kind!="clap" || c.pluginOutputIds.size()!=c.pluginOutputRoutes.size())throw std::invalid_argument("Invalid stable output routes");
            auto ids=c.pluginOutputIds;std::sort(ids.begin(),ids.end());
            if(ids.back()==0xffffffffu || std::adjacent_find(ids.begin(),ids.end())!=ids.end())throw std::invalid_argument("Invalid output IDs");
        }
        if(!c.vst3OutputIdentities.empty()){
            if(c.kind!="vst3" || c.vst3OutputIdentities.size()!=c.pluginOutputRoutes.size())
                throw std::invalid_argument("Invalid named VST3 output routes");
            auto identities=c.vst3OutputIdentities;
            for(const auto &port:identities)
                if(port.name.empty() || !port.channels || port.channels>64)
                    throw std::invalid_argument("Invalid VST3 output identity");
            std::sort(identities.begin(),identities.end());
            if(std::adjacent_find(identities.begin(),identities.end())!=identities.end())
                throw std::invalid_argument("Duplicate VST3 output identity");
        }
        for(int route:c.pluginOutputRoutes)if(route<-1 || route>=int(d.mixer.size()))throw std::invalid_argument("Invalid plugin output route");
        if (!std::isfinite(c.gain) || c.gain < 0 || c.gain > 2 || !std::isfinite(c.pan) ||
            c.pan < -1 || c.pan > 1 || c.bank < 0 || c.preset < 0)
            throw std::invalid_argument("Invalid channel");
    }
    std::size_t sysExBytes=0,pluginInputBytes=0,pluginInputControls=0;
    for (auto &p : d.patterns) {
        id(p.id);
        patterns.insert(p.id);
        if (p.pitchGrid) {
            const auto &grid = *p.pitchGrid;
            if (grid.edo < 1 || grid.edo > 4096 || grid.scale.intervals.size() > 4096 || grid.scale.keyboardMapping)
                throw std::invalid_argument("Invalid pattern pitch grid");
            validateTuningScale(grid.scale);
        }
        if(p.pluginInputStates.size()>32)throw std::invalid_argument("Plugin input state count exceeds limit");
        std::unordered_set<std::string> initialChannels;
        for(const auto &s:p.pluginInputStates){
            if(!channels.contains(s.channelId) || !initialChannels.insert(s.channelId).second ||
               (s.sourceKind!="clap" && s.sourceKind!="vst3") || s.sourceAsset.empty() || s.sourceAsset.size()>32768 || s.sourceIndex<0 ||
               s.origin.size()>16*1024*1024 || s.origin.size()>64*1024*1024-pluginInputBytes ||
               s.controls.size()>4096 || s.controls.size()>65536-pluginInputControls)
                throw std::invalid_argument("Invalid plugin input initial state");
            pluginInputBytes+=s.origin.size();pluginInputControls+=s.controls.size();
            for(const auto &c:s.controls){
                using Kind=Pattern::PluginInputControl::Kind;
                if(c.channel>15 || !std::isfinite(c.value) ||
                   (c.kind==Kind::Controller && (c.number>127 || c.value<0 || c.value>127 || c.value!=std::floor(c.value))) ||
                   (c.kind==Kind::Program && (c.number>127 || c.value!=0)) ||
                   (c.kind==Kind::Parameter && (c.channel!=0 || c.number==UINT32_MAX || c.value<0 || c.value>1)) ||
                   (c.kind!=Kind::Controller && c.kind!=Kind::Program && c.kind!=Kind::Parameter))
                    throw std::invalid_argument("Invalid plugin input initial control");
            }
        }
        if(p.masterExpression.size()>65536)throw std::invalid_argument("Master expression event limit exceeded");
        double lastMasterExpression=-1;
        for(const auto &e:p.masterExpression){
            id(e.id);const auto at=e.at.value();
            if(!std::isfinite(at) || at<0 || at>1000000 || at<lastMasterExpression || !channels.contains(e.channelId) ||
               e.midiChannel>15 || !std::isfinite(e.value) || e.value<0 || e.value>1)
                throw std::invalid_argument("Invalid master expression event");
            lastMasterExpression=at;
        }
        if(p.masterPitch.size()>65536)throw std::invalid_argument("Master pitch event limit exceeded");
        double lastMaster=-1;
        for(const auto &e:p.masterPitch){
            id(e.id);const auto at=e.at.value();
            if(!std::isfinite(at) || at<0 || at>1000000 || at<lastMaster || !channels.contains(e.channelId) ||
               e.midiChannel>15 || !std::isfinite(e.cents) || std::abs(e.cents)>12800)
                throw std::invalid_argument("Invalid master pitch event");
            lastMaster=at;
        }
        if(p.midiControls.size()>65536)throw std::invalid_argument("MIDI controller event limit exceeded");
        if(p.midiCaptureId.size()>128)throw std::invalid_argument("Invalid MIDI capture identity");
        std::unordered_set<std::uint64_t> midiOrders;
        double lastControl=-1;
        if(p.midiSysEx.size()>maxPatternSysExEvents)throw std::invalid_argument("SysEx pattern event limit exceeded");
        double lastSysEx=-1;
        for(const auto &e:p.midiSysEx){
            id(e.id);const auto at=e.at.value();
            if(!std::isfinite(at) || at<0 || at>1000000 || at<lastSysEx || !channels.contains(e.channelId) || !validMidiSysExData(e.bytes))throw std::invalid_argument("Invalid project SysEx event");
            if(e.bytes.size()>maxProjectSysExBytes-sysExBytes)throw std::invalid_argument("Project SysEx byte limit exceeded");
            sysExBytes+=e.bytes.size();lastSysEx=at;
            if((!e.order && e.orderAt!=Beat{}) || e.order>1000000 || (e.order && (p.midiCaptureId.empty() || !midiOrders.insert(e.order).second || e.orderAt.value()<0 || e.orderAt.value()>1000000)))throw std::invalid_argument("Invalid SysEx capture order");
        }
        for(const auto &control:p.midiControls){
            id(control.id);const auto at=control.at.value();
            if(!std::isfinite(at) || at<0 || at>1000000 || at<lastControl || !channels.contains(control.channelId) || control.midiChannel>15 || control.controller>127 || control.value>127 || (control.kind!=MidiControlKind::Controller && control.kind!=MidiControlKind::ProgramChange) || (control.kind==MidiControlKind::ProgramChange && (control.value!=0 || control.consumed)))throw std::invalid_argument("Invalid MIDI controller event");
            if((!control.order && control.orderAt!=Beat{}) || control.order>1000000 || (control.order && (!midiOrders.insert(control.order).second || control.orderAt.value()<0 || control.orderAt.value()>1000000)))throw std::invalid_argument("Invalid MIDI event order");
            lastControl=at;
        }
        for (auto &n : p.notes) {
            id(n.id);
            n.pitch.hz(d.referenceHz);
            if(!std::isfinite(n.sampleOffsetSeconds) || n.sampleOffsetSeconds<0 || n.sampleOffsetSeconds>86400)throw std::invalid_argument("Invalid note sample offset");
            if((!n.midiOrder && n.midiOrderAt!=Beat{}) || (!n.midiOrder && !n.midiOffOrder && !n.midiKeyRelease && !n.midiCaptureId.empty()) ||
               ((n.midiOrder || n.midiOffOrder || n.midiKeyRelease) && (n.midiCaptureId.empty() || n.midiCaptureId.size()>128)) ||
               n.midiOrder>1000000 || (n.midiOrder && (n.midiOrderAt.value()<0 || n.midiOrderAt.value()>1000000 || (n.midiCaptureId==p.midiCaptureId && midiOrders.contains(n.midiOrder)))))throw std::invalid_argument("Invalid MIDI note order");
            if((!n.midiOffOrder && n.midiOffOrderAt!=Beat{}) || n.midiOffOrder>1000000 ||
               (n.midiOffOrder && (n.midiOffOrder<=n.midiOrder || n.midiOffOrderAt.value()<n.midiOrderAt.value() ||
                n.midiOffOrderAt.value()>1000000 || (n.midiCaptureId==p.midiCaptureId && midiOrders.contains(n.midiOffOrder)))))
                throw std::invalid_argument("Invalid MIDI release capture order");
            if(n.midiKeyRelease){const auto &release=*n.midiKeyRelease;
                if(!release.order || release.order>1000000 || release.order<=n.midiOrder || release.velocity>127 ||
                   (release.zeroVelocityNoteOn && release.velocity) || release.startAnchor.value()<0 || release.startAnchor.value()>1000000 ||
                   release.at.value()<release.startAnchor.value() || release.at.value()>1000000 ||
                   (n.midiCaptureId==p.midiCaptureId && midiOrders.contains(release.order)) ||
                   (n.midiOffOrder && (release.order!=n.midiOffOrder || release.at!=n.midiOffOrderAt)))
                    throw std::invalid_argument("Invalid MIDI physical release");
                if(release.logicalEndAnchor && (release.logicalEndAnchor->value()<release.at.value() || release.logicalEndAnchor->value()>1000000))
                    throw std::invalid_argument("Invalid MIDI physical release");
            }

            if (n.start.value() < 0 || n.duration.value() <= 0 || n.midiChannel>15 || !channels.contains(n.channelId) ||
                !std::isfinite(n.velocity) || n.velocity < 0 || n.velocity > 1)
                throw std::invalid_argument("Invalid note");
            for(const auto *curve:{&n.pressureCurve,&n.brightnessCurve}){
                if(curve->size()>4096)throw std::invalid_argument("Note expression curve limit exceeded");double prior=-1;
                for(const auto &point:*curve){const auto at=point.at.value();if(!std::isfinite(at) || at<0 || at>1000000 || at<=prior || !std::isfinite(point.value) || point.value<0 || point.value>1)throw std::invalid_argument("Invalid note expression curve");prior=at;}
            }
            if(n.pitchCurve.size()>4096)throw std::invalid_argument("Note pitch curve limit exceeded");
            double lastPitchTime=-1;
            for(const auto &point:n.pitchCurve){const auto at=point.at.value();
                if(!std::isfinite(at) || at<0 || at>1000000 || at<=lastPitchTime || !std::isfinite(point.cents) || std::abs(point.cents)>25600)throw std::invalid_argument("Invalid note pitch curve");
                lastPitchTime=at;
            }
            if (!std::isfinite(n.glideCents) || std::abs(n.glideCents) > 9600 ||
                !std::isfinite(n.glideBeats) || n.glideBeats <= 0 || n.glideBeats > 100000)
                throw std::invalid_argument("Invalid note glide");
            if (n.pitch.exactRatio) {
                auto &r = *n.pitch.exactRatio;
                auto positive = [](const std::string &s) {
                    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos &&
                           s.find_first_not_of('0') != std::string::npos;
                };
                if (!positive(r.numerator) || !positive(r.denominator))
                    throw std::invalid_argument("Invalid exact ratio");
            }
        }
    }
    for (auto &c : d.clips) {
        id(c.id);
        if (!patterns.contains(c.patternId) || c.start.value() < 0 || c.length.value() <= 0 ||
            c.sourceOffset.value() < 0 || c.sourceOffset.value() > 1000000 ||
            c.loopLength.value() <= 0 || c.loopLength.value() > 1000000 ||
            clipCycleCount(c)>4096 || c.row < 0 ||
            c.row > 127 || (!c.channelId.empty() && !channels.contains(c.channelId)))
            throw std::invalid_argument("Invalid clip");
    }
    if (d.tempo.size() > 128)
        throw std::invalid_argument("Too many tempo points");
    double previousTempoBeat = -1;
    for (auto &point : d.tempo) {
        id(point.id);
        if (point.at.value() < 0 || point.at.value() > 1000000 ||
            point.at.value() <= previousTempoBeat || !std::isfinite(point.bpm) || point.bpm < 10 ||
            point.bpm > 1000)
            throw std::invalid_argument("Invalid tempo point");
        previousTempoBeat = point.at.value();
    }
    if (d.automation.size() > 577)
        throw std::invalid_argument("Too many automation lanes");
    std::unordered_set<std::string> targets;
    for (auto &lane : d.automation) {
        id(lane.id);
        const bool plugin=pluginAutomationId(lane.parameter).has_value();
        const auto eq=eqAutomationTarget(lane.parameter);
        if ((!lane.channelId.empty() && !channels.contains(lane.channelId) && !(plugin && effectIds.contains(lane.channelId))) ||
            (lane.channelId.empty() && lane.parameter != "gainDb" && !eq) ||
            (lane.parameter != "gainDb" && lane.parameter != "pan" && !plugin && !eq) ||
            !targets.insert(lane.channelId + ":" + lane.parameter).second ||
            lane.points.size() > 10000)
            throw std::invalid_argument("Invalid automation target");
        if(eq && (!lane.channelId.empty() || eq->bus>=d.mixer.size()))throw std::invalid_argument("Invalid EQ automation bus");
        if(plugin) {
            const auto channel=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==lane.channelId;});
            if(!effectIds.contains(lane.channelId) && (channel==d.channels.end() || (channel->kind!="vst3" && channel->kind!="clap")))throw std::invalid_argument("Plugin automation requires plugin instrument");
        }
        double previous = -1;
        for (auto &point : lane.points) {
            id(point.id);
            double at = point.at.value();
            if (!std::isfinite(at) || at < 0 || at > 1000000 || at <= previous ||
                !std::isfinite(point.value) ||
                (eq ? !validEqAutomationValue(eq->parameter,point.value) : plugin ? point.value<0 || point.value>1 : lane.parameter == "gainDb" ? point.value < -60 || point.value > 12 : std::abs(point.value) > 1))
                throw std::invalid_argument("Invalid automation point");
            previous = at;
        }
    }
    for (auto &m : d.markers) {
        id(m.id);
        if (m.at.value() < 0 || m.numerator < 1 || m.denominator < 1 ||
            (m.denominator & (m.denominator - 1)))
            throw std::invalid_argument("Invalid marker");
    }
    // Output references may be absent in a draft, but may never alias another
    // entity or another recipe's reserved output. Keep deleted-track recipes
    // recoverable without allowing apply to overwrite unrelated notes.
    std::unordered_set<std::string> compOutputs;
    for(const auto &comp:d.audioComps){
        for(const auto *ref:{&comp.channelId,&comp.patternId,&comp.noteId})if(!compOutputs.insert(*ref).second)throw std::invalid_argument("Comp outputs share an identity");
        if((ids.contains(comp.channelId) && !channels.contains(comp.channelId)) || (ids.contains(comp.patternId) && !patterns.contains(comp.patternId)))throw std::invalid_argument("Comp output reference has the wrong type");
        if(std::find(comp.muteChannels.begin(),comp.muteChannels.end(),comp.channelId)!=comp.muteChannels.end())throw std::invalid_argument("Comp output cannot replace an original track");
        bool ownNote=false;for(const auto &p:d.patterns)for(const auto &n:p.notes)if(n.id==comp.noteId)ownNote=p.id==comp.patternId && n.channelId==comp.channelId;
        if(ids.contains(comp.noteId) && !ownNote)throw std::invalid_argument("Comp output note belongs to another track");
        std::unordered_set<std::string> originals;for(const auto &ref:comp.muteChannels)if(ref.empty() || ref.size()>128 || !originals.insert(ref).second)throw std::invalid_argument("Invalid comp original track reference");
    }
}
TempoMap::TempoMap(const Document &d) {
    segments_[0].bpm=d.bpm;
    for(const auto &point:d.tempo){
        if(point.at.value()==0)segments_[0].bpm=point.bpm;
        else segments_.push_back({point.at.value(),0,point.bpm});
    }
    for(std::size_t i=0;i<d.tempo.size();++i){
        const auto &point=d.tempo[i];
        if(point.linearToNext && i+1<d.tempo.size()){
            auto found=std::lower_bound(segments_.begin(),segments_.end(),point.at.value(),[](const auto &s,double b){return s.beat<b;});
            found->slope=(d.tempo[i+1].bpm-point.bpm)/(d.tempo[i+1].at.value()-point.at.value());
        }
    }
    for(std::size_t i=1;i<segments_.size();++i){
        const auto &last=segments_[i-1];const double span=segments_[i].beat-last.beat;
        segments_[i].seconds=last.seconds+(last.slope==0?span*60/last.bpm:60/last.slope*std::log1p(last.slope*span/last.bpm));
    }
}
double TempoMap::secondsAt(double beat) const noexcept {
    auto next=std::upper_bound(segments_.begin(),segments_.end(),beat,[](double x,const auto &s){return x<s.beat;});
    const auto &s=next==segments_.begin()?segments_.front():*(next-1);const double delta=beat-s.beat;
    return s.seconds+(s.slope==0 || delta<0?delta*60/s.bpm:60/s.slope*std::log1p(s.slope*delta/s.bpm));
}
double TempoMap::beatAt(double seconds) const noexcept {
    auto next=std::upper_bound(segments_.begin(),segments_.end(),seconds,[](double x,const auto &s){return x<s.seconds;});
    const auto &s=next==segments_.begin()?segments_.front():*(next-1);const double delta=seconds-s.seconds;
    return s.beat+(s.slope==0 || delta<0?delta*s.bpm/60:s.bpm*std::expm1(s.slope*delta/60)/s.slope);
}
double TempoMap::bpmAt(double beat) const noexcept {
    auto next=std::upper_bound(segments_.begin(),segments_.end(),beat,[](double x,const auto &s){return x<s.beat;});
    const auto &s=next==segments_.begin()?segments_.front():*(next-1);
    return s.bpm+s.slope*std::max(0.,beat-s.beat);
}
std::optional<double> TempoMap::firstDifferentBeat(const TempoMap &other) const noexcept {
    std::size_t left=0,right=0;
    double beat=0;
    for(;;){
        const auto &a=segments_[left],&b=other.segments_[right];
        if(a.slope!=b.slope || bpmAt(beat)!=other.bpmAt(beat))return beat;
        const auto end=std::numeric_limits<double>::infinity();
        const auto nextLeft=left+1<segments_.size()?segments_[left+1].beat:end;
        const auto nextRight=right+1<other.segments_.size()?other.segments_[right+1].beat:end;
        beat=std::min(nextLeft,nextRight);
        if(beat==end)return std::nullopt;
        if(beat==nextLeft)++left;
        if(beat==nextRight)++right;
    }
}
unsigned clipCycleCount(const Clip &clip) {
    if(!clip.repeat)return 1;
    const auto &length=clip.length;
    const auto &period=clip.loopLength;
    if(length.numerator<=0 || period.numerator<=0 || length.denominator<=0 || period.denominator<=0)
        throw std::invalid_argument("Invalid clip repetition time");
    const auto estimate=unsigned(std::min(4096.,std::floor(length.value()/period.value())));
    // Compare cross-products as two base-2^32 digits. Beat denominators
    // fit in 32 bits, but the full products need more than 64 bits.
    auto product=[](std::uint64_t numerator,std::uint32_t denominator){
        const auto lower=std::uint64_t(std::uint32_t(numerator))*denominator;
        return std::pair{(numerator>>32)*denominator+(lower>>32),std::uint32_t(lower)};
    };
    return estimate+(product(length.numerator,std::uint32_t(period.denominator))>
        product(std::uint64_t(period.numerator)*estimate,std::uint32_t(length.denominator)));
}
std::vector<ClipNote> clipNotes(const Clip &clip, const Pattern &pattern) {
    std::vector<ClipNote> result;
    double length = clip.length.value(), period = clip.repeat ? clip.loopLength.value() : length;
    const auto cycles=clipCycleCount(clip);
    if (period <= 0 || length <= 0 || cycles > 4096)
        throw std::invalid_argument("Too many clip repetitions");
    for (unsigned cycle = 0; cycle < cycles; ++cycle) {
        double base = cycle * period, window = std::min(period, length - base);
        for (auto &note : pattern.notes) {
            double relative = note.start.value() - clip.sourceOffset.value();
            double start = std::max(0., relative),
                   end = std::min(window, relative + note.duration.value());
            if (end <= start || note.velocity == 0)
                continue;
            if (result.size() >= 100000)
                throw std::invalid_argument("Clip exceeds note instance limit");
            result.push_back({&note, base + start, base + end, std::max(0., -relative),unsigned(cycle)});
        }
    }
    return result;
}
void History::commit(const Document &before, const Document &after) {
    if (before == after)
        return;
    undo_.push_back(before);
    if (undo_.size() > 128)
        undo_.erase(undo_.begin());
    redo_.clear();lastUndo_=false;
}
void History::commit(Document &&before,const Document &after){
    if(before==after)return;
    undo_.push_back(std::move(before));
    if(undo_.size()>128)undo_.erase(undo_.begin());
    redo_.clear();lastUndo_=false;
}
bool History::undo(Document &d) {
    if (undo_.empty())
        return false;
    redo_.push_back(d);
    d = std::move(undo_.back());
    undo_.pop_back();lastUndo_=true;
    return true;
}
bool History::redo(Document &d) {
    if (redo_.empty())
        return false;
    undo_.push_back(d);
    d = std::move(redo_.back());
    redo_.pop_back();lastUndo_=false;
    return true;
}
bool History::preserveSourceBoundary(const Document &current,const Channel &before,const Channel &after,const std::string &state) {
    auto matches=[](const Document &d,const Channel &c)->const Channel * {
        for(const auto &v:d.channels)if(v.id==c.id && v.kind==c.kind && v.asset==c.asset && v.preset==c.preset && v.bank==c.bank && v.pluginState==c.pluginState && v.sampler==c.sampler)return &v;
        return nullptr;
    };
    auto patch=[&](std::vector<Document> &stack){
        for(std::size_t i=stack.size();i-->0;){
            const auto &adjacent=i+1<stack.size()?stack[i+1]:current;
            if(matches(stack[i],before) && matches(adjacent,after)){
                for(auto &c:stack[i].channels)if(c.id==before.id){c.pluginState=state;return true;}
            }
        }
        return false;
    };
    // Only the source-selection edge is updated. Earlier parameter edits keep their own states.
    // Repeated A/B selections can produce identical source keys in both stacks.
    // The current history movement identifies the most recent selection edge.
    return lastUndo_?(patch(redo_) || patch(undo_)):(patch(undo_) || patch(redo_));
}
} // namespace cw
