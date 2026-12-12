// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Canvas.h"
#include <iostream>
#include <stdexcept>
using namespace cw::gui;
int main(){try{
    unsigned cases=0;
    // These coordinates round to 31 on one path and just above 31 on the
    // other. A smaller cache reads past its last row under AddressSanitizer.
    for(bool clipped:{false,true}){
        DrawList list;
        list.pushClip(clipped?Rect{28,28,4,4}:Rect{0,0,40,40});
        list.circle({29.45f,29.45f},.55f,rgba(231,74,33));
        list.ring({29.45f,29.45f},.3f,rgba(45,175,81),.5f);
        Surface actual,expected;actual.resize(40,40);expected.resize(40,40);
        Renderer fast(actual),reference(expected,false);
        for(int pass=0;pass<2;++pass){
            fast.clear(rgba(0,0,0));reference.clear(rgba(0,0,0));
            fast.render(list,1);reference.render(list,1);
            if(actual.pixels!=expected.pixels)throw std::runtime_error("Fractional disc cache crossed a pixel boundary");
            ++cases;
        }
    }
    for(float scale:{.5f,1.f,1.25f,1.5f,2.f})for(float offset:{-4.25f,0.f,.125f,.75f,18.5f})for(int opacity:{83,117,255})for(float width:{3.f,7.25f,18.f,65.75f}){
        for(unsigned pass=0;pass<2;++pass){
            DrawList list;list.pushClip(pass?Rect{5.5f,3.5f,66.25f,41.25f}:Rect{-10,-10,110,85});
            for(float y:{-8.f,0.f,7.f,19.f,31.f}){
                const Rect r{offset,y,width,20};list.roundGradient(r,2,rgba(211,72,193,opacity),rgba(17,130,81,opacity));list.roundStroke(r,2,rgba(220,110,30,opacity));
                for(float radius:{.75f,2.f,3.5f,7.f}){list.circle({offset+12,y+8.5f},radius,rgba(93,204,51,opacity));list.ring({offset+22.25f,y+12},radius,rgba(52,107,219,opacity),1.25f);}
            }
            Surface actual,expected;actual.resize(int(96*scale),int(64*scale));expected.resize(actual.width,actual.height);
            Renderer fast(actual),reference(expected,false);fast.clear(rgba(47,68,91));reference.clear(rgba(47,68,91));fast.render(list,scale);reference.render(list,scale);
            if(actual.pixels!=expected.pixels){const auto at=std::mismatch(actual.pixels.begin(),actual.pixels.end(),expected.pixels.begin()).first-actual.pixels.begin();std::cerr<<"scale="<<scale<<" x="<<offset<<" width="<<width<<" opacity="<<opacity<<" clipped="<<pass<<" pixel="<<at%actual.width<<","<<at/actual.width<<'\n';throw std::runtime_error("Cached shape changed reference pixels");}
            ++cases;
        }
    }
    // More distinct paints than either bounded cache can retain. Reversed
    // painter order and a second pass exercise replacement, not only warm hits.
    for(float scale:{1.f,1.5f,2.f})for(bool reverse:{false,true}){
        DrawList list;list.pushClip({3.5f,4.25f,1820.25f,1030.5f});
        for(unsigned n=0;n<4096;++n){
            const auto i=reverse?4095-n:n;
            const float x=-2.25f+float(i%100)*17.33f,y=20+float(i/100)*20;
            const int a=i%3==0?83:i%3==1?117:255;
            const Rect r{x,y,7+float(i%19)*.125f,10};
            list.roundGradient(r,2,rgba(i%251,72,193,a),rgba(17,i%241,81,a));
            list.roundStroke(r,2,rgba(220,110,i%239,a));
            list.circle({x+1,y+12.5f},3.5f,rgba(93,i%233,51,a));
        }
        Surface actual,expected;actual.resize(int(1920*scale),int(1080*scale));expected.resize(actual.width,actual.height);
        for(unsigned pass=0;pass<2;++pass){
            Renderer fast(actual),reference(expected,false);fast.clear(rgba(47,68,91));reference.clear(rgba(47,68,91));fast.render(list,scale);reference.render(list,scale);
            if(actual.pixels!=expected.pixels)throw std::runtime_error("Evicted paint cache changed reference pixels");
        }
        ++cases;
    }

    // Mixed fill/border alpha over nonuniform destination pixels catches
    // accidentally treating a partially covered paint as destination-free.
    for(float scale:{1.f,1.5f,2.f})for(int fillAlpha:{83,117,255})for(int edgeAlpha:{83,117,255}){
        DrawList list;list.pushClip({1.25f,2.5f,83.75f,53.25f});
        for(float x:{-2.25f,17.125f,45.75f}){const Rect r{x,10,29.25f,20};list.roundGradient(r,2,rgba(211,72,193,fillAlpha),rgba(17,130,81,fillAlpha));list.roundStroke(r,2,rgba(220,110,30,edgeAlpha));}
        Surface actual,expected;actual.resize(int(96*scale),int(64*scale));expected.resize(actual.width,actual.height);
        for(std::size_t i=0;i<actual.pixels.size();++i)actual.pixels[i]=expected.pixels[i]=(i+i/actual.width)%2?rgba(19,91,73):rgba(221,47,131);
        Renderer fast(actual),reference(expected,false);fast.render(list,scale);reference.render(list,scale);
        if(actual.pixels!=expected.pixels)throw std::runtime_error("Precomposed mixed-alpha paint changed destination pixels");
        ++cases;
    }
    std::cout<<"PASS "<<cases<<" cached/reference pixel comparisons: Y translation, negative/fractional coordinates, clip changes, colors, rings, circles, mixed alpha and DPI\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
