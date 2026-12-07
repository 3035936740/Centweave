// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/ArrangementRows.h"
#include "core/Paths.h"
#include "core/InstrumentNames.h"
#include "project/MidiImport.h"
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
    if(g().beginModal("midi-file-import", L("Import MIDI data"), 492, 312, &open)) {
        const auto content = g().windowContent().shrink(12);
        Form form(g(), content.cutBottom(35), 132);
        form.dim(targeted ? draft.name + "  /  " + channel->name + "  /  " + pattern->name : draft.name);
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
            form.combo(L("SoundFont"), draft.source, {"MuseScore General", "Upright Piano KW"});
            form.checkbox(L("Import tempo"), draft.tempo);
        }
        if(!draft.midi->meters.empty())form.checkbox(L("Import time signatures"), draft.meters);
        if(!draft.error.empty())form.warning(draft.error);
        gui::Row actions(content.takeBottom(25));
        if(g().button(L("Cancel"), actions.fromRight(90)))open = false;
        if(g().key(gui::Key::Escape))open = false;
        const bool allowed = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid() &&
            std::ranges::any_of(draft.channels, [](bool channelEnabled) {return channelEnabled;});
        const bool clicked = g().button(L("Import MIDI"), actions.fromRight(128), gui::ButtonStyle::Accent, allowed);
        apply = open && allowed && (clicked || g().key(gui::Key::Enter, gui::ModNone, false));
    }
    g().endModal();
    if(apply) {
        try {applyMidiImport(draft);open = false;}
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
    const auto retainController = [&](const ImportedMidi::Control &control) {
        return (!targeted && draft.source == 0) || (!control.program && control.number != 0 && control.number != 32);
    };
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
    const std::string bankAsset = draft.source == 0 ? "resources/soundfonts/MuseScore_General.sf2" : Channel{}.asset;
    if(!targeted && !std::filesystem::is_regular_file(base_ / pathFromUtf8(bankAsset)))
        throw std::runtime_error("Bundled SoundFont missing. Rebuild or repair the installation.");
    bool hasEvents = false;
    for(std::size_t trackIndex = 0; trackIndex < midi.tracks.size(); ++trackIndex) {
        if(draft.track && std::size_t(draft.track) != trackIndex + 1)continue;
        const auto &track = midi.tracks[trackIndex];
        std::array<std::string,16> targets;
        std::array<bool,16> used{};
        for(const auto &note : track.notes)used[note.channel] = true;
        for(const auto &control : track.controls)
            if(retainController(control))used[control.channel] = true;
        for(const auto &bend : track.bends)used[bend.channel] = true;
        const auto count = std::ranges::count(used, true);
        for(unsigned midiChannel = 0; midiChannel < targets.size(); ++midiChannel) {
            if(!used[midiChannel] || !draft.channels[midiChannel])continue;
            hasEvents = true;
            if(targeted) {
                targets[midiChannel] = draft.channelId;
                continue;
            }
            if(next.channels.size() >= 32)throw std::runtime_error("MIDI import exceeds 32 instruments. Select fewer tracks or channels.");
            Channel channel;
            channel.id = newId();
            channel.name = trackName(track, trackIndex);
            if(count > 1)channel.name += " / " + std::to_string(midiChannel + 1);
            channel.name = uniqueInstrumentName(next.channels, channel.name);
            channel.asset = bankAsset;
            channel.rackGroup = group;
            channel.bank = draft.source == 0 && midiChannel == 9 ? 128 : 0;
            channel.mixer = std::min(int(next.channels.size() + 1), int(next.mixer.size() - 1));
            targets[midiChannel] = channel.id;
            next.channels.push_back(std::move(channel));
        }
        for(const auto &source : track.notes) {
            const auto &target = targets[source.channel];
            if(target.empty())continue;
            Note note;
            note.id = newId();
            note.channelId = target;
            note.start = beat(source.start);
            note.duration = beat(source.end - source.start);
            note.pitch = Pitch::relative((int(source.key) - 69) * 100.);
            note.velocity = source.velocity / 127.;
            note.midiChannel = source.channel;
            imported.notes.push_back(std::move(note));
        }
        for(const auto &source : track.bends) {
            const auto &target = targets[source.channel];
            if(!target.empty())imported.masterPitch.push_back({newId(), beat(source.at), target, source.channel, source.cents});
        }
        for(const auto &source : track.controls) {
            if(!retainController(source))continue;
            const auto &target = targets[source.channel];
            if(target.empty())continue;
            imported.midiControls.push_back({newId(), beat(source.at), target, source.channel, source.number,
                source.value, false, source.program ? MidiControlKind::ProgramChange : MidiControlKind::Controller});
        }
    }
    if(!hasEvents)throw std::runtime_error("The selected MIDI tracks and channels contain no notes or controllers.");
    std::ranges::stable_sort(imported.notes, {}, [](const Note &note) {return note.start.value();});
    std::ranges::stable_sort(imported.midiControls, {}, [](const MidiControlEvent &event) {return event.at.value();});
    std::ranges::stable_sort(imported.masterPitch, {}, [](const Pattern::MasterPitchEvent &event) {return event.at.value();});
    if(!targeted && draft.tempo) {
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
            marker.at = beat(tick);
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
        auto clip = makeArrangementPatternClip(imported, firstFreeArrangementRow(next), 0);
        const auto meter = meterAt(next, 0);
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
        rackFilter_ = group;
        rackScroll_ = 0;
        rackAutomationView_ = false;
        rackPatternId_ = id;
        selectChannel(firstNewChannel);
        const auto &clip = document_.clips.back();
        clipSelection_ = clip.id;
        playlistClipSelection_ = {clip.id};
        revealPlaylistPosition(clip.row, clip.start.value(), clip.length.value());
    }
    changed(std::move(before));
    status_ = L("MIDI imported.");
}
} // namespace cw

