// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/Form.h"
#include "ui/IntervalControls.h"
#include <iostream>
#include <array>
#include <stdexcept>
using namespace cw;
static void check(bool b,const char *s){if(!b)throw std::runtime_error(s);}
int main(int argc,char **argv){try{
    check(argc==2,"Font required");gui::Font font;font.load(argv[1]);gui::Gui g(font);unsigned cases=0;
    for(bool chinese:{false,true})for(bool dark:{false,true})for(float width:{210.f,300.f,640.f}){
        auto theme=dark?gui::darkTheme():gui::lightTheme();g.setTheme(theme);
        const std::string label=chinese?"用于当前乐器的高精度参考频率与项目调律设置":"High precision reference frequency for the selected instrument and project tuning";
        double value=440;int number=7,choice=0;std::string text="sample.wav";std::array<gui::Rect,6> rows;
        auto draw=[&](gui::Input input={}){g.beginFrame(input,width+20,1000,double(cases+1));Form f(g,{10,10,width,980},130);f.number(label+"##frequency",value,20,2000,.1,"%.2f");rows[0]=f.lastRect();f.integer(label+"##integer",number,0,127);rows[1]=f.lastRect();f.slider(label+"##slider",value,20,2000);rows[2]=f.lastRect();f.combo(label+"##combo",choice,{"One","Two"});rows[3]=f.lastRect();f.textField(label+"##text",text);rows[4]=f.lastRect();f.valueRow(label,"SF2");rows[5]=f.lastRect();g.endFrame();};
        draw();draw();
        for(unsigned i=0;i<rows.size();++i){check(rows[i].h>=20 && rows[i].right()<=width+11,"Form control bounds invalid");if(i)check(rows[i].y>=rows[i-1].bottom()+4,"Wrapped form rows overlap");}
        if(width<300)check(rows[0].h>22,"Long label did not expand the row");
        std::optional<gui::Vec2> field;
        for(const auto *list:g.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text){const auto shown=std::string_view(list->textData()).substr(c.offset,c.count);check(shown.find("...")==std::string_view::npos && shown.find("##")==std::string_view::npos,"Form label is truncated or exposes widget ID");if(shown=="440.00" && c.rect.y<rows[0].bottom())field=gui::Vec2{c.rect.cx(),c.rect.cy()};}
        check(field.has_value(),"Wrapped form numeric field missing");gui::Input click;click.mouse=*field;draw(click);click.buttons[0]=true;click.presses[0]=1;click.clickCount[0]=2;draw(click);click.buttons[0]=false;click.presses[0]=0;click.releases[0]=1;draw(click);gui::Input typed;typed.text="442";draw(typed);gui::Input enter;enter.keys.push_back({gui::Key::Enter,0,false});draw(enter);check(value==442,"Wrapped form numeric control is not interactive");++cases;
    }
    for(bool chinese:{false,true})for(float width:{210.f,300.f,434.f,594.f,640.f,860.f}){
        g.beginFrame({},width+20,300,30);
        const IntervalControls controls(g,chinese?"音分":"Cents",chinese?"频率比":"Frequency ratio");
        Form form(g,{10,10,width,280},130);
        const auto time=form.numberRow("Time");
        const auto [value,selector]=controls.besideNumber(form.numberRow("Pitch"),form.area().right());
        check(value.x==time.x && value.w>=44 && selector.w>=22,"Interval field or selector is inaccessible");
        check(value.right()+controls.gap==selector.x && selector.right()<=form.area().right(),
              "Interval controls overlap or overflow the row");
        if(width>=594)
            check(value.w==time.w,"Pitch and time fields do not align");
        if(width==594)
            check((selector.w==controls.tabsWidth)==chinese,"Unit layout ignored the translated label width");
        form.stretchNumericFields();
        const auto stretched=controls.besideNumber(form.numberRow("Offset"),form.area().right());
        check(stretched.units.right()==form.area().right(),"Stretched unit field left an empty margin");
        g.endFrame();
    }
    {
        std::string text, other;
        auto draw=[&](const gui::Input &input){
            g.beginFrame(input,500,300,40);
            g.textField("ime",{20,20,200,30},text);
            g.textField("other-ime",{20,70,200,30},other);
            g.endFrame();
        };
        auto visible=[&](std::string_view value){
            for(const auto *list:g.drawOrder())for(const auto &command:list->commands())
                if(command.type==gui::DrawCmd::Text &&
                   std::string_view(list->textData()).substr(command.offset,command.count)==value)
                    return true;
            return false;
        };
        gui::Input click;
        click.mouse={40,35};
        draw(click);
        click.presses[0]=1;
        click.buttons[0]=true;
        draw(click);
        const auto owner=g.textEntryOwner();
        check(owner!=0,"IME field did not gain focus");
        gui::Input compose;
        compose.textOwner=owner;
        compose.composition="\xe4\xb8\xad\xe6\x96\x87";
        compose.compositionStart=1;
        draw(compose);
        check(text.empty() && visible(compose.composition) && g.textEntryCursor()>6,
              "IME preedit was committed, not displayed, or has no cursor");
        gui::Input initial;
        initial.textOwner=owner;
        initial.text="AoldZ";
        draw(initial);
        auto move=[&](gui::Key key,unsigned mods=0){
            gui::Input keyboard;
            keyboard.keys.push_back({key,mods,false});
            draw(keyboard);
        };
        move(gui::Key::Home);
        move(gui::Key::Right);
        for(int i=0;i<3;++i)move(gui::Key::Right,gui::ModShift);
        draw(compose);
        check(text=="AoldZ" && visible("A") && visible("Z") &&
              visible(compose.composition) && !visible("AoldZ"),
              "IME preedit did not replace the selection in the displayed text");
        compose.textOwner=owner+1;
        draw(compose);
        check(text=="AoldZ" && !visible(compose.composition),"Stale IME preedit leaked to a different owner");
        compose.textOwner=owner;
        compose.focusLost=true;
        draw(compose);
        check(text=="AoldZ" && !visible(compose.composition),"IME preedit survived native focus loss");
        gui::Input commit;
        commit.textOwner=owner;
        commit.text=compose.composition;
        commit.compositionHandled=true;
        commit.keys.push_back({gui::Key::Enter,0,false});
        draw(commit);
        check(g.textEntryOwner()==owner,"IME confirmation also submitted the text field");
        check(text=="A"+commit.text+"Z" && other.empty(),"IME result did not replace its original selection");
        gui::Input cancel;
        cancel.textOwner=owner;
        cancel.compositionHandled=true;
        cancel.keys.push_back({gui::Key::Escape,0,false});
        draw(cancel);
        check(g.textEntryOwner()==owner && text=="A"+commit.text+"Z",
              "IME cancellation also cancelled the text field");
        move(gui::Key::Enter);
        check(!g.textEntryOwner(),"Normal Enter did not resume after composition");
    }
    for(bool reverse:{false,true}){
        gui::Gui editor(font);
        const std::string original="Aold\nnextZ\nlast";
        const std::string preedit="\xe4\xb8\xad\xe6\x96\x87";
        std::string text=original;
        auto draw=[&](const gui::Input &input={}){
            editor.beginFrame(input,500,300,40);
            editor.textArea("multi-ime",{20,20,220,100},text);
            editor.endFrame();
        };
        auto visible=[&](std::string_view value){
            for(const auto *list:editor.drawOrder())for(const auto &command:list->commands())
                if(command.type==gui::DrawCmd::Text &&
                   std::string_view(list->textData()).substr(command.offset,command.count)==value)
                    return true;
            return false;
        };
        auto move=[&](gui::Key key,unsigned mods){
            gui::Input keyboard;
            keyboard.keys.push_back({key,mods,false});
            draw(keyboard);
        };
        gui::Input click;
        click.mouse={40,35};
        draw(click);
        click.buttons[0]=true;
        click.presses[0]=1;
        draw(click);
        const auto owner=editor.textEntryOwner();
        check(owner!=0,"Multiline IME field did not gain focus");
        move(gui::Key::Home,gui::ModCtrl);
        for(int i=0;i<(reverse?9:1);++i)move(gui::Key::Right,0);
        for(int i=0;i<8;++i)move(reverse?gui::Key::Left:gui::Key::Right,gui::ModShift);
        gui::Input compose;
        compose.textOwner=owner;
        compose.composition=preedit;
        compose.compositionStart=1;
        compose.compositionLength=1;
        draw(compose);
        check(text==original && visible("A"+preedit+"Z") && visible("last") &&
              !visible("Aold") && !visible("nextZ"),
              "Multiline IME preview did not replace the selected lines");
        check(editor.textEntryRect().y==23 &&
              editor.textEntryCursor()>5+font.measure("A",editor.theme().fontSize),
              "Multiline IME candidate anchor did not follow the preedit cursor");
        gui::Input cancel;
        cancel.textOwner=owner;
        cancel.compositionHandled=true;
        cancel.keys.push_back({gui::Key::Escape,0,false});
        draw(cancel);
        check(text==original && visible("Aold") && visible("nextZ") && editor.textEntryOwner()==owner,
              "Cancelling multiline IME lost the selection or edited text");
        draw(compose);
        gui::Input commit;
        commit.textOwner=owner;
        commit.text=preedit;
        commit.compositionHandled=true;
        commit.keys.push_back({gui::Key::Enter,0,false});
        draw(commit);
        check(text=="A"+preedit+"Z\nlast" && editor.textEntryOwner()==owner,
              "Multiline IME confirmation changed the wrong text or inserted a newline");
    }
    for(bool modal:{false,true}){
        gui::Gui ui(font);
        auto window=[&](std::string_view name){
            gui::Rect area{20,20,320,200};
            check(ui.beginWindow(name,name,area),"Backdrop test window closed");
            auto *list=&ui.dl();
            ui.endWindow();
            return list;
        };
        ui.beginFrame({},500,300,0);
        window("first");
        window("last");
        ui.bringToFront("first");
        const auto backdrop=ui.snapshotWorkspace();
        ui.endFrame();
        for(int i=0;i<3;++i){
            gui::Input input;
            input.mouse={220,150};
            input.keys.push_back({gui::Key::Enter,0,false});
            ui.beginFrame(input,500,300,i+1);
            ui.drawBackdrop(backdrop);
            if(modal){
                ui.deferInputToModal("export");
                window("live");
                check(!ui.key(gui::Key::Enter),"Modal key reached a background window");
                check(ui.beginModal("export","Export",300,180) && ui.key(gui::Key::Enter),
                      "Export modal lost keyboard input");
                if(!i)ui.openPopup("format");
                check(ui.beginPopup("format",{190,100,90,20},100,75) && (!i || ui.layerHovered()),
                      "Export dropdown lost pointer input");
                ui.endPopup();
                ui.endModal();
            }
            ui.endFrame();
            check(ui.drawOrder().size()==backdrop.size()+(modal?4:1),"Frozen windows were drawn twice");
            if(!modal && i)check(ui.layerHovered(),"Frozen window intercepted pointer input");
        }
        ui.beginFrame({},500,300,4);
        check(ui.isWindowFront(modal?"live":"first"),"Window order lost before workspace resumed");
        if(modal)window("live");
        auto *first=window("first");
        auto *last=window("last");
        ui.endFrame();
        const auto lists=ui.drawOrder();
        check(lists.size()==(modal?4:3) && lists[1]==last && lists[2]==first &&
              ui.isWindowFront(modal?"live":"first"),"Resumed workspace reordered windows by submission order");
        ui.beginFrame({},500,300,5);
        window("first");
        ui.endFrame();
        ui.beginFrame({},500,300,6);
        window("last");
        window("first");
        ui.endFrame();
        check(ui.isWindowFront("last"),"Reopening a hidden window did not raise it");
    }
    // Mixer rollback uses clearActive after drawing. Continue holding and
    // crossing another control: neither control may resume until a new press.
    unsigned cancelled=0;
    for(bool dark:{false,true})for(int kind=0;kind<4;++kind){
        g.setTheme(dark?gui::darkTheme():gui::lightTheme());
        double value=50,other=50;
        auto draw=[&](gui::Input input={}){
            g.beginFrame(input,500,400,100+cancelled);
            const gui::Rect r{20,20,200,180};
            if(kind==0)g.number("cancel",r,value,0,100,1);
            if(kind==1)g.slider("cancel",r,value,0,100);
            if(kind==2)g.knob("cancel",r,value,0,100,50);
            if(kind==3)g.fader("cancel",r,value,0,100,50);
            g.slider("other",{260,20,200,180},other,0,100);
            g.endFrame();
        };
        gui::Input input;input.mouse={70,140};draw(input);draw(input);
        input.buttons[0]=true;input.presses[0]=1;draw(input);
        input.presses[0]=0;input.mouse={100,100};draw(input);
        check(g.anyActive() && value!=50,"Cancellation fixture did not start a drag");
        value=50;g.clearActive(); // same post-draw cancellation as AppShell
        input.mouse={130,60};draw(input);
        check(!g.anyActive() && value==50,"Cancelled held drag reapplied a rolled-back value");
        input.mouse={410,60};draw(input);
        check(!g.anyActive() && value==50 && other==50,"Cancelled drag transferred to another control");
        input.buttons[0]=false;input.releases[0]=1;draw(input);
        check(value==50 && other==50,"Cancelled release changed a control");
        input.releases[0]=0;input.mouse={70,140};draw(input);
        input.buttons[0]=true;input.presses[0]=1;draw(input);
        input.presses[0]=0;input.mouse={100,100};draw(input);
        check(g.anyActive() && value!=50,"Fresh press after cancellation cannot edit");
        input.buttons[0]=false;input.releases[0]=1;draw(input);++cancelled;
        if(kind!=1) {
            // Pointer motion can reach the host in the same frame as mouse-up.
            // Only the control that owned the gesture should see it.
            input={};input.mouse={75,110};draw(input);
            value=50;
            input.buttons[0]=true;input.presses[0]=1;draw(input);
            input.presses[0]=0;input.buttons[0]=false;input.releases[0]=1;
            input.mouse={315,90};draw(input);
            check(value>50 && other==50 && !g.anyActive(),"Final vertical drag movement was lost or sent to another control");
            input={};input.mouse={75,110};draw(input);
            const double initial=value;
            input.buttons[0]=true;input.presses[0]=1;draw(input);
            input.presses[0]=0;input.mouse.y-=20;draw(input);
            check(value>initial,"Second vertical drag never started");
            input.buttons[0]=false;input.releases[0]=1;input.mouse.y+=20;draw(input);
            check(value==initial && !g.anyActive(),"A release at the original position left the intermediate value");
        }
    }
    std::cout<<"PASS "<<cancelled<<" cancelled numeric/slider/knob/fader gestures, held motion/release, cross-control protection and fresh retry\n";
    std::cout<<"PASS "<<cases<<" wrapped-form language/theme/width cases, six row types, no clipped labels/ID leaks, actual numeric entry\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
