// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/Font.h"
#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace cw {
namespace {
enum Scope { All, Project, Windows, BothEditors, Navigation, Playlist, Roll, RollTools,
             Linking, FjsKeys, RttKeys, Automation, Rack, Preview, Typing, Text, Count };
constexpr std::array<const char *,Count> scopes{
    "All shortcuts","Project and playback","Workspace windows","Shared editing tools","Timeline navigation",
    "Playlist and clips","Piano roll and notes","Piano roll processing","Pitch links and slides",
    "FJS spellings","RTT constraints",
    "Automation and tempo","Channel rack and mixer","Preview controls","Typing piano keys","Text and numbers"
};
struct Entry { Scope scope; const char *keys, *description; };
constexpr Entry entries[]{
#include "ui/ShortcutEntries.inc"
};

std::string searchable(std::string_view value,bool chord=false) {
    std::string s;
    bool gap=false;
    for(unsigned char ch:value) {
        // Ignore spacing in "Ctrl + Alt" but keep word boundaries in actions.
        // Otherwise a search for RTT also matches "insert to ...".
        if(ch==' ' || ch=='\t') {gap=!chord && !s.empty();continue;}
        if(chord && ch=='+')continue;
        if(gap) {s+=' ';gap=false;}
        s+=char(ch>='A' && ch<='Z'?ch+32:ch);
    }
    return s;
}
}

void AppShell::shortcutHelpPanel() {
    if(!shortcutsOpen_)return;
    auto &ui=g();
    auto &window=dialogRect("shortcut-help",740,550);
    if(!ui.beginWindow("shortcut-help",L("Keyboard and mouse shortcuts"),window,&shortcutsOpen_,
                       gui::WindowCanMaximize,gui::Icon::Keyboard,{440,280})) {
        ui.endWindow();
        return;
    }
    const auto &t=ui.theme();
    const auto body=ui.windowContent().shrink(12);
    auto header=body.takeTop(26);
    const float category=std::min(212.f,header.w*.36f);
    std::array<std::string_view,Count> labels;
    for(std::size_t i=0;i<scopes.size();++i)labels[i]=L(scopes[i]);
    if(ui.combo("category",header.takeLeft(category),shortcutsSection_,labels))shortcutsScroll_=0;
    const auto query=header.cutLeft(category+8);
    if(ui.textField("search",query.cutRight(74),shortcutsSearch_,L("Search keys or actions")))shortcutsScroll_=0;
    if(ui.button(L("Clear"),query.takeRight(68),gui::ButtonStyle::Normal,!shortcutsSearch_.empty())) {
        shortcutsSearch_.clear();
        shortcutsScroll_=0;
    }
    const auto needle=searchable(shortcutsSearch_);
    const auto chord=searchable(shortcutsSearch_,true);
    const auto view=body.cutTop(60);
    const float width=view.w-14,keysWidth=std::clamp(width*.38f,142.f,253.f);
    struct Line {const char *keys,*label;float y,h;};
    std::vector<Line> lines;
    float height=0;
    int last=All,count=0;
    for(const auto &e:entries) {
        if(shortcutsSection_ && shortcutsSection_!=e.scope)continue;
        const auto *keys=L(e.keys),*label=L(e.description);
        if(!needle.empty() && (chord.empty() || (searchable(keys,true).find(chord)==std::string::npos &&
            searchable(e.keys,true).find(chord)==std::string::npos)) && searchable(label).find(needle)==std::string::npos &&
            searchable(e.description).find(needle)==std::string::npos && searchable(labels[e.scope]).find(needle)==std::string::npos &&
            searchable(scopes[e.scope]).find(needle)==std::string::npos)continue;
        if(last!=e.scope) {
            lines.push_back({nullptr,L(scopes[e.scope]),height,30});
            height+=30;
            last=e.scope;
        }
        const float h=std::max(ui.wrappedHeight(keysWidth-20,keys),ui.wrappedHeight(width-keysWidth-20,label))+12;
        lines.push_back({keys,label,height,h});
        height+=h;
        ++count;
    }
    ui.label(body.cutTop(29).takeTop(26),std::to_string(count)+"  ·  "+L("Click the target editor first. Text fields handle their own keys."),t.textDim,t.smallFont);
    ui.panel(view,t.panelInset,t.border);
    const auto start=ui.beginScroll("results",view,height,shortcutsScroll_);
    if(!count)ui.label(view.takeTop(64),L("No matches. Try another key or choose All shortcuts."),t.textDim,t.fontSize,gui::Align::Center);
    for(const auto &line:lines) {
        const gui::Rect row{start.x+1,start.y+line.y,width,line.h};
        if(!row.overlaps(view))continue;
        if(!line.keys) {
            ui.dl().fill(row,t.panelAlt);
            ui.label(row.cutLeft(10),line.label,t.accent);
        } else {
            if(ui.hoverable(row))ui.dl().fill(row,t.panelLight);
            ui.dl().hline(row.x,row.right(),row.bottom()-1,t.separator);
            ui.textWrapped(row.takeLeft(keysWidth).shrink(10,5),line.keys,t.textBright);
            ui.textWrapped(row.cutLeft(keysWidth).shrink(10,5),line.label,t.text);
        }
    }
    ui.endScroll();
    ui.endWindow();
}
} // namespace cw
