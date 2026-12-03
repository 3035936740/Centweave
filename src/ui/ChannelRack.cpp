#include "core/AdditiveSettings.h"
#include "core/AudioLoopRecording.h"
#include "core/RasterSettings.h"
#include "core/RasterPresets.h"
#include "core/RasterToneImport.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Channel rack: one FL-style row per instrument (mute light, pan and volume
// knobs, mixer route, channel button, pattern preview) plus the channel
// settings dialog.
#include "core/Paths.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <unordered_map>
namespace cw {
using gui::Icon;
using gui::Rect;
using gui::Rgba;
using gui::lighten;
using gui::mix;
using gui::withAlpha;
namespace {
Icon kindIcon(const std::string &kind) {
    if(kind == "sf2")return Icon::SoundFont;
    if(kind == "raster" || kind == "additive")return Icon::Synth;
    if(kind == "clap" || kind == "vst3")return Icon::Plugin;
    return Icon::AudioFile;
}
const char *kindLabel(const std::string &kind) {
    if(kind == "sf2")return "SoundFont";
    if(kind == "additive")return "Additive synthesizer";
    if(kind == "raster")return "RasterTone";
    if(kind == "clap")return "CLAP";
    if(kind == "vst3")return "VST3";
    return "Sampler";
}
} // namespace
void AppShell::selectChannel(std::size_t index) {
    if(index >= document_.channels.size())return;
    if(index != channelIndex_ && midiTake_)finishMidiRecording(true);
    if(index != channelIndex_){releaseMidiNotes();keyboardOff();}
    channelIndex_ = index;
    const auto &id = document_.channels[index].id;
    const auto part = std::find_if(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {return c.channelId == id;});
    if(part != document_.clips.end()) {
        const auto pattern = std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](const auto &p) {return p.id == part->patternId;});
        if(pattern != document_.patterns.end())patternIndex_ = std::size_t(pattern - document_.patterns.begin());
    }
    selected_.clear();
    noteSelection_.clear();
    sfPath_ = pathToUtf8(sf2Path());
}
void AppShell::addChannel(const std::string &kind) {
    if(document_.channels.size() >= 32 || recorder_ || midiTake_ || exportFuture_.valid())return;
    stop();
    const auto before = document_;
    Channel channel;
    channel.id = newId();
    channel.kind = kind;
    channel.asset.clear();
    channel.preset = 0;
    channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
    const auto number = std::to_string(document_.channels.size() + 1);
    if(kind == "sf2") {
        channel.name = "SF2 " + number;
        channel.asset = document_.channels.empty() ? Channel{}.asset : document_.channels[channelIndex_].kind == "sf2" ? document_.channels[channelIndex_].asset : Channel{}.asset;
    } else if(kind == "raster")channel.name = "RasterTone " + number;
    else if(kind == "additive")channel.name = "Additive " + number;
    else channel.name = "Sampler " + number;
    document_.channels.push_back(channel);
    changed(before);
    selectChannel(document_.channels.size() - 1);
    if(kind == "sampler")status_ = "Sampler added. Drop a WAV on its channel button or choose a sample in its settings.";
}

void AppShell::channelRack() {
    // Root window IDs must be queried before entering the rack/channel scopes.
    const bool rollInFront = g().isWindowFront("roll");
    if(!rackWin_.open)return;
    rackWin_.rect.w=std::max(230.f,rackWin_.rect.w);
    rackWin_.rect.h=std::max(150.f,rackWin_.rect.h);
    if(!g().beginWindow("rack", L("Channel rack"), rackWin_.rect, &rackWin_.open, gui::WindowCanMaximize, Icon::ChannelRack,{230,150})) {
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    const Rect content = g().windowContent();
    const bool busy = recorder_ || midiTake_ || bool(pluginTake_) || exportFuture_.valid();
    auto mixEdit = [&] {
        if(!mixBefore_)mixBefore_ = document_;
        mixEdited_ = true;
    };
    // ----- header: pattern selector and add menu
    const Rect header = content.takeTop(30);
    g().dl().gradient(header, t.panelLight, t.panel);
    g().dl().hline(header.x, header.right(), header.bottom() - 1, t.border);
    gui::Row bar(header.shrink(6, 4), 4);
    {
        const Rect patternBox = bar.next(std::min(170.f, header.w * .45f));
        if(g().beginCombo("pattern", patternBox, document_.patterns[patternIndex_].name, 220, true, L("Pattern"))) {
            for(std::size_t i = 0; i < document_.patterns.size(); ++i) {
                gui::Gui::Scope scope(g(), std::uint64_t(i));
                if(g().selectable(document_.patterns[i].name, g().menuRow(22), i == patternIndex_, true, Icon::PianoRoll)) {
                    patternIndex_ = i;selected_.clear();noteSelection_.clear();
                    g().closePopup();
                }
            }
            g().endCombo();
        }
    }
    const Rect addButton = bar.next(22);
    if(g().iconButton("add", Icon::Plus, addButton, false, L("Add instrument"), document_.channels.size() < 32 && !busy))g().togglePopup("add-channel");
    if(g().beginPopup("add-channel", addButton, 200)) {
        if(g().menuItem(L("Add SF2"), {}, false, true, Icon::SoundFont))addChannel("sf2");
        if(g().menuItem(L("Add sampler"), {}, false, true, Icon::AudioFile))addChannel("sampler");
        if(g().menuItem("RasterTone", {}, false, true, Icon::Synth))addChannel("raster");
        if(g().menuItem(L("Add additive synthesizer"), {}, false, true, Icon::Synth))addChannel("additive");
        g().menuSeparator();
        if(g().menuItem(L("Add plugin"), {}, false, true, Icon::Plugin))addPlugin();
        g().endPopup();
    }
    {
        char count[48];
        std::snprintf(count, sizeof(count), "%zu / 32", document_.channels.size());
        g().label(bar.fromRight(60), count, t.textDim, t.smallFont, gui::Align::Right);
    }

    // Add-menu actions can grow channels after draw() allocated the drop map.
    // Resize before writing this frame's rows, including the newly added source.
    trackDropRects_.resize(document_.channels.size());
    // ----- rows
    const bool compact=content.w<360;
    const float rowH = compact?62.f:34.f;
    const Rect body = content.cutTop(30);
    g().dl().fill(body, t.panelDark);
    const float contentH = float(document_.channels.size()) * (rowH + 2) + rowH + 12;
    const auto origin = g().beginScroll("rows", body, contentH, rackScroll_);
    const float barW = contentH > body.h ? 10.f : 0.f;
    const auto &pattern = document_.patterns[patternIndex_];
    if(rackPreviewIndex_.sync(pattern.notes,document_.referenceHz))rackPreviewGeometry_.clear();
    double patternBeats = 4;
    for(const auto &clip : document_.clips)
        if(clip.patternId == pattern.id)patternBeats = std::max(patternBeats, clip.repeat ? clip.loopLength.value() : clip.length.value());
    patternBeats = std::max(patternBeats,rackPreviewIndex_.maxEnd());
    patternBeats = std::ceil(patternBeats / 4) * 4;
    std::optional<std::size_t> deleteTrack, openRoll;
    bool replacedAsset=false;
    for(std::size_t i = 0; i < document_.channels.size(); ++i) {
        auto &channel = document_.channels[i];
        gui::Gui::Scope scope(g(), channel.id);
        const Rect row{origin.x + 4, origin.y + 4 + float(i) * (rowH + 2), body.w - 8 - barW, rowH};
        if(row.bottom() < body.y || row.y > body.bottom())continue;
        const bool selected = i == channelIndex_;
        g().dl().roundGradient(row, 2, selected ? lighten(t.panel, .05f) : t.panel, selected ? t.panel : t.panelAlt);
        g().dl().roundStroke(row, 2, selected ? t.accentDim : t.border);
        gui::Row cells(compact?row.shrink(5,3).takeTop(24):row.shrink(5,3),5);
        // Mute light (on = audible). Right click solos.
        {
            const Rect light = cells.next(16);
            bool on = !channel.muted;
            if(g().led("mute", light.centered(16, 16), on, L("Mute: click toggles, right click solos"), channel.solo ? t.yellow : t.green)) {
                mixEdit();channel.muted = !on;
            }
            if(g().hoverable(light) && g().pressed(1)) {mixEdit();channel.solo = !channel.solo;}
        }
        auto controls=[&](gui::Row &cells){
            double pan = channel.pan;
            if(g().knob("pan", cells.next(26).centered(26, 26), pan, -1, 1, 0, L("Channel pan"), gui::KnobStyle::Bipolar)) {mixEdit();channel.pan = pan;}
            double gain = channel.gain;
            if(g().knob("gain", cells.next(26).centered(26, 26), gain, 0, 2, 1, L("Channel gain"))) {mixEdit();channel.gain = gain;}
            const Rect route = cells.next(32).centered(32, 20);
            int mixer = channel.mixer;
            if(g().integer("route", route, mixer, 0, std::max(0, int(document_.mixer.size()) - 1))) {mixEdit();channel.mixer = mixer;}
            if(g().hoverable(route))g().hint(L("Mixer insert (0 = master)"));
        };
        if(!compact)controls(cells);
        // Channel button: select, double-click for settings, drag to the playlist.
        const Rect button = cells.next(compact?cells.remaining():std::clamp(row.w * .32f, 96.f, 170.f));
        {
            const auto press = g().behavior(g().id("channel"), button);
            const bool down = press.held && press.hovered;
            g().dl().roundGradient(button, 2, down ? t.buttonDownTop : press.hovered ? t.buttonHoverTop : t.buttonTop,
                                   down ? t.buttonDownBottom : press.hovered ? t.buttonHoverBottom : t.buttonBottom);
            g().dl().roundStroke(button, 2, selected ? t.accent : t.buttonBorder);
            if(selected)g().dl().fill({button.x + 1, button.y + 3, 3, button.h - 6}, t.accent);
            g().icon({button.x + 8, button.cy() - 7, 14, 14}, kindIcon(channel.kind), selected ? t.accent : t.textDim);
            g().label({button.x + 27, button.y, button.w - 31, button.h}, channel.name, selected ? t.textBright : t.text);
            if(press.hovered)g().hint(std::string(L(kindLabel(channel.kind))) + "  |  " + L("Click selects, double-click opens settings, drag to playlist"));
            if(press.pressed)selectChannel(i);
            if(press.doubleClicked)channelSettingsOpen_ = true;
            if(press.held && !g().dragging()) {
                const auto at = g().pressPosition();
                if(std::abs(g().mouse().x - at.x) + std::abs(g().mouse().y - at.y) > 6)g().startDrag("channel", channel.id, channel.name);
            }
            if(press.rightClicked) {selectChannel(i);g().openPopup("channel-menu");}
            if(g().beginPopup("channel-menu", {g().mouse().x, g().mouse().y, 1, 1}, 210, 0, gui::Side::Cursor)) {
                g().menuLabel(channel.name);
                if(g().menuItem(L("Piano roll"), "F7", false, true, Icon::PianoRoll))openRoll = i;
                if(g().menuItem(L("Channel settings..."), {}, false, true, Icon::Gear))channelSettingsOpen_ = true;
                if((channel.kind == "sampler" || channel.kind == "sf2") && g().menuItem(L("Replace sample..."), {}, false, !busy, Icon::Open))
                    requestFile(FileDialogKind::AudioFile, [this, id = channel.id](const std::filesystem::path &file) {
                        for(std::size_t c = 0; c < document_.channels.size(); ++c)
                            if(document_.channels[c].id == id)useAsset(file, c);
                    });
                g().menuSeparator();
                if(g().menuItem(L("Delete instrument track"), {}, false, document_.channels.size() > 1 && !busy, Icon::Trash))deleteTrack = i;
                g().endPopup();
            }
        }
        // useAsset replaces the document, invalidating channel/pattern references.
        if(assetDropTarget(button,i)){replacedAsset=true;break;}
        trackDropRects_[i] = button.intersect(body);
        if(compact){cells=gui::Row({row.x+5,row.y+32,row.w-10,24},5);controls(cells);}
        // Pattern preview: step blocks with this channel's notes drawn over them.
        const Rect preview = cells.rest().shrink(0, 2);
        if(preview.w > 30) {
            const auto press = g().behavior(g().id("preview"), preview);
            const int steps = std::clamp(int(patternBeats * 4), 4, 64);
            const float stepW = preview.w / float(steps);
            for(int s = 0; s < steps; ++s) {
                const Rect cell{std::floor(preview.x + s * stepW) + 1, preview.y, std::max(1.f, std::floor(stepW) - 1), preview.h};
                const bool odd = (s / 4) % 2;
                g().dl().roundFill(cell, 1.5f, odd ? mix(t.panelInset, t.accentDim, .18f) : t.panelInset);
            }
            const auto *indexed=rackPreviewIndex_.channel(channel.id);
            float low=indexed?indexed->low:1e9f,high=indexed?indexed->high:-1e9f;
            // Only cull against an opaque, fully on-screen front roll while
            // no input can close, move, resize or reorder its window.
            // Keep quantized thumbnail cells and fractional-DPI AA edges
            // inside the front window's fully opaque interior.
            const auto cover=rollWin_.rect.shrink(2);
            const bool covered=previewCulling_ && rollWin_.open && rollInFront && gui::alpha(t.panel)==255 &&
                cover.x>=0 && cover.y>=0 && cover.right()<=g().width() && cover.bottom()<=g().height() &&
                cover.w>=160 && cover.h>=80 && (!g().hasInput() || g().wheelOnlyInput());
            if(indexed && low <= high) {
                const Rgba color = t.clipColors[i % t.clipColors.size()];
                const auto &rectangles=rackPreviewGeometry_.queryForDisplay(channel.id,*indexed,preview,patternBeats,g().dl().clip(),covered?std::optional<Rect>(cover):std::nullopt,gui::alpha(color)==255);
                for(const auto &r:rectangles)g().dl().fill(r,color);
            }
            if(press.hovered) {g().dl().roundStroke(preview, 1.5f, withAlpha(t.accent, .6f));g().hint(L("Click to edit this channel in the piano roll"));}
            if(press.clicked)openRoll = i;
        }
    }
    if(replacedAsset){g().endScroll();g().endWindow();return;}
    // Empty slot: click to add, drop audio to create a new channel.
    {
        const Rect slot{origin.x + 4, origin.y + 4 + float(document_.channels.size()) * (rowH + 2), body.w - 8 - barW, rowH};
        const auto press = g().behavior(g().id("new-slot"), slot, document_.channels.size() < 32 && !busy);
        g().dl().roundStroke(slot, 2, press.hovered ? t.accent : t.borderLight);
        g().icon({slot.x + 10, slot.cy() - 7, 14, 14}, Icon::Plus, press.hovered ? t.accent : t.textDim);
        g().label({slot.x + 30, slot.y, slot.w - 36, slot.h}, L("Add instrument  |  drop WAV / SF2 here"), t.textDim);
        if(press.clicked)g().openPopup("add-channel");
        if(assetDropTarget(slot,std::nullopt)){g().endScroll();g().endWindow();return;}
    }
    g().endScroll();
    g().endWindow();
    if(deleteTrack)deleteInstrumentTrack(*deleteTrack);
    if(openRoll) {selectChannel(*openRoll);showPianoRoll();}
}

void AppShell::channelSettingsPanel() {
    if(channelIndex_ >= document_.channels.size())return;
    const std::string title = std::string(L("Channel settings")) + " - " + document_.channels[channelIndex_].name;
    const bool busy = recorder_ || midiTake_ || bool(pluginTake_) || recordingOpen_ ||
        recordingFuture_.valid() || exportFuture_.valid();
    auto f = dialog("channel-settings", title.c_str(), channelSettingsOpen_, 470);
    if (f) {
        channelSettings(*f, busy);
        if (!busy && channelSettingsOpen_ && channelIndex_ < document_.channels.size() &&
            document_.channels[channelIndex_].id == channelSettingsDropId_)
            assetDropTarget(channelSettingsDropRect_, channelIndex_);
    }
    endDialog("channel-settings", f);
}
void AppShell::channelSettings(Form &f, bool busy) {
    auto &channel = document_.channels[channelIndex_];
    const auto &t = g().theme();
    auto mixEdit = [&] {
        if(!mixBefore_)mixBefore_ = document_;
        mixEdited_ = true;
    };
    {
        const Rect top = f.row(30);
        const Rect slot{top.right() - 174, top.y + 2, 174, 26};
        g().icon({top.x, top.y + 5, 20, 20}, kindIcon(channel.kind), t.accent);
        g().label({top.x + 28, top.y, slot.x - top.x - 34, 30}, L(kindLabel(channel.kind)), t.textDim);
        g().dl().roundFill(slot, 3, t.panelInset);
        g().dl().roundStroke(slot, 3, t.border);
        g().label(slot, L("Drop WAV / SF2 here"), busy ? t.textDim : t.accent,
                  t.smallFont, gui::Align::Center);
        channelSettingsDropRect_ = slot.intersect(g().clip());
        channelSettingsDropId_ = channel.id;
    }
    f.textField(L("Name"), channel.name);
    // Mix strip.
    f.heading(L("Mix"));
    {
        const Rect strip = f.row(54);
        gui::Row cells(strip, 14);
        double gain = channel.gain, pan = channel.pan;
        const Rect volume = cells.next(48);
        if(g().knob("gain", volume.takeTop(38).centered(38, 38), gain, 0, 2, 1, L("Channel gain"))) {mixEdit();channel.gain = gain;}
        g().label(volume.takeBottom(14), L("Volume"), t.textDim, t.smallFont, gui::Align::Center);
        const Rect panBox = cells.next(48);
        if(g().knob("pan", panBox.takeTop(38).centered(38, 38), pan, -1, 1, 0, L("Channel pan"), gui::KnobStyle::Bipolar)) {mixEdit();channel.pan = pan;}
        g().label(panBox.takeBottom(14), L("Pan"), t.textDim, t.smallFont, gui::Align::Center);
        const Rect toggles = cells.next(170);
        bool muted = channel.muted, solo = channel.solo;
        if(g().checkbox(L("Mute"), {toggles.x, toggles.y + 4, 80, 22}, muted)) {mixEdit();channel.muted = muted;}
        if(g().checkbox(L("Solo"), {toggles.x + 84, toggles.y + 4, 80, 22}, solo)) {mixEdit();channel.solo = solo;}
        g().label({toggles.x, toggles.y + 30, 70, 22}, L("Insert"), t.textDim);
        int mixer = channel.mixer;
        if(g().integer("route", {toggles.x + 74, toggles.y + 30, 70, 22}, mixer, 0, std::max(0, int(document_.mixer.size()) - 1))) {mixEdit();channel.mixer = mixer;}
    }
    if(channel.kind == "clap" || channel.kind == "vst3") {
        f.heading(L("Plugin"));
        f.wrapped(channel.asset, t.textDim);
        f.pushDisabled(busy);
        if(f.button(L("Replace plugin...")))
            requestFile(FileDialogKind::PluginFile, [this](const std::filesystem::path &path) {
                try {replacePluginFromPath(path);} catch(const std::exception &e) {status_ = e.what();}
            });
        f.popDisabled();
        pluginPanel(f);
    } else if(channel.kind == "additive") {
        auto settings=readAdditiveSettings(channel.pluginState);bool edited=false;
        f.heading(L("Additive synthesizer"));f.pushDisabled(busy);
        f.dim(L("Each partial has its own ratio, cents, level and envelope. Above-Nyquist partials are silent."));
        if(f.button(L("Import additive preset"))) {
            requestFile(FileDialogKind::AdditivePresetOpen, [this,id=channel.id](const auto &path) {
                std::ifstream file(path,std::ios::binary);
                std::string state(65537,'\0');
                file.read(state.data(),std::streamsize(state.size()));
                const auto bytes=file.gcount();
                if(!file.eof() || file.bad() || bytes<=0 || bytes>65536)
                    throw std::runtime_error(L("Cannot read a valid additive preset file."));
                state.resize(std::size_t(bytes));
                auto normalized=writeAdditiveSettings(readAdditiveSettings(state));
                auto found=std::find_if(document_.channels.begin(),document_.channels.end(),
                    [&](const auto &c){return c.id==id && c.kind=="additive";});
                if(found==document_.channels.end())throw std::runtime_error(L("Additive channel no longer exists."));
                if(normalized!=writeAdditiveSettings(readAdditiveSettings(found->pluginState))){
                    const auto before=document_;
                    found->pluginState=std::move(normalized);
                    additivePartialIndex_=0;
                    changed(before);
                }
                status_=L("Additive preset imported.");
            });
            f.popDisabled();
            return;
        }
        f.sameLine();
        if(f.button(L("Export additive preset"))) {
            requestFile(FileDialogKind::AdditivePresetSave,[this,state=writeAdditiveSettings(settings)](const auto &path) {
                auto temporary=path;
                temporary+=".centweave-"+newId()+".tmp";
                struct Cleanup {
                    const std::filesystem::path &path;
                    ~Cleanup(){std::error_code ec;std::filesystem::remove(path,ec);}
                } cleanup{temporary};
                std::ofstream file(temporary,std::ios::binary);
                file.write(state.data(), std::streamsize(state.size()));
                file.put('\n');
                file.close();
                if(!file)throw std::runtime_error(L("Cannot write the additive preset file."));
                std::filesystem::rename(temporary,path);
                status_=L("Additive preset exported.");
            });
        }
        if(f.button(L("Pure sine"))){settings={};edited=true;}f.sameLine();
        if(f.button(L("Harmonic series"))){settings={};settings.partials.clear();for(int n=1;n<=8;++n){AdditivePartial p;p.ratio=n;p.amplitude=1./n;settings.partials.push_back(p);}edited=true;}
        edited=f.number(L("Synth gain"),settings.gain,0,1,.01,"%.3f")||edited;
        additivePartialIndex_=std::clamp(additivePartialIndex_,0,int(settings.partials.size()-1));
        std::vector<std::string> names;for(std::size_t i=0;i<settings.partials.size();++i)names.push_back(std::to_string(i+1)+"  x"+std::to_string(settings.partials[i].ratio));
        f.combo(L("Partial"),additivePartialIndex_,names);
        f.pushDisabled(settings.partials.size()>=32);
        if(f.button(L("Add partial"))){AdditivePartial p;p.ratio=settings.partials.size()+1;p.amplitude=1./p.ratio;settings.partials.push_back(p);additivePartialIndex_=int(settings.partials.size()-1);edited=true;}f.popDisabled();f.sameLine();
        f.pushDisabled(settings.partials.size()<=1);
        if(f.button(L("Remove partial"))){settings.partials.erase(settings.partials.begin()+additivePartialIndex_);additivePartialIndex_=std::min(additivePartialIndex_,int(settings.partials.size()-1));edited=true;}f.popDisabled();
        auto &p=settings.partials[additivePartialIndex_];
        edited=f.number(L("Frequency ratio"),p.ratio,.001,1024,.01,"%.6f")||edited;
        edited=f.number(L("Partial cents"),p.cents,-9600,9600,1,"%.3f")||edited;
        edited=f.number(L("Partial amplitude"),p.amplitude,0,1,.01,"%.4f")||edited;
        edited=f.number(L("Phase / turns"),p.phase,0,1,.01,"%.4f")||edited;
        edited=f.number(L("Attack seconds"),p.attack,0,60,.001,"%.4f")||edited;
        edited=f.number(L("Decay seconds"),p.decay,0,60,.001,"%.4f")||edited;
        edited=f.number(L("Sustain level"),p.sustain,0,1,.01,"%.4f")||edited;
        edited=f.number(L("Release seconds"),p.release,0,60,.001,"%.4f")||edited;
        if(edited)channel.pluginState=writeAdditiveSettings(settings);
        f.popDisabled();
    } else if(channel.kind == "raster") {
        f.heading("RasterTone");
        f.pushDisabled(busy);
        if(f.button(L("Import SFX library...")))requestFile(FileDialogKind::RasterSfx,[this,id=channel.id](const std::filesystem::path &path){
            try{const auto presets=importRasterSfx(path);std::vector<std::pair<std::string,std::string>> choices;for(const auto &p:presets){RasterSettings state;state.sequence=p.sequence;state.customTones=p.customTones;choices.emplace_back(p.sequence.name,writeRasterSettings(state));}
                auto found=std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &c){return c.id==id && c.kind=="raster";});if(found==document_.channels.end())throw std::runtime_error("RasterTone channel no longer exists");const auto before=document_;auto state=readRasterSettings(found->pluginState);state.sequence=presets[0].sequence;state.customTones=presets[0].customTones;state.namedPreset=-1;found->preset=0;found->pluginState=writeRasterSettings(state);rasterSfxChannel_=id;rasterSfxChoices_=std::move(choices);changed(before);status_=L("SFX imported; notes and tuning preserved.");
            }catch(const std::exception &e){status_=e.what();}
        });
        if(f.button(L("Import custom tone bank...")))requestFile(FileDialogKind::RasterToneBank,[this,id=channel.id](const std::filesystem::path &path){
            try{const auto bank=importRasterToneBank(path);auto found=std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &c){return c.id==id && c.kind=="raster";});if(found==document_.channels.end())throw std::runtime_error("RasterTone channel no longer exists");
                const auto before=document_;auto settings=readRasterSettings(found->pluginState);settings.customTones=bank;settings.namedPreset=-1;found->pluginState=writeRasterSettings(settings);if(found->preset<15)found->preset=15;changed(before);status_=L("Custom tone bank imported; notes and tuning preserved.");
            }catch(const std::exception &e){status_=e.what();}
        });
        f.popDisabled();
        f.dim(L("Imports four custom slots only; keeps current notes and tuning."));
        auto settings=readRasterSettings(channel.pluginState);bool edited=false;
        std::vector<std::string> names{L("Custom / imported SFX")};int named=0;for(const auto &p:rasterNamedPresets()){names.push_back(std::to_string(p.id)+"  "+std::string(p.name));if(settings.namedPreset==p.id)named=int(names.size())-1;}
        f.pushDisabled(busy);
        if(f.combo(L("Native preset"),named,names)){if(named)applyRasterNamedPreset(settings,channel.preset,rasterNamedPresets()[named-1].id);else settings.namedPreset=-1;edited=true;}
        if(rasterSfxChannel_==channel.id && !rasterSfxChoices_.empty()){
            std::vector<std::string> names{L("Select SFX preset...")};int selected=0;for(const auto &[name,state]:rasterSfxChoices_){names.push_back(name);if(settings.sequence && name==settings.sequence->name)selected=int(names.size())-1;}
            if(f.combo(L("SFX preset"),selected,names) && selected){const auto source=readRasterSettings(rasterSfxChoices_[selected-1].second);settings.sequence=source.sequence;settings.customTones=source.customTones;settings.namedPreset=-1;channel.preset=0;edited=true;}
        }
        f.popDisabled();
        if(settings.sequence){f.valueRow(L("One-shot SFX"),settings.sequence->name);f.valueRow(L("SFX events"),std::to_string(settings.sequence->events.size()));f.dim(L("Note Off releases the key; SFX finishes naturally. Stop clears it."));if(f.button(L("Use oscillator mode"))){settings.sequence.reset();edited=true;}}

        if(settings.sequence){
            if(channel.preset<15 && f.button(L("Edit SFX custom tables"))){channel.preset=15;edited=true;}
            if(channel.preset>=15){int slot=channel.preset-15;if(f.combo(L("Custom table slot"),slot,{"A","B","C","D"})){channel.preset=slot+15;edited=true;}}
            f.dim(L("SFX tone, effect and pan come from each sequence event."));
        }else{
            if(f.integer(L("Tone"),channel.preset,0,18)){settings.namedPreset=-1;if(channel.preset>=15 && !settings.customTones)settings.customTones=defaultRasterToneBank();edited=true;}
            f.dim(L("Tones 15-18 select custom slots A-D."));
        }
        if(channel.preset>=15){
            auto &tone=(*settings.customTones)[channel.preset-15];
            f.heading(L("Custom tone tables"));
            edited|=f.integer(L("Custom amplitude"),tone.amplitude,1,7);
            edited|=f.integer(L("Custom effect"),tone.effect,0,15);
            edited|=f.combo(L("Wave resolution"),tone.waveformType,{L("32 samples / 4-bit"),L("64 samples / float")});
            auto table=[&](const char *name,auto &values,float low,float high){
                gui::Gui::Scope scope(g(),name);f.text(L(name));const auto plot=f.row(98).shrink(2,4);auto &dl=g().dl();
                dl.fill(plot,t.panelInset);dl.stroke(plot,t.borderLight);
                const auto press=g().behavior(g().id("table"),plot,!busy);
                const auto mouse=g().mouse();
                if(press.held){
                    const auto previous=press.pressed?mouse:gui::Vec2{mouse.x-g().mouseDelta().x,mouse.y-g().mouseDelta().y};
                    auto index=[&](float x){return std::clamp(int((x-plot.x)/plot.w*values.size()),0,int(values.size())-1);};
                    const int a=index(previous.x),b=index(mouse.x);
                    for(int i=std::min(a,b);i<=std::max(a,b);++i){const float u=a==b?1.f:float(i-a)/float(b-a);const float y=previous.y+(mouse.y-previous.y)*u;const float v=std::clamp(low+(plot.bottom()-y)/plot.h*(high-low),low,high);if(values[i]!=v){values[i]=v;edited=true;}}
                }
                const float width=plot.w/values.size();
                for(unsigned i=0;i<values.size();++i){const float y=plot.bottom()-(values[i]-low)/(high-low)*plot.h;dl.line({plot.x+i*width,y},{plot.x+(i+1)*width,y},t.accent,2);if(i)dl.line({plot.x+i*width,plot.bottom()-(values[i-1]-low)/(high-low)*plot.h},{plot.x+i*width,y},t.accent,1);}
                if(press.hovered)g().hint(L("Drag across the table to draw values."));
            };
            table("Waveform table",tone.waveform,-1,1);
            table("Pitch table",tone.pitch,-1,1);
            edited|=f.integer(L("Pitch table speed"),tone.pitchSpeed,1,99);
            edited|=f.integer(L("Pitch table depth"),tone.pitchDepth,1,48);
            edited|=f.checkbox(L("Pitch table one-shot"),tone.pitchOneShot);
            table("Volume table",tone.volume,0,1);
            edited|=f.integer(L("Volume table speed"),tone.volumeSpeed,1,99);
            edited|=f.integer(L("Volume table depth"),tone.volumeDepth,1,48);
            edited|=f.checkbox(L("Volume table one-shot"),tone.volumeOneShot);
            edited|=f.combo(L("Volume table curve"),tone.volumeCurveType,{L("Logarithmic"),L("Linear")});
            if(f.button(L("Reset selected custom tone"))){tone=defaultRasterToneBank()[channel.preset-15];edited=true;}
        }
        std::vector<std::string> intervals{L("Native five-limit just intonation")};for(int n=1;n<=93;++n)intervals.push_back(std::to_string(n)+"-EDO");
        edited|=f.combo(L("Native interval tuning"),settings.intervalDivisions,intervals);
        f.dim(L("Changes effect and SFX intervals; preserves the note's target Hz."));
        edited|=f.number(L("Raster output"),settings.gain,0,20,.01,"%.3f");
        if(!settings.sequence){
            if(channel.preset<15){edited|=f.integer(L("Tone volume"),settings.volume,0,7);edited|=f.integer(L("Tone effect"),settings.effect,0,15);}
            edited|=f.integer(L("Tone expression"),settings.expression,0,15);
            edited|=f.integer(L("Tone pan"),settings.pan,0,15);
        }
        edited|=f.number(L("Internal sample rate"),settings.internalRate,8000,192000,1,"%.0f","Hz");
        int bits=settings.bits==8?0:settings.bits==16?1:settings.bits==32?2:3;
        if(f.combo(L("PCM bits"),bits,{"8","16","32","64"})){static constexpr int values[]{8,16,32,64};settings.bits=values[bits];edited=true;}
        if(settings.bits==8)f.dim(L("8-bit PCM can mute very quiet tones; increase Raster output if needed."));
        if(!settings.sequence){int extension=settings.extension+1;
        if(f.combo(L("Note extension"),extension,{L("Legacy gated notes"),L("Native cell"),L("Extension line"),L("Fade-out extension")})){settings.extension=extension-1;edited=true;}}
        edited|=f.number(L("Native BARS"),settings.bars,1./256,256,.01,"%.4f");
        edited|=f.checkbox(L("Connection smoothing"),settings.smoothing);
        edited|=f.checkbox(L("Follow project tempo"),settings.followTempo);
        f.dim(L("Project tuning supplies each note's Hz."));
        if(f.button(L("Reset RasterTone parameters"))){settings={};if(channel.preset>=15)settings.customTones=defaultRasterToneBank();edited=true;}
        if(edited)channel.pluginState=writeRasterSettings(settings);
    } else {
        f.heading(L(channel.kind == "sf2" ? "SoundFont" : "Sample"));
        f.textField(L("Audio asset"), sfPath_);
        if(f.button(L("Apply asset"))) {
            channel.asset = sfPath_;channel.recordedTakes.reset();
            status_ = "Asset updated; Play validates file and settings.";
        }
        f.sameLine();
        f.pushDisabled(busy);
        if(f.button(L("Choose file...")))
            requestFile(FileDialogKind::AudioFile, [this, index = channelIndex_](const std::filesystem::path &file) {useAsset(file, index);});
        f.popDisabled();
        f.dim(L("Drop WAV / SF2 on a channel button to replace its sound; notes are preserved."));
        if(channel.kind == "sf2") {
            f.integer(L("Bank"), channel.bank, 0, 16383);
            f.integer(L("Preset"), channel.preset, 0, 127);
        }
    }
    if(channel.kind == "sampler") {
        if(channel.recordedTakes){
            const auto &takes=*channel.recordedTakes;std::vector<std::string> names;
            for(const auto &pass:takes.regions){
                char label[96];std::snprintf(label,sizeof(label),"%s %llu | %.3f s",L("Take"),static_cast<unsigned long long>(pass.pass+1),double(pass.frames)/takes.rate);names.push_back(label);
            }
            int chosen=int(takes.selected);f.heading(L("Recorded loop takes"));
            f.pushDisabled(busy || recordingFuture_.valid());
            if(f.combo(L("Active take"),chosen,names)){
                try{selectRecordedAudioTake(document_,channelIndex_,unsigned(chosen));status_="Recorded take selected; other passes and the original WAV are retained.";}catch(const std::exception &e){status_=e.what();}
                f.popDisabled();return;
            }
            f.pushDisabled(takes.regions.size()<2);
            if(f.button(L("Remove selected pass"))){
                try{
                    removeRecordedAudioTake(document_,channelIndex_);status_="Pass removed from the take list; original WAV retained. Undo restores it.";
                }catch(const std::exception &e){status_=e.what();}
                f.popDisabled();f.popDisabled();return;
            }
            f.popDisabled();f.popDisabled();
            f.dim(L("Take selection and removal can be undone. The continuous WAV is never rewritten."));
            f.pushDisabled(busy || compFuture_.valid());
            if(f.button(L("Create comp from takes"))){try{newCompFromTakes();}catch(const std::exception &e){status_=e.what();}}
            f.popDisabled();
        }
        auto &settings = channel.sampler;
        f.heading(L("MIDI controllers"));
        f.dim(L("CC 7: volume; 10: stereo balance; 11: expression."));
        f.dim(L("CC 64/66: sustain/sostenuto; 120/121/123: sound off/reset/notes off."));
        f.dim(L("Other controllers are retained in the take but are not applied by this sampler."));
        f.heading(L("Waveform"));
        if(waveformFuture_.valid()) {
            if(f.button(L("Cancel waveform loading")))waveformCancel_->store(true);
        } else if(f.button(L("Load waveform preview"))) {
            try {startWaveform();} catch(const std::exception &error) {status_ = error.what();}
        }
        if(!waveform_.empty() && waveformAsset_ == channel.asset) {
            const Rect box = f.row(64);
            g().dl().fill(box, t.lcd);
            g().dl().stroke(box, t.border);
            const float step = box.w / float(waveform_.size());
            for(std::size_t i = 0; i < waveform_.size(); ++i) {
                const float h = std::clamp(waveform_[i], 0.f, 1.f) * (box.h - 6) * .5f;
                g().dl().fill({box.x + float(i) * step, box.cy() - h, std::max(1.f, step - .5f), std::max(1.f, h * 2)}, t.lcdText);
            }
        }
        f.checkbox(L("Follow project Tempo"),settings.tempoSync);
        if(settings.tempoSync){
            f.number(L("Source BPM"),settings.sourceBpm,20,999,.1,"%.3f");
            int voices=int(settings.tempoVoices);if(f.integer(L("Tempo voices"),voices,1,32))settings.tempoVoices=unsigned(voices);
            f.dim(L("Pitch is preserved. Prepared PCM: up to 33554432 frames; tempo/pitch factors 0.25 to 4."));
        }else{
            f.dim(L("Long audio uses a 16 MiB disk cache; short samples stay in memory."));
            f.combo(L("Resampling quality"), settings.resamplingQuality, {L("Linear (legacy)"), L("Band-limited sinc")});
            if(settings.resamplingQuality)f.dim(L("Sinc: source step 1/256 to 256. Higher CPU and memory use."));
        }
        f.number(L("Root Hz"), settings.rootHz, .001, 192000, 1, "%.3f", "Hz");
        f.number(L("Start seconds"), settings.startSeconds, 0, 1e6, .01, "%.3f", "s");
        f.number(L("End seconds (0=full)"), settings.endSeconds, 0, 1e6, .01, "%.3f", "s");
        f.number(L("Fine cents"), settings.fineCents, -9600, 9600, 1, "%.2f");
        f.checkbox(L("Loop sample"), settings.loop);
        f.sameLine();
        f.checkbox(L("Reverse"), settings.reverse);
    }
    if(channel.kind == "sampler" || channel.kind == "raster") {
        auto &settings = channel.sampler;
        f.heading(L("Envelope"));
        const Rect strip = f.row(58);
        gui::Row cells(strip, 10);
        struct Stage {const char *key, *label;double *value, lo, hi, def;};
        const Stage stages[] = {{"attack", "Attack", &settings.attack, 0, 60, .005}, {"decay", "Decay", &settings.decay, 0, 60, .1},
                                {"sustain", "Sustain", &settings.sustain, 0, 1, 1}, {"release", "Release", &settings.release, 0, 60, .05}};
        for(const auto &stage : stages) {
            const Rect cell = cells.next(56);
            // Time stages use a square-law knob so short times get most of the travel.
            const bool time = stage.hi > 1;
            double shown = time ? std::sqrt(*stage.value / stage.hi) : *stage.value;
            char text[64];
            std::snprintf(text, sizeof(text), time ? "%s: %.3f s" : "%s: %.2f", L(stage.label), *stage.value);
            if(g().knob(stage.key, cell.takeTop(38).centered(36, 36), shown, 0, 1, time ? std::sqrt(stage.def / stage.hi) : stage.def, text, gui::KnobStyle::Unipolar, ""))
                *stage.value = time ? shown * shown * stage.hi : shown;
            g().label(cell.takeBottom(16), L(stage.label), t.textDim, t.smallFont, gui::Align::Center);
        }
    }
    f.separator();
    f.pushDisabled(document_.channels.size() < 2 || busy);
    if(f.button(L("Delete instrument track"), gui::ButtonStyle::Danger)) {
        f.popDisabled();
        channelSettingsOpen_ = false;
        deleteInstrumentTrack(channelIndex_);
        return;
    }
    f.popDisabled();
    if(document_.channels.size() < 2)f.dim(L("Keep at least one instrument track"));
}
} // namespace cw
