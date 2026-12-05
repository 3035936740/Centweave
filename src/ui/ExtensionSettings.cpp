// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "extensions/WorkspaceExtensions.h"
#include "platform/FileDialogs.h"
#include "project/ProjectIO.h"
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
    host.patchProject = [this, checkEditable](const Json &operations) {
        checkEditable();
        if (!operations.is_array() || operations.empty() || operations.size() > 256)
            throw std::runtime_error("Expected 1 to 256 project patch operations.");
        for (const auto &change : operations) {
            const auto op = change.at("op").get<std::string>();
            const auto path = change.at("path").get<std::string>();
            if ((op != "add" && op != "replace" && op != "remove" && op != "test") ||
                !path.starts_with('/') || path == "/formatVersion" || path.starts_with("/formatVersion/"))
                throw std::runtime_error("Invalid project patch operation or path.");
        }
        auto data = projectData(document_, true);
        data.patch_inplace(operations);
        auto next = parseProjectData(std::move(data));
        if (next == document_) return;
        if (next.channels.size() > 32 && next.channels.size() > document_.channels.size())
            throw std::runtime_error("The workstation supports up to 32 live instrument channels.");
        auto before = std::exchange(document_, std::move(next));
        reconcileDocumentEditors(before);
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
    host.action = [this, checkEditable](std::string_view name, const Json &argument) {
        if (name == "view.settings") { openBasicSettings(SettingsSection::Extensions); return; }
        if (name == "view.playlist") { showPlaylist(); return; }
        if (name == "view.roll") { showPianoRoll(); return; }
        if (name == "view.rack") { showPanel("rack", rackWin_.open); return; }
        if (name == "view.mixer") { showPanel("mixer", mixerWin_.open); return; }
        checkEditable();
        const bool running = playing_ || (rollPreview_ && auditioning_);
        if (name == "transport.play") { if (!running) toggleToolbarPlayback(); }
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
        extensions_ = std::make_unique<extensions::WorkspaceExtensions>(user_, std::move(host), suspended);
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
    if (!extensionMessage_.empty()) form.wrapped(extensionMessage_);
    form.separator();
    const auto items = extensions_->list();
    if (items.empty()) form.dim(L("No workspace extensions installed."));
    for (const auto &item : items) {
        gui::Gui::Scope scope(g(), item.id);
        form.heading(item.name);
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
            if (extensionRemoveId_ == item.id) {
                form.wrapped(L("Remove this installed extension?"));
                if (form.button(L("Remove extension"), gui::ButtonStyle::Danger)) {
                    extensions_->remove(item.id);
                    extensionRemoveId_.clear();
                    extensionMessage_ = L("Extension removed.");
                }
                form.sameLine();
                if (form.button(L("Cancel"))) extensionRemoveId_.clear();
            }
        } catch (const std::exception &e) { extensionMessage_ = L(e.what()); }
        form.separator();
    }
}
} // namespace cw
