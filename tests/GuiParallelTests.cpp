#include <chrono>
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include <array>
#include <bit>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace cw::gui;
int main(int argc,char **argv){try{
    if(argc!=2)throw std::runtime_error("Font path required");Font font;font.load(argv[1]);
    {
        // Changes in every recorded field and payload must invalidate the
        // frame hash. Do not depend on raw struct layout or old hash values.
        DrawCmd command;command.clip={0,0,180,110};command.rect={1,2,30,40};
        auto hash=[](const DrawCmd &c){DrawList list;list.insertAt(0,c);return list.hash();};
        const auto baseline=hash(command);
        auto changed=[&](auto edit){auto copy=command;edit(copy);if(hash(copy)==baseline)throw std::runtime_error("Draw command change was invisible to frame hash");};
        changed([](auto &c){c.type=DrawCmd::Gradient;});changed([](auto &c){++c.fontSize;});
        changed([](auto &c){++c.align;});
        for(unsigned bit=0;bit<16;++bit)changed([&](auto &c){c.fontSize^=std::uint16_t(1u<<bit);});
        for(unsigned bit=0;bit<8;++bit){changed([&](auto &c){c.type=DrawCmd::Type(std::uint8_t(c.type)^(1u<<bit));});changed([&](auto &c){c.align^=std::uint8_t(1u<<bit);});}
        for(auto member:{&DrawCmd::clip,&DrawCmd::rect})for(unsigned axis=0;axis<4;++axis)
            changed([&](auto &c){auto &r=c.*member;switch(axis){case 0:r.x+=.125f;break;case 1:r.y+=.125f;break;case 2:r.w+=.125f;break;case 3:r.h+=.125f;break;}});
        for(auto member:{&DrawCmd::p0,&DrawCmd::p1,&DrawCmd::p2,&DrawCmd::p3,&DrawCmd::p4,&DrawCmd::p5})changed([&](auto &c){c.*member=.125f;});
        for(auto member:{&DrawCmd::c0,&DrawCmd::c1,&DrawCmd::offset,&DrawCmd::count})
            for(unsigned bit=0;bit<32;++bit)changed([&](auto &c){c.*member^=std::uint32_t(1)<<bit;});
        for(unsigned length=0;length<33;++length){
            std::string text(length,'a');DrawList original;original.text(font,0,0,text,rgba(255,255,255),12);
            for(unsigned byte=0;byte<length;++byte){auto edited=text;edited[byte]='b';DrawList other;other.text(font,0,0,edited,rgba(255,255,255),12);if(original.hash()==other.hash())throw std::runtime_error("Text payload edit missed by frame hash");}
            const auto saved=original.hash();original.clear();original.text(font,0,0,text,rgba(255,255,255),12);if(saved!=original.hash())throw std::runtime_error("Equivalent frame hash unstable after clear");
        }
        for(unsigned byte=0;byte<33;++byte){
            std::array<std::uint8_t,33> data{};DrawList a,b;a.mask({0,0,33,1},data.data(),33,1,rgba(255,255,255));data[byte]=1;b.mask({0,0,33,1},data.data(),33,1,rgba(255,255,255));if(a.hash()==b.hash())throw std::runtime_error("Mask payload edit missed by frame hash");
        }
        DrawList first,second;auto alternate=command;alternate.c0=rgba(255,0,0);first.insertAt(0,command);first.insertAt(1,alternate);second.insertAt(0,alternate);second.insertAt(1,command);if(first.hash()==second.hash())throw std::runtime_error("Painter order missed by frame hash");
    }
    {
        DrawList list;for(int i=0;i<5000;++i){list.roundFill({float(i%100),float(i/100),8,2},2,rgba(i%256,127,181));list.text(font,float(i%100),float(i/100),"C#4 +32 cents",rgba(211,221,231),12);}
        auto legacy=[&]{std::uint64_t h=1469598103934665603ull;
            auto bytes=[&](const void *data,std::size_t n){const auto *p=static_cast<const unsigned char*>(data);for(std::size_t i=0;i<n;++i){h^=p[i];h*=1099511628211ull;}};
            auto value=[&](const auto &v){bytes(&v,sizeof(v));};
            for(const auto &c:list.commands()){value(c.type);value(c.fontSize);for(float v:{c.clip.x,c.clip.y,c.clip.w,c.clip.h,c.rect.x,c.rect.y,c.rect.w,c.rect.h,c.p0,c.p1,c.p2,c.p3,c.p4,c.p5})value(v);value(c.c0);value(c.c1);value(c.offset);value(c.count);}
            bytes(list.textData().data(),list.textData().size());for(const auto &p:list.points()){value(p.x);value(p.y);}bytes(list.bytes().data(),list.bytes().size());bytes(list.pixels().data(),list.pixels().size()*sizeof(std::uint32_t));return h;
        };
        std::vector<double> oldTimes,newTimes;volatile std::uint64_t sink=0;
        auto measure=[&](auto hash){const auto start=std::chrono::steady_clock::now();sink=hash();return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();};
        for(unsigned i=0;i<80;++i){if(i%2){oldTimes.push_back(measure(legacy));newTimes.push_back(measure([&]{return list.hash();}));}else{newTimes.push_back(measure([&]{return list.hash();}));oldTimes.push_back(measure(legacy));}}
        std::sort(oldTimes.begin(),oldTimes.end());std::sort(newTimes.begin(),newTimes.end());
        std::cout<<"HASH_PAIRED oldP50Ms="<<oldTimes[40]<<" newP50Ms="<<newTimes[40]<<" oldP95Ms="<<oldTimes[75]<<" newP95Ms="<<newTimes[75]<<" checksum="<<sink<<'\n';
    }
    ParallelRenderer two(2,0),four(4,0);std::mt19937 random(57273);unsigned comparisons=0;
    for(unsigned scene=0;scene<40;++scene){
        if(scene%10==0)font.setGamma(scene%20?.85f:1.f); // Cold glyphs before shared reads.
        std::array<DrawList,3> lists;std::array<const DrawList*,3> order{&lists[0],&lists[1],&lists[2]};
        for(auto &list:lists){list.pushClip({-.5f,2.5f,174.75f,104.25f});
            for(unsigned i=0;i<60;++i){const Rect r{float(int(random()%180)-10)+.125f,float(int(random()%120)-8)+.5f,float(random()%55)+3,float(random()%30)+2};const auto c=rgba(random()%256,random()%256,random()%256,i%3?255:117);
                switch(i%13){case 0:list.fill(r,c);break;case 1:list.gradient(r,c,rgba(81,21,139,83));break;case 2:list.roundGradient(r,2,c,rgba(21,108,33));list.roundStroke(r,2,c);break;case 3:list.circle({r.x,r.y},3.5f,c);break;case 4:list.line({r.x,r.y},{r.right(),r.bottom()},c,2.5f);break;case 5:list.text(font,r.x,r.y,"jazz C#4 +20 cent",c,12);break;case 6:list.text(font,r.x,r.y,"\xe9\x9f\xb3\xe7\xbb\x87",c,15);break;case 7:list.triangle({r.x,r.y},{r.right(),r.y},{r.x,r.bottom()},c);break;case 8:list.ring({r.x,r.y},7,c,1.5f);break;case 9:list.arc({r.x,r.y},11,.2f,4.5f,c,2);break;case 10:{const std::array<Vec2,3> points{{{r.x,r.y},{r.right(),r.y+8},{r.right()-4,r.bottom()}}};list.polyline(points.data(),points.size(),c,3);break;}case 11:{const std::array<std::uint8_t,6> mask{0,63,255,255,128,23};list.mask(r,mask.data(),3,2,c);break;}case 12:{const std::array<Rgba,4> pixels{rgba(21,180,91),rgba(241,57,83),rgba(74,112,240),rgba(201,171,9)};list.image(r,pixels.data(),2,2);break;}}
            }list.popClip();
        }
        for(float scale:{.5f,1.f,1.25f,1.5f,2.f}){
            Surface reference,actual;reference.resize(int(180*scale),int(110*scale));actual.resize(reference.width,reference.height);
            Renderer serial(reference);serial.clear(rgba(39,61,78));for(auto *list:order)serial.render(*list,scale);
            for(auto *parallel:{&two,&four}){const auto workers=parallel->render(actual,order,scale,rgba(39,61,78));if(workers<2 || actual.pixels!=reference.pixels){std::cerr<<"scene="<<scene<<" scale="<<scale<<" workers="<<workers<<'\n';throw std::runtime_error("Parallel stripe pixels differ from serial painter");}++comparisons;}
        }
    }
    {
        // Every large glyph must intersect the viewport. A single long label
        // no longer fills the cache with its entirely clipped suffix.
        DrawList large;
        for(const char cp:std::string("IABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789")){
            const auto glyph=font.glyph(unsigned(cp),1024);
            large.text(font,-float(glyph.x0),-float(font.ascent(1024)+glyph.y0),std::string(1,cp),rgba(214,91,73),1024);
        }
        const std::array<const DrawList*,1> order{&large};Surface actual,reference;actual.resize(64,64);reference.resize(64,64);
        const auto workers=four.render(actual,order,1,rgba(39,61,78));Renderer serial(reference);serial.clear(rgba(39,61,78));serial.render(large);
        if(workers!=1 || actual.pixels!=reference.pixels || std::all_of(actual.pixels.begin(),actual.pixels.end(),[](auto pixel){return pixel==rgba(39,61,78);} ))throw std::runtime_error("Large glyph cache did not fall back safely to serial rendering");
    }
    font.beginRasterPass();bool rejected=false;try{font.setGamma(1);}catch(const std::exception &){rejected=true;}font.endRasterPass();if(!rejected)throw std::runtime_error("Pinned glyph storage changed");
    std::cout<<"PASS "<<comparisons<<" serial/2/4-worker frame comparisons, stripe boundaries, cold Latin/CJK glyphs, gamma, alpha, clipping and DPI\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
