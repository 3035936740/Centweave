// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/Spectrum.h"
#include "core/NoteCurveEdit.h"
#include "core/NotePitchCurve.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <random>
using namespace cw;
static void check(bool yes,const char *message){if(!yes)throw std::runtime_error(message);}
static double hz(double cents){return 440*std::exp2(cents/1200);}
static double distance(double a,double b){return std::abs(1200*std::log2(a/b));}
static SpectrumResult frames(std::vector<std::vector<SpectralPeak>> peaks){SpectrumResult r;r.sampleRate=48000;r.fftSize=2048;r.hop=2400;r.analyzedSeconds=peaks.size()*.05;r.framePeaks=std::move(peaks);for(std::size_t i=0;i<r.framePeaks.size();++i)r.times.push_back(i*.05);r.fftSize=4096;return r;}
int main(int argc,char **argv){try{
    check(argc==2,"Output folder required");std::filesystem::create_directories(argv[1]);
    SpectralTrackingSettings s;
    auto adversarial=frames({{{hz(0),-10},{hz(60),-10}},{{hz(40),-10},{hz(110),-10}}});
    auto tracks=trackSpectralPeaks(adversarial,s);check(tracks.size()==2 && distance(tracks[0].points.back().hz,hz(40))<1e-8 && distance(tracks[1].points.back().hz,hz(110))<1e-8,"Global assignment lost a valid continuation to a greedy nearest pair");
    auto crossing=frames({{{hz(0),-10},{hz(180),-15}},{{hz(40),-10},{hz(140),-15}},{{hz(80),-10},{hz(100),-15}},{{hz(120),-10},{hz(60),-15}},{{hz(160),-10},{hz(20),-15}}});
    auto crossed=trackSpectralPeaks(crossing,s);check(crossed.size()==2 && crossed[0].points.size()==5 && crossed[1].points.size()==5 && distance(crossed[0].points.back().hz,hz(160))<1e-8 && distance(crossed[1].points.back().hz,hz(20))<1e-8,"Predictive tracks exchanged identities at a resolved crossing");
    auto gap=frames({{{431,-10}},{{435,-10}},{},{{443,-10}},{{447,-10}}});
    check(trackSpectralPeaks(gap,s).size()==1,"Short missing frame split a coherent trajectory");s.maxGapFrames=0;check(trackSpectralPeaks(gap,s).size()==2,"Gap limit did not split observations");s.maxGapFrames=1;
    auto cap=s;cap.maxTracks=1;bool rejected=false;try{trackSpectralPeaks(adversarial,cap);}catch(const std::runtime_error &){rejected=true;}check(rejected,"Track capacity silently lost observations");
    auto doc=demoDocument();doc.tempo={{newId(),Beat(1),70,true},{newId(),Beat(4),150,false}};const TempoMap tempo(doc);
    auto notes=spectralTrackNotes(crossed,doc.channels[0].id,tempo,1);check(notes.size()==2 && notes[0].pitchCurve.size()>=5,"Voice import lost pitch trajectories");
    for(std::size_t voice=0;voice<crossed.size();++voice)for(const auto &point:crossed[voice].points){const auto at=tempo.beatAt(tempo.secondsAt(1)+point.seconds)-1-notes[voice].start.value();check(distance(notes[voice].pitch.value*std::exp2(notePitchCurveAt(notes[voice],at)/1200),point.hz)<.001,"Tempo mapping or imported pitch curve changed frequency");}
    doc.patterns[0].notes=notes;saveProject(doc,std::filesystem::path(argv[1])/"voice-trajectories.cwv");check(loadProject(std::filesystem::path(argv[1])/"voice-trajectories.cwv")==doc,"Polyphonic trajectory project roundtrip failed");
    double maximum=0;unsigned cases=0;
    for(int rate:{44100,48000,96000})for(bool noisy:{false,true})for(bool absent:{false,true}){
        SampleAsset sample;sample.sampleRate=rate;sample.stereo.resize(std::size_t(rate)*2);std::mt19937 random(34);std::uniform_real_distribution<double> noise(-.015,.015);
        for(int at=0;at<rate;++at){const double t=double(at)/rate;double value=noisy?noise(random):0;
            for(unsigned voice=0;voice<2;++voice){const double start=voice?701:431,slope=voice?-41:39;for(unsigned n=absent?2:1;n<=7;++n)value+=.1/n*std::sin(2*std::numbers::pi*n*(start*t+.5*slope*t*t)+.11*n);}
            sample.stereo[at*2]=float(value);sample.stereo[at*2+1]=float(-.7*value);
        }
        SpectrumSettings settings;settings.fftSize=4096;settings.hop=1024;settings.thresholdDb=-65;settings.maxPeaks=64;settings.tracking.minFrames=4;settings.tracking.maxGapFrames=2;
        const auto result=analyzeSpectrum(sample,settings);
        if(rate==96000 && !noisy && absent){auto rawSettings=settings;rawSettings.tracking.correctInitialOctave=false;const auto uncorrected=analyzeSpectrum(sample,rawSettings);check(uncorrected.fundamentalTracks.size()==3 && uncorrected.fundamentalTracks.front().points.front().hz<300,"Disabling opening octave correction did not preserve the original interpretation");}
        if(result.fundamentalTracks.size()!=2){std::cerr<<"VOICE_DETAIL rate="<<rate<<" noise="<<noisy<<" missing="<<absent<<" tracks="<<result.fundamentalTracks.size()<<'\n';for(const auto &track:result.fundamentalTracks)std::cerr<<"TRACK hz="<<track.points.front().hz<<" last="<<track.points.back().hz<<" points="<<track.points.size()<<" start="<<track.startSeconds<<" end="<<track.endSeconds<<'\n';}
        check(result.fundamentalTracks.size()==2,"Audio harmonic trajectories split or fabricated a persistent voice");double error=0;const bool reverse=result.fundamentalTracks[0].points.front().hz>result.fundamentalTracks[1].points.front().hz;
        for(unsigned voice=0;voice<2;++voice){const auto &track=result.fundamentalTracks[reverse?1-voice:voice];check(track.points.size()>=result.times.size()*.75,"Audio trajectory lost too many resolved windows");for(const auto &point:track.points){if(point.seconds>.93)continue;const double expected=(voice?701:431)+(voice?-41:39)*point.seconds;error=std::max(error,distance(point.hz,expected));}}
        if(error>=8)for(unsigned v=0;v<2;++v)for(const auto &p:result.fundamentalTracks[reverse?1-v:v].points){const auto expected=(v?701:431)+(v?-41:39)*p.seconds;if(p.seconds<=.93 && distance(p.hz,expected)>=8)std::cerr<<"VOICE_ERROR rate="<<rate<<" noise="<<noisy<<" missing="<<absent<<" voice="<<v<<" time="<<p.seconds<<" hz="<<p.hz<<" expected="<<expected<<" cents="<<distance(p.hz,expected)<<'\n';}
        maximum=std::max(maximum,error);check(error<8,"Polyphonic chirp trajectory error exceeds 8 cents");
        std::cout<<"SPECTRAL_VOICES rate="<<rate<<" noise="<<noisy<<" missing="<<absent<<" voices=2 maxCents="<<error<<'\n';++cases;
    }
    std::cout<<"PASS spectral voices audioCases="<<cases<<" maxCents="<<maximum<<" globalAssignment=1 crossingIdentity=1 gapPolicy=1 tempoCurveRoundtrip=1\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
