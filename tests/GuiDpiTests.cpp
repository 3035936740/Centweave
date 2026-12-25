// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Viewport.h"
#include "gui/Font.h"
#include "gui/ParallelRenderer.h"
#include "gui/Png.h"
#include <iostream>
#include <stdexcept>
static void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv) {
    try {
        using namespace cw::gui;
        check(argc==3,"font and output directory required");
        Font font;font.load(argv[1]);
        for(int x=0;x<256;++x)for(int y=0;y<256;++y)
        for(float t : {0.f,.01f,.1f,.25f,std::nextafter(.5f,0.f),.5f,std::nextafter(.5f,1.f),.75f,.9f,.99f,1.f}) {
            const auto actual=mix(rgba(x,255-x,y,255-y),rgba(y,255-y,x,255-x),t);
            auto reference=[&](int a,int b){return int(std::lround(a+(b-a)*t));};
            check(actual==rgba(reference(x,y),reference(255-x,255-y),reference(y,x),reference(255-y,255-x)),"Color interpolation differs from lround reference");
        }
        std::filesystem::create_directories(argv[2]);
        ParallelRenderer parallel(3,0);
        for(float scale : {1.f,1.25f,1.5f,1.75f,2.f,2.125f,2.25f,2.5f,2.75f,3.f,3.5f,4.f,5.f}) {
            // Windows: window event coordinates follow physical pixels.
            // macOS/Wayland: event coordinates can already be logical points.
            for(float density : {1.f,scale}) {
                Viewport v(int(320*scale),int(160*scale),320*scale/density,160*scale/density,scale);
                auto p=v.fromWindow({80*scale/density,40*scale/density});
                check(std::abs(p.x-80)<.001f && std::abs(p.y-40)<.001f,"pointer/drop mapping drift");
                auto ime=v.toWindow({80,40,100,20});
                check(std::abs(ime.x-80*scale/density)<.001f && std::abs(ime.w-100*scale/density)<.001f,"IME rectangle drift");
                check(v.width()==320 && v.height()==160,"logical extent drift");
            }
            const auto red=rgba(255,0,0),green=rgba(0,255,0),white=rgba(255,255,255);
            const std::uint32_t tile[]={red,green,green,red};
            const std::uint8_t mask[]={255,255,255,255};
            auto draw=[&](DrawList &list){
                list.fill({10,10,30,20},red);
                list.pushClip({50,10,10,10});list.fill({40,0,50,40},green);list.popClip();
                list.circle({100,20},8,white);
                const Vec2 line[]={{120,10},{140,30}};list.polyline(line,2,red,2);
                list.triangle({160,10},{180,10},{170,30},green);
                list.image({200,10,20,20},tile,2,2);
                list.mask({240,10,20,20},mask,2,2,white);
                list.text(font,10,60,"Centweave 440 Hz",white,16);
                list.roundGradient({5,98,310,54},5,rgba(100,110,120),rgba(23,34,45));
                list.roundStroke({5,98,310,54},5,white);
                list.pushClip({15,105,160,28});list.fill({0,0,320,160},red);list.popClip();
            };
            DrawList list,root;list.pushClip({0,0,320,160});draw(list);list.popClip();draw(root);
            Surface surface;surface.resize(int(320*scale),int(160*scale));
            Renderer renderer(surface);renderer.clear(rgba(0,0,0));renderer.render(list,scale);
            auto pixel=[&](float x,float y){return surface.pixels[std::size_t(int(y*scale))*surface.width+int(x*scale)] & 0xffffff;};
            check(pixel(20,15)==0xff0000,"rectangle scale");
            check(pixel(55,15)==0x00ff00 && pixel(45,15)==0,"clip scale");
            check(pixel(100,20)==0xffffff,"circle scale");
            check(pixel(130,20)!=0,"polyline scale");
            check(pixel(170,15)==0x00ff00,"triangle scale");
            check(pixel(203,13)==0xff0000 && pixel(217,13)==0x00ff00,"image scale");
            check(pixel(245,15)==0xffffff,"mask scale");
            std::size_t ink=0;
            for(int y=int(60*scale);y<int(90*scale);++y)
                for(int x=0;x<int(200*scale);++x)ink+=(surface.pixels[std::size_t(y)*surface.width+x]&0xffffff)!=0;
            check(ink>40*scale*scale,"font rasterization missing");
            // Window chrome is drawn before a window pushes its content clip.
            // An implicit root clip must render identically to the full viewport.
            Surface actual;actual.resize(surface.width,surface.height);
            const auto background=rgba(0,0,0);
            for(bool optimized:{true,false}){
                Renderer bounded(surface,optimized),unbounded(actual,optimized);
                bounded.clear(background);bounded.render(list,scale);
                unbounded.clear(background);unbounded.render(root,scale);
                if(actual.pixels!=surface.pixels)
                    throw std::runtime_error("root clip lost window pixels at scale "+std::to_string(scale));
            }
            const DrawList *layers[]={&root};
            check(parallel.render(actual,layers,scale,background)>1,"parallel DPI test fell back to serial");
            renderer.clear(background);renderer.render(list,scale);
            check(actual.pixels==surface.pixels,"parallel root clip lost geometry or glyphs");
            writePng(surface,std::filesystem::path(argv[2])/(std::to_string(int(scale*100))+".png"));
        }
        check(Viewport(320,160,320,160,NAN).scale==1,"invalid DPI fallback");
        // Independent full-pixel distance-field reference: exercise corners,
        // fractional edges, thick strokes, alpha and clipped/negative origins.
        for(float radius : {0.f,.4f,1.f,2.f,5.5f,30.f})
        for(float width : {.25f,1.f,3.25f,12.f})
        for(float offset : {-2.25f,0.f,.125f,.75f})
        for(auto color : {rgba(211,72,193),rgba(31,210,93,117)}) {
            Surface actual,expected;actual.resize(96,48);expected.resize(96,48);
            Renderer fast(actual),reference(expected);fast.clear(rgba(47,68,91));reference.clear(rgba(47,68,91));
            const Rect r{offset,3.125f,80.25f,25.75f},clip{4.5f,1.5f,77.25f,36.25f};
            const auto rad=std::clamp(radius,0.f,std::min(r.w,r.h)*.5f);
            fast.strokeRound(r,radius,width,color,clip);
            for(int y=std::max({0,int(std::floor(r.y)),int(std::lround(clip.y))});y<std::min({48,int(std::ceil(r.bottom())),int(std::lround(clip.bottom()))});++y)
            for(int x=std::max({0,int(std::floor(r.x)),int(std::lround(clip.x))});x<std::min({96,int(std::ceil(r.right())),int(std::lround(clip.right()))});++x) {
                const float qx=std::abs(x+.5f-r.cx())-(r.w*.5f-rad),qy=std::abs(y+.5f-r.cy())-(r.h*.5f-rad);
                const float ox=std::max(qx,0.f),oy=std::max(qy,0.f);
                const float d=std::sqrt(ox*ox+oy*oy)+std::min(std::max(qx,qy),0.f)-rad;
                const float coverage=std::clamp(.5f-d,0.f,1.f)-std::clamp(.5f-d-width,0.f,1.f);
                const auto a=std::uint32_t(alpha(color)*std::clamp(coverage,0.f,1.f)*(256.f/255.f)+.5f);
                auto &p=expected.pixels[std::size_t(y)*96+x];
                if(a>=256)p=0xff000000u|color;
                else if(a){const auto ia=256-a;const auto rb=(((color&0xff00ffu)*a+(p&0xff00ffu)*ia)>>8)&0xff00ffu;const auto g=(((color&0xff00u)*a+(p&0xff00u)*ia)>>8)&0xff00u;p=0xff000000u|rb|g;}
            }
            check(actual.pixels==expected.pixels,"Rounded stroke differs from full-pixel reference");
        }
        // Pair-composition must preserve the old two-pass integer-alpha result,
        // including fractional DPI, narrow notes and overlapping translucent UI.
        for(float scale:{1.f,1.25f,1.5f,2.f})for(float radius:{.25f,.5f,2.f,8.f})
        for(float width:{.25f,1.f,3.5f})for(float size:{3.f,7.25f,30.f,71.f})for(int opacity:{0,117,255}){
            DrawList list;list.pushClip({2.5f,1.5f,85.25f,42.25f});
            const Rect r{-1.125f+size*.1f,3.125f,size,25.75f};
            list.roundGradient(r,radius,rgba(211,72,193,opacity),rgba(17,130,81,opacity));
            list.roundStroke(r,radius,rgba(220,110,30,opacity),width);
            list.roundFill({r.x+4,r.y+3,r.w,r.h},radius,rgba(110,90,210,opacity));
            list.roundStroke({r.x+4,r.y+3,r.w,r.h},radius,rgba(50,220,130,opacity),width);
            Surface actual,expected;actual.resize(int(96*scale),int(48*scale));expected.resize(actual.width,actual.height);
            Renderer fast(actual),reference(expected,false);fast.clear(rgba(47,68,91));reference.clear(rgba(47,68,91));
            fast.render(list,scale);reference.render(list,scale);
            if(actual.pixels!=expected.pixels){
                const auto first=std::mismatch(actual.pixels.begin(),actual.pixels.end(),expected.pixels.begin()).first-actual.pixels.begin();
                std::cerr<<"scale="<<scale<<" radius="<<radius<<" width="<<width<<" size="<<size<<" opacity="<<opacity<<" pixel="<<first%actual.width<<","<<first/actual.width<<" actual="<<actual.pixels[first]<<" expected="<<expected.pixels[first]<<'\n';
                throw std::runtime_error("Combined rounded fill/stroke differs from two-pass rendering");
            }
        }
        for(float scale:{1.f,1.25f,1.5f,2.f})for(float radius:{0.f,.5f,1.5f,3.5f,9.25f,30.f,90.f})
        for(float offset:{-20.25f,0.f,.125f,.75f,150.f})for(int opacity:{0,117,255}){
            DrawList list;list.pushClip({2.5f,1.5f,85.25f,42.25f});
            for(float width:{.25f,1.f,2.125f,60.f}){
                list.fill({offset,3.125f+width*.25f,width,25.75f},rgba(211,72,193,opacity));
                list.fill({offset+5.25f,21.125f,width,.25f},rgba(19,210,81,opacity));
            }
            list.circle({offset+10.25f,20.125f},radius,rgba(90,210,130,opacity));
            list.ring({offset+18.75f,17.875f},radius,rgba(110,90,210,opacity),1.25f);
            Surface actual,expected;actual.resize(int(96*scale),int(48*scale));expected.resize(actual.width,actual.height);
            Renderer fast(actual),reference(expected,false);fast.clear(rgba(47,68,91));reference.clear(rgba(47,68,91));
            fast.render(list,scale);reference.render(list,scale);
            check(actual.pixels==expected.pixels,"Solid rectangle or circle span differs from original kernel");
        }
        std::cout<<"PASS serial and parallel DPI rendering, pointer/drop and IME from 100 to 500 percent\n";
        return 0;
    } catch(const std::exception &e) {std::cerr<<e.what()<<'\n';return 1;}
}
