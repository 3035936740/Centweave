// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AssetLibrary.h"
#include "core/Paths.h"
#include "core/Sf2Catalog.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <fstream>
#include <stdexcept>

using namespace cw;
namespace fs=std::filesystem;
static void check(bool ok,const char *message) {
    if(!ok)throw std::runtime_error(message);
}

int main(int argc,char **argv) try {
    check(argc==3 || (argc==4 && std::string_view(argv[3])=="--capture"),"Expected SoundFont and test folder [--capture]");
    const auto base=fs::absolute(argv[2]);
    const auto folder=base/"resources/soundfonts";
    fs::create_directories(folder);
    const auto file=folder/"Practice.SF3";
    fs::copy_file(argv[1],file,fs::copy_options::overwrite_existing);
    check(assetKind(argv[1])=="sf2" && assetKind(file)=="sf2","SoundFont extension");
    check(std::ranges::any_of(listAssets(folder),[&](const auto &e){return e.path==file;}),"missing from browser");
    const auto catalog=readSf2Catalog(file);
    check(!catalog.empty(),"no SF3 presets");
    auto doc=demoDocument();
    const auto index=assignAsset(doc,file,0);
    const auto &channel=doc.channels.at(index);
    check(channel.kind=="sf2" && channel.bank==catalog.front().bank && channel.preset==catalog.front().program,"wrong initial preset");
    saveProject(doc,base/"Practice.cwv",base);
    const auto saved=loadProject(base/"Practice.cwv").channels.at(index);
    check(saved.asset=="resources/soundfonts/Practice.SF3" && saved.kind==channel.kind &&
          saved.bank==channel.bank && saved.preset==channel.preset,"SF3 project round trip");
    auto synth=std::make_unique<Sf2Instrument>(base/saved.asset,48000,saved.bank,saved.preset);
    check(synth->noteOn(1,441.5,.8),"note on");
    float peak=0;
    for(int n=0;n<94;++n) {
        std::array<float,512> pcm{};
        synth->render(pcm.data(),256);
        for(float v:pcm) {
            check(std::isfinite(v),"invalid PCM");
            peak=std::max(peak,std::abs(v));
        }
    }
    check(peak>.0001f,"silent SF3");
    // Compare a reused receiver with one prepared directly at the new settings.
    Sf2ToneSettings tone;
    tone.values[7]=-3200;
    tone.values[8]=2;
    synth->silence();
    synth->requestTone(tone);
    auto reference=std::make_unique<Sf2Instrument>(base/saved.asset,48000,saved.bank,saved.preset,tone);
    check(synth->noteOn(2,441.5,.75) && reference->noteOn(2,441.5,.75),"retrigger");
    double error=0,signal=0,changed=0;
    for(int block=0;block<32;++block){
        if(block==16)synth->requestTone({});
        std::array<float,512> a{},b{};
        synth->render(a.data(),256);
        reference->render(b.data(),256);
        for(std::size_t i=0;i<a.size();++i){
            const double diff=a[i]-b[i];
            if(block<16){error+=diff*diff;signal+=b[i]*b[i];}
            else changed+=diff*diff;
        }
    }
    check(signal>0 && error<signal*1e-6,"reused SF3 differs from freshly configured tone");
    check(changed>1e-12,"resetting the filter had no effect on a held note");
    if(argc==4){
      std::ofstream capture(base/"pitch.f32",std::ios::binary);
      for(double hz:{110.,220.,415.,440.,441.5,550.,660.,880.,1760.,3520.}) {
        synth->silence();
        check(synth->noteOn(1,hz,.75),"pitch note");
        for(int i=0;i<375;++i){
            std::array<float,512> pcm{};
            synth->render(pcm.data(),256);
            capture.write(reinterpret_cast<const char *>(pcm.data()),sizeof(pcm));
        }
      }
      check(bool(capture),"pitch capture failed");
    }
    std::cout<<"PASS SF3 presets="<<catalog.size()<<" first="<<catalog.front().name<<" peak="<<peak<<"\n";
    return 0;
} catch(const std::exception &error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
