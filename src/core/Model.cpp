#include "core/AdditiveSettings.h"
#include "core/DrumKit.h"
#include "core/RasterSettings.h"
#include "core/BuiltinEffectAutomation.h"
#include "core/EqAutomationTarget.h"
#include "core/PedalAutomation.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Model.h"
#include "core/IntervalMapping.h"
#include "core/WartNotation.h"
#include "core/PitchLinkSnap.h"
#include "core/RankScale.h"
#include "core/ScaleAppearance.h"
#include "core/MarkerScales.h"
#include "core/NoteSlides.h"
#include "core/NotePitchCurve.h"
#include "core/TuningRatio.h"
#include "core/PatternEdit.h"
#include "core/ClipSourceWindow.h"
#include "core/MidiSysExData.h"
#include "core/PluginAutomationTarget.h"
#include <algorithm>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
namespace cw {
double automationShapeFraction(AutomationShape shape, double t) noexcept {
    t = std::clamp(t, 0., 1.);
    // The same quarter boundary can round down after a punch or a change
    // of time base. Use the same convention for guards and playback.
    if(shape==AutomationShape::Stairs || shape==AutomationShape::Pulse){
        const double boundary=std::round(t*4)*.25;
        if(std::abs(t-boundary)<1e-14)t=boundary;
    }
    switch (shape) {
    case AutomationShape::Hold: return 0;
    case AutomationShape::Smooth: return t * t * (3 - 2 * t);
    case AutomationShape::EaseIn: return t * t;
    case AutomationShape::EaseOut: return t * (2 - t);
    case AutomationShape::EaseInStrong: return t * t * t;
    case AutomationShape::EaseOutStrong: return 1 - (1 - t) * (1 - t) * (1 - t);
    case AutomationShape::EaseInOut: return t < .5 ? 4 * t * t * t : 1 - 4 * (1 - t) * (1 - t) * (1 - t);
    case AutomationShape::EaseOutIn: return t < .5 ? 2 * t * (1 - t) : .5 + 2 * (t - .5) * (t - .5);
    case AutomationShape::HalfSine: return .5 - .5 * std::cos(3.141592653589793 * t);
    case AutomationShape::Stairs: return std::floor(t * 4) / 4;
    case AutomationShape::SmoothStairs: {
        const double scaled = t * 4;
        const double step = std::floor(scaled), f = scaled - step;
        const double ramp = std::clamp((f - .5) * 2, 0., 1.);
        return (step + ramp * ramp * (3 - 2 * ramp)) / 4;
    }
    case AutomationShape::Pulse: return t >= .25 && t < .75 ? 1 : 0;
    case AutomationShape::Wave: return std::clamp(t + .16 * std::sin(12.566370614359172 * t), 0., 1.);
    default: return t;
    }
}
bool continuousAutomationShape(AutomationShape shape) noexcept {
    return shape != AutomationShape::Hold && shape != AutomationShape::Stairs && shape != AutomationShape::Pulse;
}
double AutomationSection::valueAt(AutomationShape shape,double fraction) const noexcept {
    // Pulse returns to its low value before the following explicit knot.
    if(fraction>=1 && end==1)return to;
    const double t=std::lerp(begin,end,fraction);
    return std::lerp(from,to,automationShapeFraction(shape,t));
}
const AutomationSection *AutomationPoint::sectionTo(const AutomationPoint &next) const noexcept {
    // Ordinary endpoint edits take precedence over a previous recording.
    if(!section || shape<AutomationShape::Smooth ||
       std::abs(section->valueAt(shape,0)-value)>1e-10 ||
       std::abs(section->valueAt(shape,1)-next.value)>1e-10)return nullptr;
    return section.get();
}
double automationValueAtBeat(const AutomationLane &lane, double beat, double fallback) noexcept {
    if (!lane.enabled || lane.outsideArrangement || lane.points.empty() || !std::isfinite(beat)) return fallback;
    if (beat <= lane.points.front().at.value()) return lane.points.front().value;
    auto next=std::upper_bound(lane.points.begin(),lane.points.end(),beat,
        [](double b,const AutomationPoint &p){return b<p.at.value();});
    if(next==lane.points.end()) return lane.points.back().value;
    const auto &previous=*(next-1);
    const auto shape = previous.shape == AutomationShape::Inherit
        ? (lane.step ? AutomationShape::Hold : AutomationShape::Linear) : previous.shape;
    const auto *section=previous.sectionTo(*next);
    const double fraction=automationBeatFraction(shape,beat,previous.at.value(),next->at.value(),section);
    if(section)return section->valueAt(shape,fraction);
    return std::lerp(previous.value, next->value, automationShapeFraction(shape, fraction));
}

const AutomationLane *referenceAutomation(const Document &document) noexcept {
    const auto found = std::ranges::find(document.automation, Document::referenceAutomationKey, &AutomationLane::parameter);
    return found == document.automation.end() ? nullptr : &*found;
}

bool Channel::validKeyLabel(std::string_view label) noexcept {
    return !label.empty() && label.size() <= maxKeyLabelBytes &&
        std::ranges::none_of(label, [](unsigned char c) {return c < 32 || c == 127;});
}

const char *pitchClassName(int pitchClass,bool flats) noexcept {
    static constexpr const char *sharp[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static constexpr const char *flat[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    return (flats ? flat : sharp)[(pitchClass % 12 + 12) % 12];
}

std::int64_t tunedKeyLabelPitch(double hz,double referenceHz) {
    return std::llround(hzToCents(hz,referenceHz)*1000000.);
}
bool validInstrumentKeyLabel(const InstrumentKeyLabel &label) noexcept {
    return label.name.empty()?label.hidePitchName:Channel::validKeyLabel(label.name);
}

PitchLabel describePitch(double hz, double reference, bool flats) {
    if (!std::isfinite(hz) || hz <= 0 || !std::isfinite(reference) || reference <= 0)
        throw std::invalid_argument("Invalid pitch label frequency");
    auto midi = 69 + 12 * std::log2(hz / reference);
    auto note = int(std::floor(midi + .5 - 1e-10));
    const auto *pitchClass = pitchClassName(note,flats);
    const int octave = int(std::floor(double(note) / 12)) - 1;
    double cents = (midi - note) * 100;
    if (std::abs(cents) < .005)
        cents = 0;
    char name[80], frequency[80];
    if (cents == 0)
        std::snprintf(name, sizeof(name), "%s%d", pitchClass, octave);
    else
        std::snprintf(name, sizeof(name), "%s%d %+.2f cent", pitchClass, octave,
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
    if (divisions < 1 || divisions > maxTuningDegrees)
        throw std::invalid_argument("EDO must be 1..8192");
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
    if(!std::isfinite(s.playbackRate) || s.playbackRate<SamplerSettings::minPlaybackRate ||
       s.playbackRate>SamplerSettings::maxPlaybackRate)
        throw std::invalid_argument("Invalid sample playback speed");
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
static void validateBuildSource(const std::optional<ScaleBuildSource> &source) {
    if (source && (source->method.empty()==source->preset.empty() ||
        source->method.size()>128 || source->preset.size()>256 ||
        (source->inputs.size()>32 && !(source->method==rankScale::name && rankScale::validSize(source->inputs.size()))) ||
        (!source->preset.empty() && !source->inputs.empty()) ||
        std::ranges::any_of(source->inputs,[](const auto &text){return text.size()>1024*1024;})))
        throw std::invalid_argument("Invalid scale builder source");
}
static void validateTuningScale(const TuningScale &scale,double referenceHz) {
    if (!std::isfinite(scale.rootCents) || std::abs(scale.rootCents) > 120000)
        throw std::runtime_error("Invalid tuning root");
    if (scale.periodic()?(!scale.pitchIds.empty() || scale.partialIds):
        (scale.mode=="edo" || scale.keyboardMapping || scale.selectedPrimeLimit))
        throw std::invalid_argument("Invalid non-repeating pitch identities.");
    if (scale.mode!="edo" && !scale.equalPeriod.empty())
        throw std::invalid_argument("Unexpected equal period for a fixed scale");
    const auto period=scale.mode=="edo"?scalePeriod(scale).cents:scaleCents(scale).back();
    if (!scale.keyboardMapping && !std::isfinite(referenceHz*std::exp2((scale.rootCents+period)/1200.)))
        throw std::invalid_argument("Period exceeds the numeric range.");
    if (scale.keyboardMapping) {
        if (scale.mode == "edo")
            throw std::runtime_error("Keyboard mapping requires a ratio scale");
        if (mappedKeyFrequencies(scale).empty())
            throw std::runtime_error("Keyboard mapping has no playable keys");
    }
}
std::optional<std::array<int,3>> TonnetzView::valColumns() const {
    if(valText.size()>2048)return {};
    std::string_view text=valText;
    const auto first=text.find_first_not_of(" \t");
    if(first==text.npos)return {};
    text=text.substr(first,text.find_last_not_of(" \t")-first+1);
    std::vector<int> row;
    if(!trimBasis(valBasis).empty())try {
        const auto b=RationalBasis::parse(valBasis);
        if(valMode==TonnetzValMode::Wart) {
            const auto w=parseWart(text);
            if(!w || w->divisions>maxTuningDegrees)return {};
            row=b->val(w->divisions,text,basisWarts);
            if(subgroupAxes(*b,row)[0]!=w->divisions)return {};
        } else if(valMode==TonnetzValMode::Custom && basisWarts.empty())row=parseMappingNumbers(text);
        if(std::ranges::any_of(row,[](int x){return x < -1000000 || x>1000000;}))return {};
        const auto [n,a,c]=subgroupAxes(*b,row);
        if(n>maxTuningDegrees)return {};
        return std::array{n,a+n,c+2*n};
    } catch(const std::invalid_argument &){return {};}
    if(!basisWarts.empty())return {};
    if(valMode==TonnetzValMode::Wart) {
        auto w=parseWart(text,3);
        if(!w || w->steps[0]!=w->divisions)return {};
        row=std::move(w->steps);
    }else if(valMode==TonnetzValMode::Custom) {
        try {row=parseMappingNumbers(text);}
        catch(const std::invalid_argument &){return {};}
    }
    if(row.size()<3 || row[0]<1 || row[0]>maxTuningDegrees ||
       std::ranges::any_of(row,[](int x){return x < -1000000 || x>1000000;}))return {};
    return std::array{row[0],row[1],row[2]};
}
std::optional<double> TonnetzView::originCents() const {
    if(note<0 || note>=12 || octave<0 || octave>10 || notation<0 || notation>2 ||
       offset.empty() || offset.size()>512)return {};
    const double base=(octave*12+note-57)*100.;
    if(!notation) {
        const auto interval=parseLinkInput(offset);
        if(!interval || !interval->factors.empty())return {};
        return base+interval->cents;
    }
    const auto ratio=notation==1?parsePitchLinkRatio(offset,false):parseMonzoRatio(offset);
    if(!ratio)return {};
    return base+pitchLinkCents({{*ratio}});
}
void validate(const Document &d) {
    if(d.tonnetz!=TonnetzView{}) {
        const auto &v=d.tonnetz;
        const auto columns=v.valColumns();
        if(v.valMode==TonnetzValMode::Patent && !v.valBasis.empty()) {
            const auto b=RationalBasis::parse(v.valBasis);
            subgroupAxes(*b,b->val(v.edo>0?v.edo:12));
        }
        if(v.hasValInput()?(!columns || (v.edo>0 && columns->front()!=v.edo)):
           (!v.valText.empty() || (!v.valBasis.empty() && v.valMode!=TonnetzValMode::Patent) || !v.basisWarts.empty()))
            throw std::invalid_argument("Invalid Tonnetz Val");
        const auto origin=v.originCents();
        const double hz=origin?d.referenceHz*std::exp2(*origin/1200.):0.;
        if(v.edo < -1 || v.edo>maxTuningDegrees || !(hz>=1e-6 && hz<=1e9) ||
           !(v.tolerance>=0 && v.tolerance<=100))throw std::invalid_argument("Invalid Tonnetz settings");
    }
    if (d.loopStart.value() < 0 || d.loopEnd.value() <= d.loopStart.value() ||
        d.loopEnd.value() > 1000000)
        throw std::invalid_argument("Invalid loop range");
    validateTuningScale(d.tuning,d.referenceHz);
    validateBuildSource(d.scaleBuildSource);
    if (!std::isfinite(d.bpm) || d.bpm < Document::minBpm || d.bpm > Document::maxBpm || !std::isfinite(d.referenceHz) ||
        d.referenceHz < 1 || d.referenceHz > 100000 || !std::isfinite(d.masterGain) ||
        d.masterGain < 0 || d.masterGain > MixerStrip::maxGain || d.edo < 1 || d.edo > maxTuningDegrees)
        throw std::invalid_argument("Invalid project settings");
    if (hasScaleAppearance(d.appearance.get())) validateScaleAppearance(d.appearance.get(),{d.tuning,d.edo});
    if (d.channels.size() > 128 || d.patterns.empty())
        throw std::invalid_argument("Unsupported channel or pattern count");
    if (d.chordAnnotations.size() > 65536) throw std::invalid_argument("Too many chord annotations");
    std::string_view previousChord;
    for (const auto &[key, annotation] : d.chordAnnotations) {
        if (key <= previousChord || key.size() > 20 || key.find_first_not_of("0123456789") != key.npos ||
            annotation.identity.size() > 128 || annotation.label.empty() || annotation.label.size() > 4096 ||
            std::ranges::any_of(annotation.label, [](unsigned char c) {return c < 32;}))
            throw std::invalid_argument("Invalid chord annotation");
        if (annotation.native && parseNativeChord(annotation.label) != annotation.native)
            throw std::invalid_argument("Invalid native chord annotation");
        previousChord = key;
    }
    if(d.rackGroups.size() > 256)throw std::invalid_argument("Too many channel filter groups.");
    std::unordered_set<std::string_view> rackGroups;
    for(const auto &group : d.rackGroups)
        if(group.empty() || group.size() > 1024 || !rackGroups.insert(group).second)
            throw std::invalid_argument("Invalid channel filter group.");
    for(const auto &channel : d.channels)
        if(!channel.rackGroup.empty() && !rackGroups.contains(channel.rackGroup))
            throw std::invalid_argument("Unknown channel filter group.");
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
        if (!std::isfinite(strip.gain) || strip.gain < 0 || strip.gain > MixerStrip::maxGain ||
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
        if (m.eqBandCount < minEqBands || m.eqBandCount > maxEqBands)
            throw std::runtime_error("Invalid EQ band count");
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
        if(c.arrangementColor > Channel::arrangementColorCount)throw std::runtime_error("Invalid track color");
        for (const auto &[key, label] : c.keyLabels) {
            if (key < Channel::firstRollKey || key > Channel::lastRollKey || !validInstrumentKeyLabel(label))
                throw std::invalid_argument("Invalid instrument key label.");
        }
        for (const auto &[pitch,label]:c.tunedKeyLabels)
            if(pitch < -maxTunedKeyLabelPitch || pitch > maxTunedKeyLabelPitch || !validInstrumentKeyLabel(label))
                throw std::invalid_argument("Invalid instrument key label.");
        validateSf2Tone(c.sf2Tone);
        if(c.kind!="sf2" && c.sf2Tone!=Sf2ToneSettings{})throw std::runtime_error("SoundFont controls require an SF2 track");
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
        if(c.kind=="drumpad"){
            (void)drumKitView(c.pluginState);
            if(!c.asset.empty() || c.bank || c.preset)throw std::invalid_argument("Drum samples belong to pad layers");
        }
        if (c.kind != "sf2" && c.kind != "sampler" && c.kind != "raster" && !isPluginKind(c.kind) && c.kind != "additive" && c.kind!="drumpad")
            throw std::invalid_argument("Unsupported instrument kind");
        if (c.mixer < 0 || std::size_t(c.mixer) >= d.mixer.size())
            throw std::invalid_argument("Invalid mixer route");
        if(c.pluginOutputRoutes.size()>32 || (!c.pluginOutputRoutes.empty() && !isPluginKind(c.kind)))throw std::invalid_argument("Invalid plugin output routes");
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
        if(p.clipColor && *p.clipColor > 0xffffffu)throw std::invalid_argument("Invalid pattern color");
        if(p.audioClip && (!p.arrangementOnly || p.audioClip->group.size()>256 ||
                          p.audioClip->icon<0 || p.audioClip->icon>AudioClipSettings::maxIcon ||
                          (!p.audioClip->channelId.empty() && !channels.contains(p.audioClip->channelId))))
            throw std::invalid_argument("Invalid audio clip settings");
        id(p.id);
        patterns.insert(p.id);
        for (const auto *stored : {&p.pitchGrid, p.midiTuning ? &p.midiTuning->grid : nullptr}) {
            if (!stored || !*stored) continue;
            const auto &grid = **stored;
            if (grid.edo < 1 || grid.edo > maxTuningDegrees || grid.scale.intervals.size() > maxTuningDegrees ||
                (stored != &p.pitchGrid && grid.scale.keyboardMapping))
                throw std::invalid_argument("Invalid pattern pitch grid");
            validateTuningScale(grid.scale,d.referenceHz);
        }
        if (p.scaleBuildSource || hasScaleAppearance(p.appearance.get())) {
            if (!p.pitchGrid) throw std::invalid_argument("Pattern scale settings require a pitch grid.");
            validateBuildSource(p.scaleBuildSource);
            validateScaleAppearance(p.appearance.get(),*p.pitchGrid);
        }
        if((p.keyboardOrigin && (!p.keyboardFallback || !p.keyboardOrigin->valid())) ||
           (p.keyboardFallback && (p.keyboardFallback->edo<1 || p.keyboardFallback->edo>maxTuningDegrees ||
            *p.keyboardFallback!=p.keyboardOrigin.value_or(KeyboardOrigin{}).grid(p.keyboardFallback->edo))))
            throw std::invalid_argument("Invalid keyboard fallback tuning");
        if(p.pluginInputStates.size()>32)throw std::invalid_argument("Plugin input state count exceeds limit");
        std::unordered_set<std::string> initialChannels;
        for(const auto &s:p.pluginInputStates){
            if(!channels.contains(s.channelId) || !initialChannels.insert(s.channelId).second ||
               (!isPluginKind(s.sourceKind)) || s.sourceAsset.empty() || s.sourceAsset.size()>32768 || s.sourceIndex<0 ||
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
            if(n.noteColor > Note::colorCount)throw std::invalid_argument("Invalid note color");
            if(!n.diagramRatio.empty()) {
                const auto r=parseTuningRatio(n.diagramRatio);
                if(n.diagramParent.empty() || n.diagramInterval || !r ||
                   r->numerator>1000000000 || r->denominator>1000000000 ||
                   n.diagramRatio!=std::to_string(r->numerator)+"/"+std::to_string(r->denominator))
                    throw std::invalid_argument("Invalid linked note ratio");
            }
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
                !std::isfinite(n.velocity) || n.velocity < 0 || n.velocity > 1 ||
                !std::isfinite(n.pan) || n.pan < -1 || n.pan > 1)
                throw std::invalid_argument("Invalid note");
            for(const auto *curve:{&n.pressureCurve,&n.brightnessCurve,&n.volumeCurve}){
                if(curve->size()>4096)throw std::invalid_argument("Note expression curve limit exceeded");double prior=-1;
                for(const auto &point:*curve){const auto at=point.at.value();if(!std::isfinite(at) || at<0 || at>1000000 || at<=prior || !std::isfinite(point.value) || point.value<0 || point.value>1)throw std::invalid_argument("Invalid note expression curve");prior=at;}
            }
            if(n.pitchCurve.size()>4096)throw std::invalid_argument("Note pitch curve limit exceeded");
            if (n.slide && (n.slide->target == n.id || n.slide->shape <= AutomationShape::Inherit ||
                            n.slide->shape > AutomationShape::Wave))
                throw std::invalid_argument("Invalid note slide");
            double lastPitchTime=-1;
            for(const auto &point:n.pitchCurve){const auto at=point.at.value();
                if(!std::isfinite(at) || at<0 || at>1000000 || at<=lastPitchTime || !std::isfinite(point.cents) || std::abs(point.cents)>25600)throw std::invalid_argument("Invalid note pitch curve");
                lastPitchTime=at;
            }
            if (!std::isfinite(n.glideCents) || std::abs(n.glideCents) > 9600 ||
                !std::isfinite(n.glideBeats) || n.glideBeats <= 0 || n.glideBeats > 100000)
                throw std::invalid_argument("Invalid note glide");
            const auto checkExactRatio = [](const Pitch &pitch) {
                if (!pitch.exactRatio) return;
                const auto &r = *pitch.exactRatio;
                auto positive = [](const std::string &s) {
                    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos &&
                           s.find_first_not_of('0') != std::string::npos;
                };
                if (!positive(r.numerator) || !positive(r.denominator))
                    throw std::invalid_argument("Invalid exact ratio");
            };
            checkExactRatio(n.pitch);
            if (n.adaptive && n.adaptive->originalPitch) checkExactRatio(*n.adaptive->originalPitch);
        }
    }
    for (auto &c : d.clips) {
        id(c.id);
        if (!patterns.contains(c.patternId) || c.start.value() < 0 || c.length.value() <= 0 ||
            c.sourceOffset.value() < 0 || c.sourceOffset.value() > 1000000 ||
            c.loopLength.value() <= 0 || c.loopLength.value() > 1000000 ||
            c.repeatPhase.numerator < 0 || (c.repeatPhase.numerator &&
                (!c.repeat || !beatDifferenceLess(beatDifference(c.repeatPhase,Beat{}),beatDifference(c.loopLength,Beat{})) ||
                 combineBeat(c.sourceOffset,c.repeatPhase,1).value()>1000000)) ||
            clipCycleCount(c)>4096 || c.row < 0 ||
            c.row > Clip::maxRow || (c.channelScoped && c.channelId.empty()) || (!c.channelId.empty() && !channels.contains(c.channelId)))
            throw std::invalid_argument("Invalid clip");
    }
    if(d.tempoAutomationColor && *d.tempoAutomationColor > 0xffffffu)throw std::invalid_argument("Invalid automation color");
    if(d.tempoAutomationName.size()>256)throw std::invalid_argument("Automation name is too long.");
    if (d.tempo.size() > Document::maxTempoPoints)
        throw std::invalid_argument("Too many tempo points");
    double previousTempoBeat = -1;
    for (auto &point : d.tempo) {
        id(point.id);
        if (point.at.value() < 0 || point.at.value() > 1000000 ||
            point.at.value() <= previousTempoBeat || !std::isfinite(point.bpm) || point.bpm < Document::minBpm ||
            point.bpm > Document::maxBpm || point.shape > AutomationShape::Wave)
            throw std::invalid_argument("Invalid tempo point");
        previousTempoBeat = point.at.value();
    }
    int previousTrack=-1;
    for(const auto &[row,track] : d.arrangementTracks) {
        if(row <= previousTrack || row > Clip::maxRow || (track.color && *track.color > 0xffffffu) || track.name.size() > 256 ||
           track.icon > ArrangementTrackIcon::Mic || (track.color && track.automaticColor))
            throw std::invalid_argument("Invalid arrangement track");
        previousTrack=row;
    }
    int previousSolo=-1;
    for(int row:d.arrangementSoloRows) {
        if(row<=previousSolo || row>Clip::maxRow)
            throw std::invalid_argument("Invalid solo arrangement track");
        previousSolo=row;
    }
    if(d.tempoAutomationRow && (*d.tempoAutomationRow < 0 || *d.tempoAutomationRow > Clip::maxRow))
        throw std::invalid_argument("Invalid tempo automation row");
    if (d.automation.size() > 577 + d.mixer.size() * builtinEffectCount)
        throw std::invalid_argument("Too many automation lanes");
    if(d.automationClipOrder.size() > 578 + 33 * builtinEffectCount)
        throw std::invalid_argument("Too many automation list entries");
    std::unordered_set<std::string_view> order;
    for(const auto &entry : d.automationClipOrder)
        if(!order.insert(entry).second)throw std::invalid_argument("Duplicate automation list entry");
    std::unordered_set<std::string> targets;
    for (auto &lane : d.automation) {
        if(lane.arrangementRow && (*lane.arrangementRow < 0 || *lane.arrangementRow > Clip::maxRow))
            throw std::invalid_argument("Invalid automation row");
        if(lane.clipColor && *lane.clipColor > 0xffffffu)throw std::invalid_argument("Invalid automation color");
        if(lane.name.size()>256)throw std::invalid_argument("Automation name is too long.");
        if(lane.anchorPatternId.size()>256 || lane.anchorClipId.size()>256 ||
           (!lane.anchorClipId.empty() && lane.anchorPatternId.empty()))
            throw std::invalid_argument("Invalid linked automation");
        id(lane.id);
        const bool plugin=pluginAutomationId(lane.parameter).has_value();
        const auto *pedal=pedalAutomationTarget(lane.parameter);
        const auto eq=eqAutomationTarget(lane.parameter);
        const auto builtin=builtinEffectTarget(lane.parameter);
        const auto fader = mixerFaderTarget(lane.parameter);
        const bool reference = lane.parameter == Document::referenceAutomationKey;
        if ((reference && !lane.channelId.empty()) || (!lane.channelId.empty() && !channels.contains(lane.channelId) && !(plugin && effectIds.contains(lane.channelId))) ||
            (lane.channelId.empty() && lane.parameter != "gainDb" && !eq && !fader && !reference && !builtin) ||
            (lane.parameter != "gainDb" && lane.parameter != "pan" && !plugin && !eq && !fader && !reference && !builtin && !pedal) ||
            !targets.insert(lane.channelId + ":" + lane.parameter).second ||
            lane.points.size() > 10000)
            throw std::invalid_argument("Invalid automation target");
        if(eq && (!lane.channelId.empty() || eq->bus>=d.mixer.size() || eq->band>=d.mixer[eq->bus].eqBandCount))
            throw std::invalid_argument("Invalid EQ automation target");
        if(builtin && (!lane.channelId.empty() || builtin->bus>=d.mixer.size() || !lane.anchorPatternId.empty()))
            throw std::invalid_argument("Invalid built-in effect automation bus");
        if(fader && (!lane.channelId.empty() || fader->bus >= d.mixer.size())) throw std::invalid_argument("Invalid mixer automation bus");
        if(plugin) {
            const auto channel=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==lane.channelId;});
            if(!effectIds.contains(lane.channelId) && (channel==d.channels.end() || (!isPluginKind(channel->kind))))throw std::invalid_argument("Plugin automation requires plugin instrument");
        }
        double previous = -1;
        for (auto &point : lane.points) {
            id(point.id);
            if(point.section){
                const auto &s=*point.section;
                const auto validLevel=[&](double value){
                    return std::isfinite(value) && (plugin ? value>=0 && value<=1 :
                        eq && validEqAutomationValue(eq->parameter,value));
                };
                if(!(s.begin>=0 && s.begin<s.end && s.end<=1) || !validLevel(s.from) || !validLevel(s.to))
                    throw std::invalid_argument("Invalid automation section");
            }
            double at = point.at.value();
            if (!std::isfinite(at) || at < 0 || at > 1000000 || at <= previous ||
                !std::isfinite(point.value) || point.shape > AutomationShape::Wave ||
                (reference ? point.value < Document::minAutomatedReferenceHz || point.value > Document::maxAutomatedReferenceHz :
                 builtin ? !validBuiltinEffectValue(builtin->parameter,point.value) :
                 eq ? !validEqAutomationValue(eq->parameter,point.value) : plugin || pedal ? point.value<0 || point.value>1 : (lane.parameter == "gainDb" || (fader && !fader->pan)) ? point.value < -60 || point.value > 12 : std::abs(point.value) > 1))
                throw std::invalid_argument("Invalid automation point");
            previous = at;
        }
    }
    for (auto &m : d.markers) {
        id(m.id);
        if (m.at.value() < 0 || m.at.value() > 1000000 ||
            m.numerator < 1 || m.numerator > Marker::maxMeterNumerator ||
            m.denominator < 1 || m.denominator > Marker::maxMeterDenominator ||
            (!m.channelId.empty() && !channels.contains(m.channelId)) ||
            (!m.patternId.empty() && (m.channelId.empty() || !patterns.contains(m.patternId))))
            throw std::invalid_argument("Invalid marker");
        if(m.midiUnisonKey && (m.type!="scale" || std::abs(std::int64_t(*m.midiUnisonKey))>1000000))
            throw std::invalid_argument("Invalid scale MIDI anchor");
        if (m.type == "scale") {
            if (m.scaleId.empty() || m.scaleId.size() > 256 || !m.scaleGrid ||
                m.scaleRoot < 0 || m.scaleRoot > 11 || m.scaleRootOctave < -96 || m.scaleRootOctave > 104 ||
                !std::isfinite(m.scaleRootOffsetCents) || std::abs(m.scaleRootOffsetCents) > 100 ||
                m.scaleSpelling.size() > 1024*1024 || (!m.scaleSpelling.empty() && m.scaleId != "custom") ||
                m.scaleGrid->edo < 1 || m.scaleGrid->edo > maxTuningDegrees ||
                m.scaleGrid->scale.intervals.size() > maxTuningDegrees)
                throw std::invalid_argument("Invalid scale marker");
            if (!m.scaleTemperament.empty() &&
                (!findMarkerScale(m.scaleId) || !findMarkerTemperament(m.scaleTemperament)))
                throw std::invalid_argument("Invalid marker temperament");
            validateTuningScale(m.scaleGrid->scale,d.referenceHz);
            validateScaleAppearance(m.appearance,*m.scaleGrid);
            if(!m.disabledDegrees.empty()) {
                const auto &grid=*m.scaleGrid;
                const int count=grid.scale.mode=="edo"?grid.edo:int(grid.scale.intervals.size());
                if(!grid.scale.periodic() || grid.scale.keyboardMapping || m.disabledDegrees.front()<=0 ||
                   m.disabledDegrees.back()>=count ||
                   std::adjacent_find(m.disabledDegrees.begin(),m.disabledDegrees.end(),std::greater_equal<int>{})!=m.disabledDegrees.end())
                    throw std::invalid_argument("Invalid disabled scale degrees");
            }
            if(m.keyboardReferenceEdo && (m.keyboardReferenceEdo<5 || m.keyboardReferenceEdo>72 || !m.keyboardLayout))
                throw std::invalid_argument("Invalid marker keyboard reference EDO");
            if(m.keyboardMode==MarkerKeyboardMode::Custom && !m.keyboardLayout)
                throw std::invalid_argument("Custom marker keyboard requires a layout");
            if(const auto &layout=m.keyboardLayout) {
                const auto validColor=[](const std::string &color){return color.empty() || appearanceColor(color).has_value();};
                if(layout->keys.empty() || layout->keys.size()>maxTuningDegrees ||
                   (layout->arrowBases && !layout->arrowBases->valid()) ||
                   std::ranges::any_of(layout->layers,[&](const auto &l){return !validColor(l.color);}) ||
                   std::ranges::any_of(layout->keys,[&](const auto &key){
                       return !validColor(key.background) || key.name.size()>256 ||
                           key.name.find_first_of("\r\n")!=key.name.npos;
                   }))throw std::invalid_argument("Invalid marker keyboard layout");
            }
            if (m.scaleBuildSource && m.scaleId!="tuning")
                throw std::invalid_argument("Invalid scale builder source");
            validateBuildSource(m.scaleBuildSource);
        } else if (!m.scaleId.empty() || m.scaleRoot != 0 || m.scaleRootOctave != 4 || m.scaleRootOffsetCents != 0 ||
                   m.scaleFold || m.scaleSnap || m.scaleGrid || !m.disabledDegrees.empty() || !m.scaleSpelling.empty() || !m.scaleTemperament.empty() ||
                   hasScaleAppearance(m.appearance) || m.scaleBuildSource || m.equalRows ||
                   m.keyboardMode!=MarkerKeyboardMode::Automatic || m.keyboardLayout || m.keyboardReferenceEdo) {
            throw std::invalid_argument("Scale settings require a scale marker");
        }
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
TempoMap::TempoMap(const Document &d, bool includeMuted) {
    segments_[0].bpm=d.bpm;
    if(!includeMuted && (!d.tempoAutomationEnabled || d.tempoOutsideArrangement))return;
    for (std::size_t i = 0; i < d.tempo.size(); ++i) {
        const auto &point = d.tempo[i];
        const double start = point.at.value();
        if (start == 0) segments_.front().bpm = point.bpm;
        else segments_.push_back({start, 0, point.bpm});
        if (i + 1 == d.tempo.size()) break;
        const auto shape = tempoPointShape(point);
        if (shape == AutomationShape::Hold) continue;
        const auto &next = d.tempo[i + 1];
        const double end = next.at.value();
        const int divisions = shape == AutomationShape::Linear ? 1 : 48;
        for (int k = 1; k <= divisions; ++k) {
            const double fraction = double(k) / divisions;
            const double at = std::lerp(start, end, fraction);
            const double bpm = std::lerp(point.bpm, next.bpm, automationShapeFraction(shape, fraction));
            auto &previous = segments_.back();
            if (at <= previous.beat) continue;
            if (continuousAutomationShape(shape)) previous.slope = (bpm - previous.bpm) / (at - previous.beat);
            if (at < end) segments_.push_back({at, 0, bpm});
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
void TempoMap::appendChangeBeats(std::vector<double> &beats) const {
    for (const auto &segment : segments_) beats.push_back(segment.beat);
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
    const auto length=clip.repeatPhase.numerator?combineBeat(clip.length,clip.repeatPhase,1):clip.length;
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
namespace {
Beat repeatPhaseAfter(const Clip &clip,const Beat &duration){
    const auto at=combineBeat(clip.repeatPhase,duration,1);
    const auto &period=clip.loopLength;
    if(period.numerator<=0)throw std::invalid_argument("Invalid clip repetition time");
    auto cycle=unsigned(std::clamp(std::floor(at.value()/period.value()),0.,4096.));
    auto remainder=beatDifference(at,period,cycle);
    if(remainder.whole<0 && cycle)remainder=beatDifference(at,period,--cycle);
    if(!beatDifferenceLess(remainder,beatDifference(period,Beat{})))remainder=beatDifference(at,period,++cycle);
    const auto divisor=std::gcd(remainder.numerator,remainder.denominator);
    const auto denominator=remainder.denominator/divisor;
    const auto fraction=remainder.numerator/divisor;
    if(remainder.whole<0 || denominator>1000000000LL || remainder.whole>(1000000000000LL-fraction)/denominator)
        throw std::invalid_argument("Repeat phase exceeds musical precision");
    return Beat(remainder.whole*denominator+fraction,denominator);
}
// The scheduling code consumes the partial opening cycle as a trimmed part.
std::pair<Clip,std::optional<Clip>> splitRepeatOpening(const Clip &clip){
    auto opening=clip;
    opening.repeatPhase={};
    opening.sliceGroup.clear();
    if(!clip.repeatPhase.numerator)return {std::move(opening),{}};
    const auto cycleRemaining=combineBeat(clip.loopLength,clip.repeatPhase,-1);
    opening.repeat=false;
    opening.sourceOffset=combineBeat(clip.sourceOffset,clip.repeatPhase,1);
    if(!beatDifferenceLess(beatDifference(cycleRemaining,Beat{}),beatDifference(clip.length,Beat{})))
        return {std::move(opening),{}};
    opening.length=cycleRemaining;
    auto tail=clip;
    tail.repeatPhase={};
    tail.sliceGroup.clear();
    tail.start=combineBeat(clip.start,cycleRemaining,1);
    tail.length=combineBeat(clip.length,cycleRemaining,-1);
    return {std::move(opening),std::move(tail)};
}
bool joinSlice(Clip &left,const Clip &right){
    if(std::tie(left.patternId,left.row,left.muted,left.channelId,left.repeat,left.audioSource,left.channelScoped,left.loopLength)!=
       std::tie(right.patternId,right.row,right.muted,right.channelId,right.repeat,right.audioSource,right.channelScoped,right.loopLength))return false;
    try{
        if(combineBeat(left.start,left.length,1)!=right.start)return false;
        if(left.repeat){
            if(left.sourceOffset!=right.sourceOffset || repeatPhaseAfter(left,left.length)!=right.repeatPhase)return false;
        }else if(combineBeat(left.sourceOffset,left.length,1)!=right.sourceOffset)return false;
        auto merged=left;
        merged.length=combineBeat(left.length,right.length,1);
        if(clipCycleCount(merged)>4096)return false;
        left.length=merged.length;
        return true;
    }catch(const std::invalid_argument &){return false;}
}
std::unordered_set<std::string> arrangementIds(const Document &d){
    std::unordered_set<std::string> ids;
    const auto add=[&](const auto &values){for(const auto &value:values)ids.insert(value.id);};
    add(d.channels);add(d.patterns);add(d.clips);add(d.tempo);add(d.markers);add(d.automation);add(d.audioComps);add(d.spectralMasks);
    for(const auto &c:d.channels)if(c.recordedTakes){ids.insert(c.recordedTakes->id);add(c.recordedTakes->regions);}
    for(const auto &p:d.patterns){add(p.notes);add(p.midiSysEx);add(p.midiControls);add(p.masterPitch);add(p.masterExpression);}
    for(const auto &m:d.mixer)add(m.effects);
    for(const auto &a:d.automation)add(a.points);
    for(const auto &a:d.audioComps){add(a.takes);add(a.sections);}
    return ids;
}
}
std::pair<Clip,Clip> sliceClip(const Clip &clip,Beat at){
    const auto offset=combineBeat(at,clip.start,-1);
    const auto remaining=combineBeat(clip.length,offset,-1);
    if(offset.numerator<=0 || remaining.numerator<=0)throw std::invalid_argument("Cut must be inside the clip");
    auto left=clip,right=clip;
    left.length=offset;
    right.id=newId();right.start=at;right.length=remaining;
    left.sliceGroup=right.sliceGroup=clip.sliceGroup.empty()?clip.id:clip.sliceGroup;
    if(clip.repeat)right.repeatPhase=repeatPhaseAfter(clip,offset);
    else right.sourceOffset=combineBeat(clip.sourceOffset,offset,1);
    return {std::move(left),std::move(right)};
}
std::vector<std::size_t> noteSlideDestinations(const Pattern &pattern, bool audibleOnly) {
    const auto &notes = pattern.notes;
    if (pattern.audioClip ||
        !std::ranges::any_of(notes, [](const Note &n) {return n.slide && !n.slide->target.empty();})) return {};
    const auto none = notes.size();
    std::unordered_map<std::string_view, std::size_t> ids;
    ids.reserve(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) ids.emplace(notes[i].id, i);
    std::vector<std::size_t> next(notes.size(), none);
    std::vector<bool> incoming(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto &source = notes[i];
        if (!source.slide || source.slide->target.empty() || (audibleOnly && source.muted)) continue;
        const auto target = ids.find(source.slide->target);
        if (target == ids.end() || incoming[target->second]) continue;
        const auto &destination = notes[target->second];
        if (!canLinkNoteSlide(source, destination) || (audibleOnly && destination.muted)) continue;
        next[i] = target->second;
        incoming[target->second] = true;
    }
    return next;
}

std::vector<NoteSlideEntry> noteSlideEntries(const Pattern &pattern,std::span<const std::size_t> next) {
    if(next.empty())return {};
    const auto &notes=pattern.notes;
    const auto none=notes.size();
    std::vector<NoteSlideEntry> entries(none);
    std::vector<bool> incoming(none);
    for(auto target:next)if(target!=none)incoming[target]=true;
    for(std::size_t root=0;root<none;++root) {
        if(incoming[root])continue;
        for(auto i=root;next[i]!=none;i=next[i]) {
            const auto &source=notes[i];
            const auto target=next[i];
            const auto elapsed=noteSlideStart(source,notes[target])-source.start.value();
            entries[target]={noteExpressionCurveAt(source.volumeCurve,elapsed,entries[i].volume),
                             notePitchCurveAt(source,elapsed,entries[i].bend)};
        }
    }
    return entries;
}

void bakeNoteSlides(Pattern &pattern, double referenceHz) {
    auto &notes = pattern.notes;
    const auto next = noteSlideDestinations(pattern, true);
    if (next.empty()) return;
    const auto entries=noteSlideEntries(pattern,next);
    const auto none = notes.size();
    std::vector<bool> incoming(none);
    for (const auto target : next) if (target != none) incoming[target] = true;
    for (std::size_t first = 0; first < notes.size(); ++first) {
        if (incoming[first] || next[first] == none) continue;
        auto &head = notes[first];
        const auto origin = head.start.value();
        const auto baseHz = head.pitch.hz(referenceHz);
        std::vector<NotePitchPoint> curve;
        std::vector<NoteExpressionPoint> volume;
        bool hasVolume = false,hasTuning=false;
        for (auto i = first; i != none; i = next[i]) {
            hasVolume |= !notes[i].volumeCurve.empty();
            hasTuning |= adaptiveCurve(notes[i])!=nullptr;
        }
        std::vector<NotePitchPoint> tuning;
        bool volumeFits = hasVolume;
        const auto appendVolume = [&](double beat, double value, bool hold) {
            if (!volumeFits) return;
            const NoteExpressionPoint point{Beat::fromDouble(std::clamp(beat - origin, 0., 1000000.)), value, hold};
            if (!volume.empty() && volume.back().at == point.at) volume.back() = point;
            else if (volume.size() < 4096) volume.push_back(point);
            else volumeFits = false;
        };
        bool viable = true;
        const auto tune=[&](double beat,double cents,bool hold) {
            if(!hasTuning)return;
            const NotePitchPoint point{Beat::fromDouble(std::max(0.,beat-origin)),cents,hold};
            if(!tuning.empty() && tuning.back().at==point.at)tuning.back()=point;
            else if(tuning.size()<4096)tuning.push_back(point);
            else viable=false;
        };
        const auto append = [&](double beat, double cents, bool hold) {
            if (!std::isfinite(cents) || std::abs(cents) > 25600. || beat - origin > 1000000.) {
                viable = false;
                return;
            }
            const NotePitchPoint point{Beat::fromDouble(std::max(0., beat - origin)), cents, hold};
            if (!curve.empty() && curve.back().at == point.at) curve.back() = point;
            else if (curve.size() < 4096) curve.push_back(point);
            else viable = false;
        };
        double end = origin;
        for (auto i = first; i != none && viable; i = next[i]) {
            const auto &note = notes[i];
            const auto start = note.start.value();
            const auto *target = next[i] == none ? nullptr : &notes[next[i]];
            end = target ? noteSlideStart(note, *target) : start + note.duration.value();
            const double baseOffset = 1200. * std::log2(note.pitch.hz(referenceHz) / baseHz);
            const auto centsAt = [&](double elapsed) {return baseOffset+authoredNotePitchOffset(note,elapsed,entries[i].bend);};
            const auto length = end - start;
            const auto appendBend = [&](double elapsed) {
                const auto nextPoint = std::ranges::upper_bound(note.pitchCurve, elapsed, {}, [](const auto &p) {return p.at.value();});
                const bool held = nextPoint != note.pitchCurve.begin() && std::prev(nextPoint)->stepToNext;
                const bool gliding = note.glideCents != 0. && elapsed < note.glideBeats;
                // Holding the bend must not freeze the independent glide.
                append(start+elapsed, centsAt(elapsed), held && !gliding);
                if (!gliding || !held || nextPoint == note.pitchCurve.end() ||
                    nextPoint->cents == std::prev(nextPoint)->cents) return;
                // A ramp followed by a bend jump needs two distinct knots.
                // Stop the ramp one Beat::fromDouble tick before the jump.
                const auto jump = nextPoint->at.value();
                if (jump <= std::min(length, note.glideBeats) && jump-elapsed > .000001)
                    append(start+jump-.000001, centsAt(jump-.000001), true);
            };
            appendBend(0.);
            if(hasTuning) {
                const auto *knots=adaptiveCurve(note);
                tune(start,adaptiveOffset(note,0.),!knots || knots->front().stepToNext);
                if(knots)for(const auto &p:*knots) {
                    if(p.at.value()>=length)break;
                    if(p.at.numerator)tune(start+p.at.value(),p.cents,p.stepToNext);
                }
                tune(end,adaptiveOffset(note,length),false);
            }
            if (volumeFits) {
                const auto &points = note.volumeCurve;
                appendVolume(start, noteExpressionCurveAt(points,0.,entries[i].volume),
                             !points.empty() && points.front().at == Beat{} && points.front().stepToNext);
                for (const auto &point : points) {
                    const auto at = point.at.value();
                    if (at >= length) break;
                    if (at > 0.) appendVolume(start + at, point.value, point.stepToNext);
                }
                appendVolume(end,noteExpressionCurveAt(points,length,entries[i].volume),false);
            }
            bool glideKnot = note.glideCents != 0 && note.glideBeats < length;
            for (const auto &point : note.pitchCurve) {
                const auto at = point.at.value();
                if (!viable || at >= length) break;
                if (glideKnot && note.glideBeats < at) {
                    appendBend(note.glideBeats);
                    glideKnot = false;
                }
                if (at > 0.) appendBend(at);
            }
            if (glideKnot) appendBend(note.glideBeats);
            if (!target) {
                append(end, centsAt(length), false);
                continue;
            }
            const auto shape = note.slide->shape;
            const auto from = centsAt(length);
            const auto arrival = target->start.value();
            const auto to=1200.*std::log2(target->pitch.hz(referenceHz)/baseHz)+
                authoredNotePitchOffset(*target,0.,entries[next[i]].bend);
            const bool stepped = !continuousAutomationShape(shape);
            const int steps = shape == AutomationShape::Hold || shape == AutomationShape::Linear ? 1 : 48;
            for (int point = 0; point <= steps && viable; ++point) {
                const double t = double(point) / steps;
                const double level = point == steps ? 1. : automationShapeFraction(shape, t);
                if(hasTuning)tune(std::lerp(end,arrival,t),
                    std::lerp(adaptiveOffset(note,length),adaptiveOffset(*target,0.),level),stepped && point<steps);
                append(std::lerp(end, arrival, t), std::lerp(from, to, level), stepped && point < steps);
            }
        }
        if (!viable) continue;
        head.duration = Beat::fromDouble(end - origin);
        head.pitchCurve = std::move(curve);
        if(hasTuning) {
            auto playback=std::make_shared<AdaptiveTuning>();
            playback->offsets=std::move(tuning);
            head.adaptive.data=std::move(playback);
        }
        if (volumeFits) head.volumeCurve = std::move(volume);
        head.glideCents = 0;
        head.midiKeyRelease.reset();
        head.midiOffOrder = 0;
        head.midiOrder = 0;
        // Keep editing identities available to capture and clip metadata.
        for (auto i = next[first]; i != none; i = next[i]) notes[i].velocity = 0;
    }
    for (auto &note : notes) note.slide.reset();
}

std::optional<Document> projectClipPlayback(const Document &document){
    const bool slices=std::ranges::any_of(document.clips,[](const auto &clip) {return !clip.sliceGroup.empty() || clip.repeatPhase.numerator;});
    const bool trackMask=!document.arrangementSoloRows.empty() || std::ranges::any_of(document.arrangementTracks,[](const auto &row) {return row.style.muted;});
    std::unordered_set<std::string_view> selfCut;
    for(const auto &pattern:document.patterns)
        if(pattern.audioClip && pattern.audioClip->cutSelf && !pattern.notes.empty()){
            const auto channel=std::ranges::find(document.channels,audioClipChannelId(pattern),&Channel::id);
            if(channel!=document.channels.end() && channel->kind=="sampler")selfCut.insert(pattern.id);
        }
    const bool slides = std::ranges::any_of(document.patterns, [](const Pattern &pattern) {
        return std::ranges::any_of(pattern.notes, [](const Note &note) {return note.slide && !note.slide->target.empty();});
    });
    if(!slices && !trackMask && selfCut.empty() && !slides)return {};
    validate(document);
    auto projected=document;
    if (slides) for (auto &pattern : projected.patterns) bakeNoteSlides(pattern, document.referenceHz);
    if(trackMask) {
        for(auto &clip : projected.clips)
            if(!arrangementRowAudible(document,clip.row))clip.muted=true;
        projected.arrangementSoloRows.clear();
        for(auto &[row,track] : projected.arrangementTracks)track.muted=false;
    }
    const auto cutOverlappingAudio = [&](std::vector<Clip> &clips) {
        std::map<std::string_view,std::vector<Clip *>> sources;
        for(auto &clip:clips)
            if(!clip.muted && selfCut.contains(clip.patternId))sources[clip.patternId].push_back(&clip);
        bool changed=false;
        for(auto &source:sources) {
            auto &parts=source.second;
            std::ranges::stable_sort(parts,[](const Clip *a,const Clip *b){
                return beatDifference(a->start,b->start).whole<0;
            });
            for(std::size_t i=1;i<parts.size();++i) {
                auto &earlier=*parts[i-1];
                const auto &later=*parts[i];
                const auto gap=beatDifference(later.start,earlier.start);
                if(!beatDifferenceLess(gap,beatDifference(earlier.length,Beat{})))continue;
                if(earlier.start==later.start)earlier.muted=true;
                else {
                    try {earlier.length=combineBeat(later.start,earlier.start,-1);}
                    catch(const std::invalid_argument &) {
                        const auto length=Beat::fromDouble(std::floor((later.start.value()-earlier.start.value())*1000000.)/1000000.);
                        if(length.numerator && !beatDifferenceLess(gap,beatDifference(length,Beat{})))
                            earlier.length=length;
                        else earlier.muted=true;
                    }
                }
                changed=true;
            }
        }
        return changed;
    };
    if(!slices) {
        const bool cut=cutOverlappingAudio(projected.clips);
        if(cut || trackMask || slides)return projected;
        return {};
    }
    auto clips=std::move(projected.clips);
    std::map<std::string_view,std::vector<std::size_t>> chains;
    for(std::size_t i=0;i<clips.size();++i)if(!clips[i].sliceGroup.empty())chains[clips[i].sliceGroup].push_back(i);
    std::vector<bool> joined(clips.size());
    for(auto &[group,indices]:chains){
        std::sort(indices.begin(),indices.end(),[&](auto a,auto b){
            return beatDifference(clips[a].start,clips[b].start).whole<0;
        });
        // Duplicated overlapping slices have independent voices.
        if(std::adjacent_find(indices.begin(),indices.end(),[&](auto a,auto b){return clips[a].start==clips[b].start;})!=indices.end())continue;
        auto previous=indices.front();
        for(std::size_t i=1;i<indices.size();++i){
            const auto current=indices[i];
            if(joinSlice(clips[previous],clips[current]))joined[current]=true;
            else previous=current;
        }
    }
    std::optional<std::unordered_set<std::string>> ids;
    projected.clips.clear();
    projected.clips.reserve(clips.size());
    for(std::size_t i=0;i<clips.size();++i){
        if(joined[i])continue;
        auto [opening,tail]=splitRepeatOpening(clips[i]);
        projected.clips.push_back(std::move(opening));
        if(tail){
            if(!ids)ids=arrangementIds(document);
            tail->id+=":loop-tail";
            while(!ids->insert(tail->id).second)tail->id+='~';
            projected.clips.push_back(std::move(*tail));
        }
    }
    cutOverlappingAudio(projected.clips);
    return projected;
}
std::vector<ClipNote> clipNotes(const Clip &clip, const Pattern &pattern) {
    if(clip.repeatPhase.numerator){
        auto [opening,tail]=splitRepeatOpening(clip);
        auto notes=clipNotes(opening,pattern);
        if(tail)for(auto note:clipNotes(*tail,pattern)){
            if(notes.size()>=100000)throw std::invalid_argument("Clip exceeds note instance limit");
            note.start+=opening.length.value();note.end+=opening.length.value();++note.repeatIndex;
            notes.push_back(note);
        }
        return notes;
    }
    std::vector<ClipNote> result;
    double length = clip.length.value(), period = clip.repeat ? clip.loopLength.value() : length;
    const auto cycles=clipCycleCount(clip);
    if (period <= 0 || length <= 0 || cycles > 4096)
        throw std::invalid_argument("Too many clip repetitions");
    for (unsigned cycle = 0; cycle < cycles; ++cycle) {
        double base = cycle * period, window = std::min(period, length - base);
        for (auto &note : pattern.notes) {
            if (!clip.includesChannel(note.channelId)) continue;
            double relative = note.start.value() - clip.sourceOffset.value();
            double start = std::max(0., relative),
                   end = std::min(window, relative + note.duration.value());
            if (end <= start || note.muted || note.velocity == 0)
                continue;
            if (result.size() >= 100000)
                throw std::invalid_argument("Clip exceeds note instance limit");
            result.push_back({&note, base + start, base + end, std::max(0., -relative),unsigned(cycle)});
        }
    }
    return result;
}
namespace {
using HistoryAction=History::Action;

HistoryAction noteEditAction(const Note &before, const Note &after) {
    if(before.id!=after.id || before.channelId!=after.channelId)return HistoryAction::EditNotes;
    if(before.start!=after.start)
        return before.pitch!=after.pitch ? HistoryAction::MoveAndChangePitch : HistoryAction::MoveNotes;
    if(before.pitch!=after.pitch)return HistoryAction::ChangePitch;
    if(before.duration!=after.duration)return HistoryAction::ResizeNotes;
    if(before.velocity!=after.velocity)return HistoryAction::ChangeVelocity;
    if(before.muted!=after.muted)return HistoryAction::ChangeNoteMute;
    if(before.noteColor!=after.noteColor)return HistoryAction::ChangeNoteColor;
    if(before.adaptive!=after.adaptive || before.pan!=after.pan || before.pitchCurve!=after.pitchCurve || before.volumeCurve!=after.volumeCurve ||
       before.pressureCurve!=after.pressureCurve || before.brightnessCurve!=after.brightnessCurve ||
       before.glideCents!=after.glideCents || before.glideBeats!=after.glideBeats || before.slide!=after.slide)
        return HistoryAction::ChangeExpression;
    return HistoryAction::EditNotes;
}

HistoryAction describeEdit(const Document &before, const Document &after) {
    if(before.channels.size()!=after.channels.size())
        return before.channels.size()<after.channels.size()?HistoryAction::AddTracks:HistoryAction::DeleteTracks;
    if(before.patterns.size()!=after.patterns.size())
        return before.patterns.size()<after.patterns.size()?HistoryAction::AddPatterns:HistoryAction::DeletePatterns;
    std::optional<HistoryAction> notes;
    const auto addNoteAction=[&](HistoryAction action){
        notes=notes && *notes!=action ? HistoryAction::EditNotes : action;
    };
    for(std::size_t i=0;i<before.patterns.size();++i){
        const auto &old=before.patterns[i], &next=after.patterns[i];
        if(old.id!=next.id)continue;
        if(old.notes.size()!=next.notes.size()){
            addNoteAction(old.notes.size()<next.notes.size()?HistoryAction::AddNotes:HistoryAction::DeleteNotes);
            continue;
        }
        for(std::size_t n=0;n<old.notes.size();++n)
            if(old.notes[n]!=next.notes[n])addNoteAction(noteEditAction(old.notes[n],next.notes[n]));
    }
    if(notes)return *notes;
    if(before.clips.size()!=after.clips.size())
        return before.clips.size()<after.clips.size()?HistoryAction::AddClips:HistoryAction::DeleteClips;
    if(before.clips!=after.clips)return HistoryAction::EditClips;
    if(before.markers!=after.markers)return HistoryAction::EditMarkers;
    if(before.automation!=after.automation)return HistoryAction::EditAutomation;
    if(before.tempo!=after.tempo || before.bpm!=after.bpm || before.tempoAutomationEnabled!=after.tempoAutomationEnabled || before.tempoOutsideArrangement!=after.tempoOutsideArrangement)return HistoryAction::EditTempo;
    if(before.mixer!=after.mixer || before.masterGain!=after.masterGain)return HistoryAction::EditMixer;
    if(before.channels!=after.channels || before.arrangementTracks!=after.arrangementTracks || before.arrangementSoloRows!=after.arrangementSoloRows)return HistoryAction::EditTracks;
    if(before.patterns!=after.patterns)return HistoryAction::EditPatterns;
    if(before.tuning!=after.tuning || before.edo!=after.edo || before.referenceHz!=after.referenceHz)
        return HistoryAction::EditTuning;
    return HistoryAction::EditProject;
}
}

void History::reset(std::shared_ptr<const Document> opened) {
    undo_.clear();redo_.clear();actions_.clear();
    firstAction_=position_=firstRedoAfterGap_=0;
    lastUndo_=false;
    resetDocument_=std::move(opened);
}
void History::setActionLimit(std::size_t limit) {
    actionLimit_=limit;
    if(actions_.size()>limit){
        const auto excess=actions_.size()-limit;
        actions_.erase(actions_.begin(),actions_.begin()+excess);
        firstAction_+=excess;
    }
    trimSnapshots();
}
void History::trimSnapshots() {
    const auto depth=actionLimit_?actionLimit_:hiddenUndoDepth_;
    if(undo_.size()+redo_.size()<=depth)return;
    // Evict the oldest edits first, preserving the opening state for Last reset.
    if(!undo_.empty() && !resetDocument_)
        resetDocument_=std::make_shared<Document>(std::move(undo_.front()));
    while(!undo_.empty() && undo_.size()+redo_.size()>depth)undo_.pop_front();
    if(redo_.size()>depth){
        // The limit shrank while the cursor was before the retained edits.
        // Keep their common baseline so the oldest edit can still be undone.
        const auto end=(firstRedoAfterGap_?firstRedoAfterGap_-1:position_)+redo_.size();
        firstRedoAfterGap_=end-depth;
        redo_.resize(depth+1);
    }
}
void History::commit(const Document &before, const Document &after) {
    if(before!=after)commitEntry(Document(before),after);
}
void History::commit(Document &&before,const Document &after){
    if(before!=after)commitEntry(std::move(before),after);
}
void History::commitEntry(Document &&before,const Document &after){
    const auto action=actionLimit_?describeEdit(before,after):Action::EditProject;
    const auto keep=position_>firstAction_?position_-firstAction_:0;
    if(keep==actions_.capacity() && keep<actionLimit_)
        actions_.reserve(std::min(actionLimit_,std::max(std::size_t(8),keep*2)));
    undo_.push_back(std::move(before));
    firstRedoAfterGap_=0;
    redo_.clear();lastUndo_=false;
    trimSnapshots();
    if(actionLimit_){
        if(position_<firstAction_)firstAction_=position_;
        actions_.resize(keep);
        if(actions_.size()==actionLimit_){
            actions_.erase(actions_.begin());
            ++firstAction_;
        }
        actions_.push_back(action);
    }else{
        firstAction_=position_+1;
    }
    ++position_;
}
std::optional<std::ptrdiff_t> History::stepsToAction(std::size_t index) const noexcept {
    if(index>=actions_.size())return {};
    const auto target=firstAction_+index+1;
    if(firstRedoAfterGap_){
        if(target<firstRedoAfterGap_)return {};
        const auto steps=target-firstRedoAfterGap_+1;
        if(steps<=redo_.size())return std::ptrdiff_t(steps);
        return {};
    }
    if(target>=position_){
        const auto steps=target-position_;
        if(steps<=redo_.size())return std::ptrdiff_t(steps);
    }else{
        const auto steps=position_-target;
        if(steps<=undo_.size())return -std::ptrdiff_t(steps);
    }
    return {};
}
bool History::returnToReset(Document &d) {
    if(atReset())return false;
    const auto oldest=position_-undo_.size();
    if(oldest && !resetDocument_)return false;
    // Keep the available redo chain. Don't reinsert an already expired
    // cursor when a smaller limit has moved the window past it.
    redo_.reserve(redo_.size()+undo_.size()+bool(oldest));
    if(!undo_.empty())undo(d,undo_.size());
    if(oldest && !firstRedoAfterGap_){
        redo_.push_back(std::move(d));
        firstRedoAfterGap_=oldest;
    }
    position_=0;
    if(resetDocument_ && (oldest || d!=*resetDocument_))d=*resetDocument_;
    lastUndo_=true;
    return true;
}
bool History::undo(Document &d, std::size_t steps) {
    if(!steps || steps>undo_.size())return false;
    if(steps>1)redo_.reserve(redo_.size()+steps);
    for(std::size_t i=0;i<steps;++i){
        redo_.push_back(std::move(d));
        d=std::move(undo_.back());
        undo_.pop_back();
    }
    lastUndo_=true;
    position_-=steps;
    return true;
}
bool History::redo(Document &d, std::size_t steps) {
    if(!steps || steps>redo_.size())return false;
    if(firstRedoAfterGap_){
        // The limit may have changed with the untitled project fully undone.
        if(!resetDocument_)resetDocument_=std::make_shared<Document>(std::move(d));
        d=std::move(redo_.back());redo_.pop_back();
        position_=firstRedoAfterGap_;
        firstRedoAfterGap_=0;
        --steps;
    }
    for(std::size_t i=0;i<steps;++i){
        undo_.push_back(std::move(d));
        d=std::move(redo_.back());
        redo_.pop_back();
    }
    lastUndo_=false;
    position_+=steps;
    return true;
}
bool History::preserveSourceBoundary(const Document &current,const Channel &before,const Channel &after,const std::string &state) {
    auto matches=[](const Document &d,const Channel &c)->const Channel * {
        for(const auto &v:d.channels)if(v.id==c.id && v.kind==c.kind && v.asset==c.asset && v.preset==c.preset && v.bank==c.bank && v.pluginState==c.pluginState && v.sampler==c.sampler)return &v;
        return nullptr;
    };
    auto patch=[&](auto &stack){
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
