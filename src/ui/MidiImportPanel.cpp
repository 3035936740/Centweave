// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/IntervalControls.h"
#include "ui/ExampleProjects.h"
#include "ui/RollMarkerTimeline.h"
#include "core/ArrangementRows.h"
#include "core/BeatMath.h"
#include "core/EqualDivision.h"
#include "core/Paths.h"
#include "core/InstrumentNames.h"
#include "project/MidiImport.h"
#include "project/KeyboardMappingFile.h"
#include "project/MidiTuning.h"
#include <cmath>
#include <cstdio>

namespace cw {
namespace {
std::string trackName(const ImportedMidi::Track &track, std::size_t index) {
    return track.name.empty() ? "Track " + std::to_string(index + 1) : track.name;
}

std::string uniqueGroupName(const Document &document, const std::string &base) {
    auto name = base;
    for(unsigned i = 2; std::ranges::find(document.rackGroups, name) != document.rackGroups.end(); ++i)
        name = base + " (" + std::to_string(i) + ")";
    return name;
}
} // namespace

void AppShell::beginMidiImport(const std::filesystem::path &path, std::optional<std::size_t> channel, bool fromRoll) {
    if(projectAudioLoad_ || recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid() || midiImportDraft_)return;
    if(channel && *channel >= document_.channels.size())return;
    try {
        MidiImportDraft draft{};
        draft.midi = std::make_shared<const ImportedMidi>(readMidiFile(path));
        if(!channel && std::ranges::any_of(draft.midi->tracks,midi_import::namesDancePiano))
            draft.source = 2;
        // All imported tracks use this file's base name for their group.
        draft.name = pathToUtf8(path.stem());
        if(draft.name.empty())draft.name = "MIDI";
        draft.tempo = !channel;
        draft.meters = !draft.midi->meters.empty();
        draft.channels.fill(true);
        if(channel) {
            draft.channelId = document_.channels[*channel].id;
            const auto pattern = fromRoll && patternIndex_ < document_.patterns.size() ? patternIndex_ : activeUserPatternIndex();
            draft.patternId = document_.patterns[pattern].id;
            const ImportedMidi::Note *first=nullptr;
            for(const auto &track:draft.midi->tracks){
                if(track.notes.empty())continue;
                if(first){draft.multipleParts=true;break;}
                first=&track.notes.front();
                draft.multipleParts=std::ranges::any_of(track.notes,[&](const auto &n){
                    return n.channel!=first->channel || n.port!=first->port;
                });
                if(draft.multipleParts)break;
            }
        }
        midiImportDraft_ = std::move(draft);
        g().requestRedraw();
    } catch(const std::exception &error) {status_ = L(error.what());}
}

void AppShell::beginPlaylistMidiImport(const std::filesystem::path &path, gui::Vec2 point,
                                        std::optional<bool> bypassSnap) {
    if(midiImportDraft_)return;
    beginMidiImport(path,std::nullopt);
    if(!midiImportDraft_ || !playlistDropRect_.contains(point))return;
    auto &draft = *midiImportDraft_;
    const int row = int(std::floor(trackOffset_ + (point.y - playlistDropRect_.y) / playlistRowHeight_));
    const auto rows = arrangementAutomationRows(document_);
    draft.playlistRow = rows.tempo == row || std::ranges::find(rows.lanes,row) != rows.lanes.end()
        ? firstFreeArrangementRow(document_) : std::clamp(row,0,Clip::maxRow);
    draft.playlistStart = Beat::fromDouble(playlistBeatAt(point.x,bypassSnap));
    // A positioned clip should not silently overwrite a song's conductor track.
    if(draft.playlistStart != Beat{} || !document_.tempo.empty() || !document_.markers.empty() ||
       std::ranges::any_of(document_.patterns,[](const Pattern &p) {return !p.notes.empty();})) {
        draft.tempo = draft.meters = false;
    }
}

void AppShell::setMidiImportTuning(const std::filesystem::path &path) {
    if(!midiImportDraft_)return;
    auto &draft=*midiImportDraft_;
    draft.error.clear();
    draft.tuning.reset();
    draft.tuningLabel.clear();
    draft.mapping.reset();
    draft.mappingFile.clear();
    draft.rootNote=draft.anchorDegree=0;
    draft.rootOctave=draft.anchorOctave=4;
    draft.rootOffset=0.;
    draft.offsetInput={};
    draft.anchorKey=60;
    draft.degreeLabels.clear();
    draft.degrees.clear();
    draft.tuningFile=pathToUtf8(path.filename());
    if(!path.empty()){
        try {
            auto scale=readTuningScale(path);
            if(scale.name.empty())scale.name=pathToUtf8(path.stem());
            if(!scale.keyboardMapping){
                // Scala omits 1/1. Its final interval is the repeat, not
                // another degree in the same period. Keep the file order.
                draft.degrees=scaleCents(scale);
                draft.degreeLabels.emplace_back("1/1");
                for(std::size_t i=1;i<scale.intervals.size();++i)
                    draft.degreeLabels.push_back(scale.intervals[i-1]);
            }
            draft.tuningLabel=tuningDisplayName(scale,document_.edo);
            draft.tuning=std::move(scale);
        }catch(const std::exception &error){draft.error=L(error.what());}
    }
    g().requestRedraw();
}

void AppShell::setMidiImportMapping(const std::filesystem::path &path) {
    if(!midiImportDraft_ || !midiImportDraft_->tuning)return;
    auto &draft=*midiImportDraft_;
    draft.mappingFile=pathToUtf8(path.filename());
    draft.mapping.reset();
    draft.error.clear();
    if(!path.empty()){
        try {
            auto scale=*draft.tuning;
            scale.keyboardMapping=parseMappingFile(readScalaFile(path));
            if(mappedKeyFrequencies(scale).empty())throw std::runtime_error("Keyboard mapping has no playable keys");
            draft.mapping=std::move(scale.keyboardMapping);
        }catch(const std::exception &error){draft.error=L(error.what());}
    }
    g().requestRedraw();
}

void AppShell::midiImportPanel() {
    if(!midiImportDraft_)return;
    auto &draft = *midiImportDraft_;
    const auto channel = std::ranges::find(document_.channels, draft.channelId, &Channel::id);
    const auto pattern = std::ranges::find(document_.patterns, draft.patternId, &Pattern::id);
    const bool targeted = !draft.channelId.empty();
    if(pendingProjectPopup_ || (targeted && (channel == document_.channels.end() || pattern == document_.patterns.end()))) {
        midiImportDraft_.reset();
        return;
    }
    bool open = true, apply = false;
    const bool teaching=guide_.open && guide_.lesson=="midi-import";
    const bool splitOption=targeted && draft.multipleParts && draft.tuning.has_value();
    const bool manual=draft.tuning && !draft.tuning->keyboardMapping && draft.mappingFile.empty();
    const bool hasMeters=!draft.midi->meters.empty();
    const bool hasMapping=draft.tuning && (draft.mapping || draft.tuning->keyboardMapping);
    const float errorHeight=draft.error.empty()?0.f:g().wrappedHeight(570,draft.error)+12.f;
    // Match Form's five-pixel gaps. Keep the actions fixed when the window is short.
    const float sourceHeight=31.f+27+54+(targeted?0:27)+27+(splitOption?27:0);
    const float tuningHeight=28.f+30+(draft.tuning?30:0)+(manual?129:hasMapping?59:0);
    const float bodyHeight=(teaching?70:0)+sourceHeight+tuningHeight+errorHeight;
    if(g().beginModal("midi-file-import", L("Import MIDI data"), 648, bodyHeight+88, &open)) {
        const auto &theme=g().theme();
        const auto content=g().windowContent().shrink(12);
        const auto view=content.cutBottom(39);
        const auto origin=g().beginScroll("midi-import-settings",view,bodyHeight,draft.scroll);
        const auto textWidth=[&](const char *key){return std::ceil(g().font().measure(L(key),g().fontSize()));};
        const float labelWidth=std::min(188.f,std::max({150.f,textWidth("Import tuning file...")+20,
            textWidth("Import mapping file...")+20,2*std::max(textWidth("Select all"),textWidth("Select none"))+32}));
        Form form(g(),{origin.x,origin.y,view.w-(view.h<bodyHeight?14.f:0.f),bodyHeight},labelWidth);
        if(teaching) {
            guide_.embedded=true;
            g().textWrapped(form.row(65),L(!targeted && draft.name + ".mid" == examples::practiceMidi?
                "Keep All MIDI tracks and all channels on for the full song. Channel 1 plays the lead, 2 plays chords and 10 plays drums. Click Import MIDI to confirm.":
                "Select the tracks and channels you want to hear, then click Import MIDI. Cancel leaves the project untouched."),theme.accent);
        }
        const auto caption=[&](gui::Rect box,const std::string &text,gui::Rgba color,gui::Align align=gui::Align::Left) {
            g().label(box,text,color,0,align);
            if(g().hoverable(box) && g().font().measure(text,g().fontSize())>box.w)g().tooltip(text);
        };
        const auto header=form.row(26);
        g().icon(header.takeLeft(18).centered(16,16),gui::Icon::Midi,theme.accent);
        const auto destination=targeted?channel->name+"  /  "+pattern->name:
            draft.playlistRow?std::string(L("Track"))+" "+std::to_string(*draft.playlistRow+1):std::string{};
        const float destW=destination.empty()?0.f:std::min(header.w*.55f,g().font().measure(destination,g().fontSize())+4.f);
        caption(header.cutLeft(24).cutRight(destW+8),draft.name,theme.textBright);
        if(destW>0)caption(header.takeRight(destW),destination,theme.textDim,gui::Align::Right);
        std::vector<std::string> tracks{L("All MIDI tracks")};
        for(std::size_t i=0;i<draft.midi->tracks.size();++i)
            tracks.push_back(std::to_string(i+1)+"  "+trackName(draft.midi->tracks[i],i));
        form.combo(L("MIDI tracks"),draft.track,tracks);
        const auto grid=form.row(49);
        const auto channelLabel=grid.takeLeft(labelWidth-8);
        g().label(channelLabel.takeTop(23),L("MIDI channels"));
        gui::Row choose(channelLabel.takeBottom(21),4);
        if(g().button(L("Select all"),choose.next(std::floor((channelLabel.w-4)/2))))draft.channels.fill(true);
        if(g().button(L("Select none"),choose.rest()))draft.channels.fill(false);
        const auto buttons=grid.cutLeft(labelWidth);
        const float width=(buttons.w+4)/8.f;
        for(int i=0;i<16;++i) {
            gui::Gui::Scope scope(g(),std::uint64_t(i));
            const float left=std::round((i%8)*width);
            const float right=std::round((i%8+1)*width);
            const gui::Rect box{buttons.x+left,buttons.y+(i/8)*26,right-left-4,23};
            g().toggle(std::to_string(i+1),box,draft.channels[i]);
        }
        if(!targeted) {
            if(std::ranges::any_of(draft.midi->tracks,midi_import::namesDancePiano))
                form.combo(L("SoundFont"),draft.source,{"MuseScore General","Upright Piano KW","Release Cut VCSL + MuseScore General"});
            else form.combo(L("SoundFont"),draft.source,{"MuseScore General","Upright Piano KW"});
        }
        const auto options=form.controlRow(22);
        const auto firstOption=options.takeLeft(options.w*.5f);
        if(targeted)g().checkbox(L("Merge with existing notes"),firstOption,draft.merge);
        else g().checkbox(L("Import tempo"),firstOption,draft.tempo);
        if(hasMeters)g().checkbox(L("Import time signatures"),options.cutLeft(firstOption.w),draft.meters);
        if(splitOption)g().checkbox(L("Create instruments for additional MIDI parts"),form.controlRow(22),draft.splitParts);

        const auto heading=form.row(23);
        g().icon(heading.takeLeft(18).centered(16,16),gui::Icon::Tuning,theme.accent);
        g().label(heading.cutLeft(24).takeLeft(214),L("Tuning and key mapping"),theme.accent);
        if(draft.tuning)caption(heading.cutLeft(240),draft.tuningLabel,theme.accent,gui::Align::Right);
        g().dl().hline(heading.x,heading.right(),heading.bottom()-1,theme.separator);
        const auto fileRow=[&](const char *title,const std::string &file,const char *placeholder,auto chooseFile,auto clearFile){
            const auto row=form.row(25);
            if(g().button(title,row.takeLeft(labelWidth-8)))chooseFile();
            const auto field=row.cutLeft(labelWidth);
            g().inset(field);
            const auto text=field.shrink(8,0);
            if(file.empty())g().label(text,placeholder,theme.textDim);
            else {
                caption(text.cutRight(64),file,theme.text);
                if(g().button(L("Clear"),field.takeRight(62).shrink(2),gui::ButtonStyle::Flat))clearFile();
            }
        };
        fileRow(L("Import tuning file..."),draft.tuningFile,".scl  /  .tun  /  .swi",[&]{
            requestFile(FileDialogKind::ScaleFile,[this](const auto &path){setMidiImportTuning(path);});
        },[&]{setMidiImportTuning({});});
        if(draft.tuning){
            gui::Gui::Scope scope(g(),"midi-key-mapping");
            const auto mappingHint=draft.tuning->keyboardMapping?std::string(L("Embedded key mapping")):
                std::string(L("Optional key mapping"))+"  ·  .kbm  /  .map  /  .txt  /  .json";
            fileRow(L("Import mapping file..."),draft.mappingFile,
                mappingHint.c_str(),[&]{
                requestFile(FileDialogKind::KeyboardMappingFile,[this](const auto &path){setMidiImportMapping(path);},
                            {},FileDialogSpec{false,false,{".kbm",".map",".txt",".json"},{}});
            },[&]{setMidiImportMapping({});});
            const auto &mapping=draft.mapping?draft.mapping:draft.tuning->keyboardMapping;
            if(mapping){
                const auto area=form.row(54);
                g().panel(area,theme.panelAlt,theme.border,3);
                char info[180];
                std::snprintf(info,sizeof(info),L("KBM: keys %d-%d; reference key %d = %.4f Hz"),
                              mapping->firstKey,mapping->lastKey,mapping->referenceKey,mapping->referenceHz);
                g().label(area.shrink(10,5).takeTop(22),info,theme.textBright);
                g().label(area.shrink(10,5).takeBottom(22),L("Notes on unmapped keys are kept muted."),theme.textDim);
            }else if(draft.mappingFile.empty()){
                const auto &names=pitchClassChoices(rollKeyboard_.preferFlats.value_or(flatNames_));
                const auto area=form.row(124);
                const float half=std::floor((area.w-8)/2);
                const auto column=[&](gui::Rect box,const char *title) {
                    g().panel(box,theme.panelAlt,theme.border,3);
                    const auto inner=box.shrink(10,8);
                    g().label(inner.takeTop(18),title,theme.accent);
                    g().dl().hline(inner.x,inner.right(),inner.bottom()-26,theme.separator);
                    return inner;
                };
                const auto root=column(area.takeLeft(half),L("Tuning root (1/1)"));
                const auto midi=column(area.cutLeft(half+8),L("MIDI starting degree"));
                // Share both column edges across the cards. The offset unit
                // and the anchor shortcut sit beside the fields they affect.
                const IntervalControls units(g(),L("Cents"),L("Frequency ratio"));
                const float captionW=std::max({textWidth("Note name"),textWidth("Degree"),
                                               textWidth("Offset"),textWidth("Anchor key")})+3;
                const float tail=std::max({units.menuWidth,textWidth("Use first note")+18,
                                           textWidth("Octave")+52,100.f});
                const auto pitchRow=[&](gui::Rect col,const char *label,const char *key,int &index,
                                        const auto &items,const char *octaveKey,int &octave) {
                    gui::Row row(col.cutTop(24).takeTop(23));
                    g().label(row.next(captionW),label);
                    const auto end=row.fromRight(tail);
                    const auto oct=end.takeRight(46);
                    const auto octLabel=end.cutRight(52);
                    g().combo(key,row.rest(),index,items,true,{},0);
                    g().label(octLabel,L("Octave"),theme.textDim,0,gui::Align::Right);
                    g().integer(octaveKey,oct,octave,-1,10);
                };
                const int oldOctave=draft.rootOctave;
                pitchRow(root,L("Note name"),"root-note",draft.rootNote,names,"root-octave",draft.rootOctave);
                if(draft.anchorOctave==oldOctave)draft.anchorOctave=draft.rootOctave;
                gui::Row offset(root.cutTop(52).takeTop(23));
                g().label(offset.next(captionW),L("Offset"));
                const auto mode=offset.fromRight(tail);
                const int key=draft.rootOctave*12+draft.rootNote;
                pitchOffsetBox(draft.offsetInput,"root-offset",offset.rest(),mode,
                               draft.rootOffset,(-12-key)*100.-100.,(131-key)*100.+100.,.01,"%+.4f",true,{},0.);
                if(draft.rootOffset<(-12-key)*100.-100. || draft.rootOffset>(131-key)*100.+100.)
                    draft.offsetInput.invalid=true;
                else if(!draft.offsetInput.mode)draft.offsetInput.invalid=false;

                pitchRow(midi,L("Degree"),"start-degree",draft.anchorDegree,draft.degreeLabels,"degree-octave",draft.anchorOctave);
                gui::Row anchor(midi.cutTop(52).takeTop(23));
                g().label(anchor.next(captionW),L("Anchor key"));
                const auto firstNote=anchor.fromRight(tail);
                g().integer("anchor-key",anchor.rest(),draft.anchorKey,0,127,true,{},{60.});
                if(g().button(L("Use first note"),firstNote)){
                    const ImportedMidi::Note *first=nullptr;
                    for(std::size_t i=0;i<draft.midi->tracks.size();++i){
                        if(draft.track && std::size_t(draft.track)!=i+1)continue;
                        for(const auto &n:draft.midi->tracks[i].notes)
                            if(draft.channels[n.channel] && (!first || n.start<first->start ||
                                (n.start==first->start && n.order<first->order)))first=&n;
                    }
                    if(first)draft.anchorKey=int(first->key);
                }
                const auto frequency=[&](gui::Rect col,const std::string &key,double cents) {
                    auto readout=col.takeBottom(21);
                    char hz[64];
                    std::snprintf(hz,sizeof(hz),"%.6f Hz",document_.referenceHz*std::exp2(cents/1200.));
                    g().label(readout.takeLeft(120),key,theme.textDim);
                    g().label(readout.cutLeft(120),hz,theme.textBright,0,gui::Align::Right);
                };
                const auto typed=offsetRatio(draft.offsetInput.mode,draft.offsetInput.text);
                if(draft.offsetInput.invalid){
                    const auto reason=typed || !draft.offsetInput.mode?"Out of range":draft.offsetInput.text.empty()?
                        "No exact conversion. Enter a new interval or switch back.":"Enter cents, a positive ratio or a Monzo.";
                    caption(root.takeBottom(21),L(reason),theme.red);
                }else{
                    // Preview the same interval in both cards while typing. The
                    // actual key map is committed only on confirmation.
                    const double preview=draft.rootCents()+(typed?pitchLinkCents({{*typed}})-draft.rootOffset:0.);
                    frequency(root,"1/1  ·  "+names[draft.rootNote]+std::to_string(draft.rootOctave),preview);
                    const auto anchorName=names[draft.anchorKey%12]+std::to_string(draft.anchorKey/12-1);
                    frequency(midi,"MIDI "+std::to_string(draft.anchorKey)+"  ·  "+anchorName,
                        preview+draft.degrees[draft.anchorDegree]+(draft.anchorOctave-draft.rootOctave)*draft.degrees.back());
                }
            }
        }
        if(!draft.error.empty())form.warning(draft.error);
        g().endScroll(true);
        g().separator(content.takeBottom(37).takeTop(2));
        gui::Row actions(content.takeBottom(25));
        if(g().button(L("Cancel"), actions.fromRight(90)))open = false;
        if(!fileRequest_ && g().key(gui::Key::Escape))open = false;
        const bool allowed = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid() &&
            !fileRequest_ && (!manual || !draft.offsetInput.invalid) && (draft.tuningFile.empty() || draft.tuning) && (draft.mappingFile.empty() || draft.mapping) &&
            std::ranges::any_of(draft.channels, [](bool channelEnabled) {return channelEnabled;});
        const auto submit=actions.fromRight(128);
        const bool clicked = g().button(L("Import MIDI"), submit, gui::ButtonStyle::Accent, allowed);
        if(teaching) {
            guide_.cue=!allowed?buttons.takeLeft(std::round(width)-4).takeTop(23):submit;
            markerGuideArrow(g(),guide_.cue);
        }
        apply = open && allowed && (clicked || (!g().textEntryActive() && !g().popupOpen() &&
                                                     g().key(gui::Key::Enter, gui::ModNone, false)));
    }
    g().endModal();
    if(apply) {
        try {
            applyMidiImport(draft);
            if(teaching)guide_.observed=true;
            open = false;
        }
        catch(const std::exception &error) {draft.error = L(error.what());g().requestRedraw();}
    }
    if(!open) {
        midiImportDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::applyMidiImport(const MidiImportDraft &draft) {
    if(!draft.tuningFile.empty() && !draft.tuning)throw std::runtime_error("Invalid tuning scale");
    if(!draft.mappingFile.empty() && !draft.mapping)throw std::runtime_error("Invalid Scala keyboard mapping");
    auto next = document_;
    const auto &midi = *draft.midi;
    const auto beat = [&](ImportedMidi::Tick tick) {return Beat(static_cast<std::int64_t>(tick), midi.division);};
    const bool targeted = !draft.channelId.empty();
    Pattern imported;
    if(targeted) {
        const auto pattern = std::ranges::find(next.patterns, draft.patternId, &Pattern::id);
        if(pattern == next.patterns.end())return;
        imported = *pattern;
        if(!draft.merge) {
            const auto replace = [&](const auto &event) {return event.channelId == draft.channelId;};
            std::erase_if(imported.notes, replace);
            std::erase_if(imported.midiControls, replace);
            std::erase_if(imported.masterPitch, replace);
            std::erase_if(imported.masterExpression, replace);
            std::erase_if(imported.midiSysEx, replace);
            std::erase_if(imported.pluginInputStates, replace);
        }
    } else {
        imported.id = newId();
        imported.name = draft.name;
    }
    const bool split=targeted && draft.tuning && draft.multipleParts && draft.splitParts;
    const auto current=std::ranges::find(next.channels,draft.channelId,&Channel::id);
    if(targeted && current==next.channels.end())return;
    const auto group = targeted ? current->rackGroup : uniqueGroupName(next, draft.name);
    const bool usePrograms = (!targeted && draft.source != 1) || split;
    const std::string bankAsset = usePrograms ? "resources/soundfonts/MuseScore_General.sf2" : Channel{}.asset;
    auto lanes=midi_import::lanes(midi,draft.track,draft.channels,targeted && !split,usePrograms);
    if(split){
        // Keep the selected patch on the first musical part. Controller-only
        // lanes must not take its place or import a new bank into it.
        auto first=std::ranges::find_if(lanes,[](const auto &l){return !l.notes.empty();});
        if(first!=lanes.end())std::rotate(lanes.begin(),first,first+1);
        if(!lanes.empty())std::erase_if(lanes.front().controls,[](const auto *c){
            return c->program || c->number==0 || c->number==32;
        });
        std::erase_if(lanes,[](const auto &l){return l.notes.empty() && l.controls.empty();});
    }
    if(lanes.empty())throw std::runtime_error("The selected MIDI tracks and channels contain no notes or controllers.");
    if((!targeted || (split && lanes.size()>1)) && !std::filesystem::is_regular_file(base_ / pathFromUtf8(bankAsset)))
        throw std::runtime_error("Bundled SoundFont missing. Rebuild or repair the installation.");
    auto scale=draft.tuning;
    std::optional<midi_import::KeyTuning> tuning;
    if(scale){
        if(draft.mapping)scale->keyboardMapping=draft.mapping;
        if(!scale->keyboardMapping){
            if(draft.offsetInput.invalid)throw std::runtime_error("Enter cents, a positive ratio or a Monzo.");
            scale->rootCents=draft.rootCents();
        }
        tuning.emplace(*scale,draft.unisonKey());
    }
    std::vector<unsigned> counts(midi.tracks.size());
    std::array<bool,16> reserved{},assigned{};
    for(const auto &lane:lanes){
        ++counts[lane.track];
        reserved[lane.channel]=true;
    }
    bool hasNewNotes=false;
    auto order=midi_import::lastOrder(imported);
    for(const auto &lane:lanes){
        auto midiChannel=lane.channel;
        auto target=draft.channelId;
        if(targeted && (!split || &lane==&lanes.front())){
            // One destination instrument has only sixteen controller states.
            // Remap port collisions to unused slots without stealing a later channel.
            if(assigned[midiChannel]){
                const auto free=std::ranges::find(reserved,false);
                if(free==reserved.end())throw std::runtime_error("Too many MIDI channels for one instrument.");
                midiChannel=unsigned(free-reserved.begin());
                reserved[midiChannel]=true;
            }
            assigned[midiChannel]=true;
        }else{
            if(next.channels.size() >= 32)throw std::runtime_error("MIDI import exceeds 32 instruments. Select fewer tracks or channels.");
            Channel channel;
            channel.id = newId();
            channel.name = trackName(midi.tracks[lane.track],lane.track);
            if(counts[lane.track]>1)channel.name += " / " + std::to_string(midiChannel + 1);
            channel.name = uniqueInstrumentName(next.channels, channel.name);
            channel.asset = bankAsset;
            if(draft.source == 2 && midi_import::usesDancePiano(midi,lane)) {
                channel.asset = midi_import::dancePianoAsset;
                if(!std::filesystem::is_regular_file(base_ / channel.asset))
                    throw std::runtime_error("Bundled SoundFont missing. Rebuild or repair the installation.");
            }
            channel.rackGroup = group;
            channel.bank = usePrograms && midiChannel == 9 ? 128 : 0;
            channel.mixer = std::min(int(next.channels.size() + 1), int(next.mixer.size() - 1));
            target = channel.id;
            next.channels.push_back(std::move(channel));
        }
        midi_import::appendLane(imported,lane,midi.division,target,midiChannel,order,foldMidiInitialBend_,
                                tuning ? &*tuning : nullptr);
        if(scale && (!targeted || split || &lane==&lanes.front())){
            Marker marker;
            marker.id=newId();
            marker.type="scale";
            marker.patternId=imported.id;
            marker.channelId=target;
            marker.scaleId="scala";
            marker.scaleGrid=importedScaleGrid(*scale,next.edo);
            marker.label=tuningDisplayName(*scale,marker.scaleGrid->edo);
            if(scale->keyboardMapping)syncMarkerRoot(marker);
            else{
                // Only the marker's spelling is restricted to a fine offset.
                // Preserve the original MIDI key alignment across octave carries.
                const auto baseKey=draft.rootOctave*12+draft.rootNote;
                const int shift=std::abs(draft.rootOffset)<=100.?0:int(std::lround(draft.rootOffset/100.));
                const int key=std::clamp(baseKey+shift,-12,131);
                marker.scaleRoot=(key+12)%12;
                marker.midiUnisonKey=draft.unisonKey();
                marker.scaleRootOctave=(key-marker.scaleRoot)/12;
                marker.scaleRootOffsetCents=draft.rootOffset-(key-baseKey)*100.;
                marker.label+=" · "+pitchClassChoices(rollKeyboard_.preferFlats.value_or(flatNames_))[marker.scaleRoot]+
                              std::to_string(marker.scaleRootOctave);
                if(marker.scaleRootOffsetCents!=0.){
                    char offset[40];
                    std::snprintf(offset,sizeof(offset)," %+.6g¢",marker.scaleRootOffsetCents);
                    marker.label+=offset;
                }
            }
            std::erase_if(next.markers,[&](const Marker &existing){
                return existing.type=="scale" && existing.at==Beat{} &&
                    existing.patternId==imported.id && existing.channelId==target;
            });
            next.markers.push_back(std::move(marker));
        }
        hasNewNotes|=!lane.notes.empty();
    }
    midi_import::sortEvents(imported);
    // A supplied scale belongs to the destination instrument(s). Do not
    // overwrite the grid inferred for unrelated instruments in this pattern.
    if (hasNewNotes && !draft.tuning) imported.midiTuning=inferMidiTuning(next,std::span(&imported,1),midi,draft.track);
    std::ranges::stable_sort(imported.masterPitch, {}, [](const Pattern::MasterPitchEvent &event) {return event.at.value();});
    const auto songBeat = [&](ImportedMidi::Tick tick) {return combineBeat(draft.playlistStart,beat(tick),1);};
    if(!targeted && draft.tempo && draft.playlistStart != Beat{} && !midi.tempo.empty()) {
        // Keep existing tempo settings outside the dropped region. SMF events are steps.
        if(next.tempo.empty() || next.tempo.front().at != Beat{})
            next.tempo.insert(next.tempo.begin(),{newId(),Beat{},next.bpm,false});
        const auto first = songBeat(midi.tempo.begin()->first);
        const auto last = songBeat(midi.tempo.rbegin()->first);
        std::erase_if(next.tempo,[&](const TempoPoint &p) {
            return p.at.value() >= first.value() && p.at.value() <= last.value();
        });
        for(const auto &[tick,bpm] : midi.tempo)next.tempo.push_back({newId(),songBeat(tick),bpm,false});
        std::ranges::sort(next.tempo,{},[](const TempoPoint &p) {return p.at.value();});
    } else if(!targeted && draft.tempo && draft.playlistStart == Beat{}) {
        next.bpm = midi.tempo.contains(0) ? midi.tempo.at(0) : Document::defaultBpm;
        next.tempo.clear();
        next.tempoAutomationRow.reset();
        next.tempoAutomationName.clear();
        next.tempoAutomationColor.reset();
        next.tempoAutomationEnabled = true;
        next.tempoOutsideArrangement = false;
        // SMF tempo events are steps. Redundant tempo events need no automation points.
        double previous = next.bpm;
        for(const auto &[tick, bpm] : midi.tempo) {
            if(!tick || bpm == previous)continue;
            if(next.tempo.empty())next.tempo.push_back({newId(), Beat{}, next.bpm, false});
            next.tempo.push_back({newId(), beat(tick), bpm, false});
            previous = bpm;
        }
        if(!next.tempo.empty() && draft.name.size() <= 250)next.tempoAutomationName = draft.name + " / BPM";
    }
    if(draft.meters) {
        for(const auto &[tick, meter] : midi.meters) {
            Marker marker;
            marker.id = newId();
            marker.type = "meter";
            marker.at = songBeat(tick);
            marker.numerator = meter.numerator;
            marker.denominator = meter.denominator;
            if(targeted) {marker.patternId = draft.patternId;marker.channelId = draft.channelId;}
            std::erase_if(next.markers, [&](const Marker &existing) {
                return existing.type == marker.type && existing.at == marker.at &&
                    existing.patternId == marker.patternId && existing.channelId == marker.channelId;
            });
            next.markers.push_back(std::move(marker));
        }
    }
    const auto id = imported.id;
    const auto firstNewChannel = document_.channels.size();
    if(targeted) {
        // When only individual instruments have been placed, the newly
        // imported lanes otherwise never reach the arrangement. Mirror the
        // destination's placements, preserving offsets, loops and mutes.
        if(split && firstNewChannel<next.channels.size() &&
           !std::ranges::any_of(next.clips,[&](const Clip &c){return c.patternId==id && c.channelId.empty();})){
            std::vector<Clip> placements;
            for(auto &clip:next.clips){
                if(clip.patternId!=id || clip.channelId!=draft.channelId)continue;
                if(!clip.channelScoped){
                    const auto &old=*std::ranges::find(document_.patterns,id,&Pattern::id);
                    if(!std::ranges::all_of(old.notes,[&](const Note &n){return n.channelId==draft.channelId;}))continue;
                    clip.channelScoped=true;
                }
                placements.push_back(clip);
            }
            for(std::size_t i=firstNewChannel;i<next.channels.size();++i){
                const auto row=firstFreeArrangementRow(next);
                for(auto clip:placements){
                    clip.id=newId();clip.channelId=next.channels[i].id;
                    clip.row=row;clip.sliceGroup.clear();
                    if(clip.start==Beat{} && clip.sourceOffset==Beat{} && !clip.repeat){
                        double end=clip.length.value();
                        for(const auto &note:imported.notes)if(note.channelId==clip.channelId)
                            end=std::max(end,note.start.value()+note.duration.value());
                        if(end>clip.length.value())clip.length=Beat::fromDouble(end);
                    }
                    next.clips.push_back(std::move(clip));
                }
            }
        }
        *std::ranges::find(next.patterns, id, &Pattern::id) = std::move(imported);
    } else {
        next.rackGroups.push_back(group);
        const auto start = draft.playlistStart.value();
        auto clip = makeArrangementPatternClip(imported,draft.playlistRow.value_or(firstFreeArrangementRow(next)),start);
        const auto meter = meterAt(next,start);
        const double bar = meter.numerator * 4. / meter.denominator;
        double length = bar;
        for(const auto &note : imported.notes)length = std::max(length, note.start.value() + note.duration.value());
        for(const auto &control : imported.midiControls)length = std::max(length, control.at.value() + 1. / midi.division);
        for(const auto &bend : imported.masterPitch)length = std::max(length, bend.at.value() + 1. / midi.division);
        clip.length = Beat::fromDouble(length);
        next.clips.push_back(std::move(clip));
        next.patterns.push_back(std::move(imported));
    }
    validate(next);
    stop();
    auto before = std::exchange(document_, std::move(next));
    reconcilePatternSelection(before);
    if(targeted) {
        const auto channel = std::ranges::find(document_.channels, draft.channelId, &Channel::id);
        selectChannel(std::size_t(channel - document_.channels.begin()), false);
        patternIndex_ = std::size_t(std::ranges::find(document_.patterns, id, &Pattern::id) - document_.patterns.begin());
        syncRollArrangement(before);
    } else {
        if(draft.playlistRow)playlistPickerTab_ = PlaylistPickerTab::Patterns;
        rackFilter_ = group;
        rackScroll_ = 0;
        // selectChannel() normally reuses the previous Pattern. Select the
        // appended one first, even if the original Pattern is still valid.
        patternIndex_ = document_.patterns.size()-1;
        playlistPatternSelection_ = {id};
        const auto &notes=document_.patterns.back().notes;
        auto channel=firstNewChannel;
        if(!notes.empty()) {
            // A conductor/controller-only track can precede all the notes.
            const auto first=std::ranges::find(document_.channels,notes.front().channelId,&Channel::id);
            if(first!=document_.channels.end())channel=std::size_t(first-document_.channels.begin());
            fitRollOnOpen_=id;
        }
        selectChannel(channel);
        const auto &clip = document_.clips.back();
        clipSelection_ = clip.id;
        playlistClipSelection_ = {clip.id};
        revealPlaylistPosition(clip.row, clip.start.value(), clip.length.value());
    }
    changed(std::move(before));
    status_ = L("MIDI imported.");
}
} // namespace cw

