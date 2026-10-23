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
        struct Candidate {double distance;std::size_t track,peak;};std::vector<Candidate> candidates;
        for(auto index:active)for(std::size_t peak=0;peak<peaks.size();++peak){const auto distance=std::abs(1200*(std::log2(peaks[peak].hz)-std::log2(working[index].track.points.back().hz)));if(distance<=s.toleranceCents)candidates.push_back({distance,index,peak});}
        std::sort(candidates.begin(),candidates.end(),[](const auto &a,const auto &b){if(a.distance!=b.distance)return a.distance<b.distance;if(a.track!=b.track)return a.track<b.track;return a.peak<b.peak;});
        std::vector<bool> assigned(peaks.size()),used(working.size());const auto seconds=std::clamp(stamp-origin+half,0.,r.analyzedSeconds);
        for(const auto &candidate:candidates)if(!assigned[candidate.peak] && !used[candidate.track]){working[candidate.track].track.points.push_back({seconds,peaks[candidate.peak].hz,peaks[candidate.peak].db});working[candidate.track].last=frame;assigned[candidate.peak]=true;used[candidate.track]=true;}
        for(std::size_t peak=0;peak<peaks.size();++peak)if(!assigned[peak]){if(working.size()>=s.maxTracks)throw std::runtime_error("Spectral track capacity reached");working.push_back({SpectralTrack{0,0,{{seconds,peaks[peak].hz,peaks[peak].db}}},frame,frame});active.push_back(working.size()-1);}
    }
    std::vector<SpectralTrack> tracks;
    for(auto &item:working)if(item.track.points.size()>=s.minFrames){item.track.startSeconds=item.first==0?0:std::max(0.,r.times[item.first]-origin+half-step*.5);item.track.endSeconds=item.last+1==r.times.size()?r.analyzedSeconds:std::min(r.analyzedSeconds,r.times[item.last]-origin+half+step*.5);if(item.track.endSeconds>item.track.startSeconds)tracks.push_back(std::move(item.track));}
    std::sort(tracks.begin(),tracks.end(),[](const auto &a,const auto &b){if(a.startSeconds!=b.startSeconds)return a.startSeconds<b.startSeconds;return a.points.front().hz<b.points.front().hz;});return tracks;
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
