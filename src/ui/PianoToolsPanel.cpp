// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/NoteQuantize.h"
#include "ui/RollMarkerTimeline.h"
#include <algorithm>

namespace cw {
namespace {
using gui::Icon;
using gui::Key;
struct ToolItem {
    PianoNoteTool tool;
    const char *name;
    const char *shortcut;
    Key key;
    unsigned mod;
    Icon icon;
    bool immediate=false;
};
constexpr ToolItem tools[]={
    {PianoNoteTool::Legato,"Quick legato","Ctrl+L",Key::L,gui::ModCtrl,Icon::Link,true},
    {PianoNoteTool::Articulate,"Articulate","Alt+L",Key::L,gui::ModAlt,Icon::TimeStretch},
    {PianoNoteTool::Chop,"Quick chop","Ctrl+U",Key::U,gui::ModCtrl,Icon::Slice,true},
    {PianoNoteTool::Chop,"Chop","Alt+U",Key::U,gui::ModAlt,Icon::Slice},
    {PianoNoteTool::Glue,"Glue","Ctrl+G",Key::G,gui::ModCtrl,Icon::Link,true},
    {PianoNoteTool::Arpeggiate,"Arpeggiate","Alt+A",Key::A,gui::ModAlt,Icon::Note},
    {PianoNoteTool::Strum,"Strum","Alt+S",Key::S,gui::ModAlt,Icon::Note},
    {PianoNoteTool::Flam,"Flam","Alt+F",Key::F,gui::ModAlt,Icon::Duplicate},
    {PianoNoteTool::Claw,"Claw machine","Alt+W",Key::W,gui::ModAlt,Icon::Slice},
    {PianoNoteTool::Limit,"Limit / transpose","Alt+K",Key::K,gui::ModAlt,Icon::Transpose},
    {PianoNoteTool::Flip,"Flip score","Alt+Y",Key::Y,gui::ModAlt,Icon::Transpose},
    {PianoNoteTool::Random,"Randomize","Alt+R",Key::R,gui::ModAlt,Icon::Note},
    {PianoNoteTool::Levels,"Scale levels","Alt+X",Key::X,gui::ModAlt,Icon::Velocity},
    {PianoNoteTool::Lfo,"Low-frequency oscillator","Alt+O",Key::O,gui::ModAlt,Icon::Wave},
};
}

void AppShell::pianoToolsMenu(gui::Rect rect){
    if(!g().beginCombo("piano-more",rect,L("More"),290,true,L("Piano roll tools")))return;
    if(g().menuItem(L(tools[0].name),tools[0].shortcut,false,true,tools[0].icon))
        openPianoTool(tools[0].tool,true);
    if(g().menuItem(L(tools[1].name),tools[1].shortcut,false,true,tools[1].icon))
        openPianoTool(tools[1].tool);
    g().menuSeparator();
    if(g().menuItem(L("Quick quantize"),"Ctrl+Q",false,true,Icon::Quantize))quickQuantizePending_=1;
    if(g().menuItem(L("Quick quantize starts"),"Shift+Q"))quickQuantizePending_=2;
    if(guide_.open && guide_.rollCue==RollCue::More)guideRollCue(RollCue::Quantizer,{});
    if(g().menuItem(L("Quantizer"),"Alt+Q"))openQuantize();
    g().menuSeparator();
    for(std::size_t i=2;i<std::size(tools);++i){
        if(i==5 || i==12)g().menuSeparator();
        const auto &item=tools[i];
        if(g().menuItem(L(item.name),item.shortcut,false,true,item.icon))openPianoTool(item.tool,item.immediate);
    }
    g().endCombo();
}

void AppShell::pianoToolsShortcuts(){
    if(g().key(Key::Q,gui::ModCtrl,false))quickQuantizePending_=1;
    if(g().key(Key::Q,gui::ModShift,false))quickQuantizePending_=2;
    if(g().key(Key::Q,gui::ModAlt,false))openQuantize();
    for(const auto &item:tools)
        if(g().key(item.key,item.mod,false)){openPianoTool(item.tool,item.immediate);return;}
}

void AppShell::openPianoTool(PianoNoteTool tool,bool immediate){
    const auto &pattern=document_.patterns[patternIndex_];
    pianoTool_=tool;
    pianoToolPattern_=pattern.id;
    pianoToolChannel_=document_.channels[channelIndex_].id;
    pianoToolSettings_={};
    auto &s=pianoToolSettings_;
    s.step=4.*snapNumerator_/snapDivision_;
    switch(tool){
    case PianoNoteTool::Chop:s.gate=100.;break;
    case PianoNoteTool::Strum:s.spacing=.04;break;
    case PianoNoteTool::Flam:s.step=.25;s.spacing=.06;s.velocity=45.;break;
    case PianoNoteTool::Claw:s.gate=75.;s.spacing=.25;break;
    case PianoNoteTool::Random:
        s.generate=pianoToolTargets(pattern,effectiveNoteSelection(),pianoToolChannel_).empty();
        s.lowest=-900.;s.highest=1500.;s.amount=75.;s.variation=10.;
        break;
    default:break;
    }
    if(immediate)pianoToolPending_=true;
    else showPanel("piano-note-tool",pianoToolsOpen_);
}

void AppShell::applyPianoTool(){
    auto next=document_;
    const auto pattern=std::ranges::find(next.patterns,pianoToolPattern_,&Pattern::id);
    if(pattern==next.patterns.end() || pattern->audioClip ||
       std::ranges::find(next.channels,pianoToolChannel_,&Channel::id)==next.channels.end())return;
    const auto targets=pianoToolTargets(*pattern,effectiveNoteSelection(),pianoToolChannel_);
    const auto pitch=rollPitchSnapMarkers(document_,*pattern,pianoToolChannel_,clipSelection_,playbackBeat());
    const auto meter=rollMarkers(document_,pattern->id,pianoToolChannel_,clipSelection_,playbackBeat());
    try{
        applyPianoNoteTool(*pattern,document_,pianoToolChannel_,targets,pianoTool_,pianoToolSettings_,pitch,meter);
        if(next==document_){status_=L("No notes changed.");return;}
        validate(next);
        auto before=document_;
        document_=std::move(next);
        changed(before);
        const auto it=std::ranges::find(document_.patterns,pianoToolPattern_,&Pattern::id);
        auto selected=effectiveNoteSelection();
        std::unordered_set<std::string> remaining;
        for(const auto &note:it->notes)if(selected.contains(note.id))remaining.insert(note.id);
        noteSelection_=std::move(remaining);
        if(!selected_.empty() && !noteSelection_.contains(selected_))selected_.clear();
        pianoToolsOpen_=false;
    }catch(const std::exception &error){status_=L(error.what());}
}

void AppShell::pianoToolsPanel(){
    if(std::exchange(pianoToolPending_,false))applyPianoTool();
    if(!pianoToolsOpen_)return;
    const auto current=document_.patterns[patternIndex_].id==pianoToolPattern_ &&
        document_.channels[channelIndex_].id==pianoToolChannel_;
    if(!current){pianoToolsOpen_=false;return;}
    const auto item=std::ranges::find_if(tools,[&](const auto &entry){return entry.tool==pianoTool_ && !entry.immediate;});
    if(item==std::end(tools))return;
    auto f=dialog("piano-note-tool",L(item->name),pianoToolsOpen_,480);
    bool invalidOffset=false;
    if(f){
        f->stretchNumericFields();
        auto &s=pianoToolSettings_;
        const auto &pattern=document_.patterns[patternIndex_];
        const auto targets=pianoToolTargets(pattern,effectiveNoteSelection(),pianoToolChannel_);
        const auto step=[&]{f->number(L("Step / beats"),s.step,1./128.,16,1./16.,"%.4f");};
        const auto gate=[&]{f->slider(L("Gate / percent"),s.gate,1.,200.,"%.0f%%");};
        const auto seed=[&]{f->integer(L("Random seed"),s.seed,0,1000000);};
        const auto pitchRange=[&]{
            pitchOffsetField(*f,"Lowest pitch vs A4",s.lowest,-9000,8400,1,"%+.2f","¢",{},&invalidOffset);
            pitchOffsetField(*f,"Highest pitch vs A4",s.highest,-9000,8400,1,"%+.2f","¢",{},&invalidOffset);
            const auto label=[&](double cents){
                const auto name=describePitch(document_.referenceHz*std::exp2(cents/1200.),document_.referenceHz,flatNames_);
                return name.name+" · "+name.frequency;
            };
            f->valueRow(L("Pitch range"),label(s.lowest)+" → "+label(s.highest));
        };
        const auto levelOptions=[&](bool randomize=false){
            f->heading(L("Note levels"));
            if(!randomize)f->slider(L("Velocity / percent"),s.velocity,0.,200.,"%.0f%%");
            f->slider(L("Pan offset"),s.pan,randomize?0.:-100.,100.,"%+.0f%%");
            f->slider(L("Volume offset"),s.volume,randomize?0.:-100.,100.,"%+.0f%%");
            f->slider(L("Pressure offset"),s.pressure,randomize?0.:-100.,100.,"%+.0f%%");
            f->slider(L("Brightness offset"),s.brightness,randomize?0.:-100.,100.,"%+.0f%%");
            pitchOffsetField(*f,"Pitch offset",s.pitch,randomize?0.:-2400.,2400.,1,"%+.2f","¢",0.,&invalidOffset);
        };
        switch(pianoTool_){
        case PianoNoteTool::Articulate:
            gate();
            f->number(L("Gap / beats"),s.spacing,0,4,.01,"%.3f");
            f->slider(L("Length variation"),s.variation,0.,100.,"%.0f%%");
            f->checkbox(L("Use original note length"),s.useNoteLength);
            seed();
            break;
        case PianoNoteTool::Chop:
            step();gate();levelOptions();
            break;
        case PianoNoteTool::Arpeggiate:
            f->combo(L("Direction"),s.order,{L("Up"),L("Down"),L("Up and down"),L("Random")});
            f->integer(L("Octaves"),s.octaves,1,5);
            step();gate();
            if(s.order==3)seed();
            levelOptions();
            break;
        case PianoNoteTool::Strum:
            f->combo(L("Direction"),s.order,{L("Up"),L("Down")});
            f->number(L("Note spacing / beats"),s.spacing,.001,1.,.005,"%.3f");
            f->slider(L("Velocity slope"),s.variation,-100.,100.,"%+.0f%%");
            f->checkbox(L("Keep note ends"),s.keepEnd);
            f->checkbox(L("Alternate direction"),s.alternate);
            break;
        case PianoNoteTool::Flam:
            f->number(L("Grace-note lead / beats"),s.spacing,.001,.25,.005,"%.3f");
            f->slider(L("Grace note velocity"),s.velocity,1.,100.,"%.0f%%");
            break;
        case PianoNoteTool::Claw:
            step();gate();
            f->slider(L("Compress removed space"),s.spacing,0.,.99,"%.2f");
            break;
        case PianoNoteTool::Limit:
            pitchRange();
            f->number(L("Semitones"),s.transpose,-120,120,1,"%+.0f");
            pitchOffsetField(*f,"Fine offset",s.fine,-1200,1200,1,"%+.2f","¢",0.,&invalidOffset);
            f->combo(L("Align to project tuning"),s.snap,{L("Off"),L("Nearest"),L("Above"),L("Below")});
            break;
        case PianoNoteTool::Flip:
            f->checkbox(L("Flip time"),s.horizontal);
            f->checkbox(L("Flip pitch"),s.vertical);
            f->pushDisabled(!s.horizontal);
            f->checkbox(L("Mirror note starts"),s.keepStarts);
            f->popDisabled();
            break;
        case PianoNoteTool::Random:
            f->pushDisabled(targets.empty());
            f->checkbox(L("Generate note pattern"),s.generate);
            f->popDisabled();
            if(s.generate){
                if(targets.empty())f->integer(L("Bars"),s.bars,1,32,4);
                pitchRange();
                f->checkbox(L("Use active tuning"),s.quantizePitch);
                step();gate();
                f->slider(L("Density"),s.amount,0.,100.,"%.0f%%");
                f->integer(L("Polyphony"),s.polyphony,1,8);
                f->checkbox(L("Glue repeated pitches"),s.merge);
            }
            f->slider(s.generate?L("Length variation"):L("Velocity variation"),s.variation,0.,100.,"%.0f%%");
            seed();
            levelOptions(!s.generate);
            break;
        case PianoNoteTool::Levels:
        case PianoNoteTool::Lfo:{
            int property=int(s.property);
            if(f->combo(L("Note property"),property,{L("Velocity"),L("Pan"),L("Pitch bend"),L("Volume"),
                                                    L("Pressure"),L("Brightness")}))
                s.property=PianoNoteProperty(property);
            f->slider(L("Center"),s.center,0.,100.,"%.0f%%");
            if(pianoTool_==PianoNoteTool::Levels){
                f->slider(L("Multiply"),s.gain,-200.,300.,"%+.0f%%");
                f->slider(L("Offset"),s.offset,-100.,100.,"%+.0f%%");
                f->slider(L("Tension"),s.tension,-2.,2.,"%+.2f");
            }else{
                f->combo(L("Waveform"),s.waveform,{L("Sine"),L("Triangle"),L("Square"),L("Saw")});
                f->number(L("Rate / cycles per beat"),s.rate,.01,32,.01,"%.2f");
                f->slider(L("Amount percent"),s.amount,0.,100.,"%.0f%%");
                f->slider(L("Phase"),s.phase,0.,360.,"%.0f°");
                f->checkbox(L("Sweep to end settings"),s.sweep);
                if(s.sweep){
                    f->number(L("End rate / cycles per beat"),s.endRate,.01,32,.01,"%.2f");
                    f->slider(L("End amount"),s.endAmount,0.,100.,"%.0f%%");
                }
            }
            break;
        }
        default:break;
        }
        f->separator();
        f->valueRow(L("Target notes"),std::to_string(targets.size()));
        if(f->button(L("Reset")))openPianoTool(pianoTool_);
        f->sameLine();
        f->pushDisabled(invalidOffset || pattern.audioClip.has_value() ||
            (targets.empty() && !(pianoTool_==PianoNoteTool::Random && s.generate)));
        if(f->button(L("Apply"),gui::ButtonStyle::Accent))applyPianoTool();
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Cancel")))pianoToolsOpen_=false;
    }
    endDialog("piano-note-tool",f);
}
} // namespace cw
