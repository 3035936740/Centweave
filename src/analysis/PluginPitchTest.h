// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/Spectrum.h"
#include "instruments/IInstrument.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace cw::pitchTest {
using Keys = std::array<int,3>;
using Frequencies = std::array<double,3>;
inline constexpr Keys tonic{60,64,67};
inline constexpr std::array<Keys,4> chords{tonic, Keys{65,69,72}, Keys{67,71,74}, tonic};
inline constexpr std::array<Frequencies,4> justRatios{Frequencies{1,5./4,3./2}, Frequencies{4./3,5./3,2},
                                                     Frequencies{3./2,15./8,9./4}, Frequencies{1,5./4,3./2}};
struct Cadence {
    const char *equalGroup;
    const char *justGroup;
    double tonicRatio;
    bool flatSpelling=false;
};
inline constexpr std::array<Cadence,3> cadences{{
    {"12 EDO · I IV V I","JI · I IV V I",1.},
    // Five-limit augmented fourth and its octave complement, relative to C.
    {"12 EDO · F#/Gb","JI · F#",45./32},
    {"12 EDO · F#/Gb","JI · Gb",64./45,true}
}};
inline constexpr int sampleRate = 48000;
struct Cancelled {};

// The normal 1.36 s probe is too late for short, beating treble strings.
// A trim sweep can instead measure three overlapping windows near the attack.
enum class ProbeWindow { Sustain, UpperAttack, TrebleAttack };
struct ProbeLayout { unsigned fft,hop,settle; };
constexpr ProbeLayout probeLayout(ProbeWindow window) {
    if(window==ProbeWindow::TrebleAttack)return {8192,1024,3};
    if(window==ProbeWindow::UpperAttack)return {16384,2048,3};
    return {32768,16384,20};
}

// The CLI and the channel panel use the same instrument events and capture
// window. Only an independent test receiver may be processed by this renderer.
class Renderer {
    IInstrument &instrument_;
    const std::atomic<bool> *cancel_;
    std::int64_t frame_ = 0;
    std::uint64_t id_ = 100;
    unsigned latencyBlocks_;
    std::array<float,512> scratch_{};
    void block(float *out) {
        if (cancel_ && cancel_->load(std::memory_order_relaxed)) throw Cancelled{};
        instrument_.setEventProjectFrame(frame_);
        instrument_.render(out, 256);
        frame_ += 256;
        if (instrument_.takeProcessingError() || instrument_.takeRestartRequest() ||
            !std::all_of(out,out+512,[](float value) { return std::isfinite(value); }))
            throw std::runtime_error("Plugin pitch probe processing failed");
    }
    void skip(unsigned count) {
        for (unsigned i=0; i<count; ++i) block(scratch_.data());
    }
    SampleAsset capture_;
  public:
    explicit Renderer(IInstrument &instrument, const std::atomic<bool> *cancel=nullptr)
        : instrument_(instrument), cancel_(cancel) {
        const auto latency = instrument.latencyFrames();
        if (latency > sampleRate*10) throw std::runtime_error("Pitch probe latency exceeds ten seconds");
        latencyBlocks_ = latency/256;
        capture_.sampleRate = sampleRate;
    }
    // A/B measurements on a disposable receiver only. An accepted event
    // alone says nothing about how the patch actually uses the controller.
    struct Levels {double left=0,right=0;};
    std::optional<Levels> controlLevels(double hz,double velocity,unsigned cc=0,unsigned value=0) {
        instrument_.silence();
        skip(16);
        instrument_.setTransport(120,frame_/24000.,4,4,true,false,0,0);
        const auto zone=instrument_.mpeOutputConfiguration();
        const unsigned channel=zone ? zone->manager() : 0;
        if(cc && !instrument_.sendMidiCC({channel,cc,value}))return {};
        skip(1);
        const auto id=id_++;
        const auto restore=[&]{
            if(cc)instrument_.sendMidiCC({channel,cc,cc==64 ? 0u : cc==10 ? 64u : 127u});
            skip(2);
        };
        if(!instrument_.noteOn(id,hz,velocity)){
            restore();
            return {};
        }
        skip(latencyBlocks_+probeLayout(ProbeWindow::Sustain).settle);
        if(cc==64){
            instrument_.noteOff(id);
            skip(48);
        }
        Levels energy;
        for(int i=0;i<36;++i){
            block(scratch_.data());
            for(std::size_t n=0;n<scratch_.size();n+=2){
                energy.left+=double(scratch_[n])*scratch_[n];
                energy.right+=double(scratch_[n+1])*scratch_[n+1];
            }
        }
        if(cc!=64)instrument_.noteOff(id);
        restore();
        return energy;
    }
    std::array<bool,3> accepted{};
    const SampleAsset &capture(std::span<const double> notes, unsigned inputChannel=0, bool reverse=false,
                               std::span<const double> held={}, bool resetBetween=false,
                               ProbeWindow window=ProbeWindow::Sustain) {
        if (notes.empty() || notes.size()>3 || (!held.empty() && held.size()!=notes.size()))
            throw std::invalid_argument("Invalid pitch probe voices");
        const auto layout=probeLayout(window);
        capture_.stereo.resize(2*(layout.fft+2*layout.hop));
        instrument_.setTransport(120, frame_/24000., 4,4,true,false,0,0);
        const auto first = id_;
        const auto index = [&](std::size_t n) { return reverse ? notes.size()-1-n : n; };
        accepted = {};
        for (std::size_t n=0; n<notes.size(); ++n) {
            const auto i = index(n);
            accepted[i] = inputChannel ? instrument_.noteOnMidiChannel(id_++,notes[i],.75,inputChannel)
                                       : instrument_.noteOn(id_++,notes[i],.75);
        }
        skip(latencyBlocks_+layout.settle);
        if (!held.empty()) {
            for (std::size_t n=0; n<notes.size(); ++n)
                if (accepted[index(n)]) instrument_.setPitch(first+n,held[index(n)]);
            skip(latencyBlocks_+layout.settle);
        }
        for (std::size_t i=0; i<capture_.stereo.size(); i+=512) block(capture_.stereo.data()+i);
        for (std::size_t n=0; n<notes.size(); ++n)
            if (accepted[index(n)]) instrument_.noteOff(first+n);
        // Render the queued note-offs before the hard reset. Some CLAP
        // instruments keep their held keys on reset, and both the direct
        // and bridged queues discard unprocessed events on silence().
        if (resetBetween) {
            skip(4);
            instrument_.silence();
            skip(90);
        } else skip(94);
        return capture_;
    }
};

struct Reading {
    std::string label;
    double targetHz = 0;
    enum class Status { Measured, Rejected, Missing, Unstable, OutOfRange };
    Status status = Status::Missing;
    double measuredHz = 0;
    bool modulated = false;
    double cents() const { return 1200*std::log2(measuredHz/targetHz); }
};
struct Summary {
    std::size_t total=0, valid=0;
    double rms=0, bias=0, meanAbsolute=0, p95=0, minimum=0, maximum=0, closest=0, worst=0;
};
inline Summary summarize(std::span<const Reading> readings) {
    Summary stats;
    stats.total=readings.size();
    std::vector<double> absolute;
    for (const auto &reading : readings) {
        if (reading.status!=Reading::Status::Measured) continue;
        const double error=reading.cents();
        if (!std::isfinite(error)) continue;
        if (!stats.valid || error<stats.minimum) stats.minimum=error;
        if (!stats.valid || error>stats.maximum) stats.maximum=error;
        if (!stats.valid || std::abs(error)<std::abs(stats.closest)) stats.closest=error;
        if (!stats.valid || std::abs(error)>std::abs(stats.worst)) stats.worst=error;
        stats.rms+=error*error;
        stats.bias+=error;
        stats.meanAbsolute+=std::abs(error);
        absolute.push_back(std::abs(error));
        ++stats.valid;
    }
    if (stats.valid) {
        const double n=double(stats.valid);
        stats.rms=std::sqrt(stats.rms/n);
        stats.bias/=n;
        stats.meanAbsolute/=n;
        std::ranges::sort(absolute);
        stats.p95=absolute[(95*stats.valid-1)/100];
    }
    return stats;
}
struct Group {
    std::string name;
    std::size_t first=0, count=0;
    Summary summary;
};
struct Attack { std::size_t first=0, count=0; };
struct Test {
    std::vector<Reading> readings;
    std::vector<Attack> attacks;
    std::vector<Group> groups;
    Summary summary;
    void add(std::string label, double hz, bool simultaneous=false) {
        if (!simultaneous) attacks.push_back({readings.size(),0});
        ++attacks.back().count;
        readings.push_back({std::move(label),hz});
        ++groups.back().count;
    }
    void beginGroup(std::string name) { groups.push_back({std::move(name),readings.size(),0,{}}); }
    void finish() {
        summary=summarize(readings);
        for (auto &group : groups)
            group.summary=summarize(std::span(readings).subspan(group.first,group.count));
    }
};

inline Test makeTest(double referenceHz, const TuningScale &scale, int divisions) {
    if (!(referenceHz>0) || !std::isfinite(referenceHz)) throw std::invalid_argument("Invalid reference pitch");
    Test test;
    const double c4=referenceHz*std::exp2(-9./12.);
    const auto note=[](int midi) {return std::string(pitchClassName(midi%12,false))+std::to_string(midi/12-1);};
    // Test every semitone against the project reference. Never subtract the
    // instrument's own 12-EDO error from the other tests.
    for (int edo : {12,24,19}) {
        test.beginGroup(std::to_string(edo)+" EDO");
        for (int i=0;i<edo;++i) {
            const auto label=edo==12 ? note(60+i) : edo==24 ? note(60+i/2)+(i%2?" +50¢":"") : std::to_string(i)+"/19";
            test.add(label,c4*std::exp2(double(i)/edo));
        }
    }
    const auto justPreset=justScale();
    const auto justSteps=scaleCents(justPreset);
    test.beginGroup("Just intonation");
    for (std::size_t i=0;i+1<justSteps.size();++i)
        test.add(note(60+int(i))+"   "+(i?justPreset.intervals[i-1]:"1/1"),c4*std::exp2(justSteps[i]/1200.));
    constexpr std::array<std::string_view,4> roman{"I","IV","V","I"};
    using Spellings=std::array<const char*,3>;
    constexpr std::array<Spellings,4> sharp{{{"F#4","A#4","C#5"},{"B4","D#5","F#5"},
                                             {"C#5","E#5","G#5"},{"F#4","A#4","C#5"}}};
    constexpr std::array<Spellings,4> flat{{{"Gb4","Bb4","Db5"},{"Cb5","Eb5","Gb5"},
                                            {"Db5","F5","Ab5"},{"Gb4","Bb4","Db5"}}};
    for (const auto &cadence : cadences) for (bool just : {false,true}) {
        const bool transposed=cadence.tonicRatio!=1.;
        if (!just && transposed && cadence.flatSpelling) continue;
        test.beginGroup(just ? cadence.justGroup : cadence.equalGroup);
        for (std::size_t i=0; i<chords.size(); ++i) {
            for (std::size_t j=0; j<chords[i].size(); ++j) {
                const int key=chords[i][j]+(transposed?6:0);
                const auto spelling=transposed ? (cadence.flatSpelling ? flat : sharp)[i][j] : note(key);
                test.add(std::string(roman[i])+"   "+spelling,
                         just ? c4*cadence.tonicRatio*justRatios[i][j] : referenceHz*std::exp2((key-69)/12.), j!=0);
            }
        }
    }
    // A periodic scale's final token is its boundary. A finite set's last
    // pitch is an actual test note. Sample large grids across the full span.
    const auto degrees=scaleCents(scale,divisions);
    if (scale.mode=="edo" && scale.rootCents==-900 && std::abs(degrees.back()-1200)<1e-8 &&
        (divisions==12 || divisions==24 || divisions==19)) return test;
    if (scale==justPreset) return test;
    const auto mapped=scale.mode!="edo" && scale.keyboardMapping ? mappedKeyFrequencies(scale) :
                      std::vector<std::pair<int,double>>{};
    if (scale.mode!="edo" && scale.keyboardMapping && mapped.empty())
        throw std::invalid_argument("Keyboard mapping has no playable keys");
    const std::size_t count=mapped.empty() ? degrees.size()-(scale.periodic()?1:0) : mapped.size();
    const std::size_t samples=std::min<std::size_t>(count,48);
    const auto title=scale.mode=="edo" ? equalDivisionName(scale,divisions) : scale.name;
    test.beginGroup(title+(count>samples?"   (48/"+std::to_string(count)+")":""));
    for (std::size_t i=0; i<samples; ++i) {
        const auto degree=samples==1 ? 0 : i*(count-1)/(samples-1);
        if (!mapped.empty()) {
            const auto &[key,hz]=mapped[degree];
            test.add("MIDI "+std::to_string(key),hz);
            continue;
        }
        const double cents=scale.rootCents+degrees[degree];
        const double hz=referenceHz*std::exp2(cents/1200.);
        const int id=scale.periodic()?int(degree):scale.pitchIds[degree];
        test.add((scale.partialIds?"H":"#")+std::to_string(id),hz);
    }
    return test;
}

// Strong vibrato can put more energy into a sideband than into the
// fundamental. Only accept an observed carrier flanked by two matching
// mirror pairs. Neither the centre nor the spacing comes from the target.
inline const SpectralPeak *modulationCentre(std::span<const SpectralPeak> peaks, const SpectralPeak &best,
                                            double binHz,double *sidebandCentre=nullptr) {
    const auto findPeak=[&](double hz,double tolerance) -> const SpectralPeak * {
        auto it=std::ranges::lower_bound(peaks,hz,{},&SpectralPeak::hz);
        if(it!=peaks.begin() && (it==peaks.end() || hz-(it-1)->hz < it->hz-hz))--it;
        return it!=peaks.end() && std::abs(it->hz-hz)<=tolerance && it->db>=best.db-28 ? &*it : nullptr;
    };
    const SpectralPeak *centre=nullptr;
    for (const auto &carrier : peaks) {
        if (carrier.db<best.db-12 || std::abs(1200*std::log2(carrier.hz/best.hz))>110) continue;
        for (const auto &left : peaks) {
            if (left.db<best.db-10 || carrier.hz-left.hz<2.5*binHz || 1200*std::log2(carrier.hz/left.hz)>110) continue;
            const auto *right=findPeak(2*carrier.hz-left.hz,1.25*binHz);
            if (!right || std::abs(right->db-left.db)>3) continue;
            // A changing vibrato depth can move a weak carrier's peak by
            // half a bin. Fit the spacing to the strong sidebands instead
            // of multiplying the carrier error when predicting the outer pair.
            const double midpoint=(left.hz+right->hz)/2;
            const double spacing=(right->hz-left.hz)/2;
            if (spacing<3*binHz) continue;
            const auto *outerLeft=findPeak(midpoint-2*spacing,.52*binHz);
            const auto *outerRight=findPeak(midpoint+2*spacing,.52*binHz);
            if (!outerLeft || !outerRight || std::abs(outerRight->db-outerLeft->db)>3 ||
                std::abs((outerLeft->hz+outerRight->hz)/2-midpoint)>.3*binHz) continue;
            if (&best!=&carrier && &best!=&left && &best!=right && &best!=outerLeft && &best!=outerRight) continue;
            if (centre && centre!=&carrier) return nullptr;
            centre=&carrier;
            if(sidebandCentre)*sidebandCentre=midpoint;
        }
    }
    return centre;
}
struct FramePitch { double hz; bool modulated; };
// The played note can be substantially displaced, including on a plain MIDI
// key. For solo notes identify a spectral family without using the expected
// frequency as its centre. For triads use non-overlapping voice windows.
inline std::optional<FramePitch> fundamental(const std::vector<SpectralPeak> &peaks,
                                             const HarmonicAnalysis &analysis, double target, bool chord, double binHz,
                                             ProbeWindow window=ProbeWindow::Sustain) {
    if (peaks.empty()) return {};
    const auto strongest=std::ranges::max_element(peaks,{},&SpectralPeak::db);
    const double threshold=std::max(analysis.noiseFloorDb+24.,strongest->db-36.);
    const SpectralPeak *best=nullptr;
    for (const auto &peak : peaks) {
        if (peak.db<threshold || (chord && std::abs(1200*std::log2(peak.hz/target))>140)) continue;
        if (!best || peak.db>best->db) best=&peak;
    }
    if (!best) return {};
    if (!chord && window==ProbeWindow::Sustain) {
        // Apply the same audibility threshold when grouping partials. Weak
        // peaks near a stretched piano partial can otherwise steal its slot
        // and leave a loud fourth harmonic in a separate, rootless group.
        const HarmonicSettings settings;
        const auto audible=analyzeHarmonics(peaks,settings,threshold-settings.minimumSnrDb);
        for (const auto &group : audible.groups) {
            if (!group.confirmed || !group.observedFundamental) continue;
            const auto contains=[&](const HarmonicPartial &partial){return &peaks[partial.peak]==best;};
            if (!std::ranges::any_of(group.partials,contains)) continue;
            const auto first=std::ranges::find(group.partials,1u,&HarmonicPartial::number);
            if (first!=group.partials.end() && peaks[first->peak].db>=threshold)
                best=&peaks[first->peak];
            break;
        }
    }
    // A detuned unison or a strong second source is not a single reliable
    // fundamental. Never use a weaker neighbour just because it is in tune.
    for (const auto &peak : peaks) {
        if (&peak==best || peak.db<best->db-6 || std::abs(1200*std::log2(peak.hz/best->hz))>=110) continue;
        double midpoint=0;
        const auto *centre=modulationCentre(peaks,*best,binHz,&midpoint);
        if (!centre || (chord && std::abs(1200*std::log2(centre->hz/target))>140)) return {};
        return FramePitch{chord ? midpoint : centre->hz,true};
    }
    return FramePitch{best->hz,false};
}
// Estimate the residual phase advance at the detected spectral peak. The
// nominal note is never used here. Summing the two channel cross-products
// avoids cancellation for patches with opposite left and right polarity.
inline std::optional<double> refineFrequency(const SampleAsset &audio, double coarse, const SpectrumSettings &settings) {
    using Complex=std::complex<double>;
    const auto step=std::polar(1.,-2*std::numbers::pi*coarse/audio.sampleRate);
    const auto windowStep=std::polar(1.,2*std::numbers::pi/settings.fftSize);
    std::array<Complex,2> previous{};
    Complex cross{};
    double norm=0;
    for (std::size_t first=0; first+settings.fftSize<=audio.frames(); first+=settings.hop) {
        std::array<Complex,2> bins{};
        Complex phase=std::polar(1.,-2*std::numbers::pi*coarse*double(first)/audio.sampleRate), window=1.;
        for (unsigned i=0; i<settings.fftSize; ++i) {
            const auto factor=phase*(1.-window.real());
            for (unsigned c=0;c<2;++c) bins[c]+=factor*double(audio.stereo[2*(first+i)+c]);
            phase*=step;
            window*=windowStep;
        }
        for (unsigned c=0;c<2;++c) {
            const auto product=std::conj(previous[c])*bins[c];
            cross+=product;
            norm+=std::abs(product);
        }
        previous=bins;
    }
    if (!norm || std::abs(cross)<.85*norm) return {};
    const double correction=std::arg(cross)*audio.sampleRate/(2*std::numbers::pi*settings.hop);
    if (std::abs(correction)>.5*audio.sampleRate/settings.fftSize) return {};
    return coarse+correction;
}
inline void measure(const SampleAsset &audio, std::span<Reading> voices, std::array<bool,3> accepted,
                    ProbeWindow window=ProbeWindow::Sustain) {
    SpectrumSettings settings;
    settings.fftSize=probeLayout(window).fft;
    settings.hop=probeLayout(window).hop;
    settings.maxWindows=3;
    settings.maxPeaks=96;
    settings.minimumHz=24;
    settings.maximumHz=16000;
    settings.thresholdDb=-90;
    const auto spectrum=analyzeSpectrum(audio,settings);
    for (std::size_t i=0; i<voices.size(); ++i) {
        auto &r=voices[i];
        if (!accepted[i]) {r.status=Reading::Status::Rejected;continue;}
        std::vector<double> estimates;
        std::size_t mirrored=0;
        for (std::size_t k=0;k<spectrum.framePeaks.size();++k) {
            const auto pitch=fundamental(spectrum.framePeaks[k],spectrum.frameHarmonics[k],r.targetHz,
                                         voices.size()>1,double(audio.sampleRate)/settings.fftSize,window);
            if (!pitch) continue;
            estimates.push_back(pitch->hz);
            if(pitch->modulated)++mirrored;
        }
        if (estimates.empty()) continue;
        std::ranges::sort(estimates);
        if (estimates.size()<2 || 1200*std::log2(estimates.back()/estimates.front())>6) {
            r.status=Reading::Status::Unstable;
            continue;
        }
        const auto coarse=estimates.size()==3 ? estimates[1] : std::sqrt(estimates[0]*estimates[1]);
        if(window!=ProbeWindow::Sustain){
            // Use the actual strongest peak, without inferring a missing
            // fundamental from sympathetic strings. Beating changes phase
            // during decay, so require three consistent, unmodulated peaks.
            if(mirrored || estimates.size()!=3 || 1200*std::log2(estimates.back()/estimates.front())>3){
                r.status=Reading::Status::Unstable;
                continue;
            }
            r.measuredHz=coarse;
            r.status=Reading::Status::Measured;
            continue;
        }
        auto refined=refineFrequency(audio,coarse,settings);
        if(voices.size()>1){
            // Growing vibrato can reverse carrier phase. Require both mirror
            // pairs in multiple frames and a stable, independently fitted centre.
            if(mirrored>=2 && mirrored==estimates.size() &&
               estimates.back()-estimates.front()<=.3*audio.sampleRate/settings.fftSize){
                refined=coarse;
            }else if(!refined && !mirrored && estimates.size()==3){
                // Resolve phase before a decaying piano partial beats through
                // a null. Keep the original long-window frequency constraint.
                auto shortWindow=settings;
                shortWindow.fftSize=16384;
                shortWindow.hop=4096;
                const auto retry=refineFrequency(audio,coarse,shortWindow);
                if(retry && std::abs(*retry-coarse)<=.5*audio.sampleRate/settings.fftSize)refined=retry;
            }
        }
        if (!refined) {r.status=Reading::Status::Unstable;continue;}
        r.measuredHz=*refined;
        r.modulated=mirrored!=0;
        r.status=Reading::Status::Measured;
    }
}
struct Progress {
    std::atomic<bool> cancel{false};
    std::atomic<std::size_t> completed{0};
    // Only the disposable automatic probe publishes weighted milestones.
    // The manual test continues to count individual readings in completed.
    std::atomic_uint *meter=nullptr;
    unsigned sweepStart=0,sweepEnd=0;
    void report(unsigned value) const {
        // One writer. Optional routes can be skipped or retried.
        if(meter && value>meter->load(std::memory_order_relaxed))
            meter->store(std::min(value,99u),std::memory_order_relaxed);
    }
    void beginSweep(unsigned first,unsigned last) {
        sweepStart=first;
        sweepEnd=last;
        report(first);
    }
};
inline void run(IInstrument &instrument, Test &test, Progress &progress, bool count=true, std::size_t completedBefore=0) {
    Renderer renderer(instrument,&progress.cancel);
    for (const auto &attack : test.attacks) {
        if (progress.cancel.load()) throw Cancelled{};
        auto voices=std::span(test.readings).subspan(attack.first,attack.count);
        Frequencies hz{};
        bool inRange=true;
        for (std::size_t i=0;i<voices.size();++i) {
            hz[i]=voices[i].targetHz;
            if (!(hz[i]>=24 && hz[i]<=16000)) inRange=false;
        }
        if (inRange) {
            const auto &audio=renderer.capture(std::span(hz).first(voices.size()),0,false,{},true);
            measure(audio,voices,renderer.accepted);
        } else {
            for (auto &voice:voices) voice.status=Reading::Status::OutOfRange;
        }
        if(count) progress.completed.store(completedBefore+attack.first+attack.count,std::memory_order_relaxed);
        if(progress.meter && progress.sweepEnd>progress.sweepStart)
            progress.report(progress.sweepStart+unsigned((progress.sweepEnd-progress.sweepStart)*
                            (attack.first+attack.count)/test.readings.size()));
    }
    test.finish();
}
} // namespace cw::pitchTest
