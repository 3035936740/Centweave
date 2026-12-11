// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "extensions/WorkspaceExtensions.h"
#include "platform/FileDialogs.h"
#include "project/ProjectIO.h"
#include "ui/RollMarkerTimeline.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace cw {
void AppShell::initExtensions(bool suspended) {
    using extensions::Json;
    extensions::Host host;
    const auto checkEditable = [this] {
        if (recordingOwnsTimeline() || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() ||
            projectAudioLoad_ || dragging_ || resizing_ || clipDragging_ || rangeDragging_ || velocityDragging_ ||
            automationDragging_ || mixBefore_ || markerDrag_ || spectralMaskDragging_ || compDragging_)
            throw std::runtime_error("The workstation is busy with another edit or recording.");
    };
    host.readProject = [this](std::string_view path) {
        auto snapshot = projectData(document_, true);
        if (path.empty()) return snapshot;
        return Json(snapshot.at(Json::json_pointer(std::string(path))));
    };
    const auto applyPatch = [](const Document &source, const Json &operations) {
        if (!operations.is_array() || operations.empty() || operations.size() > 256)
            throw std::runtime_error("Expected 1 to 256 project patch operations.");
        for (const auto &change : operations) {
            const auto op = change.at("op").get<std::string>();
            const auto path = change.at("path").get<std::string>();
            if ((op != "add" && op != "replace" && op != "remove" && op != "test") ||
                !path.starts_with('/') || path == "/formatVersion" || path.starts_with("/formatVersion/"))
                throw std::runtime_error("Invalid project patch operation or path.");
        }
        auto data = projectData(source, true);
        data.patch_inplace(operations);
        return parseProjectData(std::move(data));
    };
    host.patchProject = [this, checkEditable, applyPatch](const Json &operations) {
        checkEditable();
        auto next = applyPatch(document_, operations);
        if (next == document_) return;
        if (next.channels.size() > 32 && next.channels.size() > document_.channels.size())
            throw std::runtime_error("The workstation supports up to 32 live instrument channels.");
        auto before = std::exchange(document_, std::move(next));
        reconcileDocumentEditors(before);
        changed(before);
    };
    host.locale = [this] { return activeLocale_; };
    host.localize = [this](std::string_view key) { const std::string text(key); return std::string(L(text.c_str())); };
    host.selectedNotes = [this] {
        const auto &pattern = document_.patterns.at(patternIndex_);
        const auto ids = effectiveNoteSelection();
        const auto channel = channelIndex_ < document_.channels.size() ? document_.channels[channelIndex_].id : "";
        Json notes = Json::array();
        if (!ids.empty()) for (const auto &note : pattern.notes) {
            if (note.channelId != channel || !ids.contains(note.id)) continue;
            const auto hz = note.pitch.hz(document_.referenceHz);
            notes.push_back({{"id", note.id}, {"beat", note.start.value()}, {"hz", hz},
                             {"name", describePitch(hz, document_.referenceHz, flatNames_).name}});
            if (notes.size() == 512) break;
        }
        return Json{{"pattern", pattern.id}, {"channel", channel}, {"notes", std::move(notes)}, {"count", ids.size()}};
    };
    host.retune = [this, checkEditable](const Json &batch) {
        checkEditable();
        const auto &pattern = document_.patterns.at(patternIndex_);
        const auto ids = effectiveNoteSelection();
        const auto channel = channelIndex_ < document_.channels.size() ? document_.channels[channelIndex_].id : "";
        const auto &targets = batch.at("notes");
        if (pattern.id != batch.at("pattern").get_ref<const std::string &>() ||
            channel != batch.at("channel").get_ref<const std::string &>() ||
            !targets.is_array() || targets.empty() || targets.size() > 512)
            throw std::runtime_error("The note selection changed. Preview again.");
        std::map<std::string, const Json *, std::less<>> proposed;
        for (const auto &target : targets) {
            auto id = target.at("id").get<std::string>();
            if (!ids.contains(id) || !proposed.emplace(std::move(id), &target).second)
                throw std::runtime_error("The note selection changed. Preview again.");
        }
        auto next = document_;
        for (auto &note : next.patterns[patternIndex_].notes) {
            const auto target = proposed.find(note.id);
            if (target == proposed.end() || note.channelId != channel) continue;
            const auto oldHz = note.pitch.hz(next.referenceHz);
            const auto expected = target->second->at("from").get<double>();
            const auto hz = target->second->at("to").get<double>();
            if (!std::isfinite(hz) || hz <= 0 || !std::isfinite(expected) || std::abs(oldHz - expected) > oldHz * 1e-10)
                throw std::runtime_error("The note selection changed. Preview again.");
            if (std::abs(oldHz - hz) > oldHz * 1e-10) {
                note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? hz : std::log2(hz) - std::log2(next.referenceHz);
                note.pitch.exactRatio.reset();
                note.pitch.hz(next.referenceHz);
            }
            proposed.erase(target);
        }
        if (!proposed.empty()) throw std::runtime_error("The note selection changed. Preview again.");
        auto before = std::exchange(document_, std::move(next));
        changed(before);
    };
    host.context = [this] {
        const bool patternPlaying = rollPreview_ && rollPreview_->wholePattern && auditionGraph_;
        const auto &timeline = patternPlaying ? *auditionGraph_->score : (playing_ || paused_ ? renderedTimeline() : document_);
        const TempoMap clock(timeline);
        const double beat = patternPlaying ? clock.beatAt(double(auditionEngine_.position()) /
            (auditionDevice_ ? auditionDevice_->sampleRate() : 48000)) : playbackBeat();
        auto ids = effectiveNoteSelection();
        std::vector<std::string> selected(ids.begin(), ids.end());
        std::ranges::sort(selected);
        return Json{{"mode", patternTransport_ ? "pattern" : "song"}, {"playing", playing_ || (rollPreview_ && auditioning_)},
                    {"paused", paused_ || (rollPreview_ && !auditioning_)}, {"beat", beat}, {"bpm", clock.bpmAt(beat)},
                    {"loop", loop_}, {"pattern_id", document_.patterns.at(patternIndex_).id},
                    {"channel_id", channelIndex_ < document_.channels.size() ? document_.channels[channelIndex_].id : ""},
                    {"selected_notes", std::move(selected)}, {"locale", activeLocale_}, {"theme", uiThemeChoice_}};
    };
    host.snapRoll = [this](double beat,std::optional<double> hz) {
        const auto &pattern=document_.patterns.at(patternIndex_);
        const auto &channel=document_.channels.at(channelIndex_).id;
        const auto position=playbackBeat();
        if(hz) {
            if(!document_.pitchSnap || g().alt())return *hz;
            const auto markers=rollPitchSnapMarkers(document_,pattern,channel,clipSelection_,position);
            const auto *mark=rollPitchSnapMarkerAt(markers,beat);
            return tuningSnap(*hz,document_,mark?&*mark->scaleGrid:patternTuningGrid(document_,pattern));
        }
        const auto *clip=rollArrangementClip(document_,pattern.id,channel,clipSelection_,position);
        const auto timeline=rollArrangementWindow(clip,position);
        const auto meter=meterAt(document_,beat+timeline.origin-timeline.local);
        const auto step=timeGridStep(meter);
        if(step<=0 || !document_.timeSnap || g().alt())return beat;
        const double anchor=meter.barStart-timeline.origin+timeline.local;
        return anchor+std::round((beat-anchor)/step)*step;
    };
    host.action = [this, checkEditable, applyPatch](std::string_view name, const Json &argument) {
        if(name=="view.roll.editor") {
            const auto id=argument.get<std::string>();
            if(!extensions_->hasRollEditor(id))throw std::runtime_error("Unknown roll editor.");
            keyboardOff();rollEditorAuditionUntil_=0;
            rollEditorId_=rollEditorId_==id?std::string{}:id;
            return;
        }
        if (name == "view.settings") { openBasicSettings(SettingsSection::Extensions); return; }
        if (name == "view.playlist") { showPlaylist(); return; }
        if (name == "view.roll") { showPianoRoll(); return; }
        if (name == "view.rack") { showPanel("rack", rackWin_.open); return; }
        if (name == "view.mixer") { showPanel("mixer", mixerWin_.open); return; }
        checkEditable();
        if(name.starts_with("roll.")) { extensionRollAction(name,argument);return; }
        const bool running = playing_ || (rollPreview_ && auditioning_);
        if (name == "project.import") {
            if (pendingProjectAction_ != ProjectAction::None) throw std::runtime_error("Another project action is pending.");
            auto imported = applyPatch(Document{}, argument);
            if (imported.channels.empty() || imported.channels.size() > 32)
                throw std::runtime_error("Expected 1 to 32 instrument channels.");
            pendingImportedProject_ = std::make_unique<Document>(std::move(imported));
            requestProjectAction(ProjectAction::Import);
        } else if (name == "transport.play") { if (!running) toggleToolbarPlayback(); }
        else if (name == "transport.pause") { if (running) toggleToolbarPlayback(); }
        else if (name == "transport.stop") stopAtPlaybackAnchor();
        else if (name == "transport.mode") {
            if (argument != "pattern" && argument != "song") throw std::runtime_error("Expected pattern or song.");
            setPatternTransport(argument == "pattern");
        } else if (name == "transport.seek") {
            const double beat = argument.get<double>();
            if (!std::isfinite(beat) || beat < 0 || beat > 10000000) throw std::runtime_error("Invalid seek position.");
            setPlaybackCursor(beat);
        } else if (name == "history.undo" || name == "history.redo") restoreHistory(name == "history.redo");
        else if (name == "select.channel") {
            const auto found = std::ranges::find(document_.channels, argument.get<std::string>(), &Channel::id);
            if (found == document_.channels.end()) throw std::runtime_error("Unknown channel ID.");
            selectChannel(std::size_t(found - document_.channels.begin()), false);
        } else if (name == "select.pattern") {
            const auto found = std::ranges::find(document_.patterns, argument.get<std::string>(), &Pattern::id);
            if (found == document_.patterns.end()) throw std::runtime_error("Unknown pattern ID.");
            if (!found->arrangementOnly) rackPatternId_ = found->id;
            patternIndex_ = std::size_t(found - document_.patterns.begin());
            selected_.clear();
            noteSelection_.clear();
            midiEventSelected_.clear();
            midiEventDraft_.reset();
        } else throw std::runtime_error("Unknown workstation action.");
    };
    host.meter = [this](int bus) -> double {
        if (bus < 0 || std::size_t(bus) >= document_.mixer.size()) throw std::runtime_error("Unknown mixer bus.");
        return std::max(engine_.busPeak(bus), auditionEngine_.busPeak(bus));
    };
    try {
        extensions_ = std::make_unique<extensions::WorkspaceExtensions>(user_, std::move(host), suspended, base_ / "resources/extensions");
    } catch (const std::exception &e) {
        extensionMessage_ = e.what();
    }
}

void AppShell::extensionEvent(std::string_view name) {
    if (extensions_) extensions_->event(name);
}
std::string AppShell::extensionError(std::string_view message) const {
    for (const char *prefix : {"Dependency unavailable or cyclic: ", "Enable the required extension first: ",
                                "Missing or oversized extension file: "}) {
        const std::string_view key(prefix);
        if (message.starts_with(key)) return std::string(L(prefix)) + std::string(message.substr(key.size()));
    }
    const std::string text(message);
    return L(text.c_str());
}

void AppShell::drawExtensionSettings(Form &form) {
    form.heading(L("Workspace extensions"));
    if (!extensions_) { form.warning(extensionMessage_); return; }
    form.dim(L("Choose a ZIP, RAR or 7z package to unpack and install its Lua extension."));
    form.pushDisabled(extensions_->suspended() || extensions_->installing());
    if (form.button(L("Add extension package..."), gui::ButtonStyle::Accent))
        requestFile(FileDialogKind::WorkspaceExtension, [this](const std::filesystem::path &path) {
            try {
                extensions_->install(path);
                extensionMessage_.clear();
            } catch (const std::exception &e) { extensionMessage_ = L(e.what()); }
            if (g_) g().requestRedraw();
        });
    form.popDisabled();
    form.sameLine();
    if (form.button(L("Open extensions folder"))) openFolder(extensions_->directory());
    form.sameLine();
    form.pushDisabled(extensions_->installing());
    if (form.button(L("Reload extensions"))) {
        try {
            extensions_->reload();
            extensionMessage_ = L("Extensions reloaded.");
        } catch (const std::exception &e) { extensionMessage_ = extensionError(e.what()); }
    }
    form.popDisabled();
    if (extensions_->installing()) form.dim(L("Unpacking extension..."));
    if (extensions_->suspended()) form.warning(L("Extensions are suspended for this session."));
    const auto removed = extensions_->removedOfficial();
    if (!removed.empty() && form.beginCombo(L("Restore official extension"), L("Select an extension..."))) {
        std::string restore;
        for (const auto &[id, name] : removed) {
            gui::Gui::Scope scope(g(), id);
            if (form.option(L(name.c_str()), false)) restore = id;
        }
        form.endCombo();
        if (!restore.empty()) {
            try {
                extensions_->restoreOfficial(restore);
                extensionMessage_ = L("Official extension restored.");
            } catch (const std::exception &e) { extensionMessage_ = extensionError(e.what()); }
        }
    }
    if (!extensionMessage_.empty()) form.wrapped(extensionMessage_);
    form.separator();
    const auto items = extensions_->list();
    if (items.empty()) form.dim(L("No workspace extensions installed."));
    for (const auto &item : items) {
        gui::Gui::Scope scope(g(), item.id);
        form.heading(item.bundled ? L(item.name.c_str()) : item.name);
        if (item.bundled) form.dim(L("Official add-on"));
        form.dim(item.id + (item.version.empty() ? "" : "  ·  " + item.version));
        using Status = extensions::ExtensionStatus;
        const char *status = "Extension disabled";
        switch (item.status) {
        case Status::Disabled: break;
        case Status::Loading: status = "Loading extension..."; break;
        case Status::Active: status = "Extension loaded"; break;
        case Status::Waiting: status = "Waiting for dependencies"; break;
        case Status::Failed: status = "Extension load failed"; break;
        case Status::Crashed: status = "Extension crashed and was disabled"; break;
        case Status::Suspended: status = "Extension suspended"; break;
        }
        if (item.status == Status::Crashed || item.status == Status::Failed) form.warning(L(status));
        else form.dim(L(status));
        bool enabled = item.enabled;
        try {
            if (form.checkbox(L("Enable extension"), enabled)) extensions_->enable(item.id, enabled);
            form.sameLine();
            if (form.button(L("Remove extension..."))) extensionRemoveId_ = item.id;
            if (!item.error.empty()) form.warning(extensionError(item.error));
            if (!item.log.empty() && form.button(L("Show crash log in folder"))) revealInFileManager(item.log);
        } catch (const std::exception &e) { extensionMessage_ = L(e.what()); }
        form.separator();
    }
    if (extensionRemoveId_.empty()) return;
    const auto item = std::ranges::find(items, extensionRemoveId_, &extensions::ExtensionInfo::id);
    if (item == items.end()) { extensionRemoveId_.clear(); return; }
    bool open = true, remove = false;
    if (g().beginModal("remove-workspace-extension", L("Remove this installed extension?"), 392, 148, &open)) {
        auto &ui = g();
        const auto &theme = ui.theme();
        const auto content = ui.windowContent().shrink(14, 12);
        const auto footer = content.takeBottom(27);
        const auto name = content.takeTop(24);
        ui.label(name, item->bundled ? L(item->name.c_str()) : item->name, theme.textBright, theme.fontSize + 2);
        ui.textWrapped(content.takeTop(std::max(0.f, footer.y - content.y - 9)).cutTop(28),
                       L(item->bundled ? "You can restore this official extension from settings." :
                                         "The installed files will be deleted."), theme.textDim);
        ui.dl().hline(footer.x, footer.right(), footer.y - 8, theme.separator);

        const auto *removeLabel = L("Remove extension");
        const float buttonWidth = std::min((footer.w - 8) * .5f,
            std::max(108.f, std::ceil(ui.font().measure(removeLabel, theme.fontSize)) + 24));
        gui::Row buttons(footer, 8);
        if (ui.button(L("Cancel"), buttons.fromRight(buttonWidth))) open = false;
        remove = open && ui.button(removeLabel, buttons.fromRight(buttonWidth), gui::ButtonStyle::Danger);
    }
    g().endModal();
    if (remove) {
        try {
            extensions_->remove(extensionRemoveId_);
            extensionMessage_ = L("Extension removed.");
        } catch (const std::exception &e) { extensionMessage_ = extensionError(e.what()); }
    }
    if (remove || !open) extensionRemoveId_.clear();
}
} // namespace cw
