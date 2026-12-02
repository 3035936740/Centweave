// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Workspace chrome: menu bar, transport toolbar, hint/status bars, floating
// window layout, shared dialog frame and project/export flows.
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include "project/PartStretch.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
using gui::Icon;
using gui::Key;
using gui::Rect;
using gui::darken;
namespace {
std::string printf1(const char *format, double value) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), format, value);
    return buffer;
}
} // namespace

// ---------------------------------------------------------------- layout
void AppShell::layoutWindows(bool force) {
    const Rect w = workspace_;
    if(w.w < 50 || w.h < 50)return;
    const bool first = playlistWin_.rect.w <= 0;
    const bool resized=force || first || lastWorkspace_.w!=w.w || lastWorkspace_.h!=w.h || lastWorkspace_.x!=w.x || lastWorkspace_.y!=w.y;
    if(force || first) {
        const float split = std::round(w.h * .58f), rack = std::round(std::min(470.f, w.w * .4f));
        playlistWin_.rect = {w.x + 4, w.y + 4, w.w - rack - 12, split - 8};
        rackWin_.rect = {w.right() - rack - 4, w.y + 4, rack, split - 8};
        mixerWin_.rect = {w.x + 4, w.y + split, w.w - 8, w.h - split - 4};
        rollWin_.rect = {w.x + std::round(w.w * .04f), w.y + 10, std::round(w.w * .92f), std::round(w.h * .78f)};
    }else if(lastWorkspace_.w > 0 && resized) {
        // Keep the arrangement proportional when the main window or browser resizes.
        const float sx = w.w / lastWorkspace_.w, sy = w.h / lastWorkspace_.h;
        for(auto *panel : {&playlistWin_, &rackWin_, &mixerWin_, &rollWin_}) {
            auto &r = panel->rect;
            r = {std::round(w.x + (r.x - lastWorkspace_.x) * sx), std::round(w.y + (r.y - lastWorkspace_.y) * sy), std::round(r.w * sx), std::round(r.h * sy)};
        }
    }
    if(resized){
        const std::pair<PanelWindow *,gui::Vec2> panels[]={{&playlistWin_,{260,160}},{&rackWin_,{230,150}},{&mixerWin_,{260,180}},{&rollWin_,{380,240}}};
        for(const auto &[panel,minimum]:panels){auto &r=panel->rect;
            r.w=std::clamp(r.w,minimum.x,std::max(minimum.x,w.w-8));r.h=std::clamp(r.h,minimum.y,std::max(minimum.y,w.h-8));
            const float right=std::max(0.f,w.right()-4-r.w),bottom=std::max(0.f,w.bottom()-4-r.h);
            r.x=std::clamp(r.x,std::min(w.x+4,right),right);r.y=std::clamp(r.y,std::min(w.y+4,bottom),bottom);
        }
    }
    lastWorkspace_ = w;
}
void AppShell::showPlaylist() {
    playlistVisible_ = true;
    playlistWin_.open = true;
    if(g_)g().bringToFront("playlist");
}
void AppShell::showPianoRoll() {
    playlistVisible_ = false;
    rollWin_.open = true;
    if(g_)g().bringToFront("roll");
}
Rect &AppShell::dialogRect(const std::string &key, float width, float height) {
    auto [it, inserted] = dialogRects_.try_emplace(key);
    if(inserted || it->second.w <= 0) {
        const Rect area = workspace_.w > 0 ? workspace_ : g().screen();
        it->second = {std::round(area.cx() - width * .5f), std::round(area.y + std::max(10.f, (area.h - height) * .3f)), width, height};
    }
    return it->second;
}
std::optional<Form> AppShell::dialog(const char *key, const char *title, bool &open, float width, float height) {
    auto &rect = dialogRect(key, width, height > 0 ? height : 160);
    if(!g().beginWindow(key, title, rect, &open, height > 0 ? 0u : unsigned(gui::WindowNoResize)))return std::nullopt;
    const Rect content = g().windowContent();
    auto &scroll = dialogScroll_[key];
    const float contentHeight = dialogContent_[key];
    const auto origin = g().beginScroll("body", content, contentHeight, scroll);
    const float bar = contentHeight > content.h + .5f ? 10.f : 0.f;
    return Form(g(), {origin.x + 12, origin.y + 10, content.w - 24 - bar, 100000});
}
void AppShell::endDialog(const char *key, std::optional<Form> &form, float height) {
    if(form) {
        const float used = form->used() + 18;
        auto &stored = dialogContent_[key];
        if(std::abs(stored - used) > .5f) {stored = used;g().requestRedraw(0);}
        g().endScroll();
        if(height <= 0) {
            auto &rect = dialogRects_[key];
            rect.h = std::min(used + 24, std::max(120.f, g().height() - 40));
            rect.y = std::clamp(rect.y, 20.f, std::max(20.f, g().height() - rect.h - 20.f));
        }
    }
    g().endWindow();
}

// ---------------------------------------------------------------- project flows
void AppShell::saveProjectAs() {
    requestFile(FileDialogKind::ProjectSave, [this](const std::filesystem::path &path) {
        try {saveTo(path);status_ = "Project saved.";} catch(const std::exception &e) {status_ = e.what();}
    });
}
void AppShell::openProject() {
    requestFile(FileDialogKind::ProjectOpen, [this](const std::filesystem::path &path) {requestProjectAction(ProjectAction::Open, path);});
}
void AppShell::collectResources() {
    if(exportFuture_.valid())return;
    requestFile(FileDialogKind::Folder, [this](const std::filesystem::path &parent) {
        try {
            capturePluginStates();
            auto snapshot = document_;
            auto root = base_;
            auto folder = parent / ("Centweave-" + newId().substr(0, 8));
            auto message = std::string(L("Collected project: "));
            exportCancel_ = false;
            collectingResources_ = true;
            exportFuture_ = std::async(std::launch::async, [this, snapshot = std::move(snapshot), root, folder, message] {
                try {
                    return message + pathToUtf8(collectProject(snapshot, folder, root, &exportCancel_));
                } catch(const std::exception &e) {
                    return std::string(e.what());
                }
            });
            status_ = L("Collecting resources in background...");
        } catch(const std::exception &e) {
            status_ = e.what();
        }
    });
}
void AppShell::startExport(const std::filesystem::path &path) {
    if(exportFuture_.valid())return;
    try {
        constexpr int rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
        capturePluginStates();
        exportCancel_ = false;
        auto snapshot = document_;
        auto root = base_;
        ExportOptions options{rates[std::clamp(exportRateIndex_, 0, 5)], exportTailSeconds_,
                              static_cast<WavEncoding>(exportEncodingIndex_), exportAutomaticTail_, exportSilenceDb_, exportSilenceSeconds_, &pluginMainTasks_};
        options.workerExecutable = pluginWorkerExecutable();
        options.mastering = exportMastering_;
        if(exportEncodingIndex_ == 0)options.mastering.dither = ExportDither::None;
        exportMasteringReport_ = {};
        exportMidiReport_ = {};
        options.masteringReport = &exportMasteringReport_;
        options.midiReport = &exportMidiReport_;
        options.audibleMidiPreRoll = exportAudibleMidiPreRoll_;
        exportFuture_ = std::async(std::launch::async, [this, snapshot = std::move(snapshot), root, path, options] {
            try {
                const bool limitReached = exportProject(snapshot, root, path, &exportCancel_, options);
                return std::string(limitReached ? "Export completed; tail reached 120s limit and may be truncated." : "Export completed.");
            } catch(const std::exception &e) {
                return std::string(e.what());
            }
        });
        status_ = "Exporting in background...";
        exportSettingsOpen_ = false;
    } catch(const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::pollExport() {
    if(!exportFuture_.valid() || exportFuture_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)return;
    status_ = exportFuture_.get();
    if(partStretchJob_){
        const auto job=std::move(*partStretchJob_);partStretchJob_.reset();collectingResources_=false;
        if(status_=="Audio stretch completed." && exportCancel_.load()){
            std::error_code error;std::filesystem::remove(job.output,error);status_="Audio stretch cancelled";return;
        }
        if(status_!="Audio stretch completed.")return;
        if(document_!=*job.snapshot){status_=std::string(L("Project changed; stretched audio retained:"))+" "+pathToUtf8(job.output);return;}
        try{
            auto result=applyStretchedPart(document_,job.clipId,job.beats,job.output);
            stop();keyboardOff();const auto before=document_;document_=std::move(result);
            clipSelection_=document_.clips.back().id;selectChannel(document_.channels.size()-1);partStretchRatio_=1;
            changed(before);status_="Stretched audio part added; original part muted.";
        }catch(const std::exception &e){status_=e.what();}
        return;
    }
    if(!collectingResources_){
        appendMasteringResult();
        if(exportMidiReport_.completed){
            char message[512];std::snprintf(message,sizeof(message),L("MIDI exported: %zu ports, %zu peak voices, maximum pitch error %.3f cents."),exportMidiReport_.ports,exportMidiReport_.peakVoices,exportMidiReport_.maximumPitchErrorCents);status_=message;
            if(exportMidiReport_.ports>1){status_+=" ";status_+=L("Map MIDI ports separately in the receiving software.");}
            if(exportMidiReport_.sourceChannelsPreserved){status_+=" ";status_+=L("Source channels preserved. Route each MIDI port separately.");}
            if(exportMidiReport_.nativePresetsOmitted){status_+=" ";status_+=L("MIDI excludes native plugin presets and parameters; configure the receiving instrument.");}
            if(exportMidiReport_.expandedPreRollClips){status_+=" ";status_+=L("MIDI includes audible source pre-roll.");}
        }else if(exportMidiReport_.preRoll){
            exportSettingsOpen_=true;
        }
    }
    collectingResources_ = false;
}
void AppShell::startPartStretch(const std::string &id,double beats){
    if(exportFuture_.valid() || recorder_ || midiTake_ || pluginTake_)return;
    try{
        if(!canStretchPart(document_,id))throw std::invalid_argument("Select an unmuted sampler part and leave a free instrument track");
        stop();keyboardOff();capturePluginStates();
        auto directory=user_/"media"/"stretched";std::filesystem::create_directories(directory);
        const auto path=directory/pathFromUtf8("stretch-"+newId()+".wav");
        auto snapshot=std::make_shared<const Document>(document_);
        partStretchJob_=PartStretchJob{snapshot,id,beats,path};exportCancel_=false;partStretchProgress_=0;exportMasteringReport_={};collectingResources_=false;
        const auto root=base_;
        exportFuture_=std::async(std::launch::async,[this,snapshot,id,beats,root,path]{
            try{renderStretchedPart(*snapshot,id,beats,root,path,&exportCancel_,&partStretchProgress_);return std::string("Audio stretch completed.");}
            catch(const std::exception &e){return std::string(e.what());}
        });
        status_="Stretching audio in background...";
    }catch(const std::exception &e){partStretchJob_.reset();status_=e.what();}
}
void AppShell::exportPanel() {
    auto f = dialog("export", L("Export"), exportSettingsOpen_, 470);
    if(f) {
        f->heading(L("Export"));
        f->combo(L("Sample rate"), exportRateIndex_, {"44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz", "176400 Hz", "192000 Hz"});
        f->combo(L("WAV encoding"), exportEncodingIndex_, {"32-bit float", "16-bit PCM", "24-bit PCM"});
        f->checkbox(L("Automatic release tail"), exportAutomaticTail_);
        if(exportAutomaticTail_)f->dim(L("Automatic tail window may increase for delays/plugins; up to 120 seconds."));
        f->number(L(exportAutomaticTail_ ? "Minimum tail seconds" : "Tail seconds"), exportTailSeconds_, 0, 120, .1, "%.2f", "s");
        if(exportAutomaticTail_) {
            f->number(L("Silence threshold (dBFS)"), exportSilenceDb_, -144, -20, 1, "%.1f");
            f->number(L("Minimum silence window (s)"), exportSilenceSeconds_, .05, 120, .05, "%.2f");
        }
        f->dim(L("PCM clips peaks above 0 dBFS. Encoding applies to WAV only."));
        f->separator();
        exportMasteringControls(*f);
        f->dim(L("MIDI may use multiple device ports for independent microtones; the receiver must preserve port routing."));
        f->checkbox(L("Include audible pre-roll in MIDI"),exportAudibleMidiPreRoll_);
        if(exportAudibleMidiPreRoll_)f->dim(L("Includes trimmed notes and controls when needed. May add a lead-in before the arrangement."));
        if(!exportFuture_.valid() && exportMidiReport_.completed){
            f->heading(L("Last MIDI export"));
            f->valueRow(L("MIDI ports"),std::to_string(exportMidiReport_.ports));
            if(exportMidiReport_.sourceChannelsPreserved)f->dim(L("Source channels preserved. Route each MIDI port separately."));
            if(exportMidiReport_.nativePresetsOmitted)f->dim(L("MIDI excludes native plugin presets and parameters; configure the receiving instrument."));
            char error[64];std::snprintf(error,sizeof(error),"%.4f cents",exportMidiReport_.maximumPitchErrorCents);
            f->valueRow(L("Maximum encoded pitch error"),error);
        }else if(!exportFuture_.valid() && exportMidiReport_.preRoll){
            const auto &issue=*exportMidiReport_.preRoll;
            f->wrapped(L(issue.opaqueSysEx?"SysEx history requires pre-roll.":"Program order requires pre-roll."),g().theme().red);
            f->wrapped(issue.patternName+" / "+issue.trackName,g().theme().textDim);
            char position[192];
            std::snprintf(position,sizeof(position),L("Source beat %.4g, arrangement beat %.4g, MIDI channel %u, repeat %u."),
                issue.sourceBeat,issue.arrangementBeat,issue.midiChannel+1,issue.cycle+1);
            f->dim(position);
            const auto clip=std::find_if(document_.clips.begin(),document_.clips.end(),[&](const auto &item){return item.id==issue.clipId;});
            if(clip!=document_.clips.end() && f->smallButton(L("Show affected clip"))){
                clipSelection_=clip->id;playlistFirstBeat_=float(clip->start.value());
                exportSettingsOpen_=false;showPlaylist();
            }
        }
        f->spacing(4);
        f->pushDisabled(exportFuture_.valid());
        if(f->button(L("Choose output..."), gui::ButtonStyle::Accent))
            requestFile(FileDialogKind::ExportFile, [this](const std::filesystem::path &path) {startExport(path);});
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Cancel")))exportSettingsOpen_ = false;
    }
    endDialog("export", f);
}
void AppShell::projectGuardPanel() {
    if(pendingProjectPopup_ && pendingProjectAction_ == ProjectAction::None)pendingProjectPopup_ = false;
    if(!pendingProjectPopup_)return;
    bool open = true;
    if(g().beginModal("unsaved", L("Save changes?"), 440, 150, &open)) {
        const Rect c = g().windowContent().shrink(14, 12);
        g().icon({c.x, c.y, 22, 22}, Icon::Warning, g().theme().accent);
        g().textWrapped({c.x + 32, c.y + 2, c.w - 32, 40}, L("Save the current project before continuing?"));
        gui::Row row({c.x, c.bottom() - 26, c.w, 26});
        try {
            if(g().button(L("Save"), row.next(90), gui::ButtonStyle::Accent))resolveProjectAction(SaveChoice::Save);
            if(g().button(L("Discard changes"), row.next(130)))resolveProjectAction(SaveChoice::Discard);
            if(g().button(L("Cancel"), row.fromRight(90)))resolveProjectAction(SaveChoice::Cancel);
        } catch(const std::exception &e) {status_ = e.what();}
    }
    g().endModal();
    if(!open)resolveProjectAction(SaveChoice::Cancel);
}
void AppShell::aboutPanel() {
    auto f = dialog("about", L("About Centweave"), about_, 640, 560);
    if(f) {
        const Rect logo = f->row(40);
        g().label({logo.x, logo.y, logo.w, 26}, "CENTWEAVE  \xc2\xb7  \xe9\x9f\xb3\xe7\xbb\x87", g().theme().accent, 20);
        g().label({logo.x, logo.y + 24, logo.w, 16}, L("Centweave - Beyond the Twelve Notes."), g().theme().textDim);
        f->text("Copyright (c) 2026 BingAlpha");
        f->wrapped(L("Centweave original application code is licensed under MIT. Third-party components retain their own licenses."));
        f->wrapped(L("Thanks to BioHazard for MusicBoxDesigner, providing design references and reusable technical resources."));
        f->text("Copyright (c) 2023 BioHazard (MIT)");
        f->wrapped("Upright Piano KW: FreePats / CC0. SDL: zlib; stb_truetype / JSON / miniz: MIT; miniaudio: MIT-0; FluidSynth / libsndfile: LGPL. See THIRD_PARTY_NOTICES.md and LICENSES for full texts.");
        if(!licenseTexts_.empty()) {
            std::vector<std::string> names;
            for(const auto &license : licenseTexts_)names.push_back(license.first);
            f->combo(L("License"), licenseIndex_, names);
            licenseIndex_ = std::clamp(licenseIndex_, 0, int(licenseTexts_.size()) - 1);
            const Rect box = f->row(260);
            g().inset(box);
            const auto &text = licenseTexts_[std::size_t(licenseIndex_)].second;
            const float h = g().wrappedHeight(box.w - 26, text, g().theme().smallFont);
            const auto origin = g().beginScroll("license", box.shrink(1), h + 12, licenseScroll_);
            g().textWrapped({origin.x + 8, origin.y + 6, box.w - 26, 0}, text, g().theme().fieldText, g().theme().smallFont);
            g().endScroll();
        }
    }
    endDialog("about", f, 560);
}

// ---------------------------------------------------------------- menu bar
void AppShell::menuBar(Rect r) {
    const auto &t = g().theme();
    g().dl().gradient(r, t.toolbarBottom, darken(t.toolbarBottom, .15f));
    g().dl().hline(r.x, r.right(), r.bottom() - 1, t.toolbarLine);
    g().label({r.x + 10, r.y, 90, r.h}, "CENTWEAVE", t.accent, t.smallFont);
    float x = r.x + 92;
    auto top = [&](const char *key, const char *label) {
        const float w = std::max(46.f, g().font().measure(label, t.smallFont) + 18);
        const Rect item{x, r.y + 1, w, r.h - 2};
        x += w;
        const bool open = g().menuBarItem(key, label, item);
        return open && g().beginPopup(key, item, 250);
    };
    const bool busy = recorder_ || midiTake_ || exportFuture_.valid();
    if(top("file", L("FILE"))) {
        if(g().menuItem(L("New empty"), "Ctrl+N", false, true, Icon::New))requestProjectAction(ProjectAction::New);
        if(g().menuItem(L("Open .cwv"), "Ctrl+O", false, true, Icon::Open))openProject();
        if(g().menuItem(L("Load demo")))requestProjectAction(ProjectAction::Demo);
        g().menuSeparator();
        if(g().menuItem(L("Save .cwv"), "Ctrl+S", false, true, Icon::Save)) {
            if(savedDocument_ && !projectPath_.empty() && std::filesystem::exists(pathFromUtf8(projectPath_))) {
                try {saveTo(pathFromUtf8(projectPath_));status_ = "Project saved.";} catch(const std::exception &e) {status_ = e.what();}
            } else saveProjectAs();
        }
        if(g().menuItem(L("Save as..."), "Ctrl+Shift+S"))saveProjectAs();
        g().menuSeparator();
        if(g().menuItem(L("Export"), "Ctrl+R", false, !exportFuture_.valid(), Icon::Export))exportSettingsOpen_ = true;
        if(exportFuture_.valid() && g().menuItem(L(collectingResources_ ? "Cancel collection" : "Cancel export")))exportCancel_ = true;
        g().menuSeparator();
        if(g().menuItem(L("Project resources...")))  {resourceOpen_ = true;refreshResources();}
        if(g().menuItem(L("Collect resources..."), {}, false, !exportFuture_.valid()))collectResources();
        if(g().menuItem(L("Recover recordings..."), {}, false, true, Icon::Recovery)) {recordingRecoveryOpen_ = true;refreshRecordingRecovery();}
        g().menuSeparator();
        if(g().menuItem(L("Exit")))requestClose();
        g().endPopup();
    }
    if(top("edit", L("EDIT"))) {
        if(g().menuItem(L("Undo"), "Ctrl+Z", false, !busy, Icon::Undo))restoreHistory(false);
        if(g().menuItem(L("Redo"), "Ctrl+Shift+Z", false, !busy, Icon::Redo))restoreHistory(true);
        g().menuSeparator();
        if(g().menuItem(L("Quantize selected"), "Ctrl+Q", false, true, Icon::Quantize))openQuantize();
        if(g().menuItem(L("Transpose selected"), {}, false, true, Icon::Transpose)) {transposeSemitones_ = 0;transposeCents_ = 0;transposeOpen_ = true;}
        if(g().menuItem(L("Adjust selected velocity"), {}, false, true, Icon::Velocity)) {velocityAdjustMode_ = 0;velocityAdjustPercent_ = 75;velocityAdjustOpen_ = true;}
        if(g().menuItem(L("Transform selected time"), {}, false, true, Icon::TimeStretch))noteTimeOpen_ = true;
        if(g().menuItem(L("Repeat selected"), "Ctrl+D", false, true, Icon::Duplicate))duplicateSelectedNotes();
        if(g().menuItem(L("Note expression curves"), {}, false, selectedNote() != nullptr, Icon::Expression))expressionEditorOpen_ = true;
        if(g().menuItem(L("MIDI event editor"), {}, midiEventsOpen_, !busy, Icon::Midi))midiEventsOpen_=!midiEventsOpen_;
        g().endPopup();
    }
    if(top("add", L("ADD"))) {
        const bool full = document_.channels.size() >= 32 || busy;
        if(g().menuItem(L("Add SF2"), {}, false, !full, Icon::SoundFont))addChannel("sf2");
        if(g().menuItem(L("Add sampler"), {}, false, !full, Icon::AudioFile))addChannel("sampler");
        if(g().menuItem("RasterTone", {}, false, !full, Icon::Synth))addChannel("raster");
        if(g().menuItem(L("Add plugin"), {}, false, !full, Icon::Plugin))addPlugin();
        if(g().menuItem(L("VST3 folder"), {}, false, !full, Icon::Folder))
            requestFile(FileDialogKind::Folder, [this](const std::filesystem::path &path) {
                try {
                    if(path.extension() != ".vst3")throw std::runtime_error("Choose the .vst3 bundle folder");
                    addPluginFromPath(path);
                } catch(const std::exception &e) {status_ = e.what();}
            });
        g().menuSeparator();
        if(g().menuItem(L("Import audio clip"), {}, false, !full, Icon::Wave))
            requestFile(FileDialogKind::AudioFile, [this](const std::filesystem::path &file) {
                try {importAudioClip(file, seekBeat_, 0);showPlaylist();} catch(const std::exception &e) {status_ = e.what();}
            });
        if(g().menuItem(L("Add insert"), {}, false, document_.mixer.size() < 33, Icon::Mixer)) {
            stop();
            const auto before = document_;
            document_.mixer.push_back(MixerStrip{});
            changed(before);
        }
        g().endPopup();
    }
    if(top("patterns", L("PATTERNS"))) {
        g().menuLabel(document_.channels[channelIndex_].name);
        for(std::size_t i = 0; i < document_.patterns.size(); ++i) {
            const bool used = std::any_of(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {
                return c.patternId == document_.patterns[i].id && (c.channelId.empty() || c.channelId == document_.channels[channelIndex_].id);
            });
            if(!used)continue;
            gui::Gui::Scope scope(g(), std::uint64_t(i));
            if(g().menuItem(document_.patterns[i].name, {}, i == patternIndex_, true, Icon::PianoRoll)) {
                patternIndex_ = i;selected_.clear();noteSelection_.clear();showPianoRoll();
            }
        }
        g().endPopup();
    }
    if(top("view", L("VIEW"))) {
        if(g().menuItem(L("Playlist"), "F5", playlistWin_.open, true))playlistWin_.open ? (void)(playlistWin_.open = false) : showPlaylist();
        if(g().menuItem(L("Channel rack"), "F6", rackWin_.open, true))rackWin_.open = !rackWin_.open;
        if(g().menuItem(L("Piano roll"), "F7", rollWin_.open, true))rollWin_.open ? (void)(rollWin_.open = false) : showPianoRoll();
        if(g().menuItem(L("Browser"), "F8", browserVisible_, true))browserVisible_ = !browserVisible_;
        if(g().menuItem(L("Mixer"), "F9", mixerWin_.open, true))mixerWin_.open = !mixerWin_.open;
        if(g().menuItem(L("Reset window layout")))layoutWindows(true);
        g().menuSeparator();
        if(g().menuItem(L("Automation"), {}, automationVisible_))automationVisible_ = !automationVisible_;
        if(g().menuItem(L("Tempo map"), {}, tempoOpen_)) {tempoEditBeat_=seekBeat_;tempoEdit_ = TempoMap(document_).bpmAt(tempoEditBeat_);tempoOpen_ = !tempoOpen_;}
        g().menuSeparator();
        if(g().menuItem(L("Frequency view"), {}, frequency_))frequency_ = !frequency_;
        if(g().menuItem(L("Note labels"), {}, showNoteLabels_))showNoteLabels_ = !showNoteLabels_;
        if(g().menuItem(L("Use flats"), {}, flatNames_))flatNames_ = !flatNames_;
        if(g().menuItem(L("Harmonics"), {}, harmonics_))harmonics_ = !harmonics_;
        g().endPopup();
    }
    if(top("options", L("OPTIONS"))) {
        if(g().menuItem(L("Audio settings"), {}, false, true, Icon::Speaker))openAudioSettings();
        if(g().menuItem(L("MIDI input"), {}, false, true, Icon::Midi))openMidiPanel();
        g().menuSeparator();
        if(g().beginMenu(L("Language"))) {
            if(g().menuItem("\xe4\xb8\xad\xe6\x96\x87", {}, language_ == Language::Chinese)) {language_ = Language::Chinese;savePreferences();}
            if(g().menuItem("English", {}, language_ == Language::English)) {language_ = Language::English;savePreferences();}
            g().endMenu();
        }
        if(g().beginMenu(L("Theme"))) {
            if(g().menuItem(L("Dark workspace"), {}, !light_)) {light_ = false;applyTheme();savePreferences();}
            if(g().menuItem(L("Light workspace"), {}, light_)) {light_ = true;applyTheme();savePreferences();}
            g().endMenu();
        }
        g().menuSeparator();
        if(g().menuItem(L("Metronome"), {}, metronome_, true, Icon::Metronome)) {metronome_ = !metronome_;engine_.setMetronome(metronome_);}
        if(g().menuItem(L("Loop"), {}, loop_ || loopRangeActivation_, !pluginTake_ && !recorder_, Icon::Loop)) toggleLoop();
        if(g().menuItem(L("Time snap"), {}, document_.timeSnap))document_.timeSnap = !document_.timeSnap;
        if(g().menuItem(L("Pitch snap"), {}, document_.pitchSnap))document_.pitchSnap = !document_.pitchSnap;
        g().endPopup();
    }
    if(top("tools", L("TOOLS"))) {
        if(g().menuItem(L("Record audio"), {}, false, true, Icon::Microphone))openRecording();
        if(g().menuItem(L("Take Comping"), {}, false, true, Icon::Wave))compOpen_=true;
        if(g().menuItem(L("Input monitoring..."), {}, false, true, Icon::Headphones))inputPanelOpen_ = true;
        if(g().menuItem(L("Latency calibration"), {}, false, !recorder_, Icon::Tempo))latencyPanelOpen_ = true;
        g().menuSeparator();
        if(g().menuItem(L("Tuning scale"), {}, false, true, Icon::Tuning))tuningOpen_ = true;
        if(g().menuItem(L("Spectrum analysis"), {}, false, true, Icon::Spectrum)) {
            spectrumOpen_ = true;
            if(document_.channels[channelIndex_].kind == "sampler")spectrumPath_ = sf2Path();
        }
        if(g().menuItem(L("Reverb / lookahead limiter..."), {}, false, true, Icon::Effects))builtinEffectsOpen_ = true;
        g().endPopup();
    }
    if(top("help", L("HELP"))) {
        if(g().menuItem(L("About"), {}, false, true, Icon::Info))about_ = true;
        g().menuSeparator();
        g().menuLabel(L("Space play/stop | F5-F9 windows | Ctrl+S save"));
        g().endPopup();
    }
    // Project name at the right, FL style.
    auto name = pathToUtf8(pathFromUtf8(projectPath_).filename());
    if(name.empty())name = "Untitled.cwv";
    if(hasUnsavedChanges())name += "  *";
    const float nameLeft=std::max(x+12,r.right()-330);
    if(nameLeft<r.right()-10)g().label({nameLeft,r.y,r.right()-10-nameLeft,r.h}, name, hasUnsavedChanges() ? t.accent : t.textDim, t.smallFont, gui::Align::Right);
}

// ---------------------------------------------------------------- toolbar
std::string AppShell::toolbarMessage() const {
    if(!g_->hintText().empty())return g_->hintText();
    if(playbackCompileTicket_ || engine_.playbackUpdatePending())return L("Preparing playback update...");
    return L(status_.c_str());
}
void AppShell::toolbar(Rect r) {
    const auto &t = g().theme();
    g().dl().gradient(r, t.toolbarTop, t.toolbarBottom);
    g().dl().hline(r.x, r.right(), r.bottom() - 1, t.toolbarLine);
    float x = r.x + 6;
    const bool compact=r.w<1280;
    const float y = r.y + 6, h = 42;
    const float auxiliaryY=compact?r.y+56:y;
    // Hint panel: shows what the hovered control does, or the latest status.
    const Rect hintBox{x, compact?auxiliaryY:y, compact?std::clamp(r.w-378,80.f,460.f):236.f, h};
    g().inset(hintBox);
    {
        const auto message = toolbarMessage();
        const auto lines = g().font().wrap(message, t.smallFont, hintBox.w - 12);
        float ly = hintBox.y + 4;
        for(std::size_t i = 0; i < lines.size() && i < 2; ++i) {
            std::string line(lines[i]);
            if(i == 1 && lines.size() > 2)line = g().font().ellipsize(line + " ...", t.smallFont, hintBox.w - 12);
            g().text(hintBox.x + 6, ly, line, i == 0 && !g().hintText().empty() ? t.textBright : t.hintText, t.smallFont);
            ly += float(g().font().lineHeight(t.smallFont));
        }
    }
    if(!compact)x += hintBox.w + 10;
    // Transport.
    const float tb = h;
    if(g().iconButton("play", playing_ ? Icon::Stop : Icon::Play, {x, y, tb, tb}, playing_, L(playing_ ? "Stop and return" : "Play"), true, t.green)) {
        try {if(midiTake_)finishMidiRecording(true);else toggleTransport();} catch(const std::exception &e) {status_ = e.what();}
    }
    x += tb + 2;
    if(g().iconButton("stop", Icon::Stop, {x, y, tb, tb}, false, L("Stop"))) {
        stopAtPlaybackAnchor();
    }
    x += tb + 2;
    const bool recording = recorder_ || midiTake_;
    if(g().iconButton("record", Icon::Record, {x, y, tb, tb}, recording, L("Record audio"), true, t.red)) {
        if(recorder_)finishRecording();
        else openRecording();
    }
    x += tb + 8;
    {
        const bool loop = loop_ || loopRangeActivation_;
        if(g().iconButton("loop", Icon::Loop, {x, y + 4, 26, 26}, loop, L("Loop"), !pluginTake_ && !recorder_)) toggleLoop();
        x += 28;
        if(g().iconButton("metronome", Icon::Metronome, {x, y + 4, 26, 26}, metronome_, L("Metronome"))) {metronome_ = !metronome_;engine_.setMetronome(metronome_);}
        x += 34;
    }
    // Tempo LCD: drag vertically to change, double-click resets to 120.
    {
        const Rect tempo{x, y, 92, h};
        g().lcd(tempo, printf1("%.3f", document_.bpm), t.accent, "BPM");
        double bpm = document_.bpm;
        if(!recordingOwnsTimeline() && g().dragNumber("tempo", tempo, bpm, 10, 1000, g().shift() ? .01 : .1, 120))
            document_.bpm = std::round(bpm * 1000) / 1000;
        if(g().hoverable(tempo))g().hint(L("Tempo (BPM): drag up/down, Shift for fine, double-click resets"));
        x += tempo.w + 6;
    }
    // Song position: bar : beat : tick plus clock time.
    {
        const double beat = playbackBeat();
        const double seconds = TempoMap(playing_ || paused_?renderedTimeline():document_).secondsAt(beat);
        const auto meter = meterAt(document_, beat);
        const double inBar = beat - meter.barStart;
        const double beatLength = 4. / meter.denominator;
        const int beatIndex = int(std::floor(inBar / beatLength + 1e-9));
        const int tick = int(std::floor((inBar - beatIndex * beatLength) / beatLength * 96 + 1e-6));
        char text[48];
        std::snprintf(text, sizeof(text), "%d:%02d:%02d", meter.bar, beatIndex + 1, std::clamp(tick, 0, 95));
        const Rect position{x, y, 118, h};
        g().lcd(position, text, 0, "B:S:T");
        char clock[32];
        std::snprintf(clock, sizeof(clock), "%02d:%02d.%03d", int(seconds) / 60, int(seconds) % 60, int(seconds * 1000) % 1000);
        if(g().hoverable(position))g().hint(std::string(L("Song position")) + "  " + clock);
        x += position.w + 6;
        // Time signature and A4 reference.
        const auto current = meterAt(document_, seekBeat_);
        char meterTitle[24];
        std::snprintf(meterTitle, sizeof(meterTitle), "%d/%d", current.numerator, current.denominator);
        const Rect meterBox{x, y, 52, 20};
        if(g().button(std::string(meterTitle) + "##meter", meterBox, gui::ButtonStyle::Normal, true, L("Time signature"))) {
            meterNumerator_ = current.numerator;meterDenominator_ = current.denominator;
            g().openPopup("meter-popup");
        }
        if(g().beginPopup("meter-popup", meterBox, 230, 118)) {
            const Rect c = g().popupContent().shrink(6);
            g().label({c.x, c.y, c.w, 18}, L("Time signature"), t.accent);
            g().label({c.x, c.y + 24, 100, 22}, L("Numerator"));
            g().integer("numerator", {c.x + 110, c.y + 24, 100, 22}, meterNumerator_, 1, 32);
            g().label({c.x, c.y + 50, 100, 22}, L("Denominator"));
            static const std::string denominators[] = {"1", "2", "4", "8", "16", "32", "64"};
            int index = 0;
            for(int value = meterDenominator_; value > 1; value /= 2)++index;
            if(g().combo("denominator", {c.x + 110, c.y + 50, 100, 22}, index, std::span<const std::string>(denominators)))meterDenominator_ = 1 << index;
            if(g().button(L("Apply at cursor"), {c.x, c.y + 80, c.w, 24}, gui::ButtonStyle::Accent)) {
                auto marker = std::find_if(document_.markers.begin(), document_.markers.end(), [&](auto &m) {
                    return m.type == "meter" && std::abs(m.at.value() - seekBeat_) < 1e-9;
                });
                if(marker == document_.markers.end()) {
                    document_.markers.push_back({newId(), "meter", "", Beat::fromDouble(seekBeat_)});
                    marker = document_.markers.end() - 1;
                }
                marker->numerator = meterNumerator_;marker->denominator = meterDenominator_;marker->grouping.clear();
                g().closePopup();
            }
            g().endPopup();
        }
        g().label({x, y + 22, 52, h - 22}, clock, t.textDim, 9, gui::Align::Center);
        x += 58;
        g().label({x, y, 70, 14}, L("A4 Hz"), t.textDim, 10);
        g().number("a4", {x, y + 15, 70, h - 15}, document_.referenceHz, 20, 2000, .1, "%.2f");
        x += 76;
    }
    // Master volume knob.
    {
        double gain = document_.masterGain;
        const Rect knob{x, y, h, h};
        if(g().knob("master-volume", knob, gain, 0, 1, .7, L("Master gain"))) {
            if(!mixBefore_)mixBefore_ = document_;
            document_.masterGain = gain;mixEdited_ = true;
        }
        x += h + 6;
    }
    // Undo / redo / save.
    {
        const bool busy = recorder_ || midiTake_;
        if(g().iconButton("undo", Icon::Undo, {x, y + 4, 26, 26}, false, L("Undo"), !busy))restoreHistory(false);
        x += 28;
        if(g().iconButton("redo", Icon::Redo, {x, y + 4, 26, 26}, false, L("Redo"), !busy))restoreHistory(true);
        x += 28;
        if(g().iconButton("save", Icon::Save, {x, y + 4, 26, 26}, hasUnsavedChanges(), L("Save .cwv"), true, t.accent)) {
            if(savedDocument_ && !projectPath_.empty() && std::filesystem::exists(pathFromUtf8(projectPath_))) {
                try {saveTo(pathFromUtf8(projectPath_));status_ = "Project saved.";} catch(const std::exception &e) {status_ = e.what();}
            } else saveProjectAs();
        }
        x += 36;
    }
    // Right side: window toggles, output meter, device.
    // Narrow windows keep the primary transport/editing controls on row one;
    // feedback and window navigation occupy row two without overlapping hits.
    float right = r.right() - 8;
    {
        const float peak = engine_.peak();
        const Rect meter{right - 92, auxiliaryY + 3, 92, 12};
        g().meter(meter, peak, peak, false);
        std::string device = device_ ? printf1("%.0f Hz", device_->sampleRate()) + " / " + std::to_string(device_->period()) : std::string(L("No audio device"));
        g().label({right - 140, auxiliaryY + 18, 140, 14}, device, t.textDim, 10, gui::Align::Right);
        std::string tuning = document_.tuning.mode == "edo" ? std::to_string(document_.edo) + " EDO" : document_.tuning.name;
        g().label({right - 140, auxiliaryY + 30, 140, 14}, tuning, t.textDim, 10, gui::Align::Right);
        right -= 150;
    }
    struct Toggle {const char *key;Icon icon;const char *hint;bool on;int action;};
    const Toggle toggles[] = {
        {"win-mixer", Icon::Mixer, "Mixer (F9)", mixerWin_.open, 4},
        {"win-browser", Icon::Browser, "Browser (F8)", browserVisible_, 3},
        {"win-roll", Icon::PianoRoll, "Piano roll (F7)", rollWin_.open, 2},
        {"win-rack", Icon::ChannelRack, "Channel rack (F6)", rackWin_.open, 1},
        {"win-playlist", Icon::Playlist, "Playlist (F5)", playlistWin_.open, 0},
    };
    for(const auto &toggle : toggles) {
        right -= 32;
        if(g().iconButton(toggle.key, toggle.icon, {right, auxiliaryY + 2, 30, 30}, toggle.on, L(toggle.hint))) {
            switch(toggle.action) {
            case 0: if(playlistWin_.open && g().isWindowFront("playlist"))playlistWin_.open = false;else showPlaylist();break;
            case 1: rackWin_.open = !rackWin_.open;if(rackWin_.open)g().bringToFront("rack");break;
            case 2: if(rollWin_.open && g().isWindowFront("roll"))rollWin_.open = false;else showPianoRoll();break;
            case 3: browserVisible_ = !browserVisible_;break;
            default: mixerWin_.open = !mixerWin_.open;if(mixerWin_.open)g().bringToFront("mixer");break;
            }
        }
    }
    if(midiInput_)g().icon({right - 26, auxiliaryY + 9, 18, 18}, Icon::Midi, t.green);
}

// ---------------------------------------------------------------- status bar
void AppShell::statusBar(Rect r) {
    const auto &t = g().theme();
    g().dl().gradient(r, t.toolbarBottom, darken(t.toolbarBottom, .1f));
    g().dl().hline(r.x, r.right(), r.y, t.toolbarLine);
    gui::Row row(r.shrink(8, 2), 10);
    const auto &pattern = document_.patterns[patternIndex_];
    char stats[128];
    std::snprintf(stats, sizeof(stats), "%zu %s  |  %zu %s", pattern.notes.size(), L("notes"), document_.channels.size(), L("channels"));
    g().label(row.fromRight(220), stats, t.textDim, t.smallFont, gui::Align::Right);
    if(pluginFailure_) {
        const bool nativeFailure=nativeMidiFailure_;
        if(g().button(L(nativeFailure?"Retry playback":"Reload plugins"), row.next(110), gui::ButtonStyle::Danger, !recorder_ && !midiTake_ && !exportFuture_.valid(),
                      L(nativeFailure?"Playback failed. Repair the events and retry.":"Plugin failed. Project retained using the last captured plugin state; uncaptured edits may be lost.")))
            reloadPlugins();
        g().label(row.next(240), L(nativeFailure?"Playback stopped; edit MIDI events or retry.":"Uncaptured plugin edits may be lost"), t.accent, t.smallFont);
    }
    if(exportFuture_.valid()) {
        g().icon({row.x, r.y + 4, 14, 14}, Icon::Export, t.accent);
        row.next(16);
    }
    const std::string message = (playbackCompileTicket_ || engine_.playbackUpdatePending()) ? L("Preparing playback update...") : L(status_.c_str());
    const Rect text = row.rest();
    g().label(text, message, t.text, t.smallFont);
    if(!playbackCompileError_.empty() && g().hoverable(text))g().tooltip(playbackCompileError_);
}

// ---------------------------------------------------------------- shortcuts
void AppShell::shortcuts() {
    if(g().keyboardCaptured() || g().modalOpen())return;
    if(!recordingOpen_ || recorder_) {
        if(g().key(Key::Space, gui::ModNone, false)) {
            try {if(midiTake_)finishMidiRecording(true);else toggleTransport();} catch(const std::exception &e) {status_ = e.what();}
        }
    }
    if(g().key(Key::F5, gui::ModNone, false)) {if(playlistWin_.open && g().isWindowFront("playlist"))playlistWin_.open = false;else showPlaylist();}
    if(g().key(Key::F6, gui::ModNone, false)) {rackWin_.open = !rackWin_.open;if(rackWin_.open)g().bringToFront("rack");}
    if(g().key(Key::F7, gui::ModNone, false)) {if(rollWin_.open && g().isWindowFront("roll"))rollWin_.open = false;else showPianoRoll();}
    if(g().key(Key::F8, gui::ModNone, false))browserVisible_ = !browserVisible_;
    if(!recordingOpen_ && g().key(Key::F9, gui::ModNone, false)) {mixerWin_.open = !mixerWin_.open;if(mixerWin_.open)g().bringToFront("mixer");}
    if(midiTake_ || recordingOpen_)return;
    if(g().key(Key::S, gui::ModCtrl, false)) {
        if(savedDocument_ && !projectPath_.empty() && std::filesystem::exists(pathFromUtf8(projectPath_))) {
            try {saveTo(pathFromUtf8(projectPath_));status_ = "Project saved.";} catch(const std::exception &e) {status_ = e.what();}
        } else saveProjectAs();
    }
    if(g().key(Key::S, gui::ModCtrl | gui::ModShift, false))saveProjectAs();
    if(g().key(Key::O, gui::ModCtrl, false))openProject();
    if(g().key(Key::N, gui::ModCtrl, false))requestProjectAction(ProjectAction::New);
    if(g().key(Key::R, gui::ModCtrl, false) && !exportFuture_.valid())exportSettingsOpen_ = true;
}
} // namespace cw
