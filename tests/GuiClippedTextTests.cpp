// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>
using namespace cw::gui;
int main(int argc,char **argv){try{
    if(argc!=2)throw std::runtime_error("Font path required");
    Font font;font.load(argv[1]);ParallelRenderer parallel(4,0);
    if(!font.hasPitchSymbols())throw std::runtime_error("Missing music font");
    for(auto cp:{0xe260,0xe261,0xe262,0xe263,0xe264,0xe265,0xe266,0xee60,0xee61}) {
        const auto &symbol=font.glyph(cp,13);
        if(!symbol.w || !symbol.h || !(symbol.advance>0))throw std::runtime_error("Empty accidental");
    }
    unsigned cases=0;
    for(int size:{8,13,27,64})for(float phase:{0.f,.25f,.5f,.75f})
    for(float width:{0.f,1.25f,8.f,29.5f})for(float scale:{.5f,1.f,1.5f,2.f})for(int opacity:{91,255}){
        DrawList list;
        list.pushClip({5.25f,0,width,82});
        list.text(font,-18+phase,2,"j\xc3\x81\xcc\x81 C#4 +32 cents Db5 -49.99 cent 431.000 Hz \xe9\x9f\xb3\xe7\xbb\x87",rgba(195,227,152,opacity),size);
        list.text(font,8+phase,37,"jjf \x43\xee\xb9\xa1\xee\x89\xa2\x34\x20\x44\xee\xb9\xa0\xee\x89\xa4\x35 \xe4\xb8\xad\xe6\x96\x87 ABCDEFGHIJKLMNOPQRSTUVWXYZ",rgba(203,141,252,opacity),size,31.5f);
        list.popClip();
        Surface reference,actual;reference.resize(int(110*scale),int(85*scale));actual.resize(reference.width,reference.height);
        Renderer oracle(reference,false);oracle.clear(rgba(29,47,67));oracle.render(list,scale);
        Renderer fast(actual,true);fast.clear(rgba(29,47,67));fast.render(list,scale);
        if(actual.pixels!=reference.pixels)throw std::runtime_error("Clipped serial text differs from complete painter");
        // Do not let the complete oracle pre-warm a glyph omitted by the
        // parallel preparation pass: every comparison starts that pass cold.
        font.setGamma(1);
        const std::array<const DrawList*,1> layers{&list};parallel.render(actual,layers,scale,rgba(29,47,67));
        if(actual.pixels!=reference.pixels)throw std::runtime_error("Clipped parallel text differs from complete painter");
        ++cases;
    }
    for(int size:{8,13,64,256})for(unsigned phase=0;phase<4;++phase)
    for(unsigned cp:{unsigned('j'),unsigned('f'),unsigned('A'),0xc1u,0x301u,0x4e2du,0x7ec7u,0x10ffffu})
        if(font.glyph(cp,size,int(phase)).x0<font.minimumRasterBearing(size))throw std::runtime_error("Global font bound excludes a bitmap bearing");
    {
        DrawList labels;
        for(unsigned i=0;i<5000;++i){
            const float x=10+float(i%100)*18,y=10+float(i/100)*20;
            labels.pushClip({x,y,14,17});labels.text(font,x,y,"Db5 -49.99 cent 431.000 Hz",rgba(191,237,171),10);labels.popClip();
        }
        Surface reference,actual;reference.resize(1920,1080);actual.resize(1920,1080);
        std::vector<double> oldTimes,newTimes;
        auto paint=[&](bool optimized){
            auto &surface=optimized?actual:reference;Renderer painter(surface,optimized);painter.clear(rgba(29,47,67));
            const auto start=std::chrono::steady_clock::now();painter.render(labels);
            return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        };
        paint(false);paint(true);
        for(unsigned i=0;i<20;++i){
            if(i%2){oldTimes.push_back(paint(false));newTimes.push_back(paint(true));}
            else{newTimes.push_back(paint(true));oldTimes.push_back(paint(false));}
            if(actual.pixels!=reference.pixels)throw std::runtime_error("Dense label microbenchmark changed pixels");
        }
        std::sort(oldTimes.begin(),oldTimes.end());std::sort(newTimes.begin(),newTimes.end());
        std::cout<<"CLIPPED_TEXT_PAIRED fullP50Ms="<<oldTimes[10]<<" clippedP50Ms="<<newTimes[10]<<" fullP95Ms="<<oldTimes[18]<<" clippedP95Ms="<<newTimes[18]<<'\n';
    }
    std::cout<<"PASS "<<cases<<" full-painter/clipped serial/parallel pixel comparisons: negative bearings, combining marks, CJK, fractional clips, DPI, alpha and width limits\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
