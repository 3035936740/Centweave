// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/RasterPresets.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include "instruments/rastertone/SynthEngine.h"

namespace cw {
using gui::Rect;
using gui::ButtonStyle;
using gui::Icon;
using gui::mix;

namespace {
// A one-cycle thumbnail rendered with an independent voice. Noise uses a shorter
// period so multiple changes are visible. No live voices are started or retuned.
using RasterTrace = std::array<float, 128>;
const RasterTrace &rasterTrace(int tone) {
    static const auto traces = [] {
        std::array<RasterTrace, rasterFirstCustomTone> result{};
        for (int i=0; i<rasterFirstCustomTone; ++i) {
            rastertone::SynthEngine synth;
            synth.prepare(22050);
            rastertone::Preset p;
            p.tone=i;
            synth.noteOn(1,22050./(i==3 || i==6 ? 4 : 128),1.f,p);
            std::array<float,512> audio{};
            synth.render(audio.data(),256,p,.25f,0,0);
            auto &trace=result[i];
            float peak=.000001f;
            for (int j=0; j<128; ++j) {
                trace[j]=audio[(128+j)*2];
                peak=std::max(peak,std::abs(trace[j]));
            }
            for(auto &v:trace)v/=peak;
        }
        return result;
    }();
    return traces[std::clamp(tone,0,rasterFirstCustomTone-1)];
}

void rasterGrid(gui::Gui &ui, Rect plot, float baseline) {
    const auto &t=ui.theme();
    auto &dl=ui.dl();
    ui.inset(plot);
    for(int i=1;i<16;++i)
        dl.vline(plot.x+plot.w*i/16,plot.y+1,plot.bottom()-1,i%4?t.separator:t.borderLight);
    for(int i=1;i<4;++i)
        dl.hline(plot.x+1,plot.right()-1,plot.y+plot.h*i/4,t.separator);
    dl.hline(plot.x+1,plot.right()-1,baseline,t.borderLight);
}

// In 32-step mode the synth reads the even entries. Keep the odd entries
// intact so switching back to the 64-step table is non-destructive.
template <std::size_t N,class Window>
bool rasterDrawTable(gui::Gui &ui, Rect outer, std::array<float,N> &values,
                     const std::array<float,N> &defaults, float low, bool coarse, bool enabled,
                     const char *hint, Window &window) {
    const auto &t=ui.theme();
    auto &dl=ui.dl();
    const Rect plot=outer.shrink(4,6);
    const float baseline=low<0?plot.cy():plot.bottom();
    rasterGrid(ui,outer,baseline);
    const int stride=coarse?2:1;
    const int count=int(N)/stride;
    const float width=plot.w/count;
    const auto press=ui.behavior(ui.id("table"),outer,enabled);
    const auto mouse=ui.mouse();
    auto index=[&](float x){return std::clamp(int((x-plot.x)/width),0,count-1);};
    auto quantize=[&](float v){return coarse?std::round(v*8.f)/8.f:v;};
    if(press.rightClicked && enabled && !press.held) {
        window.rasterLineTable=window.rasterTable;
        window.rasterLineMoved=false;
    }
    if(!enabled || press.pressed || (!ui.down(1) && !ui.released(1)) ||
       window.rasterLineTable!=window.rasterTable)window.rasterLineTable=-1;
    const bool line=window.rasterLineTable>=0;
    auto preview=values;
    if(line || press.held || press.pressed) {
        auto prev=line?ui.pressPosition(1):press.pressed?mouse:
            gui::Vec2{mouse.x-ui.mouseDelta().x,mouse.y-ui.mouseDelta().y};
        if(line && std::hypot(mouse.x-prev.x,mouse.y-prev.y)>=3.f)window.rasterLineMoved=true;
        if(!line && ui.shift())prev.y=ui.pressPosition().y;
        const float endY=ui.shift()?prev.y:mouse.y;
        const int a=index(prev.x), b=index(mouse.x);
        for(int i=std::min(a,b); i<=std::max(a,b); ++i) {
            const float u=a==b?1.f:float(i-a)/float(b-a);
            const float y=prev.y+(endY-prev.y)*u;
            preview[i*stride]=quantize(std::clamp(low+(plot.bottom()-y)/plot.h*(1-low),low,1.f));
        }
        if(line && !window.rasterLineMoved)preview=ui.released(1)?defaults:values;
    }
    const bool edited=(!line || ui.released(1)) && preview!=values;
    if(edited)values=preview;
    if(ui.released(1))window.rasterLineTable=-1;
    const int hover=(press.hovered || press.held || line)?index(mouse.x):-1;
    float last=baseline;
    for(int i=0; i<count; ++i) {
        const float x=plot.x+i*width;
        const float y=plot.bottom()-(quantize(preview[i*stride])-low)/(1-low)*plot.h;
        const auto color=i==hover?t.textBright:t.accent;
        if(i==hover)dl.fill({x,plot.y,width,plot.h},mix(t.panelInset,t.accent,.19f));
        dl.fill({x,std::min(y,baseline),std::max(1.f,width-1),std::abs(y-baseline)},
                mix(t.panelInset,t.accent,i==hover?.53f:.29f));
        dl.line({x,y},{x+width,y},color,2);
        if(i)dl.line({x,last},{x,y},t.accent,1);
        last=y;
    }
    if(hover>=0) {
        char value[48];
        std::snprintf(value,sizeof(value),"%d / %d    %+.3f",hover+1,count,quantize(preview[hover*stride]));
        const Rect badge=(hover<count/2?plot.takeRight(115):plot.takeLeft(115)).takeTop(18);
        dl.roundFill(badge,3,t.panelInset);
        ui.label(badge,value,t.textBright,t.smallFont,gui::Align::Center);
        ui.hint(hint);
    }
    return edited;
}

void rasterSequenceView(gui::Gui &ui, Rect outer, const RasterSequence &s) {
    const auto &t=ui.theme();
    rasterGrid(ui,outer,outer.cy());
    if(s.events.empty())return;
    int lo=s.rootNote-2,hi=s.rootNote+2;
    for(const auto &e:s.events) {lo=std::min(lo,e.note);hi=std::max(hi,e.note);}
    auto plot=outer.shrink(6,9);
    const auto step=plot.w/std::max(s.lengthTicks,1);
    for(const auto &e:s.events) {
        const auto x=plot.x+step*e.tick;
        const auto y=plot.bottom()-plot.h*(e.note-lo)/(hi-lo);
        ui.dl().fill(Rect{x,y-3,std::max(2.f,step-1),6}.intersect(outer),t.accent);
    }
}
} // namespace

void AppShell::rasterTonePanel(Form &f, bool busy, std::size_t index, ChannelSettingsWindow &window) {
    auto &ui=g();
    auto &dl=ui.dl();
    const auto &t=ui.theme();
    auto &channel=document_.channels[index];
    auto settings=readRasterSettings(channel.pluginState);
    bool edited=false;
    const auto banner=f.row(54);
    window.drop=banner.intersect(ui.clip());
    dl.gradient(banner,t.toolbarTop,t.toolbarBottom);
    gui::drawSkin(dl,banner,t,gui::SkinSurface::Toolbar);
    dl.stroke(banner,t.border);
    const auto display=banner.shrink(9,7);
    const auto emblem=display.takeLeft(40);
    ui.inset(emblem);
    ui.icon(emblem.centered(29,29),Icon::Synth,t.accent);
    const auto *save=L("Save current tone...");
    const auto *load=L("Load custom tone...");
    const float testWidth=ui.font().measure(L("Pitch accuracy test"),ui.fontSize())+26.f;
    Form test(ui,display.takeRight(testWidth).centered(testWidth,26));
    test.pushDisabled(busy);
    const bool testing=pitchTestButton(test,index);
    test.popDisabled();
    if(testing)return;
    const auto header=display.cutRight(testWidth+6);
    const float actionWidth=std::min(std::max(90.f,header.w-166.f),
        ui.font().measure(load,ui.fontSize())+ui.font().measure(save,ui.fontSize())+52);
    const auto actions=header.takeRight(actionWidth);
    const float saveWidth=std::min(ui.font().measure(save,ui.fontSize())+24.f,actionWidth*.47f);
    const auto info=header.cutLeft(50).cutRight(actionWidth+6);
    ui.label(info.takeTop(22),"RasterTone",t.textBright,t.titleFont+4);
    ui.label(info.cutTop(22),std::to_string(int(std::lround(settings.internalRate)))+" Hz   /   "+
             std::to_string(settings.bits)+" bit",t.textDim,t.smallFont);
    const PresetTarget target{PresetTarget::Kind::Channel,channel.id};
    if(ui.button(save,actions.takeLeft(saveWidth).centered(saveWidth,26),ButtonStyle::Normal,!busy)) {
        runPresetAction(target,PresetAction::Save);
        return;
    }
    const auto read=actions.cutLeft(saveWidth+5);
    if(ui.button(load,read.centered(read.w,26),ButtonStyle::Normal,!busy)) {
        runPresetAction(target,PresetAction::Browse);
        return;
    }
    const std::string_view pages[]{L("Tone and modulation"),L("Rendering and timing"),L("Mix and envelope")};
    window.rasterPage=ui.segmented("raster-pages",f.row(27),pages,window.rasterPage);
    if(window.rasterPage==2)return;

    auto extensionMode=[&] {
        if(settings.sequence)return;
        int extension=settings.extension+1;
        if(f.combo(L("Note extension"),extension,{L("Legacy gated notes"),L("Native cell"),
                                                 L("Extension line"),L("Fade-out extension")},2)) {
            settings.extension=extension-1;
            edited=true;
        }
    };
    f.pushDisabled(busy);
    if(window.rasterPage==1) {
        f.heading(L("Rendering and timing"));
        edited|=f.number(L("Internal sample rate"),settings.internalRate,8000,RasterSettings::maxRate,1,"%.0f","Hz",48000);
        constexpr int rates[]{11025,22050,44100,48000};
        const auto quick=f.controlRow(23);
        for(int i=0;i<4;++i) {
            const float w=quick.w/4;
            const Rect cell{quick.x+i*w,quick.y,w-3,quick.h};
            if(ui.button(std::to_string(rates[i])+" Hz",cell,
                         settings.internalRate==rates[i]?ButtonStyle::Accent:ButtonStyle::Normal,!busy)) {
                settings.internalRate=rates[i];
                edited=true;
            }
        }
        int bits=settings.bits==8?0:settings.bits==16?1:settings.bits==32?2:3;
        if(f.combo(L("PCM bits"),bits,{"8","16","32","64"},1)) {
            static constexpr int values[]{8,16,32,64};
            settings.bits=values[bits];
            edited=true;
        }
        if(settings.bits==8)f.dim(L("8-bit PCM may silence very quiet tones. Raise the output gain if needed."));
        f.separator();
        extensionMode();
        edited|=f.number(L("Native BARS"),settings.bars,1./256,RasterSettings::maxBars,.01,"%.4f",{},4.);
        edited|=f.checkbox(L("Connection smoothing"),settings.smoothing,false);
        edited|=f.checkbox(L("Follow project tempo"),settings.followTempo,false);
        f.dim(L("Project tuning supplies each note's Hz."));
        f.separator();
        if(f.button(L("Reset RasterTone parameters"))) {
            settings=initialRasterSettings(channel.preset);
            window.rasterTable=0;
            edited=true;
        }
    } else {
        const auto &presets=rasterNamedPresets();
        const auto isCustom=[&]{return channel.preset>=rasterFirstCustomTone;};
        // A channel exposes a single custom sound. Older projects can refer to
        // another table. Keep playing that table until the user leaves it, then
        // carry it into the current position without discarding any table data.
        auto selectPreset=[&](int id) {
            if(!settings.sequence && isCustom()) {
                if(id==rasterFirstCustomPreset)return;
                if(channel.preset>rasterFirstCustomTone && settings.customTones)
                    std::swap(settings.customTones->front(),settings.customTones->at(channel.preset-rasterFirstCustomTone));
            }
            const int volume=settings.volume;
            applyRasterNamedPreset(settings,channel.preset,id);
            settings.volume=volume;
            edited=true;
        };
        const char *customName=L("Custom tone");
        const auto body=f.row(351);
        const auto rack=body.takeLeft(std::floor(body.w*.30f));
        const auto editor=body.cutLeft(rack.w+10);
        const Rect search=rack.takeTop(24);
        if(ui.textField("raster-search",search.cutRight(26),window.rasterSearch,L("Search sounds...")))
            window.rasterScroll=0;
        if(ui.iconButton("raster-clear",Icon::Close,search.takeRight(23),false,
                         L("Clear search"),!window.rasterSearch.empty())) {
            window.rasterSearch.clear();
            window.rasterScroll=0;
        }
        const auto contains=[&](std::string_view name) {
            return window.rasterSearch.empty() || std::ranges::search(name,window.rasterSearch,
                [](unsigned char a,unsigned char b){return std::tolower(a)==std::tolower(b);}).begin()!=name.end();
        };
        const auto customRow=rack.cutTop(29).takeTop(27);
        if(ui.selectable(customName,customRow,!settings.sequence && isCustom(),!busy,Icon::Wave))
            selectPreset(rasterFirstCustomPreset);
        std::vector<int> results;
        for(int i=0;i<int(presets.size());++i) {
            const auto &p=presets[i];
            if(p.id>=rasterFirstCustomPreset)continue;
            if(contains(p.name) || contains(L(p.name.data())) || contains(std::to_string(p.id)))
                results.push_back(i);
        }
        const auto list=rack.cutTop(60);
        ui.inset(list);
        const auto view=list.shrink(2);
        constexpr float step=24;
        const float extent=step*float(results.size());
        const auto origin=ui.beginScroll("raster-browser",view,extent,window.rasterScroll);
        if(results.empty())ui.label(view,L("No matching sounds"),t.textDim,t.fontSize,gui::Align::Center);
        for(std::size_t i=0;i<results.size();++i) {
            const Rect row{origin.x,origin.y+step*float(i),view.w-(extent>view.h?11.f:0.f),step};
            if(!row.overlaps(view))continue;
            const auto &p=presets[results[i]];
            gui::Gui::Scope scope(ui,std::uint64_t(p.id));
            const auto press=ui.behavior(ui.id("raster-preset"),row,!busy);
            if(press.clicked)selectPreset(p.id);
            const bool on=!settings.sequence && settings.namedPreset==p.id;
            if(on || press.hovered || i%2)
                dl.fill(row,on?mix(t.field,t.accent,.24f):press.hovered?t.menuHover:mix(t.field,t.fieldText,.045f));
            if(on)dl.fill(row.takeLeft(3),t.accent);
            ui.label(row.cutLeft(9).takeLeft(24),std::to_string(p.id),on?t.accent:t.textDim,t.smallFont);
            ui.label(row.cutLeft(35).cutRight(4),L(p.name.data()),t.fieldText,t.fontSize);
            if(press.hovered)ui.hint(p.name);
        }
        ui.endScroll();
        const std::string_view effects[]{L("None"),L("Slide"),L("Vibrato"),L("Fade out"),L("Fade in"),
            L("Fast fall"),L("Fast rise"),L("Double fall"),L("Rapid gate"),L("Double hit"),
            L("Orchestra hit"),"P","*",L("Octave down"),L("Octave up"),"E"};
        gui::Column column(editor,5);
        if(isCustom()) {
            if(!settings.customTones)settings.customTones=defaultRasterToneBank();
            const auto slot=std::size_t(channel.preset-rasterFirstCustomTone);
            auto &tone=settings.customTones->at(slot);
            static const auto factory=defaultRasterToneBank();
            const auto &defaults=factory.at(slot);
            const std::string_view tabs[]{L("Waveform table"),L("Pitch table"),L("Volume table")};
            window.rasterTable=ui.segmented("raster-tables",column.next(26),tabs,window.rasterTable);
            const auto plot=column.next(112);
            const char *tip=L("Shift: level · Right-drag: line · Right-click: reset");
            gui::Gui::Scope tab(ui,std::uint64_t(window.rasterTable));
            if(window.rasterTable==0) {
                edited|=rasterDrawTable(ui,plot,tone.waveform,defaults.waveform,-1,tone.waveformType==0,!busy,tip,window);
                const auto tools=column.next(24);
                const std::string_view formats[]{L("32 samples / 4-bit"),L("64 samples / float")};
                const auto format=tools.takeLeft(std::min(tools.w*.38f,std::max(126.f,
                    std::max(ui.font().measure(formats[0],t.fontSize),ui.font().measure(formats[1],t.fontSize))+24.f)));
                edited|=ui.combo("wave-resolution",format,tone.waveformType,formats,!busy,L("Wave resolution"),1);
                const auto shapes=tools.cutLeft(format.w+6);
                constexpr int shapeTone[]{5,0,1,4};
                const std::string_view shapeNames[]{L("Sine wave"),L("Triangle wave"),L("Square wave"),L("Saw wave")};
                for(int i=0;i<4;++i) {
                    const float w=(shapes.w+3)/4;
                    if(ui.button(shapeNames[i],{shapes.x+w*i,shapes.y,w-3,shapes.h},ButtonStyle::Normal,!busy)) {
                        const auto &trace=rasterTrace(shapeTone[i]);
                        for(int j=0;j<64;++j)tone.waveform[j]=trace[j*2];
                        edited=true;
                    }
                }
            } else {
                const bool pitch=window.rasterTable==1;
                if(pitch)edited|=rasterDrawTable(ui,plot,tone.pitch,defaults.pitch,-1,false,!busy,tip,window);
                else edited|=rasterDrawTable(ui,plot,tone.volume,defaults.volume,0,false,!busy,tip,window);
                const auto tools=column.next(24);
                auto param=[&](Rect r,const char *label,int &v,int max,int def) {
                    ui.label(r.takeLeft(r.w*.50f),label,t.textDim,t.smallFont);
                    edited|=ui.integer(label,r.takeRight(r.w*.50f),v,1,max,!busy,{},{double(def)});
                };
                const float w=tools.w*.29f;
                param(tools.takeLeft(w-6),L("Speed"),pitch?tone.pitchSpeed:tone.volumeSpeed,
                      RasterCustomTone::maxTableSpeed,16);
                param(tools.cutLeft(w).takeLeft(w-6),L("Depth"),pitch?tone.pitchDepth:tone.volumeDepth,
                      RasterCustomTone::maxTableDepth,12);
                const auto oneshot=tools.cutLeft(2*w);
                edited|=ui.checkbox(L("One-shot"),pitch?oneshot:oneshot.takeLeft(oneshot.w*.48f),
                                     pitch?tone.pitchOneShot:tone.volumeOneShot,!busy);
                if(!pitch) {
                    const std::string_view curves[]{L("Logarithmic"),L("Linear")};
                    edited|=ui.combo("volume-curve",oneshot.takeRight(oneshot.w*.51f),tone.volumeCurveType,
                                      curves,!busy,L("Volume table curve"),0);
                }
            }
            const auto controls=column.next(24);
            const auto amplitude=controls.takeLeft(controls.w*.34f);
            ui.label(amplitude.cutRight(50),L("Custom amplitude"),t.textDim,t.smallFont);
            edited|=ui.integer("custom-amplitude",amplitude.takeRight(48),tone.amplitude,1,
                                RasterCustomTone::maxAmplitude,!busy,{},{double(defaults.amplitude)});
            const auto fx=controls.cutLeft(amplitude.w+8);
            ui.label(fx.takeLeft(fx.w*.31f),L("Custom effect"),t.textDim,t.smallFont);
            edited|=ui.combo("custom-effect",fx.takeRight(fx.w*.68f),tone.effect,effects,!busy,L("Custom effect"));
            const auto tools=column.next(22);
            const auto reset=tools.takeRight(std::min(tools.w*.45f,ui.font().measure(L("Reset custom tone"),t.fontSize)+20));
            ui.label(tools.cutRight(reset.w+4),tip,t.textDim,t.smallFont);
            if(ui.button(L("Reset custom tone"),reset,ButtonStyle::Normal,!busy)) {
                tone=defaults;
                edited=true;
            }

        } else if(settings.sequence) {
            const auto row=column.next(26);
            ui.label(row.takeLeft(row.w*.68f),settings.sequence->name,t.textBright,t.titleFont);
            ui.label(row.takeRight(row.w*.32f),std::string(L("SFX events"))+"  "+
                std::to_string(settings.sequence->events.size()),t.textDim,t.smallFont,gui::Align::Right);
            rasterSequenceView(ui,column.next(112),*settings.sequence);
            ui.label(column.next(20),L("Note Off releases the key; SFX finishes naturally. Stop clears it."),
                     t.textDim,t.smallFont);
            if(ui.button(L("Edit SFX custom tables"),column.next(26),ButtonStyle::Normal,!busy)) {
                if(!settings.customTones)settings.customTones=defaultRasterToneBank();
                const auto event=std::ranges::find_if(settings.sequence->events,[](const RasterStep &e){
                    return e.tone>=rasterFirstCustomTone;
                });
                channel.preset=event==settings.sequence->events.end()?rasterFirstCustomTone:event->tone;
                edited=true;
            }
        } else {
            const std::string_view oscillators[]{L("Triangle wave"),L("Square wave"),L("Pulse 25%"),L("Noise"),
                L("Sawtooth wave"),L("Sine wave"),L("Short noise"),L("Pulse 12.5%"),L("Stepped triangle"),
                L("Tilted saw"),L("Organ"),L("Phaser triangle"),L("Sine sweep"),L("Decaying sweep"),L("Rising sweep")};
            const auto head=column.next(26);
            ui.label(head.takeLeft(head.w*.30f),L("Oscillator"),t.textDim,t.fontSize);
            if(ui.combo("oscillator",head.takeRight(head.w*.7f),channel.preset,oscillators,!busy)) {
                settings.namedPreset=-1;
                edited=true;
            }
            const auto area=column.next(112);
            rasterGrid(ui,area,area.cy());
            const auto plot=area.shrink(6,9);
            const auto &trace=rasterTrace(channel.preset);
            gui::Vec2 prev{};
            for(int i=0;i<int(trace.size());++i) {
                const gui::Vec2 pt{plot.x+i*plot.w/(trace.size()-1),plot.cy()-trace[i]*plot.h*.5f};
                if(i)dl.line(prev,pt,t.accent,2.f);
                prev=pt;
            }
            const auto mod=column.next(26);
            ui.label(mod.takeLeft(mod.w*.30f),L("Tone effect"),t.textDim,t.fontSize);
            if(ui.combo("tone-fx",mod.takeRight(mod.w*.70f),settings.effect,effects,!busy)) {
                settings.namedPreset=-1;
                edited=true;
            }
            ui.label(column.next(24),L("Choose Custom tone on the left to draw a waveform."),t.textDim,t.smallFont);
        }

        if(settings.sequence) {
            const auto row=editor.takeBottom(89);
            ui.label(row.takeTop(20),L("SFX tone, effect and pan come from each sequence event."),t.textDim,t.smallFont);
            ui.label(row.cutTop(28).takeTop(24).takeLeft(row.w*.35f),L("Output gain"),t.text,t.fontSize);
            edited|=ui.number("sfx-output",row.cutTop(28).takeTop(24).takeRight(row.w*.65f),settings.gain,
                               0,RasterSettings::maxGain,.01,"%.3f",!busy,{},{.25});
            if(ui.button(L("Use oscillator mode"),row.takeBottom(26),ButtonStyle::Normal,!busy)) {
                settings.sequence.reset();
                edited=true;
            }
        } else {
            const auto deck=editor.takeBottom(103);
            ui.inset(deck);
            auto dial=[&](int n,const char *label,double &value,double lo,double hi,double def,bool level=false) {
                gui::Gui::Scope scope(ui,label);
                const float w=deck.w/4;
                const auto box=Rect{deck.x+w*n,deck.y,w,deck.h}.shrink(5,5);
                if(n)dl.vline(box.x-5,box.y,box.bottom(),t.separator);
                ui.label(box.takeTop(19),label,t.text,t.smallFont,gui::Align::Center);
                const auto knob=box.cutTop(19).cutBottom(23).centered(46,46);
                bool modified=false;
                if(level) {
                    // Keep fine control of the usual sub-unity gain while exposing the full range.
                    double root=std::sqrt(value);
                    char hint[128];
                    std::snprintf(hint,sizeof(hint),"%s  %.3f",label,value);
                    if(ui.knob("dial",knob,root,0,std::sqrt(hi),std::sqrt(def),hint,
                               gui::KnobStyle::Unipolar,nullptr,!busy)) {
                        value=std::min(hi,root*root);
                        modified=true;
                    }
                    modified|=ui.number("value",box.takeBottom(22),value,lo,hi,.01,"%.3f",!busy,{},{def});
                } else {
                    modified=ui.knob("dial",knob,value,lo,hi,def,label,
                                      n==2?gui::KnobStyle::Bipolar:gui::KnobStyle::Unipolar,"%.0f",!busy);
                    int v=int(std::lround(value));
                    modified|=ui.integer("value",box.takeBottom(22),v,int(lo),int(hi),!busy,{},{def});
                    value=v;
                }
                edited|=modified;
                return modified;
            };
            int &vol=isCustom()?settings.customVolume:settings.volume;
            double volume=vol,expression=settings.expression;
            if(dial(0,L("Tone volume"),volume,0,RasterSettings::maxVolume,RasterSettings::defaultVolume))vol=int(volume);
            if(dial(1,L("Tone expression"),expression,0,RasterSettings::maxExpression,12))settings.expression=int(expression);
            constexpr double nativeSpan=RasterSettings::nativeMaxPan-1;
            constexpr double span=RasterSettings::maxPan-1;
            double pan=settings.pan==0?0:std::round((settings.pan-1)*span/nativeSpan-span*.5);
            if(dial(2,L("Tone pan"),pan,-span*.5,span*.5,0))
                settings.pan=pan==0?0:1+(pan+span*.5)*nativeSpan/span;
            dial(3,L("Output gain"),settings.gain,0,RasterSettings::maxGain,.25,true);
        }
        extensionMode();
    }
    f.popDisabled();
    if(edited)channel.pluginState=writeRasterSettings(settings);
    generalPreview(f,busy,index,window);
}
} // namespace cw
