// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/Spectrum.h"
#include "core/NoteCurveEdit.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace cw {
std::vector<SpectralTrack> trackSpectralPeaks(const SpectrumResult &r,const SpectralTrackingSettings &s){
    if(!std::isfinite(s.toleranceCents) || s.toleranceCents<=0 || s.toleranceCents>1200 || s.maxGapFrames>16 || !s.minFrames || s.minFrames>256 || !s.maxTracks || s.maxTracks>8192 || r.times.empty() || r.times.size()>256 || r.framePeaks.size()!=r.times.size() || r.sampleRate<8000 || r.sampleRate>384000 || r.fftSize<256 || r.fftSize>65536 || (r.fftSize&(r.fftSize-1)) || !r.hop || r.hop>r.fftSize || !std::isfinite(r.analyzedSeconds) || r.analyzedSeconds<=0 || r.analyzedSeconds>600)
        throw std::invalid_argument("Invalid spectral tracking settings or frames");
    const auto step=double(r.hop)/r.sampleRate,half=double(r.fftSize)/(2*r.sampleRate),origin=r.times.front();
    if(!std::isfinite(origin) || origin<0)throw std::invalid_argument("Invalid spectral frame timestamp");
    struct Working {SpectralTrack track;std::size_t first=0,last=0;};std::vector<Working> working;std::vector<std::size_t> active;
    for(std::size_t frame=0;frame<r.times.size();++frame){
        const auto stamp=r.times[frame];if(!std::isfinite(stamp) || (frame && std::abs(stamp-r.times[frame-1]-step)>1e-8) || stamp-origin>=r.analyzedSeconds)throw std::invalid_argument("Invalid spectral frame ordering");
        const auto &peaks=r.framePeaks[frame];if(peaks.size()>128)throw std::invalid_argument("Too many spectral frame peaks");
        for(const auto &peak:peaks)if(!std::isfinite(peak.hz) || peak.hz<=0 || peak.hz>r.sampleRate*.5 || !std::isfinite(peak.db))throw std::invalid_argument("Invalid spectral frame peak");
        active.erase(std::remove_if(active.begin(),active.end(),[&](auto index){return frame-working[index].last>s.maxGapFrames+1;}),active.end());
        // Rectangular Hungarian assignment: each observed peak chooses an
        // existing track or an unmatched column. A large unmatched penalty
        // maximizes valid continuations before minimizing motion/level cost.
        const auto rows=peaks.size(),columns=active.size()+rows;
        std::vector<double> costs(rows*columns,1e9);
        for(std::size_t peak=0;peak<rows;++peak){
            const double pitch=1200*std::log2(peaks[peak].hz);
            for(std::size_t j=0;j<active.size();++j){const auto &w=working[active[j]];const auto &points=w.track.points;const auto &last=points.back();
                const auto age=double(frame-w.last);const auto lastPitch=1200*std::log2(last.hz);double predicted=lastPitch;
                if(s.predictMotion && points.size()>1 && last.seconds>points[points.size()-2].seconds){const auto &previous=points[points.size()-2];
                    const auto velocity=std::clamp((lastPitch-1200*std::log2(previous.hz))/(last.seconds-previous.seconds)*step,-s.toleranceCents,s.toleranceCents);
                    predicted+=velocity*age;
                }
                const auto distance=std::abs(pitch-predicted);
                if(distance<=s.toleranceCents && std::abs(pitch-lastPitch)<=s.toleranceCents*age*2)
                    costs[peak*columns+j]=distance/s.toleranceCents+.1*std::min(1.,std::abs(peaks[peak].db-last.db)/60);
            }
            for(std::size_t j=active.size();j<columns;++j)costs[peak*columns+j]=1000;
        }
        std::vector<double> u(rows+1),v(columns+1);std::vector<std::size_t> owner(columns+1),way(columns+1);
        for(std::size_t i=1;i<=rows;++i){
            owner[0]=i;std::size_t current=0;std::vector<double> minimum(columns+1,1e12);std::vector<bool> visited(columns+1);
            do{visited[current]=true;const auto row=owner[current];double delta=1e12;std::size_t next=0;
                for(std::size_t j=1;j<=columns;++j)if(!visited[j]){const auto cost=costs[(row-1)*columns+j-1]-u[row]-v[j];if(cost<minimum[j]){minimum[j]=cost;way[j]=current;}if(minimum[j]<delta){delta=minimum[j];next=j;}}
                for(std::size_t j=0;j<=columns;++j)if(visited[j]){u[owner[j]]+=delta;v[j]-=delta;}else minimum[j]-=delta;
                current=next;
            }while(owner[current]);
            do{const auto previous=way[current];owner[current]=owner[previous];current=previous;}while(current);
        }
        std::vector<bool> assigned(peaks.size());const auto seconds=std::clamp(stamp-origin+half,0.,r.analyzedSeconds);
        for(std::size_t j=1;j<=active.size();++j)if(owner[j] && costs[(owner[j]-1)*columns+j-1]<1000){const auto peak=owner[j]-1;auto &track=working[active[j-1]];track.track.points.push_back({seconds,peaks[peak].hz,peaks[peak].db});track.last=frame;assigned[peak]=true;}
        for(std::size_t peak=0;peak<peaks.size();++peak)if(!assigned[peak]){if(working.size()>=s.maxTracks)throw std::runtime_error("Spectral track capacity reached");working.push_back({SpectralTrack{0,0,{{seconds,peaks[peak].hz,peaks[peak].db}}},frame,frame});active.push_back(working.size()-1);}
    }
    std::vector<SpectralTrack> tracks;
    for(auto &item:working)if(item.track.points.size()>=s.minFrames){item.track.startSeconds=item.first==0?0:std::max(0.,r.times[item.first]-origin+half-step*.5);item.track.endSeconds=item.last+1==r.times.size()?r.analyzedSeconds:std::min(r.analyzedSeconds,r.times[item.last]-origin+half+step*.5);if(item.track.endSeconds>item.track.startSeconds)tracks.push_back(std::move(item.track));}
    std::sort(tracks.begin(),tracks.end(),[](const auto &a,const auto &b){if(a.startSeconds!=b.startSeconds)return a.startSeconds<b.startSeconds;return a.points.front().hz<b.points.front().hz;});return tracks;
}
std::vector<SpectralTrack> trackFundamentals(const SpectrumResult &r,const SpectralTrackingSettings &settings,const HarmonicSettings &harmonics){
    validateHarmonicSettings(harmonics);
    if(r.frameHarmonics.size()!=r.times.size() || r.framePeaks.size()!=r.times.size())throw std::invalid_argument("Missing per-frame harmonic analysis");
    SpectrumResult roots;roots.sampleRate=r.sampleRate;roots.fftSize=r.fftSize;roots.hop=r.hop;roots.times=r.times;roots.analyzedSeconds=r.analyzedSeconds;
    struct Prior {double hz=0,previousHz=0;std::size_t frame=0,previousFrame=0;};std::vector<Prior> priors;
    for(std::size_t frame=0;frame<r.times.size();++frame){std::vector<SpectralPeak> peaks;std::vector<bool> claimed(r.framePeaks[frame].size());
        const auto &analysis=r.frameHarmonics[frame];
        auto add=[&](const HarmonicGroup &group){double db=-180;if(group.partials.empty())throw std::invalid_argument("Harmonic group has no supporting peaks");
            for(const auto &partial:group.partials){if(partial.peak>=claimed.size())throw std::invalid_argument("Invalid harmonic source index");claimed[partial.peak]=true;db=std::max(db,r.framePeaks[frame][partial.peak].db);}
            peaks.push_back({group.hz,db});
        };
        priors.erase(std::remove_if(priors.begin(),priors.end(),[&](const auto &prior){return frame-prior.frame>settings.maxGapFrames+1;}),priors.end());
        for(auto &prior:priors){if(peaks.size()>=std::size_t(harmonics.maximumGroups))break;double predicted=prior.hz;
            if(settings.predictMotion && prior.frame>prior.previousFrame){const auto velocity=std::clamp(1200*std::log2(prior.hz/prior.previousHz)/double(prior.frame-prior.previousFrame),-settings.toleranceCents,settings.toleranceCents);predicted*=std::exp2(velocity*double(frame-prior.frame)/1200);}
            auto local=harmonics;local.minimumHz=std::max(harmonics.minimumHz,predicted*std::exp2(-settings.toleranceCents/1200));local.maximumHz=std::min(harmonics.maximumHz,predicted*std::exp2(settings.toleranceCents/1200));local.maximumGroups=1;
            if(local.minimumHz>=local.maximumHz)continue;
            const auto candidates=analyzeHarmonics(r.framePeaks[frame],local,analysis.noiseFloorDb);
            if(candidates.groups.empty())continue;
            auto group=candidates.groups.front();
            // Overlapping partials can pull a power-weighted estimate toward
            // the other source. A median of independent harmonic root
            // estimates keeps the continuation anchored to its clean partials.
            if(group.confirmed){std::vector<double> estimates;for(const auto &p:group.partials)estimates.push_back(std::log2(r.framePeaks[frame][p.peak].hz/p.number));std::sort(estimates.begin(),estimates.end());
                const auto middle=estimates.size()/2;group.hz=std::exp2(estimates.size()%2?estimates[middle]:(estimates[middle-1]+estimates[middle])*.5);
                if(group.hz<local.minimumHz || group.hz>local.maximumHz)continue;
                for(auto &p:group.partials)p.errorCents=1200*std::log2(r.framePeaks[frame][p.peak].hz/(group.hz*p.number));
                group.partials.erase(std::remove_if(group.partials.begin(),group.partials.end(),[&](const auto &p){return std::abs(p.errorCents)>harmonics.toleranceCents;}),group.partials.end());
                if(group.partials.size()<std::size_t(harmonics.minimumMatches))continue;
            }
            if(std::any_of(peaks.begin(),peaks.end(),[&](const auto &p){return std::abs(1200*std::log2(p.hz/group.hz))<2;}))continue;
            add(group);prior.previousHz=prior.hz;prior.previousFrame=prior.frame;prior.hz=group.hz;prior.frame=frame;
        }
        for(const auto &group:analysis.groups){
            if(std::any_of(peaks.begin(),peaks.end(),[&](const auto &p){return std::abs(1200*std::log2(p.hz/group.hz))<=settings.toleranceCents;}))continue;
            // An unresolved shoulder beside an established partial is not
            // sufficient evidence to start another physical voice. Retain it
            // in the raw peak/frame analysis rather than duplicate a harmonic.
            if(!group.confirmed && std::any_of(peaks.begin(),peaks.end(),[&](const auto &p){const auto order=std::floor(group.hz/p.hz+.5);return order>=2 && order<=harmonics.maximumPartial && std::abs(group.hz-order*p.hz)<=3.*r.sampleRate/r.fftSize;}))continue;
            unsigned novel=0;for(const auto &partial:group.partials){if(partial.peak>=claimed.size())throw std::invalid_argument("Invalid harmonic source index");novel+=!claimed[partial.peak];}
            if(novel<unsigned(group.confirmed?harmonics.minimumMatches:1))continue;
            if(peaks.size()>=std::size_t(harmonics.maximumGroups))break;
            add(group);priors.push_back({group.hz,group.hz,frame,frame});
        }
        roots.framePeaks.push_back(std::move(peaks));
    }
    auto tracks=trackSpectralPeaks(roots,settings);
    if(settings.correctInitialOctave){
        // Retrospective correction is limited to an unobserved, short opening
        // alias adjoining a stable later track. Actual observed octave attacks
        // are never corrected. Raw frame/peak results remain untouched.
        bool changed=false;const auto half=double(r.fftSize)/(2*r.sampleRate),step=double(r.hop)/r.sampleRate;
        for(const auto &early:tracks){if(early.startSeconds!=0 || early.points.size()>8 || early.endSeconds>.15)continue;
            bool inferred=true;
            for(const auto &point:early.points){const auto index=std::size_t(std::clamp(std::llround((point.seconds-half)/step),0ll,static_cast<long long>(r.times.size()-1)));bool evidence=false;
                for(const auto &group:r.frameHarmonics[index].groups)if(std::abs(1200*std::log2(group.hz/point.hz))<=settings.toleranceCents){evidence=true;if(group.observedFundamental)inferred=false;}
                if(!evidence)inferred=false;
            }
            if(!inferred)continue;
            for(const auto &later:tracks){if(later.startSeconds<early.endSeconds-1e-9 || later.startSeconds-early.endSeconds>step*(settings.maxGapFrames+1) || later.points.size()<=early.points.size())continue;
                double factor=0;for(double candidate:{.5,2.})if(std::abs(1200*std::log2(early.points.back().hz*candidate/later.points.front().hz))<=settings.toleranceCents)factor=candidate;
                if(!factor)continue;
                for(const auto &point:early.points){const auto index=std::size_t(std::clamp(std::llround((point.seconds-half)/step),0ll,static_cast<long long>(r.times.size()-1)));for(auto &peak:roots.framePeaks[index])if(std::abs(1200*std::log2(peak.hz/point.hz))<1e-6){peak.hz*=factor;changed=true;}}
                break;
            }
        }
        if(changed)tracks=trackSpectralPeaks(roots,settings);
    }
    return tracks;
}
std::vector<Note> spectralTrackNotes(const std::vector<SpectralTrack> &tracks,const std::string &channel,const TempoMap &tempo,double originBeat){
    if(channel.empty() || !std::isfinite(originBeat) || originBeat<0 || originBeat>1000000 || tracks.size()>8192)throw std::invalid_argument("Invalid spectral track note target");
    const auto origin=tempo.secondsAt(originBeat);std::vector<Note> notes;notes.reserve(tracks.size());
    for(const auto &track:tracks){
        if(track.points.empty() || track.points.size()>4096 || !std::isfinite(track.startSeconds) || !std::isfinite(track.endSeconds) || track.startSeconds<0 || track.endSeconds<=track.startSeconds || track.endSeconds>600)throw std::invalid_argument("Invalid spectral track duration");
        const auto start=tempo.beatAt(origin+track.startSeconds),end=tempo.beatAt(origin+track.endSeconds);Note note;note.id=newId();note.channelId=channel;note.start=Beat::fromDouble(start-originBeat);note.duration=Beat::fromDouble(end-start);note.pitch={PitchBinding::AbsoluteHz,track.points.front().hz,{}};
        if(!std::isfinite(note.pitch.value) || note.pitch.value<=0)throw std::invalid_argument("Invalid spectral track root");
        double last=-1,maximumDb=-180;insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat{},0);
        for(const auto &point:track.points){if(!std::isfinite(point.seconds) || point.seconds<=last || point.seconds<track.startSeconds || point.seconds>track.endSeconds || !std::isfinite(point.hz) || point.hz<=0 || !std::isfinite(point.db))throw std::invalid_argument("Invalid spectral track point");last=point.seconds;maximumDb=std::max(maximumDb,point.db);const auto relative=std::clamp(tempo.beatAt(origin+point.seconds)-start,0.,note.duration.value());const auto cents=1200*(std::log2(point.hz)-std::log2(note.pitch.value));if(!insertNoteCurvePoint(note,NoteCurveType::Pitch,Beat::fromDouble(relative),cents))throw std::invalid_argument("Spectral track exceeds pitch curve limits");}
        note.velocity=std::clamp(std::pow(10.,maximumDb/20),.05,1.);notes.push_back(std::move(note));
    }return notes;
}
}
