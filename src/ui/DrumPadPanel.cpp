// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "project/DrumKitFile.h"
#include "project/BundledAssets.h"
#include "instruments/drumpads/DrumPadInstrument.h"
#include "ui/WaveformColumns.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace cw {
namespace {
using gui::Align;
using gui::Icon;
using gui::Rect;

void loadLayer(DrumPad &pad,int layer,const std::filesystem::path &path,const std::filesystem::path &base) {
    if(assetKind(path)!="sampler" || !std::filesystem::is_regular_file(path))
        throw std::invalid_argument("Choose a drum sample.");
    const auto &old=pad.layers.at(layer);
    const bool rename=!pad.assigned() || pad.name.empty() ||
        (!old.asset.empty() && pad.name==pathToUtf8(pathFromUtf8(old.asset).stem()));
    pad.layers[layer].asset=storeLibraryPath(std::filesystem::absolute(path).lexically_normal(),base);
    const auto name=pathToUtf8(path.stem());
    if(rename && name.size()<=256)pad.name=name;
}
void checkKitFiles(const DrumKit &kit,const std::filesystem::path &base) {
    std::set<std::string> seen;
    std::size_t frames=0;
    for(const auto &pad:kit.pads)for(const auto &l:pad.layers){
        if(l.asset.empty() || !seen.insert(l.asset).second)continue;
        const auto path=base/pathFromUtf8(l.asset);
        if(!std::filesystem::exists(path))continue; // Allow missing pads to be repaired one by one.
        frames+=drumSampleFrames(path);
        if(frames>24*1024*1024)throw std::invalid_argument("Drum kit exceeds the sample memory limit.");
    }
}
}

void AppShell::assignDrumFile(const std::string &id,int pad,int layer,const std::filesystem::path &path) {
    if(path.empty() || !presetEditAllowed())return;
    const auto channel=std::ranges::find(document_.channels,id,&Channel::id);
    if(channel==document_.channels.end() || channel->kind!="drumpad")return;
    auto kit=readDrumKit(channel->pluginState);
    loadLayer(kit.pads.at(pad),layer,path,base_);
    checkKitFiles(kit,base_);
    auto next=writeDrumKit(kit);
    if(next==channel->pluginState)return;
    auto before=document_;
    channel->pluginState=std::move(next);
    changed(std::move(before));
}

bool AppShell::dropOnDrumPad(std::span<const gui::FileDrop> drops) {
    if(drops.empty())return false;
    const auto layer=g().fileDropLayerAt(drops.front().point);
    const auto *id=layer?channelSettingsDropId(*layer):nullptr;
    if(!id)return false;
    const auto channel=std::ranges::find(document_.channels,*id,&Channel::id);
    if(channel==document_.channels.end() || channel->kind!="drumpad")return false;
    auto &window=channelSettingsWindows_.at(*id);
    if(!presetEditAllowed() || recordingOpen_ || projectAudioLoad_ || recordingFuture_.valid()){
        status_=L("Finish recording or export before replacing an instrument.");
        return true;
    }
    const auto target=std::ranges::find_if(window.drumTargets,[&](Rect r){
        return !r.empty() && r.contains(drops.front().point);
    });
    if(target==window.drumTargets.end()){
        status_=L("Drop audio files on a drum pad.");
        return true;
    }
    const auto pad=window.drumBank*16+int(target-window.drumTargets.begin());
    if(drops.size()>std::size_t(DrumKit::padCount-pad)){
        status_=L("Not enough pads after this pad. No samples were changed.");
        return true;
    }
    try{
        auto kit=readDrumKit(channel->pluginState);
        for(std::size_t i=0;i<drops.size();++i)
            loadLayer(kit.pads[pad+i],window.drumLayer,pathFromUtf8(drops[i].path),base_);
        checkKitFiles(kit,base_);
        auto next=writeDrumKit(kit);
        window.drumPad=pad;
        if(next!=channel->pluginState){
            auto before=document_;
            channel->pluginState=std::move(next);
            changed(std::move(before));
        }
    }catch(const std::exception &e){status_=L(e.what());}
    return true;
}

void AppShell::drumPadPanel(Form &f,bool busy,std::size_t index,ChannelSettingsWindow &w) {
    auto &channel=document_.channels[index];
    const auto id=channel.id;
    auto kit=drumKitView(channel.pluginState);
    w.drop={};
    auto &ui=g();
    auto &dl=ui.dl();
    const auto &t=ui.theme();
    const auto keyName=[&](int key){
        return std::string(pitchClassName(key,flatNames_))+std::to_string(key/12-1);
    };
    const auto fileAction=[&](bool portable){
        requestFile(portable?FileDialogKind::DrumKitExport:FileDialogKind::DrumKitSave,
          [this,id,portable](const auto &path){
            const auto source=std::ranges::find(document_.channels,id,&Channel::id);
            if(source==document_.channels.end() || source->kind!="drumpad" || path.empty())return;
            saveDrumKit(readDrumKit(source->pluginState),path,base_,portable);
            status_=L(portable?"Drum kit exported.":"Drum kit saved.");
        });
    };
    const auto banner=f.row(56);
    dl.gradient(banner,t.toolbarTop,t.toolbarBottom);
    gui::drawSkin(dl,banner,t,gui::SkinSurface::Toolbar);
    dl.stroke(banner,t.border);
    const auto header=banner.shrink(10,6);
    ui.inset(header.takeLeft(44));
    ui.icon(header.takeLeft(44).centered(28,28),Icon::ChannelRack,t.accent);
    const auto controls=header.takeRight(std::min(414.f,header.w*.57f));
    const auto heading=header.cutLeft(55).cutRight(controls.w+5);
    ui.label(heading.takeTop(24),L("Drum Pads"),t.textBright,t.titleFont+3);
    const auto assigned=std::ranges::count_if(kit.pads,&DrumPad::assigned);
    ui.label(heading.takeBottom(18),kit.name+"   /   "+std::to_string(assigned)+" "+L("pads loaded"),t.textDim,t.smallFont);
    gui::Row files(controls.cutTop(9).takeTop(26),5);
    const float fileWidth=(controls.w-10)/3;
    if(ui.button(L("Load drum kit"),files.next(fileWidth),gui::ButtonStyle::Normal,!busy)){
        requestFile(FileDialogKind::DrumKitOpen,[this,id](const auto &path){
            const auto source=std::ranges::find(document_.channels,id,&Channel::id);
            if(source==document_.channels.end() || source->kind!="drumpad" || path.empty() || !presetEditAllowed())return;
            auto next=writeDrumKit(loadDrumKit(path,base_));
            if(next!=source->pluginState){
                auto before=document_;
                source->pluginState=std::move(next);
                changed(std::move(before));
            }
            if(auto it=channelSettingsWindows_.find(id);it!=channelSettingsWindows_.end()){
                auto &s=it->second;
                s.drumPad=s.drumBank=s.drumLayer=s.drumPage=0;
            }
            status_=L("Drum kit loaded.");
        });
    }
    if(ui.button(L("Save drum kit"),files.next(fileWidth),gui::ButtonStyle::Normal,!busy,
        L("Save the settings and references to the original files.")))fileAction(false);
    if(ui.button(L("Export drum kit"),files.rest(),gui::ButtonStyle::Normal,!busy,
        L("Copy external samples next to the kit. Keep the .samples folder with the .cwkit file.")))fileAction(true);

    const std::string_view pages[]{L("Pads and samples"),L("Pad envelope"),L("Channel mix")};
    w.drumPage=ui.segmented("drum-page",f.row(28),pages,w.drumPage);
    if(w.drumPage==2)return;
    bool edited=false;
    const auto layout=f.row(407);
    const float gridWidth=std::floor(layout.w*.454f);
    const auto left=layout.takeLeft(gridWidth);
    const auto right=layout.cutLeft(gridWidth+10);
    const auto strip=left.takeTop(26);
    const std::string_view banks[]{"A","B"};
    const int bank=ui.segmented("banks",strip.takeLeft(96),banks,w.drumBank);
    if(bank!=w.drumBank){w.drumBank=bank;w.drumPad=bank*16;w.drumLayer=0;}
    const auto roll=strip.takeRight(std::min(128.f,strip.w*.38f));
    if(ui.button(L("Piano roll"),roll,gui::ButtonStyle::Normal,!busy)){
        selectChannel(index);
        drumRollTarget_=kit.pads[w.drumPad].key;
        showPianoRoll();
    }
    ui.label(strip.cutLeft(103).cutRight(roll.w+4),std::to_string(1+16*bank)+" – "+std::to_string(16+16*bank),
             t.textDim,t.smallFont,Align::Center);

    const auto grid=left.cutTop(32).cutBottom(40);
    const float cellWidth=(grid.w+5)/4,cellHeight=(grid.h+5)/4;
    for(int cell=0;cell<16;++cell){
        const int number=cell+16*bank;
        gui::Gui::Scope scope(ui,std::uint64_t(number));
        const auto &pad=kit.pads[number];
        // Physical pads count from the bottom left.
        const Rect box{grid.x+(cell%4)*cellWidth,grid.y+(3-cell/4)*cellHeight,cellWidth-5,cellHeight-5};
        const auto target=box.intersect(ui.clip());
        w.drumTargets[cell]=target;
        const auto press=ui.behavior(ui.id("pad"),box,!busy);
        std::string dropped;
        if(!busy && !target.empty() && ui.dropTarget(target,"asset",&dropped)){
            try{
                auto next=kit;
                loadLayer(next.pads[number],w.drumLayer,pathFromUtf8(dropped),base_);
                checkKitFiles(next,base_);
                kit=std::move(next);
                edited=true;
                w.drumPad=number;
            }catch(const std::exception &e){status_=L(e.what());}
        }
        const bool loaded=pad.assigned();
        if(press.pressed){
            if(w.drumPad!=number)w.drumLayer=loaded?pad.layerFor(1):0;
            w.drumPad=number;
            if(loaded){
                if(channelIndex_!=index)selectChannel(index);
                // Preview the layer being edited, even when a louder hit
                // would otherwise pick a different recording.
                const int layer=pad.layers[w.drumLayer].asset.empty()?pad.layerFor(112):w.drumLayer;
                int top=127;
                for(int l=layer+1;l<int(pad.layers.size());++l)if(!pad.layers[l].asset.empty()){
                    top=pad.layers[l].firstVelocity-1;
                    break;
                }
                keyboardOn(standardHz(pad.key),std::clamp(112,pad.layers[layer].firstVelocity,top)/127.);
                w.generalPreviewId=keyboardId_;
                w.generalPreviewKey=keyboardId_?pad.key:-1;
            }
        }
        const bool selected=w.drumPad==number;
        const auto color=pad.muted?t.red:pad.solo?t.yellow:cell%4==0?t.accent:cell%4==1?t.blue:cell%4==2?t.green:t.yellow;
        const auto fill=loaded?gui::mix(t.panelDark,color,press.held?.7f:press.hovered?.4f:.22f):
                                 (press.hovered?t.panelLight:t.panelInset);
        dl.roundFill(box,4,fill);
        dl.roundStroke(box,4,selected?t.accent:t.border,selected?2.f:1.f);
        const auto inner=box.shrink(7,5);
        const auto top=inner.takeTop(18);
        ui.label(top,std::string(1,bank?'B':'A')+std::to_string(cell+1),loaded?color:t.textDim,t.smallFont);
        ui.label(top,keyName(pad.key),t.text,t.smallFont,Align::Right);
        if(loaded){
            const auto text=pad.name.empty()?pathToUtf8(pathFromUtf8(pad.layers[pad.layerFor(1)].asset).stem()):pad.name;
            ui.label(inner.cutTop(18).cutBottom(13),text,t.textBright,t.fontSize,Align::Center);
            const auto marks=inner.takeBottom(10);
            for(int l=0;l<4;++l)
                dl.fill({marks.x+l*8.f,marks.cy()-1,6,3},pad.layers[l].asset.empty()?t.border:color);
            ui.label(marks,pad.muted?"M":pad.solo?"S":"",color,t.smallFont,Align::Right);
            if(press.hovered)ui.tooltip(text+"   ·   MIDI "+std::to_string(pad.key));
        }else{
            ui.icon(inner.cutTop(14).centered(16,16),Icon::Plus,t.textDim);
            if(press.hovered)ui.tooltip(L("Drop audio files on a drum pad."));
        }
    }
    const auto kitBar=left.takeBottom(28);
    const auto example=kitBar.takeRight(std::min(132.f,kitBar.w*.45f));
    auto name=kit.name;
    if(ui.textField("kit-name",kitBar.cutRight(example.w+6),name,L("Kit name"),!busy) && name.size()<=256){
        kit.name=std::move(name);
        edited=true;
    }
    if(ui.button(L("Restore Example"),example,gui::ButtonStyle::Normal,!busy,L("Restore the factory kit. Undo with Ctrl+Z."))){
        kit=exampleDrumKit();
        w.drumPad=w.drumBank=w.drumLayer=0;
        edited=true;
    }

    auto &pad=kit.pads[w.drumPad];
    gui::Gui::Scope current(ui,std::uint64_t(100+w.drumPad));
    const auto title=right.takeTop(26);
    const auto keyBox=title.takeRight(std::min(155.f,title.w*.40f));
    const auto label=title.takeLeft(40);
    ui.label(label,std::string(1,w.drumBank?'B':'A')+std::to_string(1+w.drumPad%16),t.accent,t.titleFont+1);
    auto padName=pad.name;
    if(ui.textField("pad-name",title.cutLeft(label.w).cutRight(keyBox.w+6),padName,L("Pad name"),!busy) && padName.size()<=256){
        pad.name=std::move(padName);
        edited=true;
    }
    int key=pad.key;
    std::array<std::string,128> keys;
    for(int i=0;i<128;++i){
        keys[i]=keyName(i)+"   ·   "+std::to_string(i);
        if(const int other=kit.padFor(i);other>=0 && other!=w.drumPad)
            keys[i]+="   ↔ "+std::string(1,other>=16?'B':'A')+std::to_string(other%16+1);
    }
    if(ui.combo("pad-midi",keyBox,key,keys,!busy,L("Trigger note. An occupied key swaps the two pads."))){
        kit.map(w.drumPad,key);
        edited=true;
    }

    const auto details=right.cutTop(32);
    const auto top=details.takeTop(210);
    dl.roundFill(top,3,t.panelAlt);
    dl.roundStroke(top,3,t.border);
    const auto inner=top.shrink(8,6);
    const auto caption=inner.takeTop(20);
    const auto dial=[&](Rect cell,const char *titleText,double &value,double lo,double hi,double step,
                         double reset,const char *format){
        gui::Gui::Scope scope(ui,titleText);
        const bool isPitch=std::string_view(titleText)=="Pitch (cents)";
        if(!isPitch)ui.label(cell.takeTop(18),L(titleText),t.textDim,t.smallFont,Align::Center);
        const auto pos=cell.cutTop(18).cutBottom(24);
        const auto dim=std::min(40.f,pos.h);
        edited|=ui.knob("dial",pos.centered(dim,dim),value,lo,hi,reset,L(titleText),
                         lo<0?gui::KnobStyle::Bipolar:gui::KnobStyle::Unipolar,nullptr,!busy);
        const auto field=cell.takeBottom(20).shrink(3,0);
        if(isPitch){
            gui::Gui::Scope index(ui,std::uint64_t(w.drumPad));
            edited|=pitchOffsetBox(offsetWidget("drum-pad"),L(titleText),field,cell.takeTop(18).shrink(3,0),
                                   value,lo,hi,step,format,!busy,{},reset,L("Pitch"));
        }else edited|=ui.number("amount",field,value,lo,hi,step,format,!busy,{},{reset});
    };
    if(w.drumPage==0){
        const auto sampleArea=inner.cutTop(22).takeTop(78);
        const auto &layer=pad.layers[w.drumLayer];
        ui.label(caption.takeLeft(74),L("Waveform"),t.accent,t.smallFont);
        const auto file=pathFromUtf8(layer.asset);
        ui.label(caption.cutLeft(75),layer.asset.empty()?L("No sample"):pathToUtf8(file.filename()),t.text,t.smallFont,Align::Right);
        ui.inset(sampleArea);
        const auto wave=sampleArea.shrink(4);
        const auto *peaks=layer.asset.empty()?nullptr:playlistWaveform(layer.asset);
        if(peaks && !peaks->empty()){
            dl.hline(wave.x,wave.right(),wave.cy(),t.separator);
            waveformColumns(*peaks,wave.x,wave.w,0,wave.w,wave.x,wave.right(),false,
                [&](double x,double barWidth,float peak){
                    const float h=std::max(.5f,peak*wave.h*.5f);
                    dl.vline(float(x),wave.cy()-h,wave.cy()+h,t.lcdText,float(barWidth));
                });
        }else ui.label(wave,L(layer.asset.empty()?"Drop audio files on a drum pad.":peaks?"Sample unavailable":"Loading waveform..."),
                       t.textDim,t.smallFont,Align::Center);
        if(!layer.asset.empty() && ui.hoverable(sampleArea))ui.tooltip(layer.asset);
        std::string dropped;
        if(!busy && ui.dropTarget(sampleArea.intersect(ui.clip()),"asset",&dropped)){
            try{
                auto next=kit;
                loadLayer(next.pads[w.drumPad],w.drumLayer,pathFromUtf8(dropped),base_);
                checkKitFiles(next,base_);
                kit=std::move(next);
                edited=true;
            }catch(const std::exception &e){status_=L(e.what());}
        }
        const auto layers=inner.cutTop(107).takeTop(24);
        const auto load=layers.takeRight(std::min(132.f,layers.w*.38f));
        ui.label(layers.cutRight(load.w),L("Velocity layers"),t.accent,t.smallFont);
        if(ui.button(L("Choose file..."),load,gui::ButtonStyle::Normal,!busy))
            requestFile(FileDialogKind::AudioClip,[this,id,number=w.drumPad,l=w.drumLayer](const auto &path){
                assignDrumFile(id,number,l,path);
            });
        const auto row=inner.cutTop(136).takeTop(25);
        for(int i=0;i<4;++i){
            gui::Gui::Scope scope(ui,std::uint64_t(i));
            const auto cell=Rect{row.x+i*(row.w+4)/4,row.y,(row.w-12)/4,row.h};
            const auto &l=pad.layers[i];
            const auto state=w.drumLayer==i?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal;
            const auto labelText=std::to_string(i+1)+(l.asset.empty()?"   –":"   ·   "+std::to_string(l.firstVelocity));
            if(ui.button(labelText,cell,state,true,l.asset.empty()?L("No sample"):l.asset))w.drumLayer=i;
        }
        const auto bottom=inner.takeBottom(26);
        auto &selected=pad.layers[w.drumLayer];
        const auto remove=bottom.takeRight(27);
        const auto number=bottom.cutRight(34).takeRight(78);
        ui.label(bottom.cutRight(118),L("Minimum velocity"),t.text,t.smallFont);
        const int min=w.drumLayer==0?1:pad.layers[w.drumLayer-1].firstVelocity+1;
        const int max=w.drumLayer==3?127:pad.layers[w.drumLayer+1].firstVelocity-1;
        edited|=ui.integer("velocity",number,selected.firstVelocity,min,max,!busy && w.drumLayer>0 && min<max);
        if(ui.iconButton("remove",Icon::Trash,remove,false,L("Clear this layer"),!busy && !selected.asset.empty())){
            selected.asset.clear();
            if(!pad.assigned())pad.name.clear();
            edited=true;
        }
    }else{
        ui.label(caption,L("Pad envelope"),t.accent);
        ui.label(caption,"ADSR",t.textDim,t.smallFont,Align::Right);
        const auto graph=inner.cutTop(24).takeTop(78);
        ui.inset(graph);
        const auto plot=graph.shrink(10,8);
        const double total=.3+pad.attack+pad.decay+pad.release;
        const float width=plot.w/float(total);
        const float y=plot.bottom()-float(pad.sustain)*plot.h;
        const float peak=plot.x+float(pad.attack)*width;
        const float sustain=peak+float(pad.decay)*width;
        const std::array<gui::Vec2,5> points{{{plot.x,plot.bottom()},{peak,plot.y},{sustain,y},
                                            {sustain+.3f*width,y},{plot.right(),plot.bottom()}}};
        for(int i=1;i<5;++i)dl.line(points[i-1],points[i],t.green,2);
        for(const auto &p:points)dl.roundFill({p.x-2,p.y-2,4,4},2,t.lcdText);
        const auto row=inner.takeBottom(88);
        auto col=[&](int i){return Rect{row.x+i*row.w/4,row.y,row.w/4,row.h};};
        dial(col(0),"Attack",pad.attack,0,30,.001,0,"%.3f s");
        dial(col(1),"Decay",pad.decay,0,30,.001,0,"%.3f s");
        dial(col(2),"Sustain",pad.sustain,0,1,.01,1,"%.3f");
        dial(col(3),"Release",pad.release,0,30,.001,.04,"%.3f s");
    }
    const auto mixer=details.cutTop(217);
    dl.roundFill(mixer,3,t.panelAlt);
    dl.roundStroke(mixer,3,t.border);
    const auto body=mixer.shrink(8,8);
    const auto toggle=body.takeTop(24);
    const std::string_view gates[]{L("One-shot"),L("Gate")};
    const int gate=ui.segmented("gate",toggle.takeLeft(toggle.w*.53f),gates,int(!pad.oneShot),!busy);
    if(gate!=int(!pad.oneShot)){pad.oneShot=gate==0;edited=true;}
    const auto actions=toggle.cutLeft(toggle.w*.53f+7);
    edited|=ui.toggle(L("Mute"),actions.takeLeft(actions.w*.5f-2),pad.muted,!busy);
    edited|=ui.toggle(L("Solo"),actions.takeRight(actions.w*.5f-2),pad.solo,!busy);
    const auto row=body.cutTop(31).takeTop(80);
    const auto col=[&](int i){return Rect{row.x+i*row.w/3,row.y,row.w/3,row.h};};
    dial(col(0),"Gain",pad.gain,0,4,.01,1,"%.2f");
    dial(col(1),"Pan",pad.pan,-1,1,.01,0,"%.2f");
    dial(col(2),"Pitch (cents)",pad.cents,-4800,4800,.1,0,"%+.2f");
    const auto group=body.takeBottom(23);
    ui.label(group.cutRight(99),L("Choke group (0 = off)"),t.text,t.smallFont);
    edited|=ui.integer("choke",group.takeRight(94),pad.choke,0,16,!busy,{},{0});
    if(ui.hoverable(group))ui.tooltip(L("Only the most recent hit in the same group keeps sounding."));
    const auto hint=f.row(21);
    ui.icon(hint.takeLeft(17),Icon::Headphones,t.accent);
    ui.label(hint.cutLeft(23),L("Click a pad to audition. Drag samples onto pads or choose a layer. F7 opens the piano roll."),t.textDim,t.smallFont);
    if(edited)channel.pluginState=writeDrumKit(kit);
}
}
