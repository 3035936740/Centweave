#include "core/EqAutomationTarget.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Model.h"
#include "core/PluginAutomationTarget.h"
#include <algorithm>
#include <iomanip>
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
        s.sustain < 0 || s.sustain > 1 || s.resamplingQuality<0 || s.resamplingQuality>1)
        throw std::invalid_argument("Invalid sampler settings");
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
void validate(const Document &d) {
    if (d.loopStart.value() < 0 || d.loopEnd.value() <= d.loopStart.value() ||
        d.loopEnd.value() > 1000000)
        throw std::invalid_argument("Invalid loop range");
    if (!std::isfinite(d.tuning.rootCents) || std::abs(d.tuning.rootCents) > 120000)
        throw std::runtime_error("Invalid tuning root");
    if (d.tuning.mode != "edo")
        scaleCents(d.tuning);
    if (d.tuning.keyboardMapping) {
        if (d.tuning.mode == "edo")
            throw std::runtime_error("Keyboard mapping requires a ratio scale");
        validateKeyboardMapping(*d.tuning.keyboardMapping);
        if (mappedKeyFrequencies(d.tuning).empty())
            throw std::runtime_error("Keyboard mapping has no playable keys");
    }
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
        if (c.kind != "sf2" && c.kind != "sampler" && c.kind != "raster" && c.kind != "clap" &&
            c.kind != "vst3")
            throw std::invalid_argument("Unsupported instrument kind");
        if (c.mixer < 0 || std::size_t(c.mixer) >= d.mixer.size())
            throw std::invalid_argument("Invalid mixer route");
        if(c.pluginOutputRoutes.size()>32 || (!c.pluginOutputRoutes.empty() && c.kind!="clap" && c.kind!="vst3"))throw std::invalid_argument("Invalid plugin output routes");
        if(!c.pluginOutputIds.empty()){
            if(c.kind!="clap" || c.pluginOutputIds.size()!=c.pluginOutputRoutes.size())throw std::invalid_argument("Invalid stable output routes");
            auto ids=c.pluginOutputIds;std::sort(ids.begin(),ids.end());
            if(ids.back()==0xffffffffu || std::adjacent_find(ids.begin(),ids.end())!=ids.end())throw std::invalid_argument("Invalid output IDs");
        }
        for(int route:c.pluginOutputRoutes)if(route<-1 || route>=int(d.mixer.size()))throw std::invalid_argument("Invalid plugin output route");
        if (!std::isfinite(c.gain) || c.gain < 0 || c.gain > 2 || !std::isfinite(c.pan) ||
            c.pan < -1 || c.pan > 1 || c.bank < 0 || c.preset < 0)
            throw std::invalid_argument("Invalid channel");
    }
    for (auto &p : d.patterns) {
        id(p.id);
        patterns.insert(p.id);
        for (auto &n : p.notes) {
            id(n.id);
            n.pitch.hz(d.referenceHz);
            if (n.start.value() < 0 || n.duration.value() <= 0 || !channels.contains(n.channelId) ||
                !std::isfinite(n.velocity) || n.velocity < 0 || n.velocity > 1)
                throw std::invalid_argument("Invalid note");
            for(const auto *curve:{&n.pressureCurve,&n.brightnessCurve}){
                if(curve->size()>4096)throw std::invalid_argument("Note expression curve limit exceeded");double prior=-1;
                for(const auto &point:*curve){const auto at=point.at.value();if(!std::isfinite(at) || at<0 || at>1000000 || at<=prior || !std::isfinite(point.value) || point.value<0 || point.value>1)throw std::invalid_argument("Invalid note expression curve");prior=at;}
            }
            if(n.pitchCurve.size()>4096)throw std::invalid_argument("Note pitch curve limit exceeded");
            double lastPitchTime=-1;
            for(const auto &point:n.pitchCurve){const auto at=point.at.value();
                if(!std::isfinite(at) || at<0 || at>1000000 || at<=lastPitchTime || !std::isfinite(point.cents) || std::abs(point.cents)>12800)throw std::invalid_argument("Invalid note pitch curve");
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
            (c.repeat && std::ceil(c.length.value() / c.loopLength.value()) > 4096) || c.row < 0 ||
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
std::vector<ClipNote> clipNotes(const Clip &clip, const Pattern &pattern) {
    std::vector<ClipNote> result;
    double length = clip.length.value(), period = clip.repeat ? clip.loopLength.value() : length;
    if (period <= 0 || length <= 0 || std::ceil(length / period) > 4096)
        throw std::invalid_argument("Too many clip repetitions");
    for (int cycle = 0; cycle < int(std::ceil(length / period)); ++cycle) {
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
