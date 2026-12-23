// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/ExampleProjects.h"
#include "core/ArrangementRows.h"
#include "core/BeatMath.h"
#include "core/Paths.h"
#include "core/InstrumentNames.h"
#include "project/MidiImport.h"
#include "project/MidiTuning.h"
#include <cmath>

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
    if(g().beginModal("midi-file-import", L("Import MIDI data"), 492, teaching?382:312, &open)) {
        auto content = g().windowContent().shrink(12);
        if(teaching) {
            guide_.embedded=true;
            g().textWrapped(content.takeTop(64),L(!targeted && draft.name + ".mid" == examples::practiceMidi?
                "Keep All MIDI tracks and all channels on for the full song. Channel 1 plays the lead, 2 plays chords and 10 plays drums. Click Import MIDI to confirm.":
                "Select the tracks and channels you want to hear, then click Import MIDI. Cancel leaves the project untouched."),g().theme().accent);
            content=content.cutTop(70);
        }
        Form form(g(), content.cutBottom(35), 132);
        form.dim(targeted ? draft.name + "  /  " + channel->name + "  /  " + pattern->name :
            draft.playlistRow ? draft.name + "  /  " + L("Track") + " " + std::to_string(*draft.playlistRow + 1) : draft.name);
        std::vector<std::string> tracks{L("All MIDI tracks")};
        for(std::size_t i = 0; i < draft.midi->tracks.size(); ++i)
            tracks.push_back(std::to_string(i + 1) + "  " + trackName(draft.midi->tracks[i], i));
        form.combo(L("MIDI tracks"), draft.track, tracks);
        const auto grid = form.row(54);
        g().label(grid.takeLeft(132).takeTop(23), L("MIDI channels"));
        const auto buttons = grid.cutLeft(132);
        const float width = buttons.w / 8.f;
        for(int i = 0; i < 16; ++i) {
            gui::Gui::Scope scope(g(), std::uint64_t(i));
            const gui::Rect box{buttons.x + (i % 8) * width, buttons.y + (i / 8) * 24, width - 3, 22};
            if(g().button(std::to_string(i + 1), box, draft.channels[i] ? gui::ButtonStyle::Accent : gui::ButtonStyle::Normal))
                draft.channels[i] = !draft.channels[i];
        }
        if(targeted)form.checkbox(L("Merge with existing notes"), draft.merge);
        else {
            if(std::ranges::any_of(draft.midi->tracks,midi_import::namesDancePiano))
                form.combo(L("SoundFont"), draft.source, {"MuseScore General", "Upright Piano KW", "Release Cut VCSL + MuseScore General"});
            else form.combo(L("SoundFont"), draft.source, {"MuseScore General", "Upright Piano KW"});
            form.checkbox(L("Import tempo"), draft.tempo);
        }
        if(!draft.midi->meters.empty())form.checkbox(L("Import time signatures"), draft.meters);
        if(!draft.error.empty())form.warning(draft.error);
        gui::Row actions(content.takeBottom(25));
        if(g().button(L("Cancel"), actions.fromRight(90)))open = false;
        if(g().key(gui::Key::Escape))open = false;
        const bool allowed = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid() &&
            std::ranges::any_of(draft.channels, [](bool channelEnabled) {return channelEnabled;});
        const auto submit=actions.fromRight(128);
        const bool clicked = g().button(L("Import MIDI"), submit, gui::ButtonStyle::Accent, allowed);
        if(teaching) {
            guide_.cue=!allowed?buttons.takeLeft(width-3).takeTop(22):submit;
            markerGuideArrow(g(),guide_.cue);
        }
        apply = open && allowed && (clicked || g().key(gui::Key::Enter, gui::ModNone, false));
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
    const auto group = targeted ? std::string{} : uniqueGroupName(next, draft.name);
    const bool usePrograms = !targeted && draft.source != 1;
    const std::string bankAsset = usePrograms ? "resources/soundfonts/MuseScore_General.sf2" : Channel{}.asset;
    if(!targeted && !std::filesystem::is_regular_file(base_ / pathFromUtf8(bankAsset)))
        throw std::runtime_error("Bundled SoundFont missing. Rebuild or repair the installation.");
    const auto lanes=midi_import::lanes(midi,draft.track,draft.channels,targeted,usePrograms);
    if(lanes.empty())throw std::runtime_error("The selected MIDI tracks and channels contain no notes or controllers.");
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
        if(targeted){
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
        midi_import::appendLane(imported,lane,midi.division,target,midiChannel,order,foldMidiInitialBend_);
        hasNewNotes|=!lane.notes.empty();
    }
    midi_import::sortEvents(imported);
    if (hasNewNotes) imported.midiTuning=inferMidiTuning(next,std::span(&imported,1),midi,draft.track);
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

