// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiTuning.h"
#include "core/NotePitchCurve.h"
#include "core/TuningPresets.h"
#include <charconv>
#include <cmath>
#include <limits>
#include <numeric>
#include <set>

namespace cw {
namespace {
constexpr double octave = 1200., fitCents = .35;
double wrap(double cents) { return cents - octave * std::floor(cents / octave); }

void collectPitches(std::vector<double> &values, const Note &note, double referenceHz,
                    std::span<const Pattern::MasterPitchEvent *const> bends) {
    const double base=hzToCents(note.pitch.hz(referenceHz),referenceHz)+900.;
    if (!adaptiveCurve(note) && note.pitchCurve.empty() && note.glideCents==0 && bends.empty()) {
        values.push_back(wrap(base));
        return;
    }
    // Between successive events pitch is linear. Only sustained plateaux identify a degree.
    const double start=note.start.value(), duration=note.duration.value();
    std::vector<double> edges{0.,duration};
    auto edge=[&](double x) { if (x>0 && x<duration) edges.push_back(x); };
    if (note.glideCents!=0) edge(note.glideBeats);
    for (const auto &point : note.pitchCurve) edge(point.at.value());
    if(const auto *curve=adaptiveCurve(note))for(const auto &point:*curve)edge(point.at.value());
    auto bend=std::upper_bound(bends.begin(),bends.end(),start,
        [](double beat,const auto *point){return beat<point->at.value();});
    for (;bend!=bends.end() && (*bend)->at.value()<start+duration;++bend) edge((*bend)->at.value()-start);
    std::ranges::sort(edges);
    for (std::size_t i=1;i<edges.size();++i) {
        const double length=edges[i]-edges[i-1];
        if (length<std::min(.125,duration*.25)) continue;
        const double a=soundingPitchOffset(note,edges[i-1]+length*.25,bends);
        const double b=soundingPitchOffset(note,edges[i-1]+length*.75,bends);
        if (std::abs(a-b)<.001) values.push_back(wrap(base+(a+b)*.5));
    }
}

std::vector<double> pitchClasses(const Document &doc, std::span<const Pattern> parts) {
    std::set<std::string_view> drums;
    for (const auto &ch : doc.channels) if (isPercussion(ch)) drums.insert(ch.id);
    std::vector<double> values;
    for (const auto &part : parts) {
        std::map<std::pair<std::string_view,unsigned>,std::vector<const Pattern::MasterPitchEvent*>> lanes;
        for (const auto &event : part.masterPitch) lanes[{event.channelId,event.midiChannel}].push_back(&event);
        for (auto &[id,events] : lanes)
            std::ranges::stable_sort(events,{},[](const auto *e){return e->at.value();});
        for (const auto &note : part.notes) {
            if (note.muted || note.velocity<=0 || drums.contains(note.channelId)) continue;
            const auto lane=lanes.find({note.channelId,note.midiChannel});
            collectPitches(values,note,doc.referenceHz,lane==lanes.end() ?
                std::span<const Pattern::MasterPitchEvent *const>{} : std::span(lane->second));
        }
    }
    // Use distinct classes so an ostinato cannot outvote the few notes that distinguish two tunings.
    std::ranges::sort(values);
    std::vector<double> pcs;
    for (std::size_t i=0; i<values.size();) {
        const double first=values[i++];
        double last=first;
        while (i<values.size() && values[i]-first<.08) last=values[i++];
        pcs.push_back((first+last)*.5);
    }
    if (pcs.size()>1 && pcs.front()+octave-pcs.back()<.08) {
        pcs.front()=std::remainder((pcs.front()+pcs.back()-octave)*.5,octave);
        pcs.pop_back();
    }
    return pcs;
}

struct Hints {
    std::set<int> edos;
    std::vector<TuningScale> ratios;
    bool adaptive=false;
};
Hints readHints(const ImportedMidi &midi, int chosen) {
    Hints hints;
    for (std::size_t t=0;t<midi.tracks.size();++t) {
        const auto &track=midi.tracks[t];
        if (chosen && int(t+1)!=chosen && !track.notes.empty()) continue;
        auto text=track.tuningText;
        for (char &c:text) if (c>='A' && c<='Z') c=char(c-'A'+'a');
        hints.adaptive |= text.find("adaptive")!=text.npos;
        std::vector<std::string> series;
        double last=0;
        for (std::size_t i=0;i<text.size();) {
            if (text[i]<'0' || text[i]>'9') {++i;continue;}
            const char *start=text.data()+i, *end=text.data()+text.size();
            unsigned n=0;
            const auto number=std::from_chars(start,end,n);
            i=std::size_t(number.ptr-text.data());
            if (number.ec!=std::errc{} || n==0) {series.clear();last=0;continue;}
            const char *p=number.ptr;
            while (p!=end && (*p==' ' || *p=='-')) ++p;
            const auto suffix=std::string_view(p,std::size_t(end-p));
            if (n<=4096 && (suffix.starts_with("edo") || suffix.starts_with("tet") || suffix.starts_with("equal divisions")))
                hints.edos.insert(int(n));
            unsigned d=1;
            if (number.ptr!=end && *number.ptr=='/') {
                const auto denom=std::from_chars(number.ptr+1,end,d);
                i=std::size_t(denom.ptr-text.data());
                if (denom.ec!=std::errc{} || !d) {series.clear();last=0;continue;}
            } else if (n!=2) {series.clear();last=0;continue;}
            const double ratio=double(n)/d;
            if (ratio<=last || ratio<=1. || ratio>2. || series.size()>=128) {series.clear();last=0;}
            if (ratio<=1. || ratio>2.) continue;
            last=ratio;
            series.push_back(std::to_string(n)+"/"+std::to_string(d));
            if (ratio==2.) {
                if (series.size()>=3 && hints.ratios.size()<32 &&
                    std::ranges::none_of(hints.ratios,[&](const auto &s){return s.intervals==series;}))
                    hints.ratios.push_back({"just","Just intonation (MIDI ratios)",series});
                series.clear();last=0;
            }
        }
    }
    return hints;
}

std::optional<PatternPitchGrid> equalGrid(const std::vector<double> &pcs,int n) {
    const double step=octave/n;
    // Fit the phase too: a transposed instrument need not put C or A on its grid.
    // A standard two-semitone bend has a wire increment of about .0244 cents.
    const double limit=std::min({fitCents,step*.15,std::max(.025,step*.015)});
    double lo=0,hi=0;
    std::set<int> steps;
    for (double pc : pcs) {
        const double err=std::remainder(pc-pcs.front(),step);
        lo=std::min(lo,err); hi=std::max(hi,err);
        if (hi-lo>2*limit) return {};
        if (steps.size()<3) steps.insert(int(std::llround((pc-pcs.front())/step)+n)%n);
    }
    if (steps.size()<std::min<std::size_t>({3,pcs.size(),std::size_t(n)})) return {};
    double phase=std::remainder(pcs.front()+(lo+hi)*.5,step);
    if (std::abs(phase)<.02) phase=0.;
    return PatternPitchGrid{TuningScale{"edo",std::to_string(n)+"-EDO",{},phase-900.},n};
}

std::optional<PatternPitchGrid> matchScale(const std::vector<double> &pcs,TuningScale scale) {
    auto degrees=scaleCents(scale);
    degrees.pop_back();
    if (pcs.size()>degrees.size()) return {};
    auto error=[&](double origin) {
        double worst=0;
        for (double pc : pcs) {
            double smallest=octave;
            for (double degree : degrees) smallest=std::min(smallest,std::abs(std::remainder(pc-origin-degree,octave)));
            worst=std::max(worst,smallest);
            if (worst>fitCents) break;
        }
        return worst;
    };
    double origin=0, best=error(0);
    if (best>fitCents) {
        for (double degree : degrees) {
            const double trial=std::remainder(pcs.front()-degree,octave);
            const double e=error(trial);
            if (e<best) {best=e; origin=trial;}
        }
    }
    if (best>fitCents) return {};
    scale.rootCents=origin-900.;
    return PatternPitchGrid{std::move(scale),int(degrees.size())};
}

struct Ratio { double cents; int numerator, denominator; };
std::optional<PatternPitchGrid> measuredRatios(const std::vector<double> &pcs) {
    if (pcs.size()<3 || pcs.size()>24) return {};
    static const auto ratios=[] {
        std::vector<Ratio> entries;
        auto smooth=[](int n) {for (int p : {2,3,5,7,11,13}) while (n%p==0) n/=p; return n==1;};
        for (int d=1;d<=64;++d) for (int n=d+1;n<2*d;++n)
            if (std::gcd(n,d)==1 && smooth(n) && smooth(d))
                entries.push_back({octave*std::log2(double(n)/d),n,d});
        std::ranges::sort(entries,{},&Ratio::cents);
        return entries;
    }();
    std::optional<PatternPitchGrid> best;
    double bestCost=std::numeric_limits<double>::infinity();
    for (double root : pcs) {
        std::vector<Ratio> tones;
        double cost=0.;
        for (double pc : pcs) {
            if (pc==root) continue;
            const double interval=wrap(pc-root);
            const auto next=std::ranges::lower_bound(ratios,interval,{},&Ratio::cents);
            auto near=next;
            if (next!=ratios.begin() && (next==ratios.end() || interval-std::prev(next)->cents<next->cents-interval))
                near=std::prev(next);
            if (near==ratios.end() || std::abs(interval-near->cents)>fitCents) break;
            tones.push_back(*near);
            cost+=std::log2(double(near->numerator)*near->denominator);
        }
        if (tones.size()+1!=pcs.size() || cost>=bestCost) continue;
        TuningScale scale{"just","Just intonation (measured ratios)",{},std::remainder(root,octave)-900.};
        std::ranges::sort(tones,{},&Ratio::cents);
        for (const auto &r : tones) scale.intervals.push_back(std::to_string(r.numerator)+"/"+std::to_string(r.denominator));
        scale.intervals.emplace_back("2/1");
        best=PatternPitchGrid{std::move(scale),int(pcs.size())}; bestCost=cost;
        // A measured C serving as 1/1 provides a stable reference for the displayed ratios.
        if (std::abs(std::remainder(root,octave))<.02) break;
    }
    return best;
}
} // namespace

MidiTuningEstimate inferMidiTuning(const Document &doc,std::span<const Pattern> parts,const ImportedMidi &midi,int track) {
    const auto pcs=pitchClasses(doc,parts);
    if (pcs.empty()) return {};
    const auto hints=readHints(midi,track);
    if (pcs.size()>=2) {
        for (const auto &s : hints.ratios) if (auto grid=matchScale(pcs,s)) return {std::move(grid)};
        for (int n : hints.edos) if (auto grid=equalGrid(pcs,n)) return {std::move(grid)};
    }
    if (pcs.size()<3) return {};
    if (hints.adaptive) return {};
    // Rank small equal grids ahead of their multiples. Dense grids require more distinct
    // evidence; an explicitly declared division count can be verified up to the project limit.
    const int maxBlind=int(std::min<std::size_t>(4096,std::max<std::size_t>(72,pcs.size()*8)));
    for (int n=2;n<=maxBlind;++n) {
        if (auto grid=equalGrid(pcs,n)) return {std::move(grid)};
    }
    if (pcs.size()>=6 && pcs.size()<=12) {
        std::optional<PatternPitchGrid> only;
        bool ambiguous=false;
        for (const auto &p : tuningPresets()) {
            if (!p.midiInference) continue;
            if (auto grid=matchScale(pcs,p.scale)) {
                if (only) {ambiguous=true;break;}
                only=std::move(grid);
            }
        }
        if (only && !ambiguous) return {std::move(only)};
    }
    if (auto grid=measuredRatios(pcs)) return {std::move(grid)};
    // In a sparse high-division scale, two consecutive observed steps give a
    // separate estimate even when the complete scale is not played.
    if (pcs.size()>=4) {
        std::vector<double> gaps;
        for (std::size_t i=1;i<pcs.size();++i) gaps.push_back(pcs[i]-pcs[i-1]);
        gaps.push_back(pcs.front()+octave-pcs.back());
        std::ranges::sort(gaps);
        if (gaps[0]>.08 && gaps[1]-gaps[0]<.05) {
            const int n=int(std::llround(2*octave/(gaps[0]+gaps[1])));
            if (n>maxBlind && n<=4096) return {equalGrid(pcs,n)};
        }
    }
    return {};
}
} // namespace cw
