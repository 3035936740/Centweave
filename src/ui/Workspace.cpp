// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Workspace chrome: menu bar, transport toolbar, hint/status bars, floating
// window layout, shared dialog frame and project/export flows.
#include "ui/AppShell.h"
#include "core/Fjs.h"
#include "project/MidiTuningBundle.h"
#include "ui/ExampleProjects.h"
#include "ui/MuseScoreGeneral.h"
#include "gui/MenuAppearance.h"
#include "core/Paths.h"
#include "core/PatternEdit.h"
#include "core/PluginFormat.h"
#include "platform/Process.h"
#include "project/Export.h"
#include "project/MidiWireExport.h"
#include "project/ProjectIO.h"
#include "project/PartStretch.h"
#include <SDL3/SDL_misc.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <unistd.h>
#endif
namespace cw {
using gui::Icon;
using gui::Key;
using gui::Rect;
using gui::darken;
namespace {
void fitDialogPosition(Rect &r,float width,float height) {
    r.x=std::clamp(r.x,0.f,std::max(0.f,width-r.w));
    r.y=std::clamp(r.y,0.f,std::max(0.f,height-r.h));
}

void openProjectLink(gui::Gui &gui, const char *url) {
    if (!SDL_OpenURL(url)) gui.setClipboard(url);
}

std::optional<std::uint64_t> residentMemoryBytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if(K32GetProcessMemoryInfo(GetCurrentProcess(),&counters,sizeof(counters)))
        return counters.WorkingSetSize;
#elif defined(__APPLE__)
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count=MACH_TASK_BASIC_INFO_COUNT;
    if(task_info(mach_task_self(),MACH_TASK_BASIC_INFO,reinterpret_cast<task_info_t>(&info),&count)==KERN_SUCCESS)
        return info.resident_size;
#elif defined(__linux__)
    std::uint64_t total=0,resident=0;
    const auto pageSize=sysconf(_SC_PAGESIZE);
    std::ifstream sizes("/proc/self/statm");
    if(pageSize>0 && (sizes>>total>>resident))return resident*std::uint64_t(pageSize);
#endif
    return {};
}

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
        const float split = std::min(std::round(w.h * .69f), std::max(168.f, w.h - 184.f));
        const float rack = std::max(230.f, std::round(w.w * .208f));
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
        // A DPI increase can shrink the logical client even on the same 4K
        // framebuffer. Keep cached dialogs (including closed ones) reachable
        // without overriding a user's position on normal drag frames.
        if(lastWorkspace_.right()>w.right()+.5f || lastWorkspace_.bottom()>w.bottom()+.5f){
            for(auto &[key,rect]:dialogRects_)fitDialogPosition(rect,g().width(),g().height());
        }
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
    showPanel("playlist",playlistWin_.open);
}
void AppShell::showPianoRoll() {
    playlistVisible_ = false;
    showPanel("roll",rollWin_.open);
}
void AppShell::showPanel(std::string_view key,bool &open) {
    open=true;
    if(g_) {
        g().bringToFront(key);
        g().requestRedraw();
    }
}
void AppShell::togglePanel(std::string_view key,bool &open) {
    if(open && g().isWindowFront(key))open=false;
    else showPanel(key,open);
}
float AppShell::resizeSidePane(Rect area, std::string_view key, SidePaneWidth &state,
                              float automatic, float minimum, float maximum) {
    float width = std::clamp(state.preferred ? float(state.preferred) : automatic, minimum, maximum);
    const Rect handle{area.x + width - 4, area.y, 8, area.h};
    const auto grip = g().behavior(g().id(key), handle);
    if (grip.pressed) state.widthAtPress = width;
    if (grip.held || grip.released) {
        const float original = width;
        width = std::clamp(std::round(state.widthAtPress + g().mouse().x - g().pressPosition().x), minimum, maximum);
        if (width != original) state.preferred = int(width);
        if (grip.released && width != state.widthAtPress) savePreferences();
    }
    if (grip.hovered || grip.held) {
        g().setCursor(gui::Cursor::ResizeH);
        g().hint(L("Drag to resize the left pane"));
    }
    return width;
}
Rect &AppShell::dialogRect(const std::string &key, float width, float height) {
    auto [it, inserted] = dialogRects_.try_emplace(key);
    if(inserted || it->second.w <= 0) {
        const Rect area = workspace_.w > 0 ? workspace_ : g().screen();
        it->second = {std::round(area.cx() - width * .5f), std::round(area.y + std::max(10.f, (area.h - height) * .3f)), width, height};
        // The browser offsets the workspace. Keep the first opening of a large
        // panel (in particular the preview inspector and its transport) on screen.
        // Manual placement on subsequent frames is still up to the user.
        fitDialogPosition(it->second,g().width(),g().height());
    }
    return it->second;
}
std::optional<Form> AppShell::dialog(const char *key, const char *title, bool &open, float width, float height,
                                     gui::WindowTitleButton *titleButton) {
    auto &rect = dialogRect(key, width, height > 0 ? height : 160);
    if(!g().beginWindow(key, title, rect, &open, height > 0 ? 0u : unsigned(gui::WindowNoResize),
                       Icon::None, {220,120}, titleButton))return std::nullopt;
    const Rect content = g().windowContent();
    auto &scroll = dialogScroll_[key];
    const float contentHeight = dialogContent_[key];
    // Let the sound browser and license pane take the wheel before the dialog.
    constexpr std::string_view prefix="channel-settings/";
    const std::string_view panel=key;
    bool nested=false;
    if (panel.starts_with(prefix) && g().wheel().y!=0 && contentHeight>content.h+.5f) {
        const auto channel=std::ranges::find(document_.channels,panel.substr(prefix.size()),&Channel::id);
        if (channel!=document_.channels.end() && general::matches(*channel,base_)) {
            const auto page=channelSettingsWindows_.at(channel->id).generalPage;
            nested=page==0 || page==3;
        }
    }
    const auto origin = g().beginScroll("body", content, contentHeight, scroll,0,nullptr,!nested);
    const float bar = contentHeight > content.h + .5f ? 10.f : 0.f;
    return Form(g(), {origin.x + 12, origin.y + 10, content.w - 24 - bar, 100000});
}
void AppShell::endDialog(const char *key, std::optional<Form> &form, float height) {
    if(form) {
        const float used = form->used() + 18;
        auto &stored = dialogContent_[key];
        if(std::abs(stored - used) > .5f) {stored = used;g().requestRedraw(0);}
        g().endScroll(std::string_view(key).starts_with("channel-settings/"));
        if(height <= 0) {
            auto &rect = dialogRects_[key];
            rect.h = std::min(used + 24, std::max(120.f, g().height() - 40));
            rect.y = std::clamp(rect.y, 20.f, std::max(20.f, g().height() - rect.h - 20.f));
        }
    }
    g().endWindow();
}

void AppShell::openBasicSettings(SettingsSection section) {
    if(!basicSettingsOpen_) {
        editHistoryLimitDraft_=editHistoryLimit_;
        basicAudioPrepared_=false;
        resetStorageSettingsDraft();
    }
    if(section==SettingsSection::Midi && (!basicSettingsOpen_ || settingsSection_!=section))
        prepareMidiSettings();
    if(section==SettingsSection::Audio && !basicAudioPrepared_) {
        prepareAudioSettings();
        basicAudioPrepared_=true;
    }
    settingsSection_=section;
    showPanel("basic-settings",basicSettingsOpen_);
}

void AppShell::basicSettingsPanel() {
    if(!basicSettingsOpen_)return;
    struct Page {
        SettingsSection section;
        const char *key,*label;
        void (AppShell::*draw)(Form &);
    };
    static constexpr std::array pages{
        Page{SettingsSection::General,"settings-general","General",&AppShell::drawGeneralSettings},
        Page{SettingsSection::Midi,"settings-midi","MIDI",&AppShell::drawMidiSettings},
        Page{SettingsSection::Audio,"settings-audio","Audio",&AppShell::drawAudioSettings},
        Page{SettingsSection::Theme,"settings-theme","Theme",&AppShell::drawThemeSettings},
        Page{SettingsSection::Locations,"settings-locations","File locations",&AppShell::drawStorageSettings},
        Page{SettingsSection::Extensions,"settings-extensions","Extensions",&AppShell::drawExtensionSettings},
        Page{SettingsSection::About,"settings-about","About",&AppShell::drawAboutSettings}
    };
    auto &rect=dialogRect("basic-settings",640,550);
    if(g().beginWindow("basic-settings",L("Basic settings"),rect,&basicSettingsOpen_)) {
        const auto content=g().windowContent();
        const bool guided=guide_.open && guide_.wanted=="settings-panel" && !guide_.observed;
        const auto guidedPage=guide_.lesson=="settings-midi"?SettingsSection::Midi:
            guide_.lesson=="settings-audio"?SettingsSection::Audio:
            guide_.settings==SettingsCue::Theme?SettingsSection::Theme:SettingsSection::Locations;
        if(guided){
            guide_.avoid=rect;
            if(guide_.lesson=="settings-workspace"){
                if(settingsSection_==SettingsSection::Theme)guide_.settings=SettingsCue::Locations;
                if(guide_.settings==SettingsCue::Locations && settingsSection_==SettingsSection::Locations)
                    guide_.settings=SettingsCue::Close;
            }
            if(guide_.settings==SettingsCue::Close && !g().popupOpen()){
                guideCloseButton(rect);
                guide_.prompt=guide_.lesson=="settings-audio"?
                    "Close Basic settings with the X. To change the output or buffer, click Apply at the bottom first. Applying stops playback.":
                    guide_.lesson=="settings-midi"?(midiConnectedName_.empty()?
                        "No MIDI keyboard connected. Refresh to try again or click the X to continue with a practice file.":
                        "The keyboard is connected. Close Basic settings with the X before you play."):
                    "Check the folder locations without changing them. Close Basic settings with the X.";
            }
        }
        gui::Row tabs(content.shrink(12,0).cutTop(8).takeTop(26));
        const auto tabWidth=std::max(1.f,(tabs.area.w-tabs.gap*float(pages.size()-1))/float(pages.size()));
        for(const auto &page:pages) {
            const gui::Gui::Scope scope(g(),page.key);
            const auto cell=tabs.next(tabWidth);
            if(guided && guide_.settings!=SettingsCue::Close && page.section==guidedPage && settingsSection_!=guidedPage){
                guideMark("settings-panel",cell);
                guide_.prompt=guidedPage==SettingsSection::Theme?"Click Theme to see the available appearances. You can leave the current theme selected.":
                    guidedPage==SettingsSection::Locations?"Click File locations to see where projects, samples and recordings are stored.":
                    guidedPage==SettingsSection::Midi?"Click the MIDI tab to find keyboard inputs.":"Click the Audio tab to find your output and recording devices.";
            }
            if(g().button(L(page.label),cell,
                          settingsSection_==page.section ? gui::ButtonStyle::Accent : gui::ButtonStyle::Normal))
                openBasicSettings(page.section);
        }
        g().separator(content.cutTop(36).takeTop(6));
        const auto &page=pages[std::size_t(settingsSection_)];
        const gui::Gui::Scope scope(g(),page.key);
        const auto view=content.cutTop(42);
        auto &height=dialogContent_[page.key];
        const bool nestedLicense = page.section == SettingsSection::About;
        const auto origin=g().beginScroll("body",view,height,dialogScroll_[page.key],0,nullptr,!nestedLicense);
        const auto scrollbar=height>view.h+.5f ? 10.f : 0.f;
        Form form(g(),{origin.x+12,origin.y+10,view.w-24-scrollbar,nestedLicense ? view.h-18 : 100000.f});
        if(page.section==SettingsSection::Midi){
            form.heading(L("Import MIDI"));
            if(form.checkbox(L("Apply initial pitch bend to note pitch"),foldMidiInitialBend_,true))savePreferences();
            form.wrapped(L("Later bends are relative to the initial pitch. Turn off to keep all bends in the pitch curve."),g().theme().textDim);
            form.separator();
        }
        (this->*page.draw)(form);
        const auto used=form.used()+18;
        if(std::abs(height-used)>.5f) {
            height=used;
            g().requestRedraw();
        }
        g().endScroll(nestedLicense);
    }
    g().endWindow();
}

void AppShell::drawGeneralSettings(Form &form) {
    int spelling=rollKeyboard_.bothNames?2:int(flatNames_);
    if(form.combo(L("Note name spelling"),spelling,{L("Sharps (C#)"),L("Flats (Db)"),L("Show enharmonic names")},0))
        setEnharmonicPreference(spelling);
    bool blackLabels=showBlackNoteLabels_, whiteLabels=showWhiteNoteLabels_;
    if(form.checkbox(L("Black key note labels"),blackLabels,true))setShowNoteLabels(true,blackLabels);
    if(form.checkbox(L("White key note labels"),whiteLabels,true))setShowNoteLabels(false,whiteLabels);
    if(form.checkbox(L("Show degree numbers"),rollDegreeNumbers_,false))savePreferences();
    drawLanguageSettings(form);
    form.heading(L("Plugins"));
    bool autoPitch=autoPluginPitch_;
    if(form.checkbox(L("Automatically correct pitch when loading plugins"),autoPitch,true))
        setAutoPluginPitch(autoPitch);
    form.wrapped(L("Checks new instruments in the background and remembers verified tuning. Manual choices take priority."),g().theme().textDim);
    form.heading(L("Arrangement"));
    bool crossTrackNotes = rollCrossTrackNotes_;
    if(form.checkbox(L("Show notes from other arrangement tracks"),crossTrackNotes,true))
        setRollCrossTrackNotes(crossTrackNotes);
    form.separator();
    form.integer(L("Edit history limit"),editHistoryLimitDraft_,0,maxEditHistoryLimit_,200);
    form.wrapped(L("Set to 0 to hide and clear the edit log. Undo and Redo stay available."),g().theme().textDim);
    form.spacing(4);
    form.pushDisabled(editHistoryLimitDraft_==editHistoryLimit_);
    if(form.button(L("Apply"),gui::ButtonStyle::Accent)) {
        try {setEditHistoryLimit(editHistoryLimitDraft_);}
        catch(const std::exception &e) {status_=L(e.what());}
    }
    form.popDisabled();
}

// ---------------------------------------------------------------- project flows
void AppShell::saveCurrentProject() {
    const auto path=pathFromUtf8(projectPath_);
    if(!savedDocument_ || path.empty() || !std::filesystem::exists(path) ||
       path.parent_path().lexically_normal()==(base_/"example").lexically_normal()) {
        saveProjectAs();
        return;
    }
    try {saveTo(path);} catch(const std::exception &e) {status_ = e.what();}
}
void AppShell::saveProjectAs() {
    requestFile(FileDialogKind::ProjectSave, [this](const std::filesystem::path &path) {
        try {
            saveTo(path);
            if(guide_.open && guide_.lesson=="save-copy")guide_.observed=true;
        } catch(const std::exception &e) {status_ = e.what();}
    });
}
void AppShell::openProject() {
    requestFile(FileDialogKind::ProjectOpen, [this](const std::filesystem::path &path) {requestProjectAction(ProjectAction::Open, path);});
}
bool AppShell::canCollectResources() const {
    return !exportFuture_.valid() && !recordingOwnsTimeline() && !recordingOpen_ && !projectAudioLoad_;
}
void AppShell::collectResources() {
    if(!canCollectResources())return;
    requestFile(FileDialogKind::Folder, [this](const std::filesystem::path &parent) {
        if(!canCollectResources())return;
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
namespace {
constexpr std::array exportRates{44100, 48000, 88200, 96000, 176400, 192000};
constexpr std::array exportBitrates{96, 128, 160, 192, 256, 320};
constexpr std::array exportFileKinds{FileDialogKind::ExportWav, FileDialogKind::ExportFlac,
    FileDialogKind::ExportOgg, FileDialogKind::ExportMp3, FileDialogKind::ExportM4a, FileDialogKind::ExportMidi};
constexpr std::array<std::string_view, 6> exportFormatNames{"WAV", "FLAC", "OGG", "MP3", "M4A", "MIDI"};

double exportArrangementEnd(const Document &document) {
    double end = 0;
    for (const auto &clip : document.clips)
        end = std::max(end, clip.start.value() + clip.length.value());
    for (const auto &lane : document.automation)
        if (lane.enabled && !lane.outsideArrangement && !lane.points.empty() && lane.parameter != Document::referenceAutomationKey)
            end = std::max(end, lane.points.back().at.value());
    return end > 0 ? end : 8.;
}
}

void AppShell::openExportSettings() {
    if (!exportSettingsOpen_ && !exportRenderActive_) {
        exportEncoderAvailable_.reset();
        exportScopeIndex_ = int(patternTransport_ ? ExportScope::Pattern : ExportScope::Song);
    }
    showPanel("export", exportSettingsOpen_);
}

void AppShell::startExport(const std::filesystem::path &path) {
    if (exportFuture_.valid() || recordingOwnsTimeline() || recordingOpen_ || projectAudioLoad_) return;
    try {
        completedExport_.clear();
        const auto format = static_cast<ExportFormat>(exportFormatIndex_);
        const bool bundle = format==ExportFormat::Midi && exportMidiTunings_ &&
                            exportMidiFormatIndex_==int(MidiFileFormat::Compatible);
        const auto spec = bundle ? FileDialogSpec{true,false,{".zip"},".zip"} : fileDialogSpec(format==ExportFormat::Midi &&
            exportMidiFormatIndex_==int(MidiFileFormat::Pitch79) ? FileDialogKind::ExportMidi2 : exportFileKinds[exportFormatIndex_]);
        auto extension = pathToUtf8(path.extension());
        std::ranges::transform(extension, extension.begin(), [](unsigned char letter) { return char(std::tolower(letter)); });
        auto output = path;
        if (extension.empty()) output += pathFromUtf8(spec.defaultExtension);
        else if (std::ranges::find(spec.extensions, extension) == spec.extensions.end())
            throw std::invalid_argument("The filename extension must match the selected export format.");
        const bool midi = format == ExportFormat::Midi;
        const auto scope = static_cast<ExportScope>(exportScopeIndex_);
        const auto tail = static_cast<ExportTail>(exportTailIndex_);
        const bool lossy = format == ExportFormat::Ogg || format == ExportFormat::Mp3 || format == ExportFormat::M4a;
        ExportOptions options;
        std::string patternId;
        if (scope == ExportScope::Pattern) {
            const auto &pattern = document_.patterns[activeUserPatternIndex()];
            if (!patternHasEvents(pattern)) throw std::invalid_argument("The current pattern is empty.");
            patternId = pattern.id;
        } else if (scope == ExportScope::Range) {
            if (midi || !document_.loopRange) throw std::invalid_argument("Select a loop range in the Playlist first.");
            options.fromBeat = document_.loopStart.value();
            options.toBeat = document_.loopEnd.value();
        }
        options.sampleRate = exportRates[lossy ? exportLossyRateIndex_ : exportRateIndex_];
        options.audioChannels = exportAudioChannelIndex_ == 0 ? 2u : 1u;
        options.tailSeconds = tail == ExportTail::Trim ? 0. : exportTailSeconds_;
        options.automaticTail = tail == ExportTail::Automatic;
        options.silenceThresholdDb = exportSilenceDb_;
        options.silenceWindowSeconds = exportSilenceSeconds_;
        options.wavEncoding = static_cast<WavEncoding>(exportEncodingIndex_);
        options.flacEncoding = exportFlacDepthIndex_ == 0 ? WavEncoding::Pcm16 : WavEncoding::Pcm24;
        options.flacCompression = exportFlacCompression_;
        options.lossyBitrateKbps = exportBitrates[exportBitrateIndex_];
        if (options.audioChannels == 1 && lossy)
            options.lossyBitrateKbps = std::min(options.lossyBitrateKbps, 160);
        options.masterEffects = exportMasterEffects_;
        options.insertEffects = exportInsertEffects_;
        options.mainThreadTasks = &pluginMainTasks_;
        if (!midi) options.workerExecutable = offlinePluginWorkerExecutable();
        options.mastering = exportMastering_;
        options.masteringReport = &exportMasteringReport_;
        options.midiReport = &exportMidiReport_;
        options.audibleMidiPreRoll = exportAudibleMidiPreRoll_;
        options.progress = &exportProgress_;
        exportMasteringReport_ = {};
        exportMidiReport_ = {};
        exportOutput_ = output;
        exportMessage_.clear();
        exportCancel_ = false;
        exportProgress_ = 0;
        const auto root = base_;
        const auto mode=static_cast<MidiFileFormat>(exportMidiFormatIndex_);
        const MidiBendRange bendRange{mode==MidiFileFormat::Compatible && exportFixedMidiBend_ ? exportMidiBendSemitones_ : 0,mode};
        const MidiTuningBundle tuningFiles{static_cast<MidiTuningFormat>(exportMidiTuningFormat_),exportMidiMappings_};
        auto render = [this, root, output, options, midi, bendRange, patternId, bundle, tuningFiles](Document snapshot) {
            try {
                if(!patternId.empty()) {
                    const auto pattern=std::ranges::find(snapshot.patterns,patternId,&Pattern::id);
                    const auto length=Beat::fromDouble(patternPlaybackLength(snapshot,*pattern));
                    std::erase_if(snapshot.patterns,[&](const Pattern &entry){return entry.id!=patternId;});
                    // Audio already applied the pattern scope before capturing its mixer.
                    std::vector<Marker> scales;
                    if(bundle)for(const auto &marker:snapshot.markers)
                        if(marker.type=="scale" && marker.patternId==patternId)scales.push_back(marker);
                    if(midi)isolatePatternPlaybackSettings(snapshot,patternId);
                    for(auto &marker:snapshot.markers) {
                        marker.patternId.clear();
                        marker.channelId.clear();
                    }
                    snapshot.markers.insert(snapshot.markers.end(),scales.begin(),scales.end());
                    snapshot.clips={Clip{.id=newId(),.patternId=patternId,.length=length}};
                    snapshot.audioComps.clear();
                }
                if (midi) {
                    if(bundle) exportMidiBundle(snapshot,output,bendRange,tuningFiles,options.midiReport,&exportCancel_,
                                                options.audibleMidiPreRoll,options.progress);
                    else exportMidiForReceiver(snapshot,output,bendRange,options.midiReport,&exportCancel_,
                                          options.audibleMidiPreRoll,options.progress);
                    return std::string("Export completed.");
                }
                const bool limitReached = exportProject(snapshot, root, output, &exportCancel_, options);
                return std::string(limitReached ? "Export completed; tail reached 120s limit and may be truncated." : "Export completed.");
            } catch(const std::exception &e) {
                return std::string(e.what());
            }
        };
        if(midi)exportFuture_=std::async(std::launch::async,std::move(render),document_);
        else startProjectAudioExport(std::move(render),patternId);
        exportRenderActive_ = true;
        exportMidiActive_ = midi;
        if(guide_.open && guide_.lesson.starts_with("export-")) {
            guide_.armed=(guide_.lesson=="export-midi"?midi:format==ExportFormat::Wav) &&
                         (scope==ExportScope::Song || guide_.lesson!="export-loop");
        }
        status_ = midi ? "Writing MIDI..." : "Rendering audio...";
    } catch(const std::exception &e) {
        exportMessage_ = status_ = e.what();
    }
}
void AppShell::pollExport() {
    if(exportCapture_)pollExportCapture();
    if(!exportFuture_.valid() || exportFuture_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)return;
    status_ = exportFuture_.get();
    if(scorePreviewExporting_ && guide_.open && guide_.lesson=="score-export" && guide_.armed){
        guide_.observed=status_=="Export completed.";
        guide_.armed=false;
    }
    scorePreviewExporting_ = false;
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
    if (std::exchange(exportRenderActive_, false)) {
        exportBackdrop_={};
        if (exportProgress_.load(std::memory_order_relaxed) >= 1.f) completedExport_ = exportOutput_;
        if(guide_.open && guide_.lesson.starts_with("export-") && guide_.armed) {
            guide_.armed=false;
            guide_.observed=exportMidiActive_?exportMidiReport_.completed:!completedExport_.empty();
        }
        appendMasteringResult();
        if(exportMidiReport_.completed){
            char message[512];std::snprintf(message,sizeof(message),L("MIDI exported: %zu ports, %zu peak voices, maximum pitch error %.3f cents."),exportMidiReport_.ports,exportMidiReport_.peakVoices,exportMidiReport_.maximumPitchErrorCents);status_=message;
            if(exportMidiReport_.ports>1){status_+=" ";status_+=L("Map MIDI ports separately in the receiving software.");}
            if(exportMidiReport_.sourceChannelsPreserved){status_+=" ";status_+=L("Source channels preserved. Route each MIDI port separately.");}
            if(exportMidiReport_.nativePresetsOmitted){status_+=" ";status_+=L("MIDI excludes native plugin presets and parameters; configure the receiving instrument.");}
            if(exportMidiReport_.expandedPreRollClips){status_+=" ";status_+=L("MIDI includes audible source pre-roll.");}
        }else if(exportMidiReport_.preRoll){
            showPanel("export",exportSettingsOpen_);
        }
        exportMessage_ = status_;
    }
    collectingResources_ = false;
}
void AppShell::startPartStretch(const std::string &id,double beats){
    if(exportFuture_.valid() || recorder_ || midiTake_ || pluginTake_)return;
    try{
        if(!canStretchPart(document_,id))throw std::invalid_argument("Select an unmuted sampler part and leave a free instrument track");
        stop();keyboardOff();capturePluginStates();
        auto directory=storageDirectory(StorageLocation::Media)/"stretched";std::filesystem::create_directories(directory);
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
void AppShell::pluginPitchWarning(Form &form) {
    if (std::ranges::any_of(document_.channels, [](const Channel &channel) { return isPluginKind(channel.kind); }))
        form.warning(L("Some plugins may play microtones out of tune. Check per-note tuning and bend range, run Pitch accuracy test in Channel settings, then compare playback with the exported file."));
}
void AppShell::audioExportModal() {
    if (!audioExportActive()) return;
    auto &ui = g();
    ui.deferInputToModal("audio-export");
    if (ui.beginModal("audio-export", L(scorePreviewExporting_ ? "Exporting MP4..." : "Export audio"), 472, 164)) {
        const auto &theme = ui.theme();
        const auto body = ui.windowContent().shrink(18, 16);
        const auto rendered = exportProgress_.load(std::memory_order_relaxed);
        float progress = rendered;
        const char *stage = "Rendering audio...";
        if (scorePreviewExporting_) {
            progress = std::max(rendered, scorePreviewAudioProgressShare * scorePreviewAudioExportProgress_.load(std::memory_order_relaxed));
            if (rendered >= .97f) stage = "Finishing MP4...";
            else if (rendered > 0.f) stage = "Encoding video...";
        } else if (rendered >= .92f) stage = "Encoding audio...";
        else if (rendered >= .87f) stage = "Applying mastering...";
        if(exportCapture_)stage="Saving plugin states...";
        const bool cancelling = exportCancel_.load(std::memory_order_relaxed);
        std::string details;
        if (scorePreviewExporting_) {
            details = "MP4   ·   H.264 / AAC";
        } else {
            const auto scope = static_cast<ExportScope>(exportScopeIndex_);
            const auto format = static_cast<ExportFormat>(exportFormatIndex_);
            const bool lossless = format == ExportFormat::Wav || format == ExportFormat::Flac;
            const int rate = exportRates[lossless ? exportRateIndex_ : exportLossyRateIndex_];
            char rateText[24];
            std::snprintf(rateText, sizeof(rateText), "%g kHz", rate / 1000.);
            details = L(scope == ExportScope::Pattern ? "Current pattern" :
                        scope == ExportScope::Range ? "Playlist loop range" : "Entire arrangement");
            details += "   ·   ";
            details += exportFormatNames[exportFormatIndex_];
            details += std::string("   ·   ") + rateText + "   ·   " + L(exportAudioChannelIndex_ == 0 ? "Stereo" : "Mono");
        }

        const auto color = cancelling ? theme.textDim : theme.accent;
        const auto header = body.takeTop(42);
        const auto tile = header.takeLeft(42);
        ui.dl().fill(tile, theme.panelInset);
        ui.icon(tile.shrink(8), scorePreviewExporting_ ? gui::Icon::Export : gui::Icon::Wave, color);
        const auto title = header.cutLeft(54).cutRight(80);
        ui.label(title.takeTop(22), pathToUtf8(exportOutput_.filename()), theme.textBright, 16);
        ui.label(title.takeBottom(17), details, theme.textDim, theme.smallFont);
        ui.label(header.takeRight(76), std::to_string(int(progress * 100.f)) + "%", color, 24, gui::Align::Right);

        const auto bar = body.cutTop(56).takeTop(7);
        ui.dl().fill(bar, theme.field);
        const float filled = std::round(bar.w * std::clamp(progress, 0.f, 1.f));
        if (filled > 0) ui.dl().fill(bar.takeLeft(filled), color);
        const auto footer = body.takeBottom(28);
        ui.label(footer.cutRight(132), L(cancelling ? "Cancelling export..." : stage), theme.text);
        if (ui.button(L("Cancel export"), footer.takeRight(116), gui::ButtonStyle::Normal, !cancelling))
            exportCancel_ = true;
    }
    ui.endModal();
    ui.requestRedraw(exportCapture_ ? .01 : .1);
}
void AppShell::exportPanel() {
    if (audioExportActive()) return;
    auto f = dialog("export", L("Export"), exportSettingsOpen_, 568);
    if (f && exportRenderActive_) {
        f->valueRow(L("Output file"), pathToUtf8(exportOutput_.filename()));
        const float progress = exportProgress_.load(std::memory_order_relaxed);
        const auto phase=exportCancel_.load()?"Cancelling export...":
            progress>=.92f?"Writing MIDI...":progress>=.28f?"Encoding MIDI tracks...":"Preparing MIDI...";
        auto text=std::string(L(phase))+"  "+std::to_string(int(progress*100))+"%";
        f->progress(progress,text);
        f->pushDisabled(exportCancel_.load());
        if (f->button(L("Cancel export"), gui::ButtonStyle::Danger)) exportCancel_ = true;
        f->popDisabled();
        f->sameLine();
        if (f->button(L("Run in background"))) exportSettingsOpen_ = false;
    } else if (f) {
        f->heading(L("Output format"));
        const auto formats=f->row(27);
        exportFormatIndex_ = g().segmented("export-format", formats, exportFormatNames, exportFormatIndex_);
        const auto format = static_cast<ExportFormat>(exportFormatIndex_);
        const bool guiding=guide_.open && guide_.wanted=="export-options" && !guide_.observed;
        const bool guideMidi=guide_.lesson=="export-midi";
        const bool chooseFormat=guiding && format!=(guideMidi?ExportFormat::Midi:ExportFormat::Wav);
        if(guiding)guide_.avoid=g().windowContent();
        if(chooseFormat){
            const auto w=formats.w/float(exportFormatNames.size());
            guideMark("export-options",guideMidi?formats.takeRight(w):formats.takeLeft(w));
            guide_.prompt=guide_.layer?(guideMidi?
                "Click MIDI in the top row. This saves the notes and controls. It does not include the instrument sound.":
                "Click WAV in the top row. A WAV file plays the sound without needing Centweave."):
                "Scroll to the top of Export to choose the format.";
        }
        const bool midi = format == ExportFormat::Midi;
        const bool lossless = format == ExportFormat::Wav || format == ExportFormat::Flac;
        const bool canRange = !midi && document_.loopRange;
        if (!canRange && exportScopeIndex_ == int(ExportScope::Range)) exportScopeIndex_ = int(ExportScope::Song);
        f->heading(L("Render source"));
        std::vector<std::string> scopes{L("Entire arrangement"), L("Current pattern")};
        if (canRange) scopes.emplace_back(L("Playlist loop range"));
        const bool chooseSong=guiding && !chooseFormat && guide_.lesson=="export-loop" &&
                              exportScopeIndex_!=int(ExportScope::Song);
        if(chooseSong){
            if(f->beginCombo(L("Export range"),scopes[exportScopeIndex_])){
                for(std::size_t i=0;i<scopes.size();++i){
                    const auto row=g().menuRow(22);
                    if(g().selectable(scopes[i],row,int(i)==exportScopeIndex_)){
                        exportScopeIndex_=int(i);
                        g().closePopup();
                    }
                    if(!i)guidePopupCue(row,"Click Entire arrangement to include both bars.");
                }
                g().endCombo();
            }
            if(!guide_.popupCue){
                guideMark("export-options",f->lastRect().cutLeft(f->labelWidth()));
                guide_.prompt=guide_.layer?"Open Export range. Select Entire arrangement so you hear both bars.":
                    "Scroll to the top of Export to choose the format.";
            }
        } else f->combo(L("Export range"), exportScopeIndex_, scopes);
        const auto scope = static_cast<ExportScope>(exportScopeIndex_);
        const auto &pattern = document_.patterns[activeUserPatternIndex()];
        const bool emptyPattern = scope == ExportScope::Pattern && !patternHasEvents(pattern);
        const bool range = scope == ExportScope::Range;
        const auto first = range ? document_.loopStart.value() : 0.;
        const auto last = range ? document_.loopEnd.value() : scope == ExportScope::Pattern ?
            patternPlaybackLength(document_, pattern) : exportArrangementEnd(document_);
        const TempoMap tempo(document_);
        const auto duration = scope == ExportScope::Pattern ? 60. * last / document_.bpm :
            tempo.secondsAt(last) - tempo.secondsAt(first);
        char summary[96];
        std::snprintf(summary, sizeof(summary), L("%.2f beats / %.2f s"), last - first, duration);
        f->valueRow(L("Source length"), summary);
        if (scope == ExportScope::Pattern) f->valueRow(L("Current pattern"), pattern.name);

        if (midi) {
            f->heading(L("MIDI options"));
            f->combo(L("MIDI version and tuning"),exportMidiFormatIndex_,{
                L("MIDI 1.0 compatible · Pitch Bend (.mid)"),
                L("MIDI 1.0 · MTS real-time (.mid)"), "MIDI 2.0 · Pitch 7.9 (.midi2)",
                L("MIDI 1.0 · MTS bulk dump (.mid)")});
            const auto mode=static_cast<MidiFileFormat>(exportMidiFormatIndex_);
            // The external scale supplies the tuning. An embedded MTS table
            // would override it, so explicitly switching to MTS leaves ZIP mode.
            if(mode!=MidiFileFormat::Compatible)exportMidiTunings_=false;
            if(mode==MidiFileFormat::Mts)
                f->dim(L("Requires MTS real-time single-note tuning on program 0. This changes the receiver's tuning table."));
            else if(mode==MidiFileFormat::MtsBulk)
                f->dim(L("Static tuning only. Loads up to 128 pitches per port into tuning program 0. Use real-time MTS for slides."));
            else if(mode==MidiFileFormat::Pitch79)
                f->dim(L("Requires a MIDI Clip reader with Pitch 7.9 and per-note pitch bend support."));
            else {
                f->checkbox(L("Match a fixed MIDI bend range"),exportFixedMidiBend_);
                if (exportFixedMidiBend_) {
                    f->integer(L("Bend range (± semitones)"),exportMidiBendSemitones_,1,127);
                    f->dim(L("Match the receiving instrument. Export stops if a bend cannot fit."));
                } else {
                    f->dim(L("MIDI 1.0 uses ±2 semitones by default. Wider slides require a receiver that honors RPN 0."));
                }
                f->checkbox(L("Include audible pre-roll in MIDI"), exportAudibleMidiPreRoll_);
                if (exportAudibleMidiPreRoll_)
                    f->dim(L("Includes trimmed notes and controls when needed. May add a lead-in before the arrangement."));
            }
            if(mode!=MidiFileFormat::Pitch79){
                f->checkbox(L("Export tuning files with MIDI (.zip)"),exportMidiTunings_);
                if(exportMidiTunings_){
                    exportMidiFormatIndex_=int(MidiFileFormat::Compatible);
                    f->combo(L("Scale file format"),exportMidiTuningFormat_,{"Scala (.scl)","AnaMark (.tun)","SonicWeave (.swi)"});
                    f->checkbox(L("Include keyboard mappings (.kbm)"),exportMidiMappings_);
                    f->dim(L("Load the matching tuning for each part. MIDI retains bends, slides and extra pitch offsets."));
                }
            }
            f->dim(L("MIDI may use multiple device ports for independent microtones; the receiver must preserve port routing."));
        } else {
            f->heading(L("Audio format"));
            if (lossless)
                f->combo(L("Sample rate"), exportRateIndex_, {"44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz", "176400 Hz", "192000 Hz"});
            else
                f->combo(L("Sample rate"), exportLossyRateIndex_, {"44100 Hz", "48000 Hz"});
            f->combo(L("Audio channels"), exportAudioChannelIndex_, {L("Stereo"), L("Mono")});
            if (format == ExportFormat::Wav) {
                f->combo(L("WAV encoding"), exportEncodingIndex_, {"32-bit float", "16-bit PCM", "24-bit PCM"});
            } else if (format == ExportFormat::Flac) {
                f->combo(L("FLAC bit depth"), exportFlacDepthIndex_, {"16-bit PCM", "24-bit PCM"});
                f->integer(L("FLAC compression"), exportFlacCompression_, 0, 12, 5);
            } else {
                const std::vector<std::string> monoRates{"96 kbps", "128 kbps", "160 kbps"};
                const std::vector<std::string> stereoRates{"96 kbps", "128 kbps", "160 kbps", "192 kbps", "256 kbps", "320 kbps"};
                if (exportAudioChannelIndex_ != 0)
                    exportBitrateIndex_ = std::min(exportBitrateIndex_, int(monoRates.size()) - 1);
                f->combo(L("Bitrate"), exportBitrateIndex_, exportAudioChannelIndex_ ? monoRates : stereoRates);
            }
            if (!range) {
                f->combo(L("Release tail"), exportTailIndex_, {L("Trim at end"), L("Fixed length"), L("Detect automatically")});
                const auto tail = static_cast<ExportTail>(exportTailIndex_);
                if (tail != ExportTail::Trim)
                    f->number(L(tail == ExportTail::Automatic ? "Minimum tail seconds" : "Tail seconds"),
                        exportTailSeconds_, 0, 120, .1, "%.2f", "s");
                if (tail == ExportTail::Automatic) {
                    f->number(L("Silence threshold (dBFS)"), exportSilenceDb_, -144, -20, 1, "%.1f");
                    f->number(L("Minimum silence window (s)"), exportSilenceSeconds_, .05, 120, .05, "%.2f");
                }
            }
            if (format == ExportFormat::Wav && (range || exportTailIndex_ != int(ExportTail::Automatic))) {
                const auto tail = !range && exportTailIndex_ == int(ExportTail::Fixed) ? exportTailSeconds_ : 0.;
                const int bytesPerSample = exportEncodingIndex_ == 1 ? 2 : exportEncodingIndex_ == 2 ? 3 : 4;
                const auto bytes = (duration + tail) * exportRates[exportRateIndex_] * bytesPerSample *
                    (exportAudioChannelIndex_ == 0 ? 2 : 1);
                std::snprintf(summary, sizeof(summary), "%.2f MiB", bytes / (1024. * 1024.));
                f->valueRow(L("Estimated file size"), summary);
            }
            f->heading(L("Mixer processing"));
            f->checkbox(L("Include insert effects"), exportInsertEffects_);
            f->sameLine();
            f->checkbox(L("Include master effects"), exportMasterEffects_);
            exportMasteringControls(*f, format == ExportFormat::Flac || (format == ExportFormat::Wav && exportEncodingIndex_ != 0));
        }

        if (midi && !exportFuture_.valid() && exportMidiReport_.completed) {
            f->heading(L("Last MIDI export"));
            f->valueRow(L("MIDI ports"),std::to_string(exportMidiReport_.ports));
            if(exportMidiReport_.sourceChannelsPreserved)f->dim(L("Source channels preserved. Route each MIDI port separately."));
            if(exportMidiReport_.nativePresetsOmitted)f->dim(L("MIDI excludes native plugin presets and parameters; configure the receiving instrument."));
            char error[64];std::snprintf(error,sizeof(error),"%.4f cents",exportMidiReport_.maximumPitchErrorCents);
            f->valueRow(L("Maximum encoded pitch error"),error);
        } else if (midi && !exportFuture_.valid() && exportMidiReport_.preRoll) {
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

        if (!completedExport_.empty()) {
            f->valueRow(L("Exported file"), pathToUtf8(completedExport_.filename()));
            if (f->smallButton(L("Show in file manager"))) {
                try { revealInFileManager(completedExport_); }
                catch (const std::exception &e) { exportMessage_ = status_ = e.what(); }
            }
        }
        if (!exportMessage_.empty()) f->wrapped(L(exportMessage_.c_str()), g().theme().textDim);
        if (!midi) pluginPitchWarning(*f);
        if (emptyPattern) f->warning(L("The current pattern is empty."));
        const bool needsEncoder = !midi && format != ExportFormat::Wav;
        if (needsEncoder && !exportEncoderAvailable_) exportEncoderAvailable_ = !findExecutable("ffmpeg").empty();
        const bool encoderMissing = needsEncoder && !exportEncoderAvailable_.value();
        if (encoderMissing) f->warning(L("FLAC, OGG, MP3 and M4A export require FFmpeg on PATH"));
        f->spacing(4);
        f->pushDisabled(exportFuture_.valid() || recordingOwnsTimeline() || recordingOpen_ || emptyPattern || encoderMissing);
        if (f->button(L("Choose output..."), gui::ButtonStyle::Accent)) {
            const auto kind = midi && exportMidiFormatIndex_==int(MidiFileFormat::Pitch79)
                ? FileDialogKind::ExportMidi2 : exportFileKinds[exportFormatIndex_];
            std::optional<FileDialogSpec> spec;
            if(kind==FileDialogKind::ExportMidi && exportMidiTunings_)spec=FileDialogSpec{true,false,{".zip"},".zip"};
            requestFile(kind, [this](const std::filesystem::path &path) { startExport(path); },{},std::move(spec));
        }
        f->popDisabled();
        if(guiding && !chooseFormat && !chooseSong){
            if(emptyPattern){
                guide_.prompt="This pattern is empty. Choose Entire arrangement above or switch to a pattern with notes.";
            }else{
                guideMark("export-options",f->lastRect());
                if(guide_.layer)guide_.prompt=guideMidi?
                    "Check Export range and the MIDI version, then click Choose output. Use MIDI 1.0 compatible for a .mid practice file.":
                    "Check Export range and Source length. Click Choose output to name your WAV. Cancel returns here.";
            }
        }
        f->sameLine();
        if (f->button(L("Close"))) exportSettingsOpen_ = false;
    }
    endDialog("export", f);
}
std::string AppShell::timeGridLabel() const {
    if(timeGridMode_==TimeGridMode::Beat)return L("Beat grid");
    if(timeGridMode_==TimeGridMode::Bar)return L("Bar grid");
    return std::to_string(snapNumerator_)+"/"+std::to_string(snapDivision_);
}
void AppShell::resetTimeGrid() {
    timeGridMode_=TimeGridMode::Fraction;
    snapNumerator_=1;
    snapDivision_=defaultSnapDivision;
}
float AppShell::timeGridWidth() const {
    return std::max(64.f,g_->font().measure(timeGridLabel(),g_->theme().smallFont)+32.f);
}
void AppShell::timeGridControl(Rect box) {
    constexpr int divisions[]={2,3,4,8,12,16,24,32,48,64};
    const bool custom=snapNumerator_!=1 || std::ranges::find(divisions,snapDivision_)==std::end(divisions);
    if(g().wheel().y && !g().popupOpen() && !g().anyActive() && g().hoverable(box)){
        const bool previous=g().wheel().y>0;
        int index=timeGridMode_==TimeGridMode::Beat ? 0 : 1;
        if(timeGridMode_==TimeGridMode::Fraction){
            index=2;
            for(const int division:divisions){
                const auto denominator=std::int64_t(division)*snapNumerator_;
                if(previous ? denominator>=snapDivision_ : denominator>snapDivision_)break;
                ++index;
            }
            if(!previous)--index;
        }
        index=std::clamp(index+(previous?-1:1),0,1+int(std::size(divisions)));
        timeGridMode_=index==0 ? TimeGridMode::Beat : index==1 ? TimeGridMode::Bar : TimeGridMode::Fraction;
        if(index>=2){snapNumerator_=1;snapDivision_=divisions[index-2];}
        g().consumeWheel();
        g().requestRedraw();
    }
    if(g().beginCombo("grid",box,timeGridLabel(),128,true,L("Time grid"))){
        if(g().menuItem(L("Beat grid"),{},timeGridMode_==TimeGridMode::Beat)){
            timeGridMode_=TimeGridMode::Beat;
            g().requestRedraw();
        }
        if(g().menuItem(L("Bar grid"),{},timeGridMode_==TimeGridMode::Bar)){
            timeGridMode_=TimeGridMode::Bar;
            g().requestRedraw();
        }
        g().menuSeparator();
        for(const auto division:divisions){
            auto item=g().popupContent().takeTop(gui::menuItemHeight);
            item.y=g().menuCursor();
            if(g().menuItem("1/"+std::to_string(division),{},timeGridMode_==TimeGridMode::Fraction && !custom && snapDivision_==division)){
                timeGridMode_=TimeGridMode::Fraction;
                snapNumerator_=1;
                snapDivision_=division;
                g().requestRedraw();
            }
            if(division==16 && guide_.open && (guide_.wanted=="roll-grid-size" || guide_.wanted=="roll-first") &&
               g().isWindowFront("roll"))guidePopupCue(item,"Click 1/16 in this list. A checkmark shows the current grid.");
        }
        g().menuSeparator();
        if(g().menuItem(L("Custom..."),{},custom && timeGridMode_==TimeGridMode::Fraction)){
            gridNumeratorDraft_=custom?snapNumerator_:4;
            gridDenominatorDraft_=custom?snapDivision_:4;
            customTimeGridOpen_=true;
        }
        g().endCombo();
    }
    if(g().controlResetMenu("grid",box)){
        resetTimeGrid();
        g().requestRedraw();
    }
}
void AppShell::customTimeGridPanel() {
    if(!customTimeGridOpen_)return;
    bool open=true;
    if(g().beginModal("custom-time-grid",L("Custom time grid"),320,150,&open)){
        const auto content=g().windowContent().shrink(14,10);
        Form form(g(),content,100);
        form.integer(L("Numerator"),gridNumeratorDraft_,1,1024,4);
        form.integer(L("Denominator"),gridDenominatorDraft_,1,1024,4);
        gui::Row buttons(content.takeBottom(26),8);
        if(g().button(L("Cancel"),buttons.fromRight(84)) || g().keyDownAny(gui::Key::Escape))open=false;
        if(open && g().button(L("OK"),buttons.fromRight(84),gui::ButtonStyle::Accent)){
            timeGridMode_=TimeGridMode::Fraction;
            snapNumerator_=gridNumeratorDraft_;
            snapDivision_=gridDenominatorDraft_;
            document_.timeSnap=true;
            open=false;
        }
    }
    g().endModal();
    if(!open){
        customTimeGridOpen_=false;
        g().requestRedraw();
    }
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
void AppShell::drawAboutSettings(Form &form) {
    const auto logo=form.row(26);
    g().label(logo,L("Centweave"),g().theme().accent,20);
    form.valueRow(L("Version"),CW_APP_VERSION);
    constexpr auto repositoryLabel = "GitHub · 3035936740/Centweave";
    const auto licenseLabel = L("MIT license");
    const auto links = form.row(24);
    const auto repositoryWidth = g().font().measure(repositoryLabel,g().theme().fontSize) + 18;
    const auto licenseWidth = g().font().measure(licenseLabel,g().theme().fontSize) + 18;
    constexpr float gap = 8;
    const auto licenseRow = links.w >= repositoryWidth + gap + licenseWidth
        ? links.cutLeft(repositoryWidth + gap) : form.row(24);
    if (g().button(repositoryLabel,links.takeLeft(repositoryWidth),gui::ButtonStyle::Flat,
                   true,centweaveRepository))
        openProjectLink(g(),centweaveRepository);
    if (g().button(licenseLabel,licenseRow.takeLeft(licenseWidth),gui::ButtonStyle::Flat,
                   true,centweaveLicense))
        openProjectLink(g(),centweaveLicense);
    form.dim(L("Beyond the Twelve Notes."));
    form.heading(L("Microtonal playback and export"));
    form.wrapped(L("Pitch accuracy varies by sound source, plugin and preset. Some plugins round notes to semitones or share one pitch bend across a chord. Where available, apply the correction suggested by the pitch test to reduce deviations. Even after calibration, some notes or chords may still be noticeably out of tune during playback or export."));
    form.wrapped(L("To check a plugin or SoundFont, stop playback and run Pitch accuracy test in Channel settings. It measures the selected sound before mixing, including deviations from 12 EDO."));
    form.separator();
    const auto more=form.row(23);
    if(g().button("##adaptive-about",more,gui::ButtonStyle::Flat))adaptiveAboutOpen_=!adaptiveAboutOpen_;
    g().icon(more.takeLeft(20).centered(12,12),
             adaptiveAboutOpen_?gui::Icon::ChevronDown:gui::Icon::ChevronRight,g().theme().accent);
    g().label(more.cutLeft(24),L("Adaptive Just Intonation"),g().theme().accent);
    if(adaptiveAboutOpen_) {
        form.wrapped(L("Centweave's Adaptive Just Intonation feature is informed by the adaptive tuning, floating pitch reference, and common-tone preservation concepts described in the Xenharmonic Wiki. It uses heuristic tuning algorithms based on musical context, interval spaces, and pitch-link constraints."));
        form.wrapped(L("The algorithm cannot guarantee correct interpretation of musical intent, tonal centers, harmonic relationships, or all commas, nor can it guarantee a globally optimal tuning solution. Results may contain ambiguities, approximations, omissions, accumulated commas, and pitch drift."));
        form.wrapped(L("Users should review the tuning results and decide whether to preserve or compensate for commas according to their musical intentions. Automatically generated tuning results should not be considered the only correct just intonation solution."));
        form.wrapped(L("Theory reference: Xenharmonic Wiki."));
        const auto theory=form.row(24);
        const auto wiki=[&](int index,const char *label,const char *url) {
            const float w=(theory.w-2*gap)/3;
            if(g().button(L(label),theory.cutLeft(index*(w+gap)).takeLeft(w),gui::ButtonStyle::Flat,true,url))
                openProjectLink(g(),url);
        };
        wiki(0,"Adaptive JI","https://en.xen.wiki/w/Adaptive_just_intonation");
        wiki(1,"Fluid JI","https://en.xen.wiki/w/Fluid_just_intonation");
        wiki(2,"Comma pump","https://en.xen.wiki/w/Comma_pump");
        form.separator();
    }
    form.text(L("Copyright (c) 2026 BingAlpha"));
    form.wrapped(L("Centweave original application code is licensed under MIT. Third-party components retain their own licenses."));
    form.wrapped(L("Thanks to BioHazard for MusicBoxDesigner, providing design references and reusable technical resources."));
    form.text(L("Copyright (c) 2023 BioHazard (MIT)"));
    form.wrapped(L("MuseScore General 0.2 (MIT): S. Christian Collins, Frank Wen, Michael Cowgill, Ethan Winer and Michael Schorsch. Full sample credits in LICENSES."));
    form.wrapped(L("Upright Piano KW: FreePats / CC0. SDL: zlib; stb_truetype / JSON / miniz: MIT; miniaudio: MIT-0; FluidSynth / libsndfile: LGPL. See THIRD_PARTY_NOTICES.md and LICENSES for full texts."));
    if(!licenseTexts_.empty()) {
        std::vector<std::string> names;
        for(const auto &license : licenseTexts_)names.push_back(license.first);
        const auto field=form.row(22);
        const auto label=L("License");
        g().label(field.takeLeft(form.labelWidth()-8),label);
        const auto combo=field.cutLeft(form.labelWidth());
        if(g().combo(label,combo,licenseIndex_,std::span<const std::string>(names)))licenseScroll_=0;
        licenseIndex_=std::clamp(licenseIndex_,0,int(licenseTexts_.size())-1);
        const auto box=form.row(std::max(120.f,form.area().h-form.used()-5.f));
        g().inset(box);
        const auto &text=licenseTexts_[std::size_t(licenseIndex_)].second;
        const auto h=g().wrappedHeight(box.w-26,text,g().theme().smallFont);
        const auto origin=g().beginScroll("license",box.shrink(1),h+12,licenseScroll_);
        g().textWrapped({origin.x+8,origin.y+6,box.w-26,0},text,g().theme().fieldText,g().theme().smallFont);
        g().endScroll();
        if (g().hoverable(box) && g().wheel().y != 0) g().consumeWheel();
    }
}

// ---------------------------------------------------------------- menu bar
void AppShell::menuBar(Rect r) {
    const auto &t = g().theme();
    g().dl().gradient(r, t.toolbarBottom, darken(t.toolbarBottom, .15f));
    g().dl().hline(r.x, r.right(), r.bottom() - 1, t.toolbarLine);
    g().label({r.x + 10, r.y, 90, r.h}, "CENTWEAVE", t.accent, t.smallFont);
    float x = r.x + 92;
    auto top = [&](const char *key, const char *label, float width = 250) {
        const float w = std::max(46.f, g().font().measure(label, t.smallFont) + 18);
        const Rect item{x, r.y + 1, w, r.h - 2};
        x += w;
        const bool open = g().menuBarItem(key, label, item);
        guideMark(key, item);
        return open && g().beginPopup(key, item, width);
    };
    const bool busy = recorder_ || midiTake_ || exportFuture_.valid();
    if(top("file", L("FILE"))) {
        if(g().menuItem(L("New empty"), "Ctrl+N", false, true, Icon::New))requestProjectAction(ProjectAction::New);
        if(g().menuItem(L("Open .cwv"), "Ctrl+O", false, true, Icon::Open))openProject();
        if(g().beginMenu(L("Example songs"),!busy,320)) {
            for(const auto name:examples::songs)
                if(g().menuItem(name))requestProjectAction(ProjectAction::Open,base_/"example"/name);
            g().endMenu();
        }
        g().menuSeparator();
        if(g().menuItem(L("Save .cwv"), "Ctrl+S", false, true, Icon::Save)) {
            saveCurrentProject();
        }
        if(guide_.open)guideMark("menu/Save as...",{});
        if(g().menuItem(L("Save as..."), "Ctrl+Shift+S"))saveProjectAs();
        const bool named=std::ranges::any_of(document_.patterns,hasFjs);
        if((!document_.intervalMappings.empty() || document_.tonnetz.spelling || named ||
            std::ranges::any_of(document_.markers,[](const Marker &m){return bool(m.mapping);})) &&
           g().menuItem(L(named?"Save fixed copy without FJS...":"Save fixed-interval copy..."))) {
            requestFile(FileDialogKind::ProjectSave,[this](const std::filesystem::path &path) {
                try {saveTo(path,true);} catch(const std::exception &e){status_=e.what();}
            });
        }
        g().menuSeparator();
        if(guide_.open)guideMark("menu/Export",{});
        if(g().menuItem(L("Export"), "Ctrl+R", false, !exportFuture_.valid() || exportRenderActive_, Icon::Export))openExportSettings();
        if(exportFuture_.valid() && g().menuItem(L(collectingResources_ ? "Cancel collection" : "Cancel export")))exportCancel_ = true;
        g().menuSeparator();
        if(g().menuItem(L("Project resources...")))  {showPanel("resources",resourceOpen_);refreshResources();}
        if(g().menuItem(L("Collect resources..."), {}, false, canCollectResources()))collectResources();
        if(g().menuItem(L("Recover recordings..."), {}, false, true, Icon::Recovery)) {showPanel("recording-recovery",recordingRecoveryOpen_);refreshRecordingRecovery();}
        g().menuSeparator();
        if(g().menuItem(L("Exit")))requestClose();
        g().endPopup();
    }
    if(top("edit", L("EDIT"))) {
        if(g().menuItem(L("Undo"), "Ctrl+Z", false, !busy, Icon::Undo))restoreHistory(false);
        if(g().menuItem(L("Redo"), "Ctrl+Shift+Z", false, !busy, Icon::Redo))restoreHistory(true);
        g().menuSeparator();
        if(g().menuItem(L("Quantize selected"), "Alt+Q", false, true, Icon::Quantize))openQuantize();
        if(g().menuItem(L("Transpose selected"), {}, false, true, Icon::Transpose)) {transposeSemitones_ = 0;transposeCents_ = 0;showPanel("transpose",transposeOpen_);}
        if(g().menuItem(L("Adjust selected velocity"), {}, false, true, Icon::Velocity)) {velocityAdjustMode_ = 0;velocityAdjustPercent_ = 75;showPanel("velocity",velocityAdjustOpen_);}
        if(g().menuItem(L("Transform selected time"), {}, false, true, Icon::TimeStretch))showPanel("note-time",noteTimeOpen_);
        if(g().menuItem(L("Repeat selected"), "Ctrl+D", false, true, Icon::Duplicate))duplicateSelectedNotes();
        if(g().menuItem(L("Note expression curves"), {}, false, selectedNote() != nullptr, Icon::Expression))showPanel("expression",expressionEditorOpen_);
        if(g().menuItem(L("MIDI event editor"), {}, midiEventsOpen_, !busy, Icon::Midi))togglePanel("midi-events",midiEventsOpen_);
        g().endPopup();
    }
    if(top("add", L("ADD"))) {
        const bool full = document_.channels.size() >= 32 || busy;
        factorySoundFontMenu(!full);
        factoryPluginMenu(!full);
        if(g().menuItem(L("Add SF2/SF3"), {}, false, !full, Icon::SoundFont))addChannel("sf2");
        if(g().menuItem(L("Add sampler"), {}, false, !full, Icon::AudioFile))addChannel("sampler");
        const bool synthLesson=guide_.open && guide_.lesson=="add" && !guide_.observed;
        if(synthLesson && !guide_.popupCue && !full){
            guideMenuChoice("No bundled plug-in here. Click RasterTone to add the built-in synth.");
        }
        if(g().menuItem("RasterTone", {}, false, !full, Icon::Synth)){
            const auto count=document_.channels.size();
            addChannel("raster");
            if(synthLesson && document_.channels.size()>count)guide_.observed=true;
        }
        if(g().menuItem(L("Add plugin"), {}, false, !full, Icon::Plugin))addPlugin();
        if(g().menuItem(L("VST3 folder"), {}, false, !full, Icon::Folder))
            requestFile(FileDialogKind::Folder, [this](const std::filesystem::path &path) {
                try {
                    if(path.extension() != ".vst3")throw std::runtime_error("Choose the .vst3 bundle folder");
                    addPluginFromPath(path);
                } catch(const std::exception &e) {status_ = e.what();}
            });
        g().menuSeparator();
        lastTweakedEffectMenu(true);
        if(guide_.open)guideMark("menu/Import audio clip",{});
        if(g().menuItem(L("Import audio clip"), {}, false, !full, Icon::Wave))
            requestFile(FileDialogKind::AudioClip, [this](const std::filesystem::path &file) {
                try {
                    importAudioClip(file,seekBeat_,0);
                    if(guide_.open && guide_.lesson=="import-wave")guide_.observed=true;
                    showPlaylist();
                }catch(const std::exception &e){status_=e.what();}
            });
        if(g().menuItem(L("Add insert"), {}, false, document_.mixer.size() < 33, Icon::Mixer)) {
            addMixerInsert();
        }
        generalInstrumentMenu(!full);
        g().endPopup();
    }
    if(top("patterns", L("PATTERNS"))) {
        g().menuLabel(document_.channels.empty() ? L("No instrument track") : document_.channels[channelIndex_].name);
        for(std::size_t i = 0; i < document_.patterns.size(); ++i) {
            if(document_.patterns[i].arrangementOnly)continue;
            gui::Gui::Scope scope(g(), document_.patterns[i].id);
            if(g().menuItem(document_.patterns[i].name, {}, i == patternIndex_, true, Icon::PianoRoll)) {
                patternIndex_ = i;selected_.clear();noteSelection_.clear();showPianoRoll();
            }
        }
        g().endPopup();
    }
    if(top("view", L("VIEW"))) {
        if(g().menuItem(L("Playlist"), "F5", playlistWin_.open, true))playlistWin_.open && g().isWindowFront("playlist") ? (void)(playlistWin_.open = false) : showPlaylist();
        if(g().menuItem(L("Channel rack"), "F6", rackWin_.open, true))togglePanel("rack",rackWin_.open);
        if(g().menuItem(L("Piano roll"), "F7", rollWin_.open, true))rollWin_.open && g().isWindowFront("roll") ? (void)(rollWin_.open = false) : showPianoRoll();
        if(guide_.open)guideMark("menu/Browser",{});
        if(g().menuItem(L("Browser"), "F8", browserVisible_, true))browserVisible_ = !browserVisible_;
        if(g().menuItem(L("Mixer"), "F9", mixerWin_.open, true))togglePanel("mixer",mixerWin_.open);
        if(g().menuItem(L("Reset window layout")))resetWindowLayout_ = true;
        g().menuSeparator();
        if(g().menuItem(L("Automation"), {}, automationVisible_))automationVisible_ = !automationVisible_;
        if(guide_.open)guideMark("menu/Tempo map",{});
        if(g().menuItem(L("Tempo map"), {}, tempoOpen_)) {tempoEditBeat_=playbackBeat();tempoEdit_=TempoMap(document_).bpmAt(tempoEditBeat_);togglePanel("tempo",tempoOpen_);}
        g().menuSeparator();
        if(g().menuItem(L("Frequency view"), {}, frequencyView()))toggleFrequencyView();
        noteLabelMenuItems();
        if(g().menuItem(L("Use flats"), {}, flatNames_))setFlatNames(!flatNames_);
        if(g().menuItem(L("Harmonics"), {}, harmonics_))harmonics_ = !harmonics_;
        g().endPopup();
    }
    if(top("options", L("OPTIONS"))) {
        if(guide_.open)guideMark("menu/Basic settings",{});
        if(g().menuItem(L("Basic settings"), {}, false, true, Icon::Gear))openBasicSettings();
        if(g().menuItem(L("Workspace extensions")))openBasicSettings(SettingsSection::Extensions);
        if(guide_.open)guideMark("menu/Audio settings",{});
        if(g().menuItem(L("Audio settings"), {}, false, true, Icon::Speaker))openAudioSettings();
        if(guide_.open)guideMark("menu/MIDI input",{});
        if(g().menuItem(L("MIDI input"), {}, false, true, Icon::Midi))openMidiPanel();
        g().menuSeparator();
        if(g().menuItem(L("Metronome"), {}, metronome_, true, Icon::Metronome)) setMetronomeEnabled(!metronome_);
        if(g().menuItem(L("Loop"), {}, loop_ || loopRangeActivation_, !pluginTake_ && !recorder_, Icon::Loop)) toggleLoop();
        if(g().menuItem(L("Auto scrolling"), {}, playbackScroll_ != PlaybackScroll::Off, true, Icon::AutoScroll))
            playbackScroll_ = playbackScroll_ == PlaybackScroll::Off ? PlaybackScroll::Page : PlaybackScroll::Off;
        if(g().menuItem(L("Time snap"), {}, document_.timeSnap))document_.timeSnap = !document_.timeSnap;
        if(g().menuItem(L("Pitch snap"), {}, document_.pitchSnap))document_.pitchSnap = !document_.pitchSnap;
        g().endPopup();
    }
    if(top("tools", L("TOOLS"))) {
        lastTweakedEffectMenu(false);
        g().menuSeparator();
        if(g().menuItem(L("Tap tempo"), {}, false, true, Icon::Tempo))
            showPanel("tap-tempo", tapTempoOpen_);
        if(g().menuItem(L("Music Visualization"), {}, scorePreviewOpen_, true, Icon::Monitor)) openScorePreview();
        if(g().menuItem(L("Detect audio tempo..."), {}, false, !audioTempoJob_.valid(), Icon::Wave))
            requestFile(FileDialogKind::AudioFile, [this](const std::filesystem::path &file) { startAudioTempo(file, nullptr, false); });
        if(guide_.open)guideMark("menu/Record audio",{});
        if(g().menuItem(L("Record audio"), {}, false, true, Icon::Microphone))openRecording();
        if(g().menuItem(L("Take Comping"), {}, false, true, Icon::Wave))showPanel("audio-comp",compOpen_);
        if(g().menuItem(L("Input monitoring..."), {}, false, true, Icon::Headphones))showPanel("input-monitor",inputPanelOpen_);
        if(g().menuItem(L("Latency calibration"), {}, false, !recorder_, Icon::Tempo))showPanel("latency",latencyPanelOpen_);
        g().menuSeparator();
        if(guide_.open)guideMark("menu/Tuning",{});
        if(g().menuItem(L("Tuning"), {}, false, true, Icon::Tuning))showPanel("tuning",tuningOpen_);
        if(guide_.open)guideMark("menu/Oscilloscope",{});
        if(g().menuItem(L("Oscilloscope"), {}, oscilloscopeOpen_, true, Icon::Wave))
            showPanel("oscilloscope",oscilloscopeOpen_);
        if(guide_.open)guideMark("menu/Spectrum analysis",{});
        if(g().menuItem(L("Spectrum analysis"), {}, false, true, Icon::Spectrum)) {
            showPanel("spectrum",spectrumOpen_);
            if(!document_.channels.empty() && document_.channels[channelIndex_].kind == "sampler")spectrumPath_ = sf2Path();
        }
        if(g().menuItem(L("Built-in effects..."), {}, false, true, Icon::Effects))showPanel("builtin-effects",builtinEffectsOpen_);
        g().endPopup();
    }
    if (releaseCheckJob_.valid() && releaseCheckJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        releaseCheckResult_ = releaseCheckJob_.get();
    if (top("update", L("UPDATE"))) {
        const bool checking = releaseCheckJob_.valid();
        if (g().selectable(L("Check for updates"),g().menuRow(22),false,!checking)) {
            releaseCheckResult_.reset();
            releaseCheckJob_ = std::async(std::launch::async,[] { return checkReleaseUpdate(CW_APP_VERSION); });
        }
        g().menuLabel(std::string(L("Version")) + " " + CW_APP_VERSION);
        if (releaseCheckJob_.valid()) {
            g().menuLabel(L("Checking GitHub releases..."));
            g().requestRedraw(.1);
        } else if (releaseCheckResult_) {
            using Status = ReleaseCheck::Status;
            const auto &[status,version] = *releaseCheckResult_;
            switch (status) {
            case Status::Available: g().menuLabel(std::string(L("Update available")) + " " + version); break;
            case Status::Current: g().menuLabel(L("You are up to date")); break;
            case Status::NoRelease: g().menuLabel(L("No published releases")); break;
            case Status::UnknownVersion: g().menuLabel(L("Could not read a release version")); break;
            case Status::Failed: g().menuLabel(L("Could not check for updates")); break;
            }
        }
        g().menuSeparator();
        if (g().menuItem(L("Open GitHub releases"),{},false,true,Icon::Link))
            openProjectLink(g(),centweaveReleases);
        g().endPopup();
    }
    if(top("guide", L("Beginner guide"), 304)) {
        guideMenu();
        g().endPopup();
    }
    const bool help = top("help", L("HELP"), 330);
    if(help) {
        if(g().menuItem(L("About"), {}, false, true, Icon::Info))openBasicSettings(SettingsSection::About);
        if(g().menuItem(L("Keyboard and mouse shortcuts"))) {
            shortcutsSearch_.clear();
            shortcutsSection_=0;
            shortcutsScroll_=0;
            showPanel("shortcut-help",shortcutsOpen_);
        }
        g().menuSeparator();
        guideTip();
        g().endPopup();
    }
    guide_.helpOpen = help;
    // Project name at the right, FL style.
    auto name = savedDocument_ ? pathToUtf8(pathFromUtf8(projectPath_).filename()) : std::string{};
    if(name.empty())name = "Untitled";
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
void AppShell::drawAudioPerformance(Rect panel) {
    const auto now=std::chrono::steady_clock::now();
    if(now>=audioPerformanceAt_){
        audioPerformanceAt_=now+std::chrono::milliseconds(200);
        const bool main=device_ && device_->running();
        const bool audition=auditionDevice_ && auditionDevice_->running();
        audioLoadPercent_=float(std::max(main?device_->callbackLoadPercent():0.,
                                         audition?auditionDevice_->callbackLoadPercent():0.));
        audioProcessingTracks_=(main?engine_.processingTracks():0)+(audition?auditionEngine_.processingTracks():0);
        audioLoadHistory_[audioLoadHistoryNext_]=audioLoadPercent_;
        audioLoadHistoryNext_=(audioLoadHistoryNext_+1)%audioLoadHistory_.size();
        audioLoadHistorySize_=std::min(audioLoadHistorySize_+1,audioLoadHistory_.size());
    }
    if(now>=memorySampleAt_){
        processResidentBytes_=residentMemoryBytes();
        memorySampleAt_=now+std::chrono::seconds(1);
    }
    g().requestRedraw(.2);

    const auto &theme=g().theme();
    auto &draw=g().dl();
    g().inset(panel);
    const Rect content=panel.shrink(5,3);
    const Rect cpu=content.takeLeft(73).cutRight(5);
    const Rect details=content.cutLeft(79);
    const Rect cpuLabel=cpu.takeTop(15);
    const Rect history=cpu.cutTop(18);
    const auto loadColor=audioLoadPercent_>=100?theme.red:audioLoadPercent_>=75?theme.yellow:theme.lcdText;
    g().label(cpuLabel,"CPU",theme.textDim,10);
    g().label(cpuLabel,printf1("%.0f%%",audioLoadPercent_),loadColor,10,gui::Align::Right);
    draw.fill(history,theme.lcd);
    draw.hline(history.x,history.right(),history.cy(),theme.toolbarLine);
    const float step=(history.w-2)/float(audioLoadHistory_.size()-1);
    gui::Vec2 last{};
    for(std::size_t i=0;i<audioLoadHistorySize_;++i){
        const auto offset=audioLoadHistorySize_-i;
        const auto index=(audioLoadHistoryNext_+audioLoadHistory_.size()-offset)%audioLoadHistory_.size();
        const float value=audioLoadHistory_[index];
        const gui::Vec2 at{history.right()-1-float(offset-1)*step,
                           history.bottom()-1-std::clamp(value/100.f,0.f,1.f)*(history.h-2)};
        if(i)draw.line(last,at,value>=100?theme.red:theme.blue);
        last=at;
    }
    draw.vline(details.x-5,content.y,content.bottom(),theme.border);
    const Rect memory=details.takeTop(17), tracks=details.cutTop(18);
    g().label(memory,"RAM",theme.textDim,10);
    std::string usage="—";
    if(processResidentBytes_){
        const double mib=double(*processResidentBytes_)/1048576.;
        usage=mib>=1024.?printf1("%.1f GiB",mib/1024.):printf1("%.0f MiB",mib);
    }
    g().label(memory,usage,theme.textBright,10,gui::Align::Right);
    g().label(tracks,L("Tracks"),theme.textDim,10);
    g().label(tracks,std::to_string(audioProcessingTracks_),theme.textBright,10,gui::Align::Right);
    if(g().hoverable(cpu))g().hint(L("Audio callback time as a percentage of its buffer deadline."));
    else if(g().hoverable(memory))g().hint(L("Resident memory of the Centweave process."));
    else if(g().hoverable(tracks))g().hint(L("Instrument tracks rendered in the latest audio callback."));
}

std::optional<float> AppShell::followPlaybackCursor(float &firstBeat, Rect grid, float beatWidth, double cursor, float anchor) {
    if (playbackScroll_ == PlaybackScroll::Off || grid.empty() || g().anyActive() ||
        g().dragging() || g().focusLost() || g().modalOpen() || g().popupOpen() ||
        g().wheel().x || g().wheel().y) return {};
    for (int button = 0; button < 3; ++button)
        if (g().pressed(button) || g().down(button) || g().released(button)) return {};

    const double visibleBeats = grid.w / beatWidth;
    g().requestRedraw(1. / 60);
    if (playbackScroll_ == PlaybackScroll::Continuous) {
        const auto left=cursor-anchor*visibleBeats;
        firstBeat=float(std::max(0.,left));
        // Do not project back through the rounded scroll offset. It can
        // alternate between adjacent pixel columns at a fixed anchor.
        if(left>=0)return grid.x+anchor*grid.w;
    } else if (cursor + .5 / beatWidth < firstBeat || cursor >= firstBeat + .94 * visibleBeats)
        firstBeat = float(std::max(0., cursor));
    return {};
}

void AppShell::toolbar(Rect r) {
    const auto &t = g().theme();
    g().dl().gradient(r, t.toolbarTop, t.toolbarBottom);
    gui::drawSkin(g().dl(), r, t, gui::SkinSurface::Toolbar);
    g().dl().hline(r.x, r.right(), r.bottom() - 1, t.toolbarLine);
    float x = r.x + 6;
    const bool compact=r.w<compactToolbarWidth_;
    const float y = r.y + 6, h = 42;
    const float auxiliaryY=compact?r.y+56:y;
    const float smallControlY = y + (h - 26) * .5f;
    const auto divider = [&](float px) {
        g().dl().vline(px, y + 5, y + h - 5, t.toolbarLine);
    };
    // Hint panel: shows what the hovered control does, or the latest status.
    const Rect hintBox{x,compact?auxiliaryY:y,
        compact?std::clamp(r.w-550.f,60.f,460.f):std::clamp(r.w-1352.f,76.f,236.f),h};
    g().inset(hintBox);
    {
        const auto message = toolbarMessage();
        const auto lines = g().font().wrap(message, t.smallFont, hintBox.w - 12);
        const float lineHeight = float(g().font().lineHeight(t.smallFont));
        float ly = hintBox.y + std::max(4.f, (hintBox.h - lineHeight * float(std::min<std::size_t>(2, lines.size()))) * .5f);
        for(std::size_t i = 0; i < lines.size() && i < 2; ++i) {
            std::string line(lines[i]);
            if(i == 1 && lines.size() > 2)line = g().font().ellipsize(line + " ...", t.smallFont, hintBox.w - 12);
            g().text(hintBox.x + 6, ly, line, i == 0 && !g().hintText().empty() ? t.textBright : t.hintText, t.smallFont);
            ly += lineHeight;
        }
    }
    if(!compact)x += hintBox.w + 10;
    // Transport.
    const float tb = r.w < 850 ? 28.f : h;
    const float transportY = y + (h - tb) * .5f;
    const bool modeEditable = !recordingOpen_ && !recordingOwnsTimeline() &&
        !exportFuture_.valid() && !latencyProbe_;
    const float modeWidth = std::max(42.f, std::ceil(g().font().measure("SONG", t.smallFont)) + 16.f);
    const Rect modeSwitch{x, y + 4, modeWidth, 34};
    constexpr float modeRadius = 6.f;
    const auto modeSurface = gui::mix(t.toolbarBottom, t.panelInset, .6f);
    g().panel(modeSwitch, modeSurface, gui::withAlpha(t.toolbarLine, .65f), modeRadius);
    const auto modeHint = L(patternTransport_ ? "Play the song arrangement" : "Play only the current pattern");
    if (g().button("##transport-mode", modeSwitch, gui::ButtonStyle::Flat, modeEditable, modeHint, modeRadius)) {
        try { setPatternTransport(!patternTransport_); }
        catch (const std::exception &e) { status_ = e.what(); }
        g().requestRedraw();
    }
    const Rect modes = modeSwitch.shrink(2);
    guideMark("mode", modeSwitch);
    const auto modeRow = [&](Rect row, bool selected, const char *label) {
        if (selected) {
            const auto tint = gui::mix(modeSurface, t.accent, modeEditable ? .32f : .1f);
            g().dl().roundFill(row, 4.f, tint);
        }
        const auto ink = !modeEditable ? t.textDisabled : selected ? t.textBright : gui::mix(t.text, t.textDim, .55f);
        g().label(row, label, ink, t.smallFont, gui::Align::Center);
    };
    modeRow(modes.takeTop(15), patternTransport_, "PAT");
    modeRow(modes.takeBottom(15), !patternTransport_, "SONG");
    x = modeSwitch.right() + 6;
    const bool recording=recorder_ || midiTake_;
    const bool transportPlaying=playing_ || (rollPreview_ && auditioning_);
    guideMark("play", {x,transportY,tb,tb});
    if(g().iconButton("play",recording?Icon::Stop:transportPlaying?Icon::Pause:Icon::Play,{x,transportY,tb,tb},
                      transportPlaying,L(recording?"Stop":transportPlaying?"Pause":"Play"),!recordingOpen_ || recording,t.green)){
        try {toggleToolbarPlayback();} catch(const std::exception &e) {status_ = e.what();}
        g().requestRedraw();
    }
    x += tb + 2;
    guideMark("stop", {x,transportY,tb,tb});
    if(g().iconButton("stop", Icon::Stop, {x, transportY, tb, tb}, false, L("Stop"))) {
        stopAtPlaybackAnchor();
        g().requestRedraw();
    }
    x += tb + 2;
    if(g().iconButton("record", Icon::Record, {x, transportY, tb, tb}, recording, L("Record audio"), true, t.red)) {
        if(recorder_)finishRecording();
        else openRecording();
    }
    x += tb + 8;
    {
        const bool loop = loop_ || loopRangeActivation_;
        const Rect loopControl{x, smallControlY, 26, 26};
        if(guide_.open && guide_.wanted=="list-unloop" && !document_.loopRange && loop)
            guideMark("list-unloop",loopControl);
        const bool loopEditable = !pluginTake_ && !recorder_;
        if (g().iconButton("loop", Icon::Loop, loopControl, loop, L("Loop"), loopEditable)) toggleLoop();
        if (g().controlResetMenu("loop", loopControl, loopEditable) && loop) toggleLoop();
        x += 28;
        const Rect click{x, smallControlY, 26, 26};
        guideMark("click", click);
        if (g().iconButton("metronome", Icon::Metronome, click, metronome_, L("Metronome")))
            setMetronomeEnabled(!metronome_);
        if (g().controlResetMenu("metronome", click)) setMetronomeEnabled(false);
        x += 28;
        const Rect scroll{x, smallControlY, 26, 26};
        const bool continuous = playbackScroll_ == PlaybackScroll::Continuous;
        if (g().iconButton("playback-scroll", Icon::AutoScroll, scroll, playbackScroll_ != PlaybackScroll::Off,
                           L("Left-click for continuous scrolling. Right-click for page scrolling.")))
            playbackScroll_ = continuous ? PlaybackScroll::Off : PlaybackScroll::Continuous;
        if (g().pressed(1) && !g().anyActive() && g().hoverable(scroll))
            playbackScroll_ = playbackScroll_ == PlaybackScroll::Page ? PlaybackScroll::Off : PlaybackScroll::Page;
        x += 36;
        divider(x - 5);
    }
    // Tempo LCD: drag vertically or double-click for precise input.
    {
        const Rect tempo{x, y, 114, h};
        guideMark("tempo", tempo);
        constexpr auto editKey="tempo-text";
        const auto editId=g().id(editKey);
        const bool editable=!recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
        if(tempoTextEdit_ && (!editable || g().focusLost() || g().modalOpen())) {
            tempoTextEdit_.reset();
            if(g().focused()==editId)g().unfocus();
        }
        const bool preciseTempo = !tempoTextEdit_ && editable && g().hoverable(tempo) && (g().doubleClicked(0) || g().doubleClicked(1));
        if(preciseTempo) {
            g().closeAllPopups();
            tempoTextEdit_=printf1("%.3f",document_.bpm);
            g().focusSelectAll(editId);
        }
        double bpm = document_.bpm;
        if(tempoTextEdit_) {
            const bool enter=g().keyDownAny(Key::Enter);
            const bool commit=g().lcdTextField(editKey, tempo, *tempoTextEdit_, t.accent, "BPM");
            if(commit && enter) {
                const auto &input=*tempoTextEdit_;
                double value=0;
                const auto result=std::from_chars(input.data(),input.data()+input.size(),value);
                if(result.ec==std::errc{} && result.ptr==input.data()+input.size() && std::isfinite(value) && value>=Document::minBpm && value<=Document::maxBpm)
                    bpm=value;
                else {
                    status_=L("Enter a tempo from 1 to 65535 BPM.");
                    g().focusSelectAll(editId);
                }
            }
            if(g().focused()!=editId) {tempoTextEdit_.reset();g().requestRedraw();}
        } else {
            double displayedBpm = document_.bpm;
            if (!liveBaseTempoDeadline_ && rollPreview_) {
                const auto &timeline = auditionGraph_ ? *auditionGraph_->score : document_;
                const TempoMap map(timeline);
                const double seconds = double(auditionEngine_.position()) / (auditionDevice_ ? auditionDevice_->sampleRate() : 48000);
                displayedBpm = map.bpmAt(map.beatAt(seconds));
            } else if (!liveBaseTempoDeadline_ && (playing_ || paused_ || !document_.tempo.empty())) {
                const TempoMap map(playing_ || paused_ ? renderedTimeline() : document_);
                displayedBpm = map.bpmAt(playbackBeat());
            }
            g().lcd(tempo, printf1("%.3f", displayedBpm), t.accent, "BPM");
            if(editable)g().dragNumber("tempo", tempo, bpm, Document::minBpm, Document::maxBpm, g().shift() ? .01 : .1, 120);
            if(g().hoverable(tempo))g().hint(L("Tempo (BPM): drag to adjust, double-click to type"));
        }
        if (!tempoTextEdit_ && !preciseTempo && editable) {
            bool automate = false;
            if (g().controlResetMenu("tempo-lcd", tempo, true, &automate)) bpm = Document::defaultBpm;
            if (automate) selectTempoAutomation();
        }
        if(bpm!=document_.bpm)document_.bpm=std::round(bpm*1000)/1000;
        x += tempo.w + 6;
    }
    // Song position: bar : beat : tick plus clock time.
    {
        // Both PAT and a piano-roll range use a local preview timeline.
        const bool patternPlaying = rollPreview_ && auditionGraph_;
        const auto &timeline = patternPlaying ? *auditionGraph_->score :
            playing_ || paused_ ? renderedTimeline() : document_;
        const TempoMap clock(timeline);
        const double patternSeconds = patternPlaying ? double(auditionEngine_.position()) /
            (auditionDevice_ ? auditionDevice_->sampleRate() : 48000) : 0.;
        const double beat = patternPlaying ? clock.beatAt(patternSeconds) :
            patternTransport_ && !playing_ && !paused_ ? 0. : playbackBeat();
        const double seconds = clock.secondsAt(beat);
        const auto meter = meterAt(patternPlaying ? timeline : document_, beat);
        const double inBar = beat - meter.barStart;
        const double beatLength = 4. / meter.denominator;
        const int beatIndex = int(std::floor(inBar / beatLength + 1e-9));
        const int tick = int(std::floor((inBar - beatIndex * beatLength) / beatLength * 96 + 1e-6));
        char text[48];
        std::snprintf(text, sizeof(text), "%d:%02d:%02d", meter.bar, beatIndex + 1, std::clamp(tick, 0, 95));
        const Rect position{x, y, 118, h};
        if (g().behavior(g().id("song-position-display"), position).clicked) {
            transportClockMode_ = !transportClockMode_;
            g().requestRedraw();
        }
        char timecode[32];
        const auto centiseconds = std::llround(std::max(0., seconds) * 100.);
        std::snprintf(timecode, sizeof(timecode), "%02lld:%02lld:%02lld",
                      centiseconds / 6000, centiseconds / 100 % 60, centiseconds % 100);
        g().lcd(position, transportClockMode_ ? timecode : text, 0, transportClockMode_ ? "M:S:CS" : "B:S:T");
        if (g().controlResetMenu("song-position", position, !recordingOwnsTimeline())) {
            try {setPlaybackCursor(0);} catch (const std::exception &e) {status_ = e.what();}
        }
        if (g().hoverable(position))
            g().hint(L("Click to switch between bars and elapsed time"));
        x += position.w + 6;
        // Time signature and A4 reference.
        // Read the same beat and meter as the adjacent position display. The
        // edit cursor stays at the playback anchor while audio advances.
        const auto current = playing_ || paused_ || patternPlaying ? meter : meterAt(document_, seekBeat_);
        char meterTitle[24];
        std::snprintf(meterTitle, sizeof(meterTitle), "%d/%d", current.numerator, current.denominator);
        constexpr float parameterCaption = 14;
        const auto parameterValue = [&](float width, std::string_view caption) {
            const Rect column{x, y, width, h};
            g().label(column.takeTop(parameterCaption), caption, t.textDim, 10, gui::Align::Center);
            x += width + 6;
            return column.cutTop(parameterCaption);
        };
        const auto meterCaption = L("Time signature");
        const Rect meterBox = parameterValue(std::max(70.f, std::ceil(g().font().measure(meterCaption, 10)) + 4.f), meterCaption);
        const bool meterEditable = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
        // Match the adjacent numeric field, but keep the entire meter a single popup target.
        const auto meterHit=g().behavior(g().id("meter"),meterBox,meterEditable);
        const bool meterOpen=g().isPopupOpen("meter-popup") || meterHit.clicked;
        g().dl().fill(meterBox,t.lcd);
        g().dl().stroke(meterBox,meterOpen?t.accent:meterHit.hovered?t.borderLight:t.fieldBorder);
        g().dl().textIn(g().font(),meterBox.cutLeft(5).cutRight(17),meterTitle,
                        meterEditable?t.lcdText:t.textDisabled,t.fontSize,gui::Align::Center);
        g().icon(meterBox.takeRight(20).centered(12,12),gui::Icon::ChevronDown,
                 !meterEditable?t.textDisabled:meterOpen?t.accent:t.textDim);
        if(meterHit.hovered)g().hint(meterCaption);
        if(meterHit.clicked) {
            // "Apply at cursor" still edits the arrangement at the fixed cursor.
            const auto editMeter = meterAt(document_, seekBeat_);
            meterNumeratorText_ = std::to_string(editMeter.numerator);
            meterDenominatorText_ = std::to_string(editMeter.denominator);
            g().openPopup("meter-popup");
        }
        if(g().beginPopup("meter-popup", meterBox, 290)) {
            Form form(g(), g().popupContent().shrink(6), 128);
            form.pushDisabled(!meterEditable);
            form.textField(L("Numerator"), meterNumeratorText_, {}, false, "4");
            form.textField(L("Denominator"), meterDenominatorText_, {}, false, "4");
            const auto meterValue = [](const std::string &input, int max) {
                int value = 0;
                const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
                return result.ec == std::errc{} && result.ptr == input.data() + input.size() && value >= 1 && value <= max ? value : 0;
            };
            const int numerator = meterValue(meterNumeratorText_, Marker::maxMeterNumerator);
            const int denominator = meterValue(meterDenominatorText_, Marker::maxMeterDenominator);
            const bool apply = g().button(L("Apply at cursor"), form.controlRow(),
                                          gui::ButtonStyle::Accent, meterEditable && numerator && denominator);
            form.popDisabled();
            g().menuRow(form.used() + 12);
            if(apply) {
                const auto at = Beat::fromDouble(seekBeat_);
                auto marker = std::find_if(document_.markers.rbegin(), document_.markers.rend(), [&](const Marker &m) {
                    return m.type == "meter" && m.arrangementGlobal() && m.at == at;
                });
                if(marker == document_.markers.rend()) {
                    document_.markers.push_back({newId(), "meter", "", at});
                    marker = document_.markers.rbegin();
                }
                if(marker->numerator != numerator || marker->denominator != denominator) {
                    marker->numerator = numerator;marker->denominator = denominator;marker->grouping.clear();
                }
                g().closePopup();
            }
            g().endPopup();
        }
        const Rect referenceBox = parameterValue(70, L("A4 Hz"));
        if(guide_.open && guide_.wanted=="reference-field"){
            guideMark("reference-field",referenceBox);
            if(g().hoverable(referenceBox) && !g().down())guide_.armed=true;
        }
        bool automateReference = false;
        double reference = document_.referenceHz;
        if (playing_ || paused_) {
            const auto &timeline = renderedTimeline();
            if (const auto *curve = referenceAutomation(timeline))
                reference = automationValueAtBeat(*curve, beat, timeline.referenceHz);
        }
        const auto applyReference=[&] {
            if(keepNotePositionsOnReferenceEdit_ && reference!=document_.referenceHz) {
                const double ratio=reference/document_.referenceHz;
                for(auto &pattern:document_.patterns)
                    for(auto &note:pattern.notes)
                        if(note.pitch.binding==PitchBinding::AbsoluteHz)note.pitch.value*=ratio;
            }
            document_.referenceHz = reference;
        };
        if (g().number("a4", referenceBox, reference, Document::minAutomatedReferenceHz,
                       Document::maxAutomatedReferenceHz, .1, "%.2f", meterEditable))applyReference();
        if(meterEditable && g().pressed(1) && !g().anyActive() && g().hoverable(referenceBox))
            g().openPopup("reference-context");
        if(g().beginPopup("reference-context",referenceBox,270)) {
            if(g().menuItem(L("Keep note positions when changing A4"), {}, keepNotePositionsOnReferenceEdit_, meterEditable)) {
                keepNotePositionsOnReferenceEdit_=!keepNotePositionsOnReferenceEdit_;
                savePreferences();
            }
            if(g().menuItem(L("Reset to default"), {}, false, meterEditable)) {
                reference=Document::defaultReferenceHz;
                applyReference();
            }
            automateReference=g().menuItem(L("Create automation clip"), {}, false, meterEditable);
            g().endPopup();
        }
        if (automateReference) {
            try {
                ensureAutomation({}, std::string(Document::referenceAutomationKey),
                                 std::clamp(document_.referenceHz, Document::minAutomatedReferenceHz, Document::maxAutomatedReferenceHz));
                openAutomationEditor(8);
            } catch (const std::exception &e) { status_ = L(e.what()); }
        }
        x += 7;
        divider(x - 7);
    }
    // Master volume knob.
    {
        double gain = document_.masterGain;
        const Rect knob{x, y, h, h};
        bool automate = false;
        const bool canAutomate = !recordingOwnsTimeline() && !exportFuture_.valid();
        if(g().knob("master-volume", knob, gain, 0, MixerStrip::maxGain, Document::defaultMasterGain, L("Master gain"),
                    gui::KnobStyle::Unipolar, "%.2f", true, canAutomate ? &automate : nullptr)) {
            if(!mixBefore_)mixBefore_ = document_;
            document_.masterGain = gain;mixEdited_ = true;
        }
        if (automate) selectMixAutomation(0, false, true);
        x += h + 6;
    }
    // Undo / redo / save.
    {
        const bool busy = recorder_ || midiTake_;
        guideMark("note-undo",{x,smallControlY,26,26});
        if(g().iconButton("undo", Icon::Undo, {x, smallControlY, 26, 26}, false, L("Undo"), !busy))restoreHistory(false);
        x += 28;
        if(g().iconButton("redo", Icon::Redo, {x, smallControlY, 26, 26}, false, L("Redo"), !busy))restoreHistory(true);
        x += 28;
        if(g().iconButton("save", Icon::Save, {x, smallControlY, 26, 26}, hasUnsavedChanges(), L("Save .cwv"), true, t.accent)) {
            saveCurrentProject();
        }
        x += 36;
    }
    // Right side: window toggles, output meter, device.
    // Narrow windows keep the primary transport/editing controls on row one;
    // feedback and window navigation occupy row two without overlapping hits.
    float right = r.right() - 8;
    struct Toggle {const char *key;Icon icon;const char *hint;bool on;int action;};
    const Toggle toggles[] = {
        {"win-mixer", Icon::Mixer, "Mixer (F9)", mixerWin_.open, 4},
        {"win-browser", Icon::Browser, "Browser (F8)", browserVisible_, 3},
        {"win-roll", Icon::PianoRoll, "Piano roll (F7)", rollWin_.open, 2},
        {"win-score-preview", Icon::Monitor, "Music Visualization", scorePreviewOpen_, 5},
        {"win-rack", Icon::ChannelRack, "Channel rack (F6)", rackWin_.open, 1},
        {"win-playlist", Icon::Playlist, "Playlist (F5)", playlistWin_.open, 0},
    };
    {
        // Reserve the actual control widths before sizing the device readout.
        // On a single row the CPU panel must clear the Save button.
        const float left=compact?hintBox.right()+6:x;
        const float reserved=32.f*std::size(toggles)+performancePanelWidth_+9+(midiInput_?26:0);
        const float width=std::clamp(right-left-reserved-10,92.f,140.f);
        const float peak = engine_.peak();
        const Rect meter{right - 92, auxiliaryY + 3, 92, 12};
        g().meter(meter, peak, peak, false);
        std::string device = device_ ? printf1("%.0f Hz", device_->sampleRate()) + " / " + std::to_string(device_->period()) : std::string(L("No audio device"));
        g().label({right - width, auxiliaryY + 18, width, 14}, device, t.textDim, 10, gui::Align::Right);
        const auto tuning=tuningDisplayName(document_.tuning,document_.edo);
        g().label({right - width, auxiliaryY + 30, width, 14}, tuning, t.textDim, 10, gui::Align::Right);
        right -= width + 10;
    }
    for(const auto &toggle : toggles) {
        right -= 32;
        const Rect box{right, auxiliaryY + (h - 30) * .5f, 30, 30};
        if(guide_.open) {
            if(toggle.icon==Icon::Browser)guideMark("browser-show",box);
            const auto target=guide_.wanted;
            if((toggle.icon==Icon::Monitor && target.starts_with("score-")) ||
               (toggle.icon==Icon::Playlist && target.starts_with("list-")) ||
               (toggle.icon==Icon::ChannelRack && target.starts_with("rack-")) ||
               (toggle.icon==Icon::PianoRoll && (target.starts_with("roll-") || target=="link-advanced")) ||
               (toggle.icon==Icon::Mixer && target.starts_with("mix-")))
                guide_.launcher=box.intersect(g().screen());
        }
        if(g().iconButton(toggle.key, toggle.icon, box, toggle.on, L(toggle.hint))) {
            switch(toggle.action) {
            case 0: if(playlistWin_.open && g().isWindowFront("playlist"))playlistWin_.open = false;else showPlaylist();break;
            case 1: togglePanel("rack",rackWin_.open);break;
            case 2: if(rollWin_.open && g().isWindowFront("roll"))rollWin_.open = false;else showPianoRoll();break;
            case 3: browserVisible_ = !browserVisible_;break;
            case 5: if(scorePreviewOpen_ && g().isWindowFront("score-preview")) scorePreviewOpen_ = false;
                    else openScorePreview();break;
            default: togglePanel("mixer",mixerWin_.open);break;
            }
        }
    }
    if(midiInput_){
        g().icon({right - 26, auxiliaryY + (h - 18) * .5f, 18, 18}, Icon::Midi, t.green);
        right-=26;
    }
    right-=performancePanelWidth_+9;
    drawAudioPerformance({right,auxiliaryY+1,performancePanelWidth_,40});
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
    const auto pitch=autoPitch_ && !pluginFailure_ && !exportFuture_.valid() && playbackCompileError_.empty()
        ? autoPitchStatus() : std::string{};
    const std::string message = (playbackCompileTicket_ || engine_.playbackUpdatePending()) ? L("Preparing playback update...") :
        !pitch.empty() ? pitch : L(status_.c_str());
    if(rollReferenceFocus_ && rollWin_.open && g().isWindowFront("roll") && !pluginFailure_ &&
       !exportFuture_.valid() && playbackCompileError_.empty()) {
        const auto hint=L("Roll follow paused · Esc to resume");
        const float w=g().font().measure(hint,t.smallFont)+4;
        if(row.remaining()>=w+row.gap+g().font().measure(message,t.smallFont))
            g().label(row.fromRight(w),hint,t.accent,t.smallFont,gui::Align::Right);
    }
    const Rect text = row.rest();
    g().label(text, message, t.text, t.smallFont);
    if(!playbackCompileError_.empty() && g().hoverable(text))g().tooltip(playbackCompileError_);
}

// ---------------------------------------------------------------- shortcuts
void AppShell::shortcuts() {
    if(g().keyboardCaptured() || g().modalOpen())return;
    if(!recordingOpen_ || recorder_) {
        if(g().key(Key::Space, gui::ModNone, false)) {
            try {
                if(midiTake_)finishMidiRecording(true);
                else if (scorePreviewOpen_ && g().isWindowFront("score-preview")) {
                    if (scorePreviewPlaying_) pauseScorePreview();
                    else if (scorePreviewScene_)
                        playScorePreview(scorePreviewPosition_ >= scorePreviewDuration() ? 0. : scorePreviewPosition_);
                } else toggleTransport();
            } catch(const std::exception &e) {status_ = e.what();}
        }
    }
    if(g().key(Key::F5, gui::ModNone, false)) {if(playlistWin_.open && g().isWindowFront("playlist"))playlistWin_.open = false;else showPlaylist();}
    if(g().key(Key::F6, gui::ModNone, false)) {togglePanel("rack",rackWin_.open);}
    if(g().key(Key::F7, gui::ModNone, false)) {if(rollWin_.open && g().isWindowFront("roll"))rollWin_.open = false;else showPianoRoll();}
    if(g().key(Key::F8, gui::ModNone, false))browserVisible_ = !browserVisible_;
    if(!recordingOpen_ && g().key(Key::F9, gui::ModNone, false)) {togglePanel("mixer",mixerWin_.open);}
    if(midiTake_ || recordingOpen_)return;
    if(g().key(Key::S, gui::ModCtrl, false)) {
        saveCurrentProject();
    }
    if(g().key(Key::S, gui::ModCtrl | gui::ModShift, false))saveProjectAs();
    if(g().key(Key::O, gui::ModCtrl, false))openProject();
    if(g().key(Key::N, gui::ModCtrl, false))requestProjectAction(ProjectAction::New);
    if(g().key(Key::R, gui::ModCtrl, false) && (!exportFuture_.valid() || exportRenderActive_))openExportSettings();
}
} // namespace cw
