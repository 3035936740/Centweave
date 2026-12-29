#include "core/AdditiveSettings.h"
#include "core/DrumKit.h"
#include "core/AudioLoopRecording.h"
#include "core/AssetLibrary.h"
#include "project/BundledAssets.h"
#include "core/Sf2Catalog.h"
#include "core/InstrumentNames.h"
#include "core/RasterSettings.h"
#include "core/RasterPresets.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Channel rack: one FL-style row per instrument (mute light, pan and volume
// knobs, mixer route, channel button, pattern preview) plus the channel
// settings dialog.
#include "core/Paths.h"
#include "core/ChannelSolo.h"
#include "gui/MenuAppearance.h"
#include "ui/MixLight.h"
#include "ui/ArrangementTrackColor.h"
#include "core/PatternEdit.h"
#include "core/ArrangementRows.h"
#include "core/PedalAutomation.h"
#include "ui/AppShell.h"
#include "ui/WaveformColumns.h"
#include "ui/BeginnerGuide.h"
#include "ui/MuseScoreGeneral.h"
#include <SDL3/SDL_misc.h>
#include "ui/RollMarkerTimeline.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <utility>
namespace cw {
using gui::Icon;
using gui::Rect;
using gui::Rgba;
using gui::lighten;
using gui::mix;
using gui::withAlpha;
namespace {
AdditiveSettings harmonicSeries() {
    AdditiveSettings result;
    result.partials.resize(8);
    for(int n=1;n<=8;++n){
        auto &partial=result.partials[n-1];
        partial.ratio=n;
        partial.amplitude=1./n;
    }
    return result;
}

float channelSignal(const AudioEngine &engine,const Document &score,std::string_view id) {
    const auto channel=std::ranges::find(score.channels,id,&Channel::id);
    return channel==score.channels.end()?0.f:engine.channelPeak(std::size_t(channel-score.channels.begin()));
}

void drawRasterLevel(gui::Gui &ui,Rect area,float peak,const char *label) {
    const auto &t=ui.theme();
    auto &dl=ui.dl();
    const float db=20.f*std::log10(std::max(peak,.000001f));
    const auto header=area.takeTop(18);
    ui.label(header.cutRight(90),label,t.textDim,t.smallFont);
    char text[32];
    std::snprintf(text,sizeof(text),"%.1f dB",db);
    ui.label(header.takeRight(90),db<=-60?"—":text,db>0?t.dangerButton:t.text,t.smallFont,gui::Align::Right);
    const auto meter=area.cutTop(20).takeTop(14);
    ui.inset(meter);
    const auto bar=meter.shrink(3);
    const float w=bar.w/40;
    for(int i=0;i<40;++i) {
        const bool on=db>-60+1.5f*i;
        const auto color=i>=38?t.accent:t.green;
        dl.fill({bar.x+w*i,bar.y,std::max(1.f,w-2),bar.h},on?color:mix(t.panelInset,color,.12f));
    }
    const auto ticks=area.takeBottom(16);
    ui.label(ticks.takeLeft(40),"-60",t.textDim,t.smallFont);
    ui.label(ticks.centered(40,16),"-30",t.textDim,t.smallFont,gui::Align::Center);
    ui.label(ticks.takeRight(40),"0 dB",t.textDim,t.smallFont,gui::Align::Right);
}

void drawRasterEnvelope(gui::Gui &ui,Rect area,const SamplerSettings &s) {
    // Display linear ADSR segments. The middle plateau represents a held key.
    const auto &t=ui.theme();
    auto &dl=ui.dl();
    ui.inset(area);
    const auto plot=area.shrink(10,10);
    const auto total=s.attack+s.decay+s.release;
    const float unit=float(plot.w/(total+std::max(.1,total/3)));
    const float attackEnd=plot.x+unit*float(s.attack);
    const float decayEnd=attackEnd+unit*float(s.decay);
    const float releaseStart=plot.right()-unit*float(s.release);
    const float level=plot.bottom()-plot.h*float(s.sustain);
    const gui::Vec2 points[]{{plot.x,plot.bottom()},{attackEnd,plot.y},
        {decayEnd,level},{releaseStart,level},{plot.right(),plot.bottom()}};
    for(int i=1;i<4;++i)dl.hline(plot.x,plot.right(),plot.y+plot.h*i/4,t.separator);
    for(int i=1;i<4;++i)dl.vline(points[i].x,plot.y,plot.bottom(),t.borderLight);
    dl.hline(plot.x,plot.right(),plot.bottom(),t.borderLight);
    for(int i=1;i<5;++i)dl.line(points[i-1],points[i],t.accent,2);
    for(int i=1;i<4;++i) {
        dl.circle(points[i],4,t.panelInset);
        dl.circle(points[i],2.8f,t.accent);
    }
}

float settingsWidth(const Channel &channel, const std::filesystem::path &root) {
    if(channel.kind=="drumpad")return 812.f;
    if(channel.kind=="raster" || channel.kind=="additive")return 756.f;
    if(isPluginKind(channel.kind))return 704.f;
    if(general::matches(channel,root))return 686.f;
    return channel.kind=="sf2" || channel.kind=="sampler" ? 616.f : 470.f;
}
void changeSampleSpeed(Document &document, std::size_t index, double speed) {
    auto &channel=document.channels.at(index);
    const double ratio=channel.sampler.playbackRate/speed;
    const TempoMap tempo(document);
    const auto scale=[&](Beat duration,double origin) {
        const double seconds=tempo.secondsAt(origin);
        const double beats=channel.sampler.tempoSync?duration.value()*ratio:
            tempo.beatAt(seconds+(tempo.secondsAt(origin+duration.value())-seconds)*ratio)-origin;
        return recordingBeat(std::max(0.,beats));
    };
    std::unordered_set<std::string_view> resizedPatterns;
    for(auto &clip:document.clips){
        if(clip.channelId!=channel.id || (!clip.audioSource &&
           !(channel.recordedTakes && channel.recordedTakes->patternId==clip.patternId)))continue;
        auto pattern=std::ranges::find(document.patterns,clip.patternId,&Pattern::id);
        if(pattern==document.patterns.end() || pattern->notes.size()!=1)continue;
        const double at=clip.start.value();
        // Trims and repeats stay at the corresponding source position.
        clip.length=scale(clip.length,at);
        clip.sourceOffset=scale(clip.sourceOffset,at);
        if(clip.repeat){
            clip.repeatPhase=scale(clip.repeatPhase,at);
            clip.loopLength=scale(clip.loopLength,at);
        }
        if(!resizedPatterns.insert(clip.patternId).second)continue;
        auto &note=pattern->notes.front();
        const double origin=std::max(0.,at-clip.sourceOffset.value());
        const auto end=scale(recordingBeat(note.start.value()+note.duration.value()),origin);
        note.start=scale(note.start,origin);
        note.duration=recordingBeat(std::max(0.,end.value()-note.start.value()));
    }
    channel.sampler.playbackRate=speed;
    validate(document);
}
Icon kindIcon(const std::string &kind) {
    if(kind == "sf2")return Icon::SoundFont;
    if(kind == "raster" || kind == "additive")return Icon::Synth;
    if(kind == "drumpad")return Icon::ChannelRack;
    if(isPluginKind(kind))return Icon::Plugin;
    return Icon::AudioFile;
}
const char *kindLabel(const std::string &kind) {
    if(kind == "sf2")return "SoundFont";
    if(kind == "additive")return "Additive synthesizer";
    if(kind == "drumpad")return "Drum Pads";
    if(kind == "raster")return "RasterTone";
    if(kind == "clap")return "CLAP";
    if(kind == "vst3")return "VST3";
    if(kind == "vst2")return "VST2";
    return "Sampler";
}
} // namespace
std::filesystem::path AppShell::factorySoundFontMenu(bool enabled, bool replacing) {
    std::filesystem::path selected;
    if(!g().beginMenu(L(replacing?"Replace with preset sound library":"Preset Sound Library"),enabled,280))return selected;
    const auto use=[&](const std::string &asset,const std::string &name,double gain=1.) {
        if(replacing)selected=base_/pathFromUtf8(asset);
        else addFactorySoundFont(asset,name,gain);
    };
    if(g().menuItem("FM Electric Piano · MIT",{},false,true,Icon::SoundFont))
        use(Channel::defaultPianoAsset,Channel::defaultPianoName);
    if(replacing && g().menuItem("MuseScore General · MIT",{},false,true,Icon::SoundFont))
        use(general::asset,"MuseScore General");
    if(g().menuItem("Release Cut VCSL · CC0",{},false,true,Icon::SoundFont))
        use("resources/soundfonts/Release_Cut_VCSL.sf2","Release Cut VCSL",std::pow(10.,3./20));
    if(g().menuItem("Upright Piano KW · CC0",{},false,true,Icon::SoundFont)) {
        const Channel upright;
        use(upright.asset,upright.name);
    }
    g().endMenu();
    return selected;
}

void AppShell::generalInstrumentMenu(bool enabled) {
    g().menuSeparator();
    if(g().menuItem("MuseScore General", "MIT", false, enabled, Icon::Keyboard))
        addFactorySoundFont(general::asset,"MuseScore General");
}

void AppShell::addFactorySoundFont(const std::string &asset, const std::string &name, double gain) {
    std::error_code error;
    if(!std::filesystem::is_regular_file(base_/pathFromUtf8(asset),error)) {
        status_=L("Bundled SoundFont missing. Rebuild or repair the installation.");
        return;
    }
    if(document_.channels.size()>=32 || recordingOwnsTimeline() || exportFuture_.valid())return;
    stop();
    const auto before=document_;
    Channel channel;
    channel.id=newId();
    channel.asset=asset;
    makeBundledAssetRelative(channel.asset,base_);
    channel.name=uniqueInstrumentName(document_.channels, name);
    channel.gain=gain;
    channel.mixer=std::min(int(document_.channels.size()+1),int(document_.mixer.size()-1));
    document_.channels.push_back(std::move(channel));
    changed(before);
    selectChannel(document_.channels.size()-1);
    openChannelSettings();
}

void AppShell::loadSf2Catalog(std::size_t index, ChannelSettingsWindow &window) {
    const auto path=sf2Path(index);
    std::error_code error;
    const auto modified=std::filesystem::last_write_time(path,error);
    if(path!=window.sf2CatalogPath || modified!=window.sf2CatalogTime) {
        window.sf2Catalog.clear();
        window.generalPage = 0;
        window.generalFamily = -1;
        window.generalScroll = window.generalLicenseScroll = 0;
        window.generalSearch.clear();
        window.sf2CatalogPath=path;
        window.sf2CatalogTime=modified;
        for(auto &preset:readSf2Catalog(path))
            window.sf2Catalog.push_back({preset.bank,preset.program,std::move(preset.name)});
    }
}

void AppShell::sf2PresetControls(Form &form, Channel &channel, ChannelSettingsWindow &window) {
    if(window.sf2Catalog.empty()) {
        form.integer(L("Bank"),channel.bank,0,16383,0);
        form.integer(L("Preset"),channel.preset,0,127,0);
        return;
    }
    const auto label=[](const Sf2PresetEntry &preset) {
        return std::to_string(preset.bank)+":"+std::to_string(preset.program)+"  "+preset.name;
    };
    const auto selected=std::ranges::find_if(window.sf2Catalog,[&](const auto &p){return p.bank==channel.bank && p.program==channel.preset;});
    if(form.beginCombo(L("Preset"),selected==window.sf2Catalog.end()?L("Select SoundFont preset"):label(*selected),335)) {
        for(const auto &preset:window.sf2Catalog) {
            if(!form.option(label(preset),preset.bank==channel.bank && preset.program==channel.preset))continue;
            channel.bank=preset.bank;
            channel.preset=preset.program;
        }
        form.endCombo();
    }
}

void AppShell::generalInstrumentPanel(Form &f, bool busy, std::size_t index, ChannelSettingsWindow &window) {
    auto &channel=document_.channels[index];
    auto &ui=g();
    auto &dl=ui.dl();
    const auto &t=ui.theme();
    const auto &catalog=window.sf2Catalog;
    const auto active=[&](const Sf2PresetEntry &p){return p.bank==channel.bank && p.program==channel.preset;};
    const auto selected=std::ranges::find_if(catalog,active);
    const auto presetName=[&](const Sf2PresetEntry &p) {
        // The piano roll also has a Brush tool.
        return L(p.bank==128 && p.name=="Brush" ? "Brush kit" : p.name.c_str());
    };
    const auto family=general::family(channel.bank,channel.preset);
    if(window.generalFamily<0)window.generalFamily=family;

    const auto banner=f.row(62);
    window.drop=banner.intersect(ui.clip());
    dl.gradient(banner,t.toolbarTop,t.toolbarBottom);
    gui::drawSkin(dl,banner,t,gui::SkinSurface::Toolbar);
    dl.stroke(banner,t.border);
    const auto display=banner.shrink(9,7);
    const auto emblem=display.takeLeft(46);
    ui.inset(emblem);
    ui.icon(emblem.centered(32,32),isGmDrumKit(channel)?Icon::ChannelRack:Icon::Keyboard,t.accent);
    const float testWidth=std::max(64.f,ui.font().measure(L("Pitch accuracy test"),ui.fontSize())+24.f);
    const auto info=display.cutLeft(58).cutRight(testWidth+12);
    const std::string program=std::to_string(channel.bank)+":"+std::to_string(channel.preset);
    ui.label(info.takeTop(18),std::string(L(general::families[family]))+"   /   "+program,t.textDim,t.smallFont);
    std::string title=L("Select SoundFont preset");
    if(selected!=catalog.end()) {
        title=presetName(*selected);
        if(title!=selected->name)title+="  ·  "+selected->name;
    }
    ui.label(info.cutTop(18),title,t.textBright,t.titleFont+4);
    Form tools(ui,display.takeRight(testWidth).centered(testWidth,24));
    tools.pushDisabled(busy);
    const bool testing=pitchTestButton(tools,index);
    tools.popDisabled();

    const std::string_view pages[]{L("Instruments"),L("Tone controls"),L("Channel"),L("About")};
    const auto tabs=f.row(26);
    window.generalPage=ui.segmented("general-page",tabs,pages,window.generalPage);
    const bool guided=guide_.open && guide_.lesson=="rack-sound" && guide_.laneId==channel.id &&
        !guide_.observed && guide_.wanted.starts_with("sound-");
    if(guided && window.generalPage!=0 && guide_.wanted!="sound-close") {
        guide_.wanted="sound-select";
        guideMark("sound-select",tabs.takeLeft(tabs.w/4));
        guide_.prompt="Click Instruments to return to the list of sounds.";
    }
    if(testing)return;
    if(window.generalPage==3) {
        f.heading("MuseScore General 0.2   ·   MIT");
        f.wrapped(L("Free for commercial use. Include the MIT license, copyrights and credits when redistributing the SoundFont or a derivative."));
        f.wrapped(L("MuseScore General 0.2 (MIT): S. Christian Collins, Frank Wen, Michael Cowgill, Ethan Winer and Michael Schorsch. Full sample credits in LICENSES."));
        const auto link=[&](const char *label,const char *url) {
            if(f.button(L(label),gui::ButtonStyle::Normal,0,url) && !SDL_OpenURL(url))ui.setClipboard(url);
        };
        link("MuseScore project","https://musescore.org/");
        f.sameLine();
        link("Source code","https://github.com/musescore/MuseScore");
        f.sameLine();
        link("SoundFont archive","https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/");
        f.dim("LICENSES/MuseScore-General-Sample-Sources.csv");
        const auto license=std::ranges::find_if(licenseTexts_,[](const auto &entry){
            return entry.first.ends_with("MuseScore-General-MIT.md") || entry.first.ends_with("MuseScore_General_License.md");
        });
        if(license!=licenseTexts_.end()){
            const auto box=f.row(242);
            ui.inset(box);
            const float width=box.w-30;
            const auto height=ui.wrappedHeight(width,license->second,t.smallFont);
            const auto origin=ui.beginScroll("general-license",box.shrink(1),height+16,window.generalLicenseScroll);
            ui.textWrapped({origin.x+9,origin.y+8,width,0},license->second,t.fieldText,t.smallFont);
            ui.endScroll();
        }else f.warning("LICENSES/MuseScore-General-MIT.md");
        return;
    }
    if(window.generalPage!=0)return;
    if(catalog.empty()) {
        f.warning(L("Bundled SoundFont missing. Rebuild or repair the installation."));
        return;
    }

    const auto search=f.row(25);
    ui.icon(search.takeLeft(22).centered(15,15),Icon::Search,t.textDim);
    if(ui.textField("general-search",search.cutLeft(25).cutRight(112),window.generalSearch,L("Search all sounds..."))) {
        window.generalFamily=0;
        window.generalScroll=0;
    }
    if(ui.iconButton("clear-general-search",Icon::Close,search.takeRight(108).takeLeft(24),
                     false,L("Clear"),!window.generalSearch.empty())) {
        window.generalSearch.clear();
        window.generalScroll=0;
    }
    const auto browser=f.row(252);
    const auto groups=browser.takeLeft(std::min(246.f,browser.w*.4f));
    const auto sounds=browser.cutLeft(groups.w+8);
    ui.inset(groups);
    ui.inset(sounds);
    const auto cells=groups.shrink(4);
    constexpr int rows=9;
    static_assert(std::size(general::families)==2*rows);
    for(int i=0;i<2*rows;++i) {
        const float w=std::floor(cells.w/2);
        const Rect cell{cells.x+(i%2)*w,cells.y+27*(i/2),w-1,26};
        const bool chosen=window.generalFamily==i;
        if(ui.button(L(general::families[i]),cell,chosen?gui::ButtonStyle::Accent:gui::ButtonStyle::Flat)) {
            window.generalFamily=i;
            window.generalSearch.clear();
            window.generalScroll=0;
        }
    }
    const auto contains=[&](std::string_view text) {
        return std::ranges::search(text,window.generalSearch,[](unsigned char a,unsigned char b){
            return std::tolower(a)==std::tolower(b);
        }).begin()!=text.end();
    };
    std::vector<const Sf2PresetEntry *> results;
    results.reserve(catalog.size());
    for(const auto &p:catalog) {
        const int group=general::family(p.bank,p.program);
        if(window.generalFamily && window.generalFamily!=group)continue;
        if(!window.generalSearch.empty() && !contains(p.name) && !contains(presetName(p)) &&
           !contains(L(general::families[group])) && !contains(std::to_string(p.bank)+":"+std::to_string(p.program)))continue;
        results.push_back(&p);
    }
    ui.label(search.takeRight(80),std::to_string(results.size())+" / "+std::to_string(catalog.size()),
             t.textDim,t.smallFont,gui::Align::Right);
    const auto view=sounds.shrink(2);
    constexpr float step=27;
    const float extent=step*float(results.size());
    if(guided && guide_.wanted=="sound-select" &&
       std::ranges::none_of(results,[&](const auto *p){return !active(*p);})) {
        if(!window.generalSearch.empty()){
            guideMark("sound-select",search.takeRight(108).takeLeft(24));
            guide_.prompt="Clear the search to show more sounds.";
        }else {
            guideMark("sound-select",cells.takeLeft(std::floor(cells.w/2)-1).takeTop(26));
            guide_.prompt="Click All sounds to see other instruments.";
        }
    }
    const auto origin=ui.beginScroll("general-sounds",view,extent,window.generalScroll);
    if(results.empty())ui.label(view,L("No matching sounds"),t.textDim,t.fontSize,gui::Align::Center);
    for(std::size_t i=0;i<results.size();++i) {
        const auto &p=*results[i];
        const Rect row{origin.x,origin.y+step*float(i),view.w-(extent>view.h?10.f:0.f),step};
        if(!row.overlaps(view))continue;
        gui::Gui::Scope scope(ui,std::uint64_t(p.bank)*128+p.program);
        const auto press=ui.behavior(ui.id("program"),row,!busy);
        if(guided && !active(p) && guide_.wanted=="sound-select") {
            if(row.intersect(ui.clip()).h>=step*.75f) {
                guideMark("sound-select",row);
                guide_.prompt="Click a different sound in the right column. The name at the top changes.";
            }
            if(press.clicked)guide_.wanted="sound-listen";
        }
        if(press.clicked) {
            channel.bank=p.bank;
            channel.preset=p.program;
        }
        const bool on=active(p);
        if(on || press.hovered || (i%2==1))
            dl.fill(row,on?mix(t.field,t.accent,.24f):press.hovered?t.menuHover:mix(t.field,t.fieldText,.045f));
        if(on)dl.fill(row.takeLeft(3),t.accent);
        const auto code=std::to_string(p.bank)+":"+std::to_string(p.program);
        ui.label(row.cutLeft(10).takeLeft(57),code,on?t.accent:t.textDim,t.smallFont);
        const auto label=row.cutLeft(67).cutRight(9);
        const std::string_view translated=presetName(p);
        const bool bilingual=translated!=p.name && label.w>230;
        ui.label(label.takeLeft(bilingual?label.w*.52f:label.w),translated,t.fieldText,t.fontSize);
        if(bilingual)ui.label(label.takeRight(label.w*.46f),p.name,t.textDim,t.smallFont,gui::Align::Right);
        if(press.hovered)ui.hint(p.name);
    }
    ui.endScroll();
    generalPreview(f,busy,index,window);
}

void AppShell::generalPreview(Form &f, bool busy, std::size_t index, ChannelSettingsWindow &window) {
    auto &ui=g();
    auto &dl=ui.dl();
    const auto &t=ui.theme();
    const auto &channel=document_.channels[index];
    const bool drums=isGmDrumKit(channel);
    const auto heading=f.row(18);
    ui.icon(heading.takeLeft(16),Icon::Headphones,t.accent);
    ui.label(heading.cutLeft(22),L(drums?"Hold a pad to audition. Open the piano roll for the full kit.":"Hold a key to audition this sound."),t.textDim,t.smallFont);
    const auto area=f.row(66);
    ui.inset(area);
    const auto body=area.shrink(3);
    const auto press=ui.behavior(ui.id("general-keys"),body,!busy);
    const bool listening=guide_.open && guide_.wanted=="sound-listen" && guide_.laneId==channel.id;
    int hit=-1;
    const auto keyName=[&](int key) {
        return std::string(pitchClassName(key,flatNames_))+std::to_string(key/12-1);
    };
    const auto key=[&](Rect face,int midi,bool black) {
        if(listening && midi==60) {
            guideMark("sound-listen",face.takeBottom(20));
            guide_.prompt="Hold the white C4 key at the bottom to hear the new sound. Release to stop.";
        }
        if(face.contains(ui.mouse()))hit=midi;
        const bool held=window.generalPreviewKey==midi && window.generalPreviewId==keyboardId_;
        const auto ink=held?t.textOnAccent:black?t.keyWhite:t.keyBlack;
        dl.fill(face,held?t.accent:black?t.keyBlack:t.keyWhite);
        dl.stroke(face,t.keyEdge);
        if(midi%12==0)ui.label(face.takeBottom(18),keyName(midi),ink,t.smallFont,gui::Align::Center);
    };
    if(drums) {
        // Common kit pieces first. Sparse marching kits need their own mapped keys.
        std::array<int,12> pads{};
        int count=0;
        const auto add=[&](int midi) {
            if(count<int(pads.size()) && *general::drum(channel.preset,midi) &&
               std::find(pads.begin(),pads.begin()+count,midi)==pads.begin()+count)pads[count++]=midi;
        };
        for(int midi:{36,38,42,46,49,51,39,41,45,48,50,56})add(midi);
        for(int midi=0;midi<128 && count<int(pads.size());++midi)add(midi);
        for(int i=0;i<count;++i) {
            const int midi=pads[i];
            const float w=body.w/6.f;
            const Rect pad{body.x+w*(i%6),body.y+30*(i/6),w-2,28};
            if(listening && i==0) {
                guideMark("sound-listen",pad);
                guide_.prompt="Hold a drum pad at the bottom to try it. Release to stop.";
            }
            if(pad.contains(ui.mouse()))hit=midi;
            const bool held=window.generalPreviewKey==midi && window.generalPreviewId==keyboardId_;
            dl.fill(pad,held?t.accent:t.panelAlt);
            dl.stroke(pad,t.borderLight);
            ui.label(pad.shrink(3,0),L(general::drum(channel.preset,midi)),held?t.textOnAccent:t.text,t.smallFont,gui::Align::Center);
        }
    }else {
        constexpr int natural[]{0,2,4,5,7,9,11};
        const float w=body.w/15;
        for(int i=0;i<15;++i)
            key({body.x+i*w,body.y,w+1,body.h},48+12*(i/7)+natural[i%7],false);
        for(int i=0;i<14;++i)
            if(i%7!=2 && i%7!=6)
                key({body.x+(i+.69f)*w,body.y,.62f*w,body.h*.61f},49+12*(i/7)+natural[i%7],true);
    }
    if(press.hovered && hit>=0)ui.hint(keyName(hit));
    if((press.held || press.pressed) && hit>=0 && hit!=window.generalPreviewKey) {
        if(channelIndex_!=index)selectChannel(index);
        keyboardOn(standardHz(hit)*(drums?1.:document_.referenceHz/440.));
        if(listening)guide_.wanted="sound-close";
        window.generalPreviewId=keyboardId_;
        window.generalPreviewKey=keyboardId_?hit:-1;
    }
}

std::size_t AppShell::activeUserPatternIndex() {
    // A newly selected document can have fewer patterns than the old one.
    if (patternIndex_ < document_.patterns.size() && !document_.patterns[patternIndex_].arrangementOnly) {
        rackPatternId_ = document_.patterns[patternIndex_].id;
        return patternIndex_;
    }
    auto pattern = std::ranges::find(document_.patterns, rackPatternId_, &Pattern::id);
    if (pattern == document_.patterns.end() || pattern->arrangementOnly)
        pattern = std::ranges::find(document_.patterns, false, &Pattern::arrangementOnly);
    if (pattern != document_.patterns.end()) return std::size_t(pattern - document_.patterns.begin());
    return patternIndex_ < document_.patterns.size() ? patternIndex_ : 0;
}

void AppShell::selectChannel(std::size_t index, bool useReusablePattern) {
    if(index >= document_.channels.size())return;
    if(index != channelIndex_ && midiTake_)finishMidiRecording(true);
    if(index != channelIndex_){releaseMidiNotes();keyboardOff();}
    channelIndex_ = index;
    if(useReusablePattern)patternIndex_ = activeUserPatternIndex();
    selected_.clear();
    noteSelection_.clear();
    sfPath_ = pathToUtf8(sf2Path());
}
void AppShell::addChannel(const std::string &kind) {
    if(document_.channels.size() >= 32 || recorder_ || midiTake_ || exportFuture_.valid())return;
    if(kind == "sf2" || kind == "sampler") {
        requestFile(kind == "sf2" ? FileDialogKind::SoundFontFile : FileDialogKind::AudioClip,
                    [this, kind](const std::filesystem::path &path) {
            if(assetKind(path) == kind){
                const auto previous=document_.channels.size();
                useAsset(path, std::nullopt, /*channelOnly=*/true);
                if(guide_.open && guide_.lesson=="rack-file" && document_.channels.size()>previous)guide_.observed=true;
            }
        });
        return;
    }
    stop();
    const auto before = document_;
    Channel channel;
    channel.id = newId();
    channel.kind = kind;
    channel.asset.clear();
    channel.preset = 0;
    channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
    if(kind == "raster") {
        channel.name = "RasterTone";
        channel.pluginState=writeRasterSettings(initialRasterSettings(channel.preset));
    } else if(kind=="drumpad") {
        channel.name=L("Drum Pads");
        channel.pluginState=writeDrumKit(exampleDrumKit());
    } else {
        channel.name = "Additive";
        channel.pluginState=writeAdditiveSettings(harmonicSeries());
    }
    channel.name = uniqueInstrumentName(document_.channels, channel.name);
    document_.channels.push_back(std::move(channel));
    changed(before);
    selectChannel(document_.channels.size() - 1);
    if(kind=="drumpad")openChannelSettings(channelIndex_);
}

void AppShell::cloneInstrumentTracks(std::span<const std::string> ids) {
    if (ids.empty() || ids.size() + document_.channels.size() > 32 || !presetEditAllowed()) return;
    try {
        const auto isSelectedPlugin = [&](const Channel &channel) {
            return (isPluginKind(channel.kind)) &&
                std::ranges::find(ids, channel.id) != ids.end();
        };
        if (std::ranges::any_of(document_.channels, isSelectedPlugin)) capturePluginStates();
        stop();
        auto next = document_;
        std::vector<std::string> clones;
        clones.reserve(ids.size());
        for (const auto &id : ids) {
            const auto source = std::ranges::find(document_.channels, id, &Channel::id);
            if (source == document_.channels.end()) continue;
            Channel clone = *source;
            clone.id = newId();
            clone.name = uniqueInstrumentName(next.channels, instrumentNameBase(source->name));
            // The sample and its current slice are copied with the parameters;
            // the take list owns separate Pattern and note identities.
            clone.recordedTakes.reset();
            clones.push_back(clone.id);
            next.channels.push_back(std::move(clone));
        }
        if (clones.empty()) return;
        validate(next);
        auto before = std::exchange(document_, std::move(next));
        const auto first = before.channels.size();
        changed(std::move(before));
        selectChannel(first);
        rackChannelSelection_ = std::move(clones);
        if(guide_.open && guide_.wanted=="rack-copy")guide_.observed=true;
        status_ = L("Instruments cloned.");
        g().requestRedraw();
    } catch (const std::exception &e) {status_ = L(e.what());}
}

void AppShell::rackGroupsBar(Rect area, bool editable) {
    if(rackFilter_ && !rackFilter_->empty() && std::ranges::find(document_.rackGroups,*rackFilter_) == document_.rackGroups.end())
        rackFilter_.reset();
    gui::Row bar(area, 4);
    const auto options = bar.fromRight(22);
    std::vector<std::string> names{L("All channels"), L("Ungrouped channels")};
    names.insert(names.end(), document_.rackGroups.begin(), document_.rackGroups.end());
    int choice = 0;
    if(rackFilter_)choice = rackFilter_->empty() ? 1 :
        2 + int(std::ranges::find(document_.rackGroups,*rackFilter_) - document_.rackGroups.begin());
    const auto selector = bar.rest();
    const bool reveal=guide_.open && guide_.wanted=="rack-filter";
    if(reveal)guideMark("rack-filter",selector);
    bool changedFilter=false;
    const float menuWidth=std::max(180.f,g().font().measure(names.front(),g().theme().fontSize)+44.f);
    if(g().beginCombo("rack-filter-group",selector,names.at(choice),menuWidth,true,L("Filter group"))){
        for(std::size_t i=0;i<names.size();++i){
            gui::Gui::Scope scope(g(),std::uint64_t(i));
            const auto item=g().menuRow(22);
            if(g().selectable(names[i],item,choice==int(i))){
                choice=int(i);
                changedFilter=true;
                g().closePopup();
            }
            if(reveal && i==0)guidePopupCue(item,"Choose All channels at the top of the list.");
        }
        g().endCombo();
    }
    if(changedFilter) {
        if(choice == 0)rackFilter_.reset();
        else rackFilter_ = choice == 1 ? std::string{} : names[std::size_t(choice)];
        rackScroll_ = 0;
    }
    if(g().iconButton("rack-group-options", Icon::Menu, options, g().isPopupOpen("rack-groups"), L("Filter groups")))
        g().togglePopup("rack-groups");
    if(g().pressed(1) && g().hoverable(selector))g().openPopup("rack-groups");
    if(g().beginPopup("rack-groups", options, 218)) {
        const bool named = rackFilter_ && !rackFilter_->empty();
        if(g().menuItem(L("Add filter group..."), {}, false, editable && document_.rackGroups.size() < 256, Icon::Plus))
            rackGroupDraft_ = RackGroupDraft{{}, {}};
        if(g().menuItem(L("Rename filter group..."), {}, false, editable && named, Icon::Pencil))
            rackGroupDraft_ = RackGroupDraft{*rackFilter_, *rackFilter_};
        if(g().menuItem(L("Delete filter group"), {}, false, editable && named, Icon::Trash)) {
            auto before = document_;
            const auto name = *rackFilter_;
            std::erase(document_.rackGroups, name);
            for(auto &channel : document_.channels)if(channel.rackGroup == name)channel.rackGroup.clear();
            rackFilter_.reset();
            rackScroll_ = 0;
            changed(before);
        }
        g().endPopup();
    }
}

void AppShell::rackGroupPanel() {
    if(!rackGroupDraft_)return;
    auto &draft = *rackGroupDraft_;
    const bool creating = draft.oldName.empty();
    auto group = std::ranges::find(document_.rackGroups,draft.oldName);
    if(pendingProjectPopup_ || recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid() ||
        (creating ? document_.rackGroups.size() >= 256 : group == document_.rackGroups.end())) {
        rackGroupDraft_.reset();
        return;
    }
    bool open = true, apply = false;
    if(g().beginModal("rack-group-name", L(creating ? "Add filter group..." : "Rename filter group..."), 390, 115, &open)) {
        const auto content = g().windowContent().shrink(12);
        gui::Row field(content.takeTop(24));
        g().label(field.next(66), L("Name"));
        if(draft.focus) {g().focus(g().id("group-name"));draft.focus = false;}
        const bool enter = g().keyDownAny(gui::Key::Enter);
        const bool submitted = g().textField("group-name", field.rest(), draft.name, {}, open, true);
        if(g().keyDownAny(gui::Key::Escape))open = false;
        const auto match = std::ranges::find(document_.rackGroups,draft.name);
        const bool valid = draft.name.find_first_not_of(" \t\r\n") != std::string::npos &&
            draft.name.size() <= 1024 && (match == document_.rackGroups.end() || match == group);
        gui::Row footer(content.takeBottom(24));
        if(g().button(L("Cancel"), footer.fromRight(86)))open = false;
        const bool clicked = g().button(L("Apply"), footer.fromRight(106), gui::ButtonStyle::Accent, valid);
        apply = open && valid && (clicked || (enter && submitted));
    }
    g().endModal();
    if(apply) {
        auto before = document_;
        if(creating)document_.rackGroups.push_back(draft.name);
        else {
            *group = draft.name;
            for(auto &channel : document_.channels)if(channel.rackGroup == draft.oldName)channel.rackGroup = draft.name;
        }
        rackFilter_ = draft.name;
        rackScroll_ = 0;
        changed(before);
    }
    if(!open || apply) {
        rackGroupDraft_.reset();
        g().requestRedraw();
    }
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
    const auto rackPatternIndex = activeUserPatternIndex();
    auto mixEdit = [&] {
        if(!mixBefore_)mixBefore_ = document_;
        mixEdited_ = true;
    };
    // ----- header: channel filter and view controls
    const Rect header = content.takeTop(30);
    g().dl().gradient(header, t.panelLight, t.panel);
    g().dl().hline(header.x, header.right(), header.bottom() - 1, t.border);
    gui::Row bar(header.shrink(6, 4), 4);
    const Rect trackCount = bar.fromRight(header.w < 290.f ? 46 : 60);
    const Rect previewMode = bar.fromRight(24);
    rackGroupsBar(bar.next(std::min(196.f,bar.remaining())), !busy && !recordingOpen_);
    {
        char count[48];
        std::snprintf(count, sizeof(count), L("Track %zu"), document_.channels.size());
        g().label(trackCount, count, t.textDim, t.smallFont, gui::Align::Right);
        if (g().iconButton("rack-preview-mode", Icon::ChannelRack, previewMode, rackStepView_,
                           L(rackStepView_ ? "Show note previews" : "Show step grid")))
            rackStepView_ = !rackStepView_;
    }

    // The browser can add a channel after the frame initialized both hit-test arrays.
    trackDropRects_.resize(document_.channels.size());
    rackMidiRows_.resize(document_.channels.size());
    // ----- rows
    const auto showChannel = [&](const Channel &channel) {return !rackFilter_ || channel.rackGroup == *rackFilter_;};
    const auto displayed = std::ranges::count_if(document_.channels, showChannel);
    const bool compact=content.w<360;
    const float rowH = compact?62.f:34.f;
    const Rect body = content.cutTop(30);
    rackMidiDropRect_ = body;
    g().dl().fill(body, t.panelDark);
    const float contentH = float(displayed) * (rowH + 2) + rowH + 12;
    const bool adding=guide_.open && !guide_.observed && (guide_.wanted=="rack-add" || guide_.wanted=="rack-file");
    if(adding && guide_.position)rackScroll_=std::max(0.f,contentH-body.h);
    if(guide_.open && (guide_.wanted=="rack-test" || guide_.wanted=="rack-sampler" || guide_.wanted=="rack-sound") &&
       !guide_.observed && !guide_.laneId.empty()){
        const auto voice=std::ranges::find(document_.channels,guide_.laneId,&Channel::id);
        if(voice!=document_.channels.end()){
            const auto y=4.f+float(std::count_if(document_.channels.begin(),voice,showChannel))*(rowH+2);
            if(y<rackScroll_ || y+rowH>rackScroll_+body.h)rackScroll_=std::max(0.f,y-(body.h-rowH)*.5f);
        }
    }
    const auto origin = g().beginScroll("rows", body, contentH, rackScroll_);
    const float barW = contentH > body.h ? 10.f : 0.f;
    if (g().pressed(0) && g().hoverable(body.cutRight(barW))) {
        const auto pointer = g().leftPressPosition();
        const float offset = pointer.y - origin.y - 4;
        const bool overChannel = offset >= 0 && offset < float(displayed) * (rowH + 2) &&
            std::fmod(offset, rowH + 2) < rowH &&
            pointer.x >= origin.x + 4 && pointer.x < body.right() - barW - 4;
        if (!overChannel) rackChannelSelection_.clear();
    }
    const auto &pattern = document_.patterns[rackPatternIndex];
    if(rackPreviewIndex_.sync(pattern.notes,document_.referenceHz))rackPreviewGeometry_.clear();
    double patternBeats = 4;
    for(const auto &clip : document_.clips)
        if(clip.patternId == pattern.id)
            patternBeats=std::max(patternBeats,clip.sourceOffset.value()+(clip.repeat?clip.loopLength.value():clip.length.value()));
    patternBeats = std::max(patternBeats,rackPreviewIndex_.maxEnd());
    patternBeats = std::ceil(patternBeats / 4) * 4;
    const auto &runningScore=renderedTimeline();
    std::optional<double> patternPosition;
    if(playing_){
        const double beat=playheadBeat();
        const Clip *occurrence=nullptr;
        for(const auto &clip:runningScore.clips){
            if(clip.patternId!=pattern.id || clip.muted || !arrangementRowAudible(runningScore,clip.row))continue;
            if(beat<clip.start.value() || beat>=clip.start.value()+clip.length.value())continue;
            if(clip.id==clipSelection_){occurrence=&clip;break;}
            if(!occurrence || clip.start.value()>occurrence->start.value())occurrence=&clip;
        }
        if(occurrence){
            const auto window=rollArrangementWindow(occurrence,beat);
            patternPosition=window.local+beat-window.origin;
        }
    }else if(auditioning_ && rollPreview_ && rollPreview_->patternId==pattern.id && auditionGraph_){
        patternPosition=previewPlayhead_ ? *previewPlayhead_ : TempoMap(*auditionGraph_->score).beatAt(double(auditionEngine_.position())/
            (auditionDevice_?auditionDevice_->sampleRate():48000));
    }
    std::optional<std::size_t> deleteTrack, openRoll;
    std::vector<std::string> cloneTracks;
    std::optional<std::pair<std::size_t,std::size_t>> reorder;
    bool replacedAsset=false;
    bool replaceRaster=false;
    std::string replacementChannel;
    std::filesystem::path replacementFile;
    const bool anySolo = hasChannelSolo(document_);
    std::optional<std::pair<std::size_t,bool>> lightClick;
    std::erase_if(rackChannelSelection_, [&](const std::string &id) {
        return std::ranges::find(document_.channels, id, &Channel::id) == document_.channels.end();
    });
    const auto rackSelected = [&](std::string_view id) {
        return std::ranges::find(rackChannelSelection_, id) != rackChannelSelection_.end();
    };
    std::size_t visibleIndex = 0;
    for(std::size_t i = 0; i < document_.channels.size(); ++i) {
        auto &channel = document_.channels[i];
        if(!showChannel(channel))continue;
        gui::Gui::Scope scope(g(), channel.id);
        const Rect row{origin.x + 4, origin.y + 4 + float(visibleIndex++) * (rowH + 2), body.w - 8 - barW, rowH};
        if(row.bottom() < body.y || row.y > body.bottom())continue;
        rackMidiRows_[i] = row.intersect(body);
        std::string midiFile;
        if(!busy && g().dropTarget(rackMidiRows_[i], "midi-file", &midiFile))
            beginMidiImport(pathFromUtf8(midiFile), i);
        const bool selected = rackSelected(channel.id);
        g().dl().roundGradient(row, 2, selected ? lighten(t.panel, .05f) : t.panel,
                               selected ? t.panel : t.panelAlt);
        g().dl().roundStroke(row, 2, selected ? t.accentDim : t.border);
        gui::Row cells(compact?row.shrink(5,3).takeTop(24):row.shrink(5,3),5);
        // Left-click edits the active set without overwriting the underlying mutes.
        {
            const Rect light = cells.next(16);
            bool on = !channelMutedByMix(channel.muted, channel.solo, anySolo);
            if(guide_.open && body.contains(light.cx(),light.cy())){
                const auto box=light.centered(16,16);
                if(!anySolo || channel.solo)guideMark("rack-light",box);
                if(channel.solo){
                    guideMark("rack-restore",box);
                    guideMark("rack-remove",box);
                }
                if(!on)guideMark("rack-dark",box);
            }
            const bool left=g().led("mute", light.centered(16, 16), on, L("Click to mute this track. Right-click to toggle solo."), t.green);
            const bool right=g().hoverable(light) && g().pressed(1);
            if(right && g().shift())g().openPopup("mute-options");
            else if(left || right) {
                mixEdit();
                lightClick={{i,right}};
            }
            if (g().beginPopup("mute-options", light, 170)) {
                if (g().menuItem(L("Solo"), {}, channel.solo)) {mixEdit();toggleChannelSolo(channel);}
                if (g().menuItem(L("Reset to default"))) {mixEdit();channel.muted = channel.solo = false;}
                g().endPopup();
            }
        }
        auto controls=[&](gui::Row &cells){
            bool automatePan = false, automateGain = false;
            double pan = channel.pan;
            const Rect panControl = cells.next(26).centered(26, 26);
            if(g().knob("pan", panControl, pan, -1, 1, 0, L("Channel pan"), gui::KnobStyle::Bipolar, "%.2f", true, busy ? nullptr : &automatePan)) {mixEdit();channel.pan = pan;}
            double gain = channel.gain;
            const Rect gainControl = cells.next(26).centered(26, 26);
            guide_.gainMenu=guide_.open && guide_.wanted=="rack-gain";
            if(g().knob("gain", gainControl, gain, 0, 2, 1, L("Channel gain"), gui::KnobStyle::Unipolar, "%.2f", true, busy ? nullptr : &automateGain)) {mixEdit();channel.gain = gain;}
            guide_.gainMenu=false;
            if (automatePan || automateGain) selectMixAutomation(i, automatePan, false);
            const Rect route = cells.next(32).centered(32, 20);
            if(guide_.open && guide_.wanted=="rack-route" && !guide_.layer && !guide_.observed){
                guideMark("rack-route",route);
                if(guide_.layer){
                    if(g().pressed(0))guide_.armed=g().hoverable(route);
                    guide_.unchanged=channel.mixer==1;
                    if(guide_.armed && !g().down()){
                        guide_.observed=channel.mixer==1;
                        guide_.armed=false;
                    }
                    guide_.prompt="Hold the left button on this number. Drag up or down to 1, then release. The number selects a mixer insert.";
                }
            }
            guideMark("rack-gain", gainControl);
            int mixer = channel.mixer;
            if(g().integer("route", route, mixer, 0, std::max(0, int(document_.mixer.size()) - 1), true, {}, {Channel::defaultMixer})) {mixEdit();channel.mixer = mixer;}
            if(g().hoverable(route))g().hint(L("Mixer insert (0 = master)"));
        };
        if(!compact)controls(cells);
        // Channel button: select, double-click for settings, drag to the playlist.
        const Rect button = cells.next(compact?cells.remaining():std::clamp(row.w * .32f, 96.f, 170.f));
        guideMark("rack-name", button);
        guideMark("rack-copy", button);
        if(guide_.open && guide_.laneId==channel.id){
            guideMark("rack-sampler",button);
            guideMark("rack-test",button);
            guideMark("rack-sound",button);
        }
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
            const bool toggle = g().leftPressMods() & gui::ModCtrl;
            if (press.pressed) {
                if (toggle) {
                    if (!std::erase(rackChannelSelection_, channel.id)) {
                        rackChannelSelection_.push_back(channel.id);
                        selectChannel(i);
                    }
                } else {
                    rackChannelSelection_ = {channel.id};
                    selectChannel(i);
                }
            }
            if (press.doubleClicked && !toggle) openChannelSettings(i);
            if(press.held && !g().dragging()) {
                const auto at = g().pressPosition();
                if(std::abs(g().mouse().x - at.x) + std::abs(g().mouse().y - at.y) > 6)g().startDrag("channel", channel.id, channel.name);
            }
            if (press.rightClicked) {
                if (!rackSelected(channel.id)) rackChannelSelection_ = {channel.id};
                selectChannel(i);
                g().openPopup(rackChannelSelection_.size() > 1 ? "channel-batch-menu" : "channel-menu");
            }
            if (rackSelected(channel.id) && rackChannelSelection_.size() > 1) rackChannelBatchMenu(button, !busy, cloneTracks);
            if (!cloneTracks.empty()) break;
            if(g().beginPopup("channel-menu", {g().mouse().x, g().mouse().y, 1, 1}, 210, 0, gui::Side::Cursor)) {
                g().menuLabel(channel.name);
                if(g().menuItem(L("Piano roll"), "F7", false, true, Icon::PianoRoll))openRoll = i;
                if(g().menuItem(L("Channel settings..."), {}, false, true, Icon::Gear))openChannelSettings(i);
                if(g().beginMenu(L("Pedal automation"), !busy, 224)) {
                    for(const auto &pedal:pianoPedals) {
                        if(!g().menuItem(L(pedal.label),{},false,true,Icon::Automation))continue;
                        ensureAutomation(channel.id,std::string(pedal.key),0.);
                        const auto lane=std::ranges::find_if(document_.automation,[&](const AutomationLane &entry){
                            return entry.channelId==channel.id && entry.parameter==pedal.key;
                        });
                        openAutomationClip(&*lane);
                    }
                    g().endMenu();
                }
                if(g().menuItem(L("Rename"), {}, false, !busy, Icon::Pencil))
                    channelRenameDraft_ = ChannelRenameDraft{channel.id, channel.name};
                if(guide_.open && guide_.wanted=="rack-copy"){
                    guideMenuChoice("Click Clone to add another channel with the same sound. Replace instrument would change the original.");
                }
                if(g().menuItem(L("Clone"), {}, false,
                    !busy && presetEditAllowed() && document_.channels.size() < 32, Icon::Duplicate))
                    cloneTracks.push_back(channel.id);
                if(g().menuItem(L("Replace instrument"), {}, false, !busy, Icon::Open))
                    replacementChannel=channel.id;
                replacementFile=factorySoundFontMenu(!busy,true);
                if(!replacementFile.empty())replacementChannel=channel.id;
                if(factoryPluginMenu(!busy,{},channel.id)){
                    replacementChannel=channel.id;
                    replaceRaster=true;
                }
                if(g().beginMenu(L("Move to filter group"), !busy, 210)) {
                    const auto assign = [&](const std::string &group) {
                        if(channel.rackGroup == group)return;
                        auto before = document_;
                        channel.rackGroup = group;
                        changed(before);
                    };
                    if(g().menuItem(L("Ungrouped channels"), {}, channel.rackGroup.empty()))assign({});
                    for(const auto &group : document_.rackGroups)
                        if(g().menuItem(group, {}, channel.rackGroup == group))assign(group);
                    g().endMenu();
                }
                g().menuSeparator();
                if(g().menuItem(L("Delete instrument track"), {}, false, !busy, Icon::Trash))deleteTrack = i;
                g().endPopup();
                if(!replacementChannel.empty() || !cloneTracks.empty())break;
            }
        }
        std::string dragged;
        if(!busy && g().dropTarget(row.intersect(body),"channel",&dragged)) {
            const auto from = std::ranges::find(document_.channels,dragged,&Channel::id);
            if(from != document_.channels.end())reorder = {std::size_t(from - document_.channels.begin()),i};
        }
        // useAsset replaces the document, invalidating channel/pattern references.
        if(assetDropTarget(button,i)){replacedAsset=true;break;}
        trackDropRects_[i] = button.intersect(body);
        if(compact){cells=gui::Row({row.x+5,row.y+32,row.w-10,24},5);controls(cells);}
        // Both views share the same miniature note geometry.
        auto previewArea=cells.rest().shrink(0,2);
        if(previewArea.w>38){
            const Rect signal{previewArea.x,previewArea.y,4,previewArea.h};
            g().dl().roundFill(signal,1,t.panelInset);
            float peak=playing_ || (enginePreviewing_ && !paused_)?channelSignal(engine_,runningScore,channel.id):0.f;
            if(auditioning_ && auditionGraph_)
                peak=std::max(peak,channelSignal(auditionEngine_,*auditionGraph_->score,channel.id));
            if(peak>.001f && !channelMutedByMix(channel.muted,channel.solo,anySolo)){
                const auto level=std::clamp((20.f*std::log10(peak)+60.f)/60.f,0.f,1.f);
                const auto height=std::max(2.f,level*signal.h);
                g().dl().roundFill({signal.x,signal.bottom()-height,signal.w,height},1,t.green);
            }
            previewArea.x+=8;
            previewArea.w-=8;
        }
        const Rect preview=previewArea;
        if(preview.w > 30) {
            guideMark("rack-preview", preview);
            const auto press = g().behavior(g().id("preview"), preview);
            const bool openEditor = press.doubleClicked || press.rightClicked;
            const int steps = std::clamp(int(patternBeats * 4), 4, 64);
            if (rackStepView_) {
                const float stepW = preview.w / float(steps);
                for (int s = 0; s < steps; ++s) {
                    const Rect cell{std::floor(preview.x + s * stepW) + 1, preview.y, std::max(1.f, std::floor(stepW) - 1), preview.h};
                    g().dl().roundFill(cell, 1.5f, (s / 4) % 2 ? mix(t.panelInset, t.accentDim, .18f) : t.panelInset);
                }
            } else {
                g().dl().roundFill(preview, 2, t.panelInset);
                const int bars = std::clamp(int(std::min(patternBeats / 4, 16.)), 1, 16);
                const float barWidth = preview.w / bars;
                for (int bar = 1; bar < bars; ++bar) {
                    const float x = preview.x + barWidth * bar;
                    if (bar % 2) g().dl().fill({x, preview.y, barWidth, preview.h}, t.panelAlt);
                    g().dl().vline(x, preview.y, preview.bottom(), t.gridBeat);
                }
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
                const Rgba color = t.clipColors[channel.arrangementColor ? channel.arrangementColor - 1 : i % t.clipColors.size()];
                const auto &rectangles=rackPreviewGeometry_.queryForDisplay(channel.id,*indexed,preview,patternBeats,g().dl().clip(),covered?std::optional<Rect>(cover):std::nullopt,gui::alpha(color)==255);
                for(const auto &r:rectangles)g().dl().fill(r,color);
            }
            if(patternPosition && *patternPosition>=0 && *patternPosition<=patternBeats){
                const float x=std::min(preview.right()-1,preview.x+float(*patternPosition/patternBeats)*preview.w);
                g().dl().pushClip(preview);
                g().dl().fill({x-2,preview.y,5,preview.h},withAlpha(t.playhead,.19f));
                g().dl().vline(x,preview.y,preview.bottom(),t.playhead);
                g().dl().popClip();
            }
            if (press.hovered) {
                g().dl().roundStroke(preview, 1.5f, withAlpha(t.accent, .6f));
                g().hint(L("Click to edit this channel in the piano roll"));
            }
            if (openEditor || press.clicked) openRoll = i;
        }
    }
    if(replacedAsset){g().endScroll();g().endWindow();return;}
    if(lightClick)clickMixLight(std::span(document_.channels),document_.channels[lightClick->first],lightClick->second);
    if (!cloneTracks.empty()) {
        g().endScroll();
        g().endWindow();
        cloneInstrumentTracks(cloneTracks);
        return;
    }
    if(!replacementChannel.empty()) {
        g().endScroll();
        g().endWindow();
        if(replaceRaster) {
            try {
                auto next=document_;
                auto it=std::ranges::find(next.channels,replacementChannel,&Channel::id);
                if(it==next.channels.end() || it->kind=="raster")return;
                const auto index=std::size_t(it-next.channels.begin());
                it->kind="raster";
                it->name=uniqueInstrumentName(next.channels,"RasterTone");
                it->asset.clear();
                it->bank=0;
                it->sf2Tone={};
                it->sampler={};
                it->recordedTakes.reset();
                it->pluginOutputRoutes.clear();
                it->pluginOutputIds.clear();
                it->vst3OutputIdentities.clear();
                it->pluginState=writeRasterSettings(initialRasterSettings(it->preset));
                validate(next);
                stopAssetPreview();
                auto before=std::exchange(document_,std::move(next));
                selectChannel(index);
                changed(before);
                status_=L("Instrument replaced; notes preserved.");
            } catch(const std::exception &e) {status_=L(e.what());}
            return;
        }
        const auto replace=[this,id=std::move(replacementChannel)](const std::filesystem::path &file) {
            const auto channel=std::ranges::find(document_.channels,id,&Channel::id);
            if(channel==document_.channels.end())return;
            if(!assetKind(file).empty())useAsset(file,std::size_t(channel-document_.channels.begin()));
            else queuePluginImport({file,PluginDestination::Replacement,id});
        };
        if(replacementFile.empty())requestFile(FileDialogKind::InstrumentFile,replace);
        else replace(replacementFile);
        return;
    }
    // Empty slot: click to add, drop audio to create a new channel.
    Rect instrumentSlot;
    {
        const Rect slot{origin.x + 4, origin.y + 4 + float(displayed) * (rowH + 2), body.w - 8 - barW, rowH};
        const auto press = g().behavior(g().id("new-slot"), slot, document_.channels.size() < 32 && !busy);
        g().dl().roundStroke(slot, 2, press.hovered ? t.accent : t.borderLight);
        g().icon({slot.x + 10, slot.cy() - 7, 14, 14}, Icon::Plus, press.hovered ? t.accent : t.textDim);
        g().label({slot.x + 30, slot.y, slot.w - 36, slot.h}, L("Add instrument  |  drop audio, SF2/SF3 or MIDI"), t.textDim);
        instrumentSlot = slot.intersect(body);
        if(adding)guideMark(guide_.wanted,instrumentSlot);
        if(press.clicked)g().togglePopup("add-channel");
        if(assetDropTarget(slot,std::nullopt)){g().endScroll();g().endWindow();return;}
    }
    std::string midiFile;
    if(!busy && g().dropTarget(body, "midi-file", &midiFile))beginMidiImport(pathFromUtf8(midiFile), std::nullopt);
    g().endScroll();
    if(g().beginPopup("add-channel", instrumentSlot, 200)) {
        factorySoundFontMenu(!busy && document_.channels.size()<32);
        factoryPluginMenu(!busy && document_.channels.size()<32);
        g().menuSeparator();
        if(adding && guide_.wanted=="rack-add")guideMenuChoice(
            "Click RasterTone. This built-in instrument needs no file or plug-in.");
        if(g().menuItem("RasterTone", {}, false, true, Icon::Synth)){
            const auto count=document_.channels.size();
            addChannel("raster");
            if(adding && guide_.wanted=="rack-add" && document_.channels.size()>count)guide_.observed=true;
        }
        if(g().menuItem(L("Add additive synthesizer"), {}, false, true, Icon::Synth))addChannel("additive");
        if(g().menuItem(L("Add drum sampler"), {}, false, !busy && document_.channels.size()<32, Icon::ChannelRack))addChannel("drumpad");
        g().menuSeparator();
        if(g().menuItem(L("Add SF2/SF3"), {}, false, true, Icon::SoundFont))addChannel("sf2");
        if(adding && guide_.wanted=="rack-file")guideMenuChoice(
            "Choose Add sampler for a WAV. Add SF2/SF3 opens a SoundFont instead.");
        if(g().menuItem(L("Add sampler"), {}, false, true, Icon::AudioFile))addChannel("sampler");
        if(g().menuItem(L("Add plugin"), {}, false, true, Icon::Plugin))addPlugin();
        generalInstrumentMenu(!busy && document_.channels.size()<32);
        g().endPopup();
    }
    g().endWindow();
    if(reorder)moveInstrumentTrack(reorder->first,reorder->second);
    else if(deleteTrack)deleteInstrumentTrack(*deleteTrack);
    if(openRoll) {
        selectChannel(*openRoll);
        showPianoRoll();
        if(guide_.open && guide_.wanted=="rack-preview")guide_.observed=true;
    }
}

void AppShell::beginRackPatternCreate(std::string_view insertBefore) {
    std::size_t number = 1;
    std::string name;
    do { name = "Pattern " + std::to_string(number++); }
    while(std::ranges::find(document_.patterns, name, &Pattern::name) != document_.patterns.end());
    rackPatternNameDraft_ = PatternNameDraft{{}, std::move(name), true, std::string(insertBefore)};
}

void AppShell::commitPatternList(Document next, std::string newPatternId) {
    ensureEditablePattern(next);
    if(newPatternId.empty()) {
        const auto &last = next.patterns.back();
        // Only the blank replacement created by ensureEditablePattern gets
        // a default clip. An existing pattern keeps its original placements.
        if(!last.arrangementOnly && std::ranges::find(document_.patterns, last.id, &Pattern::id) == document_.patterns.end()){
            newPatternId = last.id;
            if(std::ranges::find(next.clips,last.id,&Clip::patternId)==next.clips.end())
                next.clips.push_back(makeArrangementPatternClip(last,firstFreeArrangementRow(next),0));
        }
    }
    const auto pattern = std::ranges::find(next.patterns, newPatternId, &Pattern::id);
    const auto createdIndex=std::size_t(pattern-next.patterns.begin());
    auto before = std::exchange(document_, std::move(next));
    reconcilePatternSelection(before);
    if(createdIndex<document_.patterns.size()) {
        rackPatternId_ = std::move(newPatternId);
        playlistPatternSelection_ = {rackPatternId_};
        patternIndex_ = createdIndex;
        selected_.clear();
        noteSelection_.clear();
        midiEventSelected_.clear();
        clipSelection_.clear();
        playlistClipSelection_.clear();
    }
    changed(std::move(before));
}

void AppShell::rackPatternDeletePanel() {
    if(rackPatternDeleteId_.empty())return;
    const auto pattern = std::ranges::find(document_.patterns, rackPatternDeleteId_, &Pattern::id);
    if((!rackWin_.open && !playlistWin_.open) || pendingProjectPopup_ || recordingOwnsTimeline() || exportFuture_.valid() ||
       pattern == document_.patterns.end() || pattern->arrangementOnly) {
        rackPatternDeleteId_.clear();
        return;
    }
    bool open = true, remove = false;
    if(g().beginModal("rack-delete-pattern", L("Delete pattern?"), 410, 148, &open)) {
        const auto content = g().windowContent().shrink(12);
        g().label(content.takeTop(24), pattern->name);
        g().textWrapped(content.cutTop(26).takeTop(40), L("This also removes the pattern's playlist clips and markers. Ctrl+Z restores them."));
        gui::Row buttons(content.takeBottom(25));
        if(g().button(L("Cancel"), buttons.fromRight(84), gui::ButtonStyle::Normal, open))open = false;
        remove = open && g().button(L("Delete pattern"), buttons.fromRight(124), gui::ButtonStyle::Danger);
    }
    g().endModal();
    if(remove) {
        auto next = document_;
        if(removePattern(next, rackPatternDeleteId_)) {
            commitPatternList(std::move(next));
            status_ = L("Pattern deleted. Ctrl+Z restores it.");
        }
    }
    if(remove || !open) {
        rackPatternDeleteId_.clear();
        g().requestRedraw();
    }
}

void AppShell::rackPatternNamePanel() {
    if(!rackPatternNameDraft_)return;
    auto &draft = *rackPatternNameDraft_;
    const bool creating = draft.id.empty();
    const auto target = std::ranges::find(document_.patterns, draft.id, &Pattern::id);
    if(pendingProjectPopup_ || recordingOwnsTimeline() || exportFuture_.valid() ||
       (!creating && (target == document_.patterns.end() || target->arrangementOnly))) {
        rackPatternNameDraft_.reset();
        return;
    }
    bool open = true, committed = false;
    const bool guided=creating && guide_.open && guide_.wanted=="list-new-pattern";
    if(g().beginModal("rack-name-pattern", L(creating ? "New pattern" : "Rename pattern"), 380, guided?170:112, &open)) {
        auto content = g().windowContent().shrink(12);
        if(guided){
            guide_.embedded=true;
            g().textWrapped(content.takeTop(52),L("Type Practice or keep the suggested name. Click Create. You can place the pattern on the playlist later."),g().theme().accent);
            content=content.cutTop(58);
        }
        gui::Row field(content.takeTop(24));
        g().label(field.next(56), L("Name"));
        if(draft.focusName) {
            g().focus(g().id("name"));
            draft.focusName = false;
        }
        const bool enter = g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt();
        if(g().keyDownAny(gui::Key::Escape))open = false;
        const bool finished = g().textField("name", field.rest(), draft.name, {}, open, true);
        const bool hasName = draft.name.find_first_not_of(" \t\r\n") != std::string::npos;
        gui::Row buttons(content.takeBottom(24));
        if(g().button(L("Cancel"), buttons.fromRight(84), gui::ButtonStyle::Normal, open))open = false;
        const auto create=buttons.fromRight(100);
        const bool clicked = g().button(L(creating ? "Create" : "Rename"), create, gui::ButtonStyle::Accent, open && hasName);
        if(guided){
            guide_.cue=hasName?create:field.rest();
            markerGuideArrow(g(),guide_.cue);
        }
        committed = open && hasName && (clicked || (enter && finished));
    }
    g().endModal();
    if(committed && (creating || draft.name != target->name)) {
        if(creating) {
            auto next = document_;
            Pattern pattern;
            pattern.id = newId();
            pattern.name = std::move(draft.name);
            const auto id = pattern.id;
            const auto position = std::ranges::find(next.patterns, draft.insertBefore, &Pattern::id);
            next.patterns.insert(position, std::move(pattern));
            commitPatternList(std::move(next), id);
            if(guided)guide_.observed=true;
        } else {
            auto before = document_;
            target->name = std::move(draft.name);
            changed(std::move(before));
        }
    }
    if(committed || !open) {
        rackPatternNameDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::channelRenamePanel() {
    if(!channelRenameDraft_)return;
    auto &draft = *channelRenameDraft_;
    const auto channel = std::ranges::find(document_.channels, draft.id, &Channel::id);
    if(channel == document_.channels.end() || pendingProjectPopup_ ||
       recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid()) {
        channelRenameDraft_.reset();
        return;
    }

    bool open = true, rename = false;
    if(g().beginModal("channel-rename", L("Rename instrument track"), 380, 112, &open)) {
        if(g().key(gui::Key::Escape))open = false;
        const Rect content = g().windowContent().shrink(12);
        gui::Row nameRow(content.takeTop(24), 6);
        g().label(nameRow.next(56), L("Name"));
        if(open && draft.focusName) {
            g().focus(g().id("name"));
            draft.focusName = false;
        }
        // The text field also finishes on blur or Tab. Only Enter submits the rename.
        const bool enter = g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt();
        const bool finished = g().textField("name", nameRow.rest(), draft.name, {}, open, true);
        gui::Row buttons(content.takeBottom(24), 6);
        if(g().button(L("Cancel"), buttons.fromRight(84), gui::ButtonStyle::Normal, open))open = false;
        rename = open && (g().button(L("Rename"), buttons.fromRight(100), gui::ButtonStyle::Accent) || (enter && finished));
    }
    g().endModal();

    if(rename && channel->name != draft.name) {
        const auto before = document_;
        channel->name = std::move(draft.name);
        changed(before);
    }
    if(rename || !open) {
        channelRenameDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::rackChannelBatchMenu(Rect row, bool editable, std::vector<std::string> &cloneTracks) {
    if (!g().beginPopup("channel-batch-menu", row, 240, 0, gui::Side::Cursor)) return;
    std::vector<Channel *> channels;
    for (const auto &id : rackChannelSelection_) {
        const auto channel = std::ranges::find(document_.channels, id, &Channel::id);
        if (channel != document_.channels.end()) channels.push_back(&*channel);
    }
    g().menuLabel(L("Selection") + std::string(" (") + std::to_string(channels.size()) + ")");
    if (g().menuItem(L("Channel settings..."), {}, false, true, Icon::Gear))
        for (const auto *channel : channels) openChannelSettings(std::size_t(channel - document_.channels.data()));
    if (g().menuItem(L("Clone selected instruments or plugins"), {}, false,
        editable && presetEditAllowed() && document_.channels.size() + channels.size() <= 32, Icon::Duplicate))
        cloneTracks = rackChannelSelection_;
    const auto apply = [&](auto edit) {
        auto before = document_;
        for (auto *channel : channels) edit(*channel);
        changed(std::move(before));
    };
    const bool muted = std::ranges::all_of(channels, [](const Channel *channel) {return channel->muted;});
    const bool solo = std::ranges::all_of(channels, [](const Channel *channel) {return channel->solo;});
    if (g().menuItem(L("Mute"), {}, muted)) apply([&](Channel &channel) {channel.muted = !muted;});
    if (g().menuItem(L("Solo"), {}, solo)) apply([&](Channel &channel) {channel.solo = !solo;});
    if (g().beginMenu(L("Mixer insert"), true, 210)) {
        for (std::size_t i = 0; i < document_.mixer.size(); ++i) {
            const auto label = i ? std::string(L("Insert")) + " " + std::to_string(i) : std::string(L("Master"));
            if (g().menuItem(label))
                apply([&](Channel &channel) {channel.mixer = int(i);});
        }
        g().endMenu();
    }
    if (g().beginMenu(L("Move to filter group"), editable, 210)) {
        if (g().menuItem(L("Ungrouped channels"))) apply([](Channel &channel) {channel.rackGroup.clear();});
        for (const auto &group : document_.rackGroups)
            if (g().menuItem(group)) apply([&](Channel &channel) {channel.rackGroup = group;});
        g().endMenu();
    }
    g().menuSeparator();
    if (g().menuItem(L("Delete selected instrument tracks..."), {}, false, editable, Icon::Trash))
        batchDeleteDraft_ = BatchDeleteDraft{BatchDeleteDraft::Kind::Instruments, rackChannelSelection_};
    g().endPopup();
}

std::string AppShell::channelSettingsKey(std::string_view id) {
    return "channel-settings/" + std::string(id);
}

std::string AppShell::channelSettingsKey() const {
    return channelSettingsKey(document_.channels.at(channelIndex_).id);
}

AppShell::ChannelSettingsWindow &AppShell::channelSettingsState() {
    return channelSettingsWindows_[document_.channels.at(channelIndex_).id];
}

void AppShell::openChannelSettings(std::optional<std::size_t> channel) {
    const auto index = channel.value_or(channelIndex_);
    if (index >= document_.channels.size()) return;
    const auto &instrument = document_.channels[index];
    const auto key = channelSettingsKey(instrument.id);
    auto &state = channelSettingsWindows_[instrument.id];
    if (g_ && !dialogRects_.contains(key)) {
        const float width = std::min(g().width(), settingsWidth(instrument,base_));
        auto &rect = dialogRect(key, width, 160);
        for (const auto &[id, existing] : channelSettingsWindows_) {
            if (id == instrument.id || !existing.open) continue;
            const auto position = dialogRects_.find(channelSettingsKey(id));
            if (position == dialogRects_.end()) continue;
            const auto other = position->second;
            const float maxX = std::max(0.f, g().width() - width);
            const float right = std::clamp(other.right() + 8.f, 0.f, maxX);
            const float left = std::clamp(other.x - width - 8.f, 0.f, maxX);
            rect.x = right - other.x >= other.x - left ? right : left;
            rect.y = std::min(other.y + 24.f, std::max(0.f, g().height() - 80.f));
            break;
        }
    }
    showPanel(key, state.open);
}

void AppShell::closeChannelSettings(std::optional<std::size_t> channel) {
    const auto index = channel.value_or(channelIndex_);
    if (index >= document_.channels.size()) return;
    const auto found = channelSettingsWindows_.find(document_.channels[index].id);
    if (found != channelSettingsWindows_.end()) found->second.open = false;
}

const std::string *AppShell::channelSettingsDropId(gui::Id layer) const {
    if (layer == 0) return nullptr;
    for (const auto &[id, state] : channelSettingsWindows_)
        if (state.open && state.layer == layer) return &id;
    return nullptr;
}

void AppShell::channelSettingsPanel() {
    const bool busy = recorder_ || midiTake_ || bool(pluginTake_) || recordingOpen_ ||
        recordingFuture_.valid() || exportFuture_.valid();
    std::erase_if(channelSettingsWindows_, [&](const auto &entry) {
        return std::ranges::find(document_.channels, entry.first, &Channel::id) == document_.channels.end();
    });
    for (auto &[id, state] : channelSettingsWindows_) {
        state.layer = 0;
        state.drumTargets={};
        if (state.generalPreviewId && (!state.open || !g().down(0) || g().focusLost())) {
            if (keyboardId_ == state.generalPreviewId) keyboardOff();
            state.generalPreviewId = 0;
            state.generalPreviewKey = -1;
        }
        if (!state.open) continue;
        const auto channel = std::ranges::find(document_.channels, id, &Channel::id);
        if (channel == document_.channels.end()) continue;
        const auto index = std::size_t(channel - document_.channels.begin());
        const PresetTarget preset{PresetTarget::Kind::Channel, id};
        std::string title = std::string(L("Channel settings")) + " - " + channel->name;
        if(general::matches(*channel,base_))
            title = channel->name=="MuseScore General" ? channel->name : "MuseScore General · "+channel->name;
        if (const auto name = presetName(preset); !name.empty()) title += " · " + name;
        const auto key = channelSettingsKey(id);
        const float width = std::min(g().width(), settingsWidth(*channel,base_));
        auto &rect = dialogRect(key, width, 160);
        if (rect.w != width) {
            rect.x = std::clamp(rect.x, 0.f, std::max(0.f, g().width() - width));
            rect.w = width;
        }
        state.layer = g().id(key);
        if(state.asset!=channel->asset) {
            state.soundFontPage=state.pluginPage=state.samplerPage=0;
            state.parameterSearch.clear();
            state.asset=channel->asset;
            state.assetDraft = storeLibraryPath(sf2Path(index),base_);
        }
        gui::WindowTitleButton presetButton{Icon::MoreVertical, L("Presets")};
        auto form = dialog(key.c_str(), title.c_str(), state.open, width, 0, &presetButton);
        if (form) {
            presetMenu(preset, presetButton.bounds, presetButton.clicked, !busy, true);
            channelSettings(*form, busy, index, state);
            if(guide_.open && guide_.lesson=="rack-sound" && guide_.laneId==id && !guide_.observed){
                guide_.avoid=rect;
                if(guide_.wanted=="sound-close"){
                    guideCloseButton(rect);
                    guide_.prompt="Release the mouse, then click the X in the sound window to return to the rack.";
                }
            }
            if (!busy && state.open && index < document_.channels.size() && document_.channels[index].id == id &&
                document_.channels[index].kind!="drumpad")
                assetDropTarget(state.drop, index);
        }
        endDialog(key.c_str(), form);
    }
}

void AppShell::channelSettings(Form &f, bool busy, std::size_t index, ChannelSettingsWindow &window) {
    if(document_.channels[index].kind=="drumpad"){
        drumPadPanel(f,busy,index,window);
        if(window.drumPage!=2)return;
    }
    if(document_.channels[index].kind=="raster"){
        rasterTonePanel(f,busy,index,window);
        if(window.rasterPage!=2)return;
    }
    // Opening a tone preset can replace the document synchronously.
    auto &channel = document_.channels[index];
    const auto &t = g().theme();
    const bool generalBank=general::matches(channel,base_);
    if(channel.kind=="sf2")loadSf2Catalog(index,window);
    if(generalBank) {
        generalInstrumentPanel(f,busy,index,window);
        if(window.generalPage==0 || window.generalPage==3)return;
    }
    auto mixEdit = [&] {
        if(!mixBefore_)mixBefore_ = document_;
        mixEdited_ = true;
    };
    const bool pluginChannel=isPluginKind(channel.kind);
    const bool soundFont=channel.kind=="sf2" && !generalBank;
    const bool sampler=channel.kind=="sampler";
    if(soundFont || pluginChannel || sampler) {
        auto &ui=g();
        auto &dl=ui.dl();
        const auto banner=f.row(58);
        window.drop=banner.intersect(ui.clip());
        dl.gradient(banner,t.toolbarTop,t.toolbarBottom);
        gui::drawSkin(dl,banner,t,gui::SkinSurface::Toolbar);
        dl.stroke(banner,t.border);
        const auto display=banner.shrink(8,7);
        const auto emblem=display.takeLeft(44);
        ui.inset(emblem);
        ui.icon(emblem.centered(29,29),kindIcon(channel.kind),t.accent);
        auto info=display.cutLeft(54);
        const auto action=[&](const char *label){
            const float width=std::max(70.f,ui.font().measure(L(label),t.fontSize)+24);
            const Rect r=info.takeRight(width).centered(width,26);
            info=info.cutRight(width+6);
            return r;
        };
        if(!sampler){
            Form tools(ui,action("Pitch accuracy test"));
            tools.pushDisabled(busy);
            const bool testing=pitchTestButton(tools,index);
            tools.popDisabled();
            if(testing)return;
        }
        if(pluginChannel){
            if(ui.button(L("Open plugin"),action("Open plugin"),gui::ButtonStyle::Accent))
                pendingPluginEditorId_=channel.id;
        }else if(ui.button(L("Choose file..."),action("Choose file..."),gui::ButtonStyle::Normal,!busy)){
            requestFile(FileDialogKind::AudioFile,[this,id=channel.id](const std::filesystem::path &file){
                const auto track=std::ranges::find(document_.channels,id,&Channel::id);
                if(track!=document_.channels.end())useAsset(file,std::size_t(track-document_.channels.begin()));
            });
            return;
        }
        std::string title=channel.name;
        std::string subtitle=L(kindLabel(channel.kind));
        if(soundFont){
            const auto found=std::ranges::find_if(window.sf2Catalog,[&](const auto &p){
                return p.bank==channel.bank && p.program==channel.preset;
            });
            if(found!=window.sf2Catalog.end())title=found->name;
            subtitle+="   /   "+std::to_string(channel.bank)+":"+std::to_string(channel.preset);
        }
        if(!channel.asset.empty())subtitle+="   ·   "+pathToUtf8(pathFromUtf8(channel.asset).filename());
        ui.label(info.takeTop(24),title,t.textBright,t.titleFont+3);
        ui.label(info.takeBottom(17),subtitle,t.textDim,t.smallFont);
        if(info.contains(ui.mouse()))ui.tooltip(L("Drag a file here to replace the sound and keep the notes."));
        const auto tabs=f.row(28);
        if(soundFont){
            const std::string_view pages[]{L("Sound and preset"),L("Sound parameters"),L("Channel mix")};
            window.soundFontPage=ui.segmented("sf-page",tabs,pages,window.soundFontPage);
        }else if(pluginChannel){
            const std::string_view pages[]{L("Programs"),L("Pitch and MPE"),L("Output routing"),
                                           L("Parameters"),L("Channel mix")};
            window.pluginPage=ui.segmented("plugin-page",tabs,pages,window.pluginPage);
        }else{
            const std::string_view pages[]{L("Playback and pitch"),L("Sample and region"),
                                           L("Processing and envelope"),L("Channel mix")};
            window.samplerPage=ui.segmented("sampler-page",tabs,pages,window.samplerPage);
            if(guide_.open && guide_.wanted=="sample-speed" && guide_.laneId==channel.id)window.samplerPage=0;
        }
    }
    auto drawTone = [&] {
        constexpr const char *shortLabels[]{"Attack","Decay","Sustain","Release","LFO Delay","LFO Depth","LFO Rate",
            "Cutoff","Resonance","Reverb","Chorus"};
        constexpr const char *units[]{"tc","tc","dB","tc","tc","¢","¢","¢","dB","%","%"};
        static_assert(std::size(shortLabels)==sf2ToneControls.size() && std::size(units)==sf2ToneControls.size());
        auto card=[&](Rect panel,const char *title,std::size_t first,std::size_t count){
            auto &dl=g().dl();
            dl.fill(panel,t.panelAlt);
            gui::drawSkin(dl,panel,t,gui::SkinSurface::Panel);
            dl.stroke(panel,t.border);
            const auto heading=panel.shrink(10,0).takeTop(22);
            g().label(heading,L(title),t.accent,t.smallFont);
            const auto lineX=heading.x+g().font().measure(L(title),t.smallFont)+8;
            dl.hline(lineX,heading.right(),heading.cy(),t.separator);
            const auto body=panel.cutTop(23).shrink(5,0);
            const float width=body.w/float(count);
            for(std::size_t column=0;column<count;++column) {
                const std::size_t i=first+column;
                gui::Gui::Scope scope(g(),std::uint64_t(i));
                const Rect cell{body.x+width*float(column),body.y,width,body.h};
                const auto &control=sf2ToneControls[i];
                auto &value=channel.sf2Tone.values[i];
                g().knob("tone-knob",cell.takeTop(38).centered(34,34),value,control.min,control.max,0,
                    L(control.label),control.min<0?gui::KnobStyle::Bipolar:gui::KnobStyle::Unipolar,"%.2f",f.enabled());
                const auto toneLabel=cell.cutTop(38).takeTop(17);
                // Reserve room for the full pitch unit and chevron on narrow knobs.
                const auto field=cell.cutTop(56).takeTop(20).centered(std::min(112.f,width-8),19);
                const auto caption=L(shortLabels[i]);
                if(std::string_view(units[i])=="¢"){
                    gui::Gui::Scope channelScope(g(),channel.id);
                    pitchOffsetBox(offsetWidget("sf2"),caption,field,toneLabel.centered(field.w,17),value,
                                   control.min,control.max,control.step,"%.2f",f.enabled(),units[i],0.,caption);
                }else{
                    g().label(toneLabel,caption,t.text,t.smallFont,gui::Align::Center);
                    g().number("tone-value",field,value,control.min,control.max,control.step,
                               control.step<1?"%.1f":"%.0f",f.enabled(),units[i],{0});
                }
            }
        };
        card(f.row(108),"Envelope",0,4);
        card(f.row(108),"Vibrato",4,3);
        const auto pair=f.row(108);
        const float half=(pair.w-8)/2;
        card(pair.takeLeft(half),"Filter",7,2);
        card(pair.takeRight(half),"Effects",9,2);
        f.dim(L("Double-click a value to type, or a knob to reset."));
        if(f.button(L("Reset SoundFont tone controls")))channel.sf2Tone={};
    };
    if(generalBank && window.generalPage==1) {
        f.pushDisabled(busy);
        drawTone();
        f.popDisabled();
        generalPreview(f,busy,index,window);
        return;
    }
    auto channelMix=[&] {
        const auto sourceName = channel.asset.empty() ? std::string(L(kindLabel(channel.kind))) :
            pathToUtf8(pathFromUtf8(channel.asset).stem());
        f.textField(L("Name"), channel.name, {}, false, sourceName);
        // Mix strip.
        f.heading(L("Mix"));
        {
            const Rect strip = f.row(54);
            gui::Row cells(strip, 14);
            double gain = channel.gain, pan = channel.pan;
            bool automateGain = false, automatePan = false;
            const Rect volume = cells.next(48);
            if(g().knob("gain", volume.takeTop(38).centered(38, 38), gain, 0, 2, 1, L("Channel gain"), gui::KnobStyle::Unipolar, "%.2f", true, busy ? nullptr : &automateGain)) {mixEdit();channel.gain = gain;}
            g().label(volume.takeBottom(14), L("Volume"), t.textDim, t.smallFont, gui::Align::Center);
            const Rect panBox = cells.next(48);
            if(g().knob("pan", panBox.takeTop(38).centered(38, 38), pan, -1, 1, 0, L("Channel pan"), gui::KnobStyle::Bipolar, "%.2f", true, busy ? nullptr : &automatePan)) {mixEdit();channel.pan = pan;}
            g().label(panBox.takeBottom(14), L("Pan"), t.textDim, t.smallFont, gui::Align::Center);
            if (automateGain || automatePan) selectMixAutomation(index, automatePan, false);
            const Rect toggles = cells.next(170);
            bool muted = channel.muted, solo = channel.solo;
            if(g().checkbox(L("Mute"), {toggles.x, toggles.y + 4, 80, 22}, muted, true, {}, {false})) {mixEdit();channel.muted = muted;}
            if(g().checkbox(L("Solo"), {toggles.x + 84, toggles.y + 4, 80, 22}, solo, true, {}, {false})) {mixEdit();toggleChannelSolo(channel);}
            g().label({toggles.x, toggles.y + 30, 70, 22}, L("Insert"), t.textDim);
            int mixer = channel.mixer;
            if(g().integer("route", {toggles.x + 74, toggles.y + 30, 70, 22}, mixer, 0, std::max(0, int(document_.mixer.size()) - 1), true, {}, {Channel::defaultMixer})) {mixEdit();channel.mixer = mixer;}
            if((channel.kind=="raster" || channel.kind=="additive" || channel.kind=="drumpad" || pluginChannel || sampler || soundFont) && cells.remaining()>130) {
                float peak=playing_ || (enginePreviewing_ && !paused_)?channelSignal(engine_,renderedTimeline(),channel.id):0.f;
                if(auditioning_ && auditionGraph_)
                    peak=std::max(peak,channelSignal(auditionEngine_,*auditionGraph_->score,channel.id));
                drawRasterLevel(g(),cells.rest(),peak,L("Peak level"));
            }
        }
    };
    const bool mixPage=(soundFont && window.soundFontPage==2) || (sampler && window.samplerPage==3) ||
                       (pluginChannel && window.pluginPage==4);
    if(mixPage || generalBank || channel.kind=="raster" || channel.kind=="drumpad")channelMix();
    if(pluginChannel && !mixPage) {
        if(window.pluginPage==0) {
            f.heading(L("Plugin"));
            f.wrapped(channel.asset,t.textDim);
            f.pushDisabled(busy);
            if(f.button(L("Replace plugin..."),gui::ButtonStyle::Normal,0,L("Drag a file here to replace the sound and keep the notes.")))
                requestFile(FileDialogKind::PluginFile,[this,id=channel.id](const std::filesystem::path &path){
                    if(!path.empty() && std::ranges::find(document_.channels,id,&Channel::id)!=document_.channels.end())
                        queuePluginImport({path,PluginDestination::Replacement,id});
                });
            f.popDisabled();
        }
        // Plugin operations use the active engine channel. Scope that index to this panel.
        struct RestoreIndex {
            std::size_t &index, previous;
            ~RestoreIndex() {index = previous;}
        } restore{channelIndex_, channelIndex_};
        channelIndex_ = index;
        pluginPanel(f);
        return;
    } else if(channel.kind == "additive") {
        auto settings=readAdditiveSettings(channel.pluginState);bool edited=false;
        auto &ui=g();
        auto &draw=ui.dl();
        f.pushDisabled(busy);
        const auto banner=f.row(48);
        window.drop=banner.intersect(ui.clip());
        draw.gradient(banner,t.toolbarTop,t.toolbarBottom);
        gui::drawSkin(draw,banner,t,gui::SkinSurface::Toolbar);
        draw.stroke(banner,t.border);
        const auto header=banner.shrink(10,12);
        const float testWidth=std::max(64.f,ui.font().measure(L("Pitch accuracy test"),ui.fontSize())+24.f);
        Form test(ui,header.takeRight(testWidth));
        test.pushDisabled(busy);
        const bool testing=pitchTestButton(test,index);
        test.popDisabled();
        if(testing) {
            f.popDisabled();
            return;
        }
        const auto tools=header.cutRight(testWidth+6);
        ui.icon(tools.takeLeft(28),Icon::Synth,t.accent);
        const float fileWidth=std::min(tools.w*.315f,24.f+std::max(
            ui.font().measure(L("Import additive preset"),t.fontSize),
            ui.font().measure(L("Export additive preset"),t.fontSize)));
        ui.label(tools.cutLeft(38).cutRight(2*fileWidth+12),L("Additive synthesizer"),t.textBright,t.titleFont+3);
        if(ui.button(L("Import additive preset"),tools.cutRight(fileWidth+6).takeRight(fileWidth),gui::ButtonStyle::Normal,!busy)) {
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
                    channelSettingsWindows_[id].additivePartial = 0;
                    changed(before);
                }
                status_=L("Additive preset imported.");
            });
            f.popDisabled();
            return;
        }
        if(ui.button(L("Export additive preset"),tools.takeRight(fileWidth),gui::ButtonStyle::Normal,!busy)) {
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
        const auto presets=f.row(28);
        const auto bank=presets.takeLeft(presets.w*.43f);
        const auto harmonics=harmonicSeries();
        const auto presetButton=[&](const char *name,Rect r,const AdditiveSettings &preset){
            const bool on=settings.partials==preset.partials;
            if(ui.button(L(name),r,on?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal,!busy)){
                settings=preset;
                window.additivePartial=0;
                edited=true;
            }
        };
        presetButton("Pure sine",bank.takeLeft(bank.w*.45f-2),AdditiveSettings{});
        presetButton("Harmonic series",bank.cutLeft(bank.w*.45f+2),harmonics);
        const auto gainRow=presets.cutLeft(bank.w+15);
        const float gainLabel=ui.font().measure(L("Synth gain"),t.fontSize)+10;
        ui.label(gainRow.takeLeft(gainLabel),L("Synth gain"),t.textDim);
        edited|=ui.slider("synth-gain",gainRow.cutLeft(gainLabel).shrink(0,3),settings.gain,0,1,"%.3f",!busy,false,{AdditiveSettings{}.gain});
        const auto levels=f.row(25);
        ui.label(levels.takeLeft(levels.w*.40f),L("Partial levels"),t.accent);
        ui.label(levels.cutLeft(ui.font().measure(L("Partial levels"),t.fontSize)+12),
                 std::to_string(settings.partials.size())+" / 32",t.textDim,t.smallFont);
        const float btn=std::min(levels.w*.28f,std::max(ui.font().measure(L("Add partial"),t.fontSize),
                                  ui.font().measure(L("Remove partial"),t.fontSize))+24.f);
        if(ui.button(L("Add partial"),levels.cutRight(btn+5).takeRight(btn),gui::ButtonStyle::Normal,!busy && settings.partials.size()<32)){
            AdditivePartial added;
            added.ratio=double(settings.partials.size()+1);
            added.amplitude=1./added.ratio;
            settings.partials.push_back(added);
            window.additivePartial=int(settings.partials.size()-1);
            edited=true;
        }
        window.additivePartial=std::clamp(window.additivePartial,0,int(settings.partials.size()-1));
        if(ui.button(L("Remove partial"),levels.takeRight(btn),gui::ButtonStyle::Normal,!busy && settings.partials.size()>1)){
            settings.partials.erase(settings.partials.begin()+window.additivePartial);
            edited=true;
        }
        window.additivePartial=std::clamp(window.additivePartial,0,int(settings.partials.size()-1));
        const Rect area = f.row(145);
        const Rect plot = area.shrink(8).cutLeft(35).cutBottom(18);
        const int count = int(settings.partials.size());
        const float width = plot.w / count;
        const auto hit = g().behavior(g().id("partial-levels"), plot, !busy);
        if (hit.pressed)
            window.additivePartial = std::clamp(int((g().mouse().x - plot.x) / width), 0, count - 1);
        auto &level = settings.partials[window.additivePartial].amplitude;
        const double delta = g().pressPosition().y - g().mouse().y;
        const double shown = !busy && (hit.held || hit.released) && std::abs(delta) >= 2
            ? std::clamp(level + delta / plot.h, 0., 1.) : level;
        if (hit.released && shown != level) {level = shown;edited = true;}
        if (hit.hovered || hit.held) {
            g().setCursor(gui::Cursor::ResizeV);
            g().hint(L("Click to select a partial. Drag it vertically to change its level."));
        }
        draw.roundFill(area, 4, t.panelInset);
        draw.roundStroke(area, 4, t.border);
        for (int step = 0; step <= 4; ++step) {
            const float y = plot.bottom() - plot.h * step / 4;
            draw.hline(plot.x, plot.right(), y, t.separator);
            if (step % 2 == 0)
                g().label({area.x, y - 7, plot.x - area.x - 5, 14}, std::to_string(step * 25) + "%",
                          t.textDim, t.smallFont, gui::Align::Right);
        }
        for (int i = 0; i < count; ++i) {
            const Rect column{plot.x + i * width, plot.y, width, plot.h};
            const bool selected = i == window.additivePartial;
            const auto color = selected ? t.accent : mix(t.textDim,t.green,.78f);
            if (selected) draw.fill(column, withAlpha(color, .12f));
            const float height = std::max(2.f, float(selected ? shown : settings.partials[i].amplitude) * plot.h);
            const float barWidth = std::min(36.f, width * .72f);
            const Rect bar{column.cx() - barWidth / 2, column.bottom() - height, barWidth, height};
            draw.gradient(bar,withAlpha(color,.86f),withAlpha(color,.28f));
            if(width>=48){
                char amount[24];
                std::snprintf(amount,sizeof(amount),"%.1f%%",100.*(selected?shown:settings.partials[i].amplitude));
                const Rect badge{column.x,std::max(plot.y+2,bar.y-18.f),width,16};
                draw.roundFill(badge.centered(44,16),2,withAlpha(t.panelInset,.9f));
                ui.label(badge,amount,color,t.smallFont,gui::Align::Center);
            }
            draw.hline(bar.x, bar.right(), bar.y, color, 2);
            if (width >= 18 || i % 4 == 0)
                g().label({column.x, plot.bottom(), width, 18}, std::to_string(i + 1), color,
                          t.smallFont, gui::Align::Center);
        }
        auto &p=settings.partials[window.additivePartial];
        gui::Gui::Scope partialScope(ui,std::uint64_t(window.additivePartial));
        const auto panels=f.row(202);
        const float panelWidth=(panels.w-8)*.5f;
        const auto left=panels.takeLeft(panelWidth), right=panels.takeRight(panelWidth);
        auto panel=[&](Rect rect,const std::string &name,const std::string &info){
            draw.roundFill(rect,3,t.panelAlt);
            draw.roundStroke(rect,3,t.border);
            const auto title=rect.shrink(9,0).takeTop(27);
            ui.label(title,name,t.accent);
            ui.label(title,info,t.textDim,t.smallFont,gui::Align::Right);
            const auto scope=rect.shrink(6,0).cutTop(27).takeTop(86);
            ui.inset(scope);
            return scope;
        };
        const auto wave=panel(left,std::string(L("Partial"))+" "+std::to_string(window.additivePartial+1),L("Waveform"));
        const auto envelope=panel(right,L("Partial envelope"),"ADSR");
        auto parameter=[&](Rect parent,int n,const char *name,double &v,double min,double max,double step,
                           double reset,const char *format,double scale=1.){
            gui::Gui::Scope scope(ui,name);
            const float cellWidth=(parent.w-8)/4;
            const Rect cell{parent.x+4+n*cellWidth,parent.y+117,cellWidth,80};
            int labelSize=t.smallFont;
            while(labelSize>9 && ui.font().measure(L(name),labelSize)>cell.w-3)--labelSize;
            const bool isCents=std::string_view(name)=="Partial cents";
            if(!isCents)ui.label(cell.takeTop(16),L(name),t.text,labelSize,gui::Align::Center);
            // Keep short attack times and near-unison ratios easy to dial.
            double position=std::asinh(v/scale);
            if(ui.knob("dial",cell.cutTop(17).takeTop(34).centered(34,34),position,
                       std::asinh(min/scale),std::asinh(max/scale),std::asinh(reset/scale),L(name),
                       min<0?gui::KnobStyle::Bipolar:gui::KnobStyle::Unipolar,nullptr,!busy)){
                v=position==std::asinh(reset/scale)?reset:std::clamp(scale*std::sinh(position),min,max);
                edited=true;
            }
            const auto field=cell.cutTop(53).takeTop(20).shrink(2,0);
            if(isCents){
                gui::Gui::Scope index(ui,std::uint64_t(window.additivePartial));
                edited|=pitchOffsetBox(offsetWidget("partial"),L(name),field,cell.takeTop(17).shrink(2,0),
                                       v,min,max,step,format,!busy,{},reset,L("Partial"));
            }else edited|=ui.number("value",field,v,min,max,step,format,!busy,{},{reset});
        };
        const AdditivePartial def;
        parameter(left,0,"Frequency ratio",p.ratio,.001,1024,.01,def.ratio,"%.6f",2);
        parameter(left,1,"Partial cents",p.cents,-9600,9600,1,def.cents,"%.3f",100);
        parameter(left,2,"Partial amplitude",p.amplitude,0,1,.01,def.amplitude,"%.4f");
        parameter(left,3,"Phase / turns",p.phase,0,1,.01,def.phase,"%.4f");
        parameter(right,0,"Attack seconds",p.attack,0,60,.001,def.attack,"%.4f",.02);
        parameter(right,1,"Decay seconds",p.decay,0,60,.001,def.decay,"%.4f",.1);
        parameter(right,2,"Sustain level",p.sustain,0,1,.01,def.sustain,"%.4f");
        parameter(right,3,"Release seconds",p.release,0,60,.001,def.release,"%.4f",.1);
        const auto bounds=wave.shrink(8,8);
        draw.hline(bounds.x,bounds.right(),bounds.cy(),t.separator);
        for(int i=1;i<8;++i)draw.vline(bounds.x+bounds.w*i/8,bounds.y,bounds.bottom(),t.separator);
        constexpr int samples=384;
        std::array<gui::Vec2,samples+1> trace{};
        float peak=1.f;
        for(int i=0;i<=samples;++i)trace[i]={bounds.x+bounds.w*i/samples,0};
        for(const auto &part:settings.partials){
            const double cycles=part.ratio*std::exp2(part.cents/1200.);
            if(cycles>=samples*.5)continue;
            const double amplitude=&part==&p && !edited?shown:part.amplitude;
            for(int i=0;i<=samples;++i)
                trace[i].y+=float(amplitude*std::sin(6.283185307179586*(part.phase+cycles*i/samples)));
        }
        for(const auto &point:trace)peak=std::max(peak,std::abs(point.y));
        for(auto &point:trace)point.y=bounds.cy()-point.y*bounds.h*.48f/peak;
        draw.polyline(trace.data(),int(trace.size()),t.accent,1.7f);
        const Rect curve = envelope.shrink(9).cutBottom(16);
        const float weights[]{.25f + float(std::log1p(p.attack * 20.)),
                              .25f + float(std::log1p(p.decay * 20.)),
                              1.f, .25f + float(std::log1p(p.release * 20.))};
        const float total = weights[0] + weights[1] + weights[2] + weights[3];
        const float sustainY = curve.bottom() - float(p.sustain) * curve.h;
        gui::Vec2 points[]{{curve.x, curve.bottom()}, {0, curve.y}, {0, sustainY},
                           {0, sustainY}, {curve.right(), curve.bottom()}};
        const char *stages[]{"A", "D", "S", "R"};
        for (int i = 0; i < 4; ++i) {
            const float x = points[i].x;
            const float stageWidth = curve.w * weights[i] / total;
            points[i + 1].x = x + stageWidth;
            if (i) draw.vline(x, curve.y, curve.bottom(), t.separator);
            g().label({x, curve.bottom(), stageWidth, 16}, stages[i], t.textDim, t.smallFont, gui::Align::Center);
        }
        draw.hline(curve.x, curve.right(), curve.bottom(), t.separator);
        draw.polyline(points, 5, t.green, 2);
        for(const auto &point:points)draw.roundFill({point.x-3,point.y-3,6,6},3,t.green);
        if(edited)channel.pluginState=writeAdditiveSettings(settings);
        f.popDisabled();
        generalPreview(f,busy,index,window);
        f.separator();
        channelMix();
    }
    if((soundFont && window.soundFontPage==0) || (sampler && window.samplerPage==1)){
        if(soundFont) {
            f.heading(L("Sound and preset"));
            f.pushDisabled(busy);
            sf2PresetControls(f,channel,window);
            f.popDisabled();
        }else f.heading(L("Sample and region"));
        f.textField(L("Audio asset"),window.assetDraft);
        f.pushDisabled(busy);
        const bool applyAsset=f.button(L("Apply asset"));
        f.popDisabled();
        if (applyAsset) {
            const auto typed=pathFromUtf8(window.assetDraft);
            useAsset(isLibraryPath(typed)?base_/typed:typed,index);
            return;
        }
        f.dim(L("Drag a file here to replace the sound and keep the notes."));
    }
    if(soundFont && !mixPage) {
        if(window.soundFontPage==1){
            f.pushDisabled(busy);
            drawTone();
            f.popDisabled();
        }
        generalPreview(f,busy,index,window);
        return;
    }
    if(sampler) {
        auto &settings=channel.sampler;
        if(mixPage) {
            f.heading(L("MIDI controllers"));
            f.dim(L("CC 7: volume; 10: stereo balance; 11: expression."));
            f.dim(L("CC 64/66: sustain/sostenuto; 120/121/123: sound off/reset/notes off."));
            f.dim(L("Other controllers are retained in the take but are not applied by this sampler."));
        } else if(window.samplerPage==1) {
            f.stretchNumericFields();
            f.number(L("Start seconds"), settings.startSeconds, 0, 1e6, .01, "%.3f", "s", SamplerSettings{}.startSeconds);
            f.number(L("End seconds (0=full)"), settings.endSeconds, 0, 1e6, .01, "%.3f", "s", SamplerSettings{}.endSeconds);
            f.checkbox(L("Loop sample"), settings.loop, SamplerSettings{}.loop);
            f.sameLine();
            f.checkbox(L("Reverse"), settings.reverse, SamplerSettings{}.reverse);
            if(channel.recordedTakes){
                const auto &takes=*channel.recordedTakes;std::vector<std::string> names;
                for(const auto &pass:takes.regions){
                    char label[96];std::snprintf(label,sizeof(label),"%s %llu | %.3f s",L("Take"),static_cast<unsigned long long>(pass.pass+1),double(pass.frames)/takes.rate);names.push_back(label);
                }
                int chosen=int(takes.selected);f.heading(L("Recorded loop takes"));
                f.pushDisabled(busy || recordingFuture_.valid());
                if(f.combo(L("Active take"),chosen,names)){
                    try{selectRecordedAudioTake(document_,index,unsigned(chosen));status_="Recorded take selected; other passes and the original WAV are retained.";}catch(const std::exception &e){status_=e.what();}
                    f.popDisabled();return;
                }
                f.pushDisabled(takes.regions.size()<2);
                if(f.button(L("Remove selected pass"))){
                    try{
                        removeRecordedAudioTake(document_,index);status_="Pass removed from the take list; original WAV retained. Undo restores it.";
                    }catch(const std::exception &e){status_=e.what();}
                    f.popDisabled();f.popDisabled();return;
                }
                f.popDisabled();f.popDisabled();
                f.dim(L("Take selection and removal can be undone. The continuous WAV is never rewritten."));
                f.pushDisabled(busy || compFuture_.valid());
                if(f.button(L("Create comp from takes"))){try{newCompFromTakes(index);}catch(const std::exception &e){status_=e.what();}}
                f.popDisabled();
            }
            return;
        } else if(window.samplerPage==0) {
            f.stretchNumericFields();
            const auto *peaks = waveformAsset_ == channel.asset && !waveform_.empty() ? &waveform_ :
                (channel.asset.empty() ? nullptr : playlistWaveform(channel.asset));
            const auto heading=f.row(23);
            const bool loading=waveformFuture_.valid();
            const auto action=L(loading?"Cancel waveform loading":peaks && !peaks->empty()?"Refresh waveform":"Load waveform preview");
            const auto reload=heading.takeRight(std::min(heading.w*.55f,std::max(104.f,g().font().measure(action,t.fontSize)+18)));
            g().label(heading.cutRight(reload.w+8),L("Waveform"),t.accent,t.fontSize);
            if(g().button(action,reload,gui::ButtonStyle::Normal,loading || !channel.asset.empty())){
                if(loading)waveformCancel_->store(true);
                else try {startWaveform(index);} catch(const std::exception &error) {status_ = error.what();}
            }
            // Reserve the preview while decoding so controls below it stay under the cursor.
            if (!channel.asset.empty() && (!peaks || !peaks->empty())) {
                const Rect box=f.row(96);
                auto &dl=g().dl();
                dl.fill(box,t.lcd);
                dl.stroke(box,t.border);
                dl.hline(box.x+1,box.right()-1,box.cy(),t.separator);
                if(peaks){
                    const auto wave=box.shrink(4);
                    waveformColumns(*peaks,wave.x,wave.w,0,wave.w,wave.x,wave.right(),settings.reverse,
                        [&](double x,double width,float peak){
                            const float height=std::max(.5f,peak*wave.h*.5f);
                            dl.vline(float(x),wave.cy()-height,wave.cy()+height,t.lcdText,float(width));
                        });
                }
            }
            channelAudioClipRollButton(f,channel,busy);
            double speed=settings.playbackRate;
            f.pushDisabled(busy);
            const bool speedChanged=f.number(L("Playback speed"),speed,SamplerSettings::minPlaybackRate,
                                             SamplerSettings::maxPlaybackRate,.01,"%.5f","×",1.);
            const bool guideSpeed=guide_.open && guide_.wanted=="sample-speed" && guide_.laneId==channel.id;
            if(guideSpeed)guideMark("sample-speed",f.lastRect().cutLeft(f.labelWidth()));
            f.popDisabled();
            if(speedChanged && speed!=settings.playbackRate){
                try {
                    // Stage clip and note resizes together. The frame's pointer
                    // transaction commits history and playback once on release.
                    auto next=document_;
                    changeSampleSpeed(next,index,speed);
                    document_=std::move(next);
                    if(guideSpeed)guide_.observed=true;
                    return;
                }catch(const std::exception &error){status_=L(error.what());}
            }
            const auto width=std::floor((f.width()-6)*.5f);
            if(f.button(L("Detect tempo..."), gui::ButtonStyle::Normal, width)) startAudioTempo(sf2Path(index), &channel, false);
            f.sameLine();
            if(f.button(L("Fit to tempo..."), gui::ButtonStyle::Normal, width)) startAudioTempo(sf2Path(index), &channel, true);
            f.checkbox(L("Follow project Tempo"),settings.tempoSync, SamplerSettings{}.tempoSync);
            if(settings.tempoSync){
                f.number(L("Source BPM"),settings.sourceBpm,20,999,.1,"%.3f",{},SamplerSettings{}.sourceBpm);
                int voices=int(settings.tempoVoices);if(f.integer(L("Tempo voices"),voices,1,32,int(SamplerSettings{}.tempoVoices)))settings.tempoVoices=unsigned(voices);
                f.dim(L("Pitch is preserved. Prepared PCM: up to 33554432 frames; tempo/pitch factors 0.25 to 4."));
            }else{
                f.dim(L("Long audio uses a 16 MiB disk cache; short samples stay in memory."));
                f.combo(L("Resampling quality"), settings.resamplingQuality, {L("Linear (legacy)"), L("Band-limited sinc")}, SamplerSettings{}.resamplingQuality);
                if(settings.resamplingQuality)f.dim(L("Sinc: source step 1/256 to 256. Higher CPU and memory use."));
            }
            f.number(L("Root Hz"), settings.rootHz, .001, 192000, 1, "%.3f", "Hz", SamplerSettings{}.rootHz);
            pitchOffsetField(f,"Fine offset",settings.fineCents,-9600,9600,1,"%.2f","¢",SamplerSettings{}.fineCents);
            return;
        } else {
            f.heading(L("Sample processing"));
            f.pushDisabled(busy);
            f.checkbox(L("Remove DC offset"),settings.processing.removeDc,false);
            f.sameLine();
            f.checkbox(L("Normalize sample"),settings.processing.normalize,false);
            f.checkbox(L("Invert polarity"),settings.processing.invertPolarity,false);
            f.sameLine();
            f.checkbox(L("Swap left and right"),settings.processing.swapStereo,false);
            f.popDisabled();
        }
    }
    if((sampler && window.samplerPage==2) || channel.kind=="raster") {
        auto &settings = channel.sampler;
        f.heading(L("Envelope"));
        const bool raster=channel.kind=="raster";
        const Rect strip=f.row(100);
        gui::Row cells(strip, 10);
        struct Stage {const char *key, *label;double *value, lo, hi, def;};
        const Stage stages[] = {{"attack", "Attack", &settings.attack, 0, 60, .005}, {"decay", "Decay", &settings.decay, 0, 60, .1},
                                {"sustain", "Sustain", &settings.sustain, 0, 1, 1}, {"release", "Release", &settings.release, 0, 60, .05}};
        for(const auto &stage : stages) {
            const Rect cell=cells.next(std::min(98.f,strip.w*.14f));
            // Time stages use a square-law knob so short times get most of the travel.
            const bool time = stage.hi > 1;
            double shown = time ? std::sqrt(*stage.value / stage.hi) : *stage.value;
            char text[64];
            std::snprintf(text, sizeof(text), time ? "%s: %.3f s" : "%s: %.2f", L(stage.label), *stage.value);
            if(g().knob(stage.key, cell.takeTop(38).centered(36, 36), shown, 0, 1, time ? std::sqrt(stage.def / stage.hi) : stage.def, text, gui::KnobStyle::Unipolar, ""))
                *stage.value = time ? shown * shown * stage.hi : shown;
            gui::Gui::Scope scope(g(),stage.key);
            g().label(cell.cutTop(41).takeTop(24),L(stage.label),t.text,t.smallFont,gui::Align::Center);
            g().number("value",cell.cutTop(69).takeTop(22),*stage.value,stage.lo,stage.hi,.001,
                       "%.3f",!busy,time?"s":"",{stage.def});
        }
        if(cells.remaining()>70)drawRasterEnvelope(g(),cells.rest(),settings);
        if(!raster)return;
    }
    if(channel.kind=="raster")generalPreview(f,busy,index,window);
    f.separator();
    f.pushDisabled(busy);
    if(f.button(L("Delete instrument track"), gui::ButtonStyle::Danger)) {
        f.popDisabled();
        window.open = false;
        deleteInstrumentTrack(index);
        return;
    }
    f.popDisabled();
    if(document_.channels.size() < 2)f.dim(L("Keep at least one instrument track"));
}
} // namespace cw
