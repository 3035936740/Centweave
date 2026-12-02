// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/Spectrum.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numbers>
#include <random>
#include <set>
using namespace cw;
static void check(bool yes,const char *message){if(!yes)throw std::runtime_error(message);}
static double cents(double a,double b){return std::abs(1200*std::log2(a/b));}
static void coverage(const HarmonicAnalysis &r,std::size_t count){
    std::set<std::size_t> used;
    for(const auto &g:r.groups)for(const auto &p:g.partials)check(p.peak<count && used.insert(p.peak).second,"A peak was duplicated or lost its source index");
    for(auto i:r.residual)check(i<count && used.insert(i).second,"Residual peak duplicated");
    check(used.size()==count,"Harmonic analysis silently dropped a peak");
}
static SampleAsset material(int rate,const std::vector<double> &roots,int first,int last,double noise,unsigned seed){
    SampleAsset sample;sample.sampleRate=rate;sample.stereo.resize(std::size_t(rate)*2);
    std::mt19937 random(seed);std::uniform_real_distribution<double> uniform(-1,1);
    for(int at=0;at<rate;++at){double value=noise*uniform(random);
        for(auto root:roots)for(int n=first;n<=last;++n)if(root*n<rate*.5)value+=.12/n*std::sin(2*std::numbers::pi*root*n*at/rate+.17*n);
        sample.stereo[at*2]=float(value);sample.stereo[at*2+1]=float(-.8*value);
    }return sample;
}
int main(int argc,char **argv){try{
    check(argc==2,"Output folder required");std::filesystem::create_directories(argv[1]);
    HarmonicSettings h;std::vector<SpectralPeak> exact;for(unsigned n=2;n<=8;++n)exact.push_back({431.25*n,-10.-2*n});
    auto missing=analyzeHarmonics(exact,h);coverage(missing,exact.size());check(missing.groups.size()==1 && missing.groups[0].confirmed && !missing.groups[0].observedFundamental && cents(missing.groups[0].hz,431.25)<1e-8,"Missing fundamental or subharmonic rejection failed");
    auto range=h;range.minimumHz=450;range.maximumHz=600;check(analyzeHarmonics(exact,range).groups.empty(),"Root range was ignored");
    auto empty=analyzeHarmonics({},h);check(empty.groups.empty() && empty.residual.empty(),"Empty spectrum fabricated a pitch");
    check(analyzeHarmonics(exact,h,-10).groups.empty(),"SNR gate did not reject sub-threshold peaks");
    auto wide=h;wide.toleranceCents=30;const std::vector<SpectralPeak> detuned{{431.25,-10},{862.5*std::exp2(18./1200),-10},{1293.75*std::exp2(-18./1200),-10}};
    check(analyzeHarmonics(detuned,wide).groups.front().confirmed,"Wide harmonic tolerance did not admit detuned partials");
    wide.toleranceCents=5;const auto narrow=analyzeHarmonics(detuned,wide);check(std::none_of(narrow.groups.begin(),narrow.groups.end(),[](const auto &g){return g.confirmed;}),"Narrow tolerance still accepted detuned family");
    for(unsigned change=0;change<5;++change){auto bad=h;if(change==0)bad.toleranceCents=NAN;if(change==1)bad.minimumHz=bad.maximumHz;if(change==2)bad.maximumPartial=33;if(change==3)bad.minimumMatches=1;if(change==4)bad.minimumSnrDb=-1;bool rejected=false;try{analyzeHarmonics(exact,bad);}catch(const std::invalid_argument &){rejected=true;}check(rejected,"Invalid harmonic settings accepted");}
    SpectrumSettings settings;settings.durationSeconds=1;settings.maxPeaks=64;settings.thresholdDb=-90;settings.harmonics=h;
    double maximum=0;unsigned cases=0;SpectrumResult saved;
    for(int rate:{44100,48000,96000})for(bool poly:{false,true})for(bool noisy:{false,true})for(bool absent:{false,true}){
        const std::vector<double> roots=poly?std::vector<double>{431.25,613.7}:std::vector<double>{431.25};
        const auto result=analyzeSpectrum(material(rate,roots,absent?2:1,8,noisy?.025:0,19),settings);
        coverage(result.harmonics,result.peaks.size());check(result.frameHarmonics.size()==result.times.size(),"Per-window harmonic groups missing");
        if(result.harmonics.groups.size()!=roots.size())for(const auto &g:result.harmonics.groups){std::cerr<<"GROUP rate="<<rate<<" poly="<<poly<<" noise="<<noisy<<" missing="<<absent<<" hz="<<g.hz<<" confirmed="<<g.confirmed;for(const auto &p:g.partials)std::cerr<<" partial="<<p.number<<":"<<result.peaks[p.peak].hz<<":"<<result.peaks[p.peak].db;std::cerr<<'\n';}
        check(result.harmonics.groups.size()==roots.size(),"Harmonic family count differs from resolved test sources");
        double error=0;for(auto root:roots){const auto g=std::min_element(result.harmonics.groups.begin(),result.harmonics.groups.end(),[&](const auto &a,const auto &b){return cents(a.hz,root)<cents(b.hz,root);});check(g!=result.harmonics.groups.end() && g->confirmed && g->observedFundamental!=absent,"Harmonic evidence or missing-root flag incorrect");error=std::max(error,cents(g->hz,root));}
        maximum=std::max(maximum,error);check(error<2,"Resolved harmonic fundamental error exceeds 2 cents");
        for(std::size_t i=0;i<result.frameHarmonics.size();++i)coverage(result.frameHarmonics[i],result.framePeaks[i].size());
        std::cout<<"HARMONIC_AUDIO rate="<<rate<<" poly="<<poly<<" noise="<<noisy<<" missing="<<absent<<" groups="<<result.harmonics.groups.size()<<" maxCents="<<error<<'\n';++cases;saved=result;
    }
    auto pure=analyzeSpectrum(material(48000,{431.25},1,1,0,1),settings);check(pure.harmonics.groups.size()==1 && !pure.harmonics.groups[0].confirmed && pure.harmonics.groups[0].observedFundamental,"Pure sinusoid falsely claimed harmonic confirmation");
    unsigned falseNoise=0;for(unsigned seed=0;seed<12;++seed){auto noise=analyzeSpectrum(material(48000,{},1,1,.1,seed),settings);falseNoise+=unsigned(!noise.harmonics.groups.empty());}check(falseNoise==0,"Broadband calibration noise fabricated a fundamental");
    // This ambiguous chord is mathematically identical to harmonics 2,3,4 of
    // 220 Hz. Report that limitation instead of claiming physical separation.
    auto ambiguous=analyzeHarmonics({{440,-12},{660,-14},{880,-16}},h);check(ambiguous.groups.size()==1 && !ambiguous.groups[0].observedFundamental && cents(ambiguous.groups[0].hz,220)<1e-8,"Ambiguous chord diagnostic changed");
    auto doc=demoDocument();std::vector<SpectralPeak> roots;for(const auto &g:saved.harmonics.groups)roots.push_back({g.hz,-12});doc.patterns.front().notes=spectralPeakNotes(roots,doc.channels.front().id);const auto path=std::filesystem::path(argv[1])/"fundamentals.cwv";saveProject(doc,path);check(loadProject(path)==doc,"Fundamental note import or project roundtrip changed pitch");
    std::cout<<"PASS harmonic analysis audioCases="<<cases<<" maxCents="<<maximum<<" noiseFalseGroups="<<falseNoise<<" noiseSeeds=12 ambiguousChord=220 exactHzProject=1\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
