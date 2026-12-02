// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Gui.h"
#include <iostream>
#include <stdexcept>
using namespace cw::gui;
static void check(bool b,const char *s){if(!b)throw std::runtime_error(s);}
int main(int argc,char **argv){try{check(argc==2,"Font required");Font font;font.load(argv[1]);unsigned cases=0;
    for(bool dark:{false,true})for(Vec2 screen:{Vec2{800,500},Vec2{1280,720}})for(Vec2 minimum:{Vec2{230,150},Vec2{260,160},Vec2{380,240},Vec2{260,180}}){
        Gui g(font);g.setTheme(dark?darkTheme():lightTheme());Rect rect{20,140,480,300};bool open=true;unsigned flags=0;double time=0;
        auto frame=[&](Input input={}){g.beginFrame(input,screen.x,screen.y,time+=.02);g.beginWindow("panel","Panel",rect,&open,flags,Icon::None,minimum);g.endWindow();g.endFrame();};
        frame();frame();
        Input input;input.mouse={rect.right()-5,rect.bottom()-5};frame(input);input.buttons[0]=true;input.presses[0]=1;frame(input);check(g.anyActive(),"Resize grip did not capture pointer");input.presses[0]=0;input.mouse={-1000,-1000};frame(input);
        check(rect.w>=minimum.x && rect.h>=minimum.y,"Panel shrank below minimum during held drag");
        input.buttons[0]=false;input.releases[0]=1;frame(input);frame();check(rect.w>=minimum.x && rect.h>=minimum.y,"Minimum changed after release");
        input={};input.mouse={rect.right()-5,rect.bottom()-5};frame(input);input.buttons[0]=true;input.presses[0]=1;frame(input);input.presses[0]=0;input.mouse={input.mouse.x+80,input.mouse.y+40};frame(input);check(rect.w>=minimum.x+80 && rect.h>=minimum.y+40,"Minimum prevents growing the panel");input.buttons[0]=false;input.releases[0]=1;frame(input);frame();
        flags=WindowNoResize;const auto before=rect;input={};input.mouse={rect.right()-5,rect.bottom()-5};frame(input);input.buttons[0]=true;input.presses[0]=1;frame(input);input.presses[0]=0;input.mouse={-1000,-1000};frame(input);check(rect==before,"No-resize window accepted resizing");++cases;
    }
    std::cout<<"PASS "<<cases<<" theme/viewport/panel minimum cases: held shrink, release, grow, no-resize\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
