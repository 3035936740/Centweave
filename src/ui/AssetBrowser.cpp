// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "platform/FileDialogs.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cmath>
namespace cw {
void AppShell::startWaveform(){
    if(waveformFuture_.valid())return;
    const auto path=sf2Path();waveformJobAsset_=document_.channels[channelIndex_].asset;
    waveformCancel_=std::make_shared<std::atomic<bool>>(false);auto cancel=waveformCancel_;
    waveformFuture_=std::async(std::launch::async,[path,cancel]{return SampleAsset::waveform(path,256,cancel.get());});
    status_=L("Loading waveform in background...");
}
void AppShell::pollWaveform(){
    if(!waveformFuture_.valid() || waveformFuture_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
    const bool notify=!pluginFailure_ && channelIndex_<document_.channels.size() && document_.channels[channelIndex_].asset==waveformJobAsset_;
    try{auto result=waveformFuture_.get();if(!waveformCancel_->load()){waveform_=std::move(result);waveformAsset_=waveformJobAsset_;if(notify)status_="Decoded sample waveform (peak envelope).";}}
    catch(const std::exception &e){if(!waveformCancel_->load() && notify)status_=e.what();}
}
void AppShell::refreshBrowser() {
    const bool recovering=!browserError_.empty();
    browserPath_=pathToUtf8(browserDirectory_);
    try {
        browserEntries_ = listAssets(browserDirectory_);
        browserError_.clear();
        if(!selectedAsset_.empty() && std::none_of(browserEntries_.begin(),browserEntries_.end(),[&](const auto &entry){return !entry.directory && entry.path==selectedAsset_;}))selectedAsset_.clear();
        savePreferences();
        if(recovering)status_="Asset folder loaded.";
    } catch (const std::exception &e) {
        browserEntries_.clear();selectedAsset_.clear();browserScroll_=0;browserError_=e.what();
        status_=std::string(L("Cannot open asset folder:"))+" "+browserPath_;
    }
}
void AppShell::useAsset(const std::filesystem::path &file, std::optional<std::size_t> replace) {
    try {
        if(!replace || *replace>=document_.channels.size())stop();
        auto before = document_;
        channelIndex_ = assignAsset(document_, file, replace);
        selected_.clear();
        waveform_.clear();
        sfPath_ = pathToUtf8(sf2Path());
        changed(before);
        status_ = replace ? "Instrument replaced; notes preserved."
                          : "Instrument added. Draw notes in its lane; Play validates the asset.";
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
bool AppShell::assetDropTarget(gui::Rect r, std::optional<std::size_t> replace) {
    std::string payload;
    if (!g().dropTarget(r, "asset", &payload))return false;
    useAsset(pathFromUtf8(payload), replace);
    return true;
}
void AppShell::previewAsset(const std::filesystem::path &file,bool fullLength) {
    if (latencyProbe_) {
        status_=L("Finish latency calibration first");
        return;
    }
    try {
        if(midiAudioEngine_==&auditionEngine_)releaseMidiNotes();
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if (auditionDevice_ && !auditionDevice_->stop()) {
            auditionDevice_.reset();
            throw std::runtime_error("Audio stop failed; check device connection.");
        }
        Document preview;
        assignAsset(preview, file, 0);
        preview.masterGain = document_.masterGain;
        preview.mixer = document_.mixer;
        preview.channels[0].mixer = 0;
        preview.patterns[0].notes.push_back(
            {newId(), Beat(0), Beat(1), Pitch{}, .8, preview.channels[0].id});
        preview.clips[0].length = Beat(2);
        if(fullLength){
            const auto sample=SampleAsset::inspect(file);
            const auto length=Beat::fromDouble(TempoMap(preview).beatAt(double(sample.frames)/sample.sampleRate));
            preview.patterns[0].notes.back().duration=length;
            preview.patterns[0].notes.back().velocity=1;
            preview.clips[0].length=length;
            auto &parameters=preview.channels[0].sampler;
            parameters.attack=parameters.decay=parameters.release=0;parameters.sustain=1;
        }
        auditionEngine_.prepare(preview, file,
                                (auditionDevice_ ? auditionDevice_->sampleRate() : 48000), false, pluginWorkerExecutable(),auditionDevice_?auditionDevice_->pluginBridgeFrames():512);
        auditionEngine_.setLoop(false);
        if (auditionDevice_)
            auditionDevice_->start();
        auditioning_ = true;
        auditionChannel_.clear();
        status_ = "Previewing sample; project notes unchanged.";
    } catch (const std::exception &e) {
        auditioning_=false;auditionChannel_.clear();
        status_ = e.what();
    }
}
void AppShell::prepareKeyboardAudition() {
    keyboardMain_ = playing_ || (enginePreviewing_ && !paused_);
    keyboardChannel_ = keyboardMain_ ? channelIndex_ : 0;
    if (!keyboardMain_) {
        if (!auditionDevice_ && !headlessAudio_)
            auditionDevice_ = std::make_unique<MiniaudioBackend>(auditionEngine_, audioSettings_);
        if (!auditioning_ || auditionChannel_ != document_.channels[channelIndex_].id) {
            detachMidiAudio();
            if (auditionDevice_)
                auditionDevice_->stop();
            Document preview;
            preview.channels = {document_.channels[channelIndex_]};
            preview.mixer = document_.mixer;
            preview.masterGain = document_.masterGain;
            preview.patterns[0].notes.clear();
            auditionEngine_.prepare(preview, base_,
                                    (auditionDevice_ ? auditionDevice_->sampleRate() : 48000), false, pluginWorkerExecutable(),auditionDevice_?auditionDevice_->pluginBridgeFrames():512);
            auditionEngine_.setAuditionOnly(true);
            auditionEngine_.setLoop(false);
            primeMidiControls(auditionEngine_,0);
            if (auditionDevice_)
                auditionDevice_->start();
            auditioning_ = true;
            auditionChannel_ = document_.channels[channelIndex_].id;
        }
    }
}
void AppShell::keyboardOn(double hz) {
    if(latencyProbe_)return;
    try {
        keyboardOff();
        if (!device_ && !headlessAudio_)
            throw std::runtime_error("No audio device. WAV export is available.");
        prepareKeyboardAudition();
        keyboardId_ = (std::uint64_t(1) << 63) | previewCounter_++;
        if (!(keyboardMain_ ? engine_ : auditionEngine_)
                 .previewNote(keyboardId_, keyboardChannel_, hz, .8, true))
            throw std::runtime_error("Audition queue is full");
        keyboardHz_ = hz;
        status_ = "Keyboard audition; release to stop the note.";
    } catch (const std::exception &e) {
        status_ = e.what();
        keyboardId_ = 0;
    }
}
void AppShell::keyboardOff() {
    if (keyboardId_) {
        (keyboardMain_ ? engine_ : auditionEngine_)
            .previewNote(keyboardId_, keyboardChannel_, 440, .8, false);
        keyboardId_ = 0;
        if(status_=="Keyboard audition; release to stop the note.")status_="Keyboard key released.";
    }
    keyboardHz_ = 0;
    activeKey_ = -1;
}
void AppShell::browser(gui::Rect area) {
    using gui::Icon;
    using gui::Rect;
    const auto &t = g().theme();
    g().dl().fill(area, t.panelDark);
    // Header with folder tools.
    const bool narrowHeader=area.w<240;
    const float headerHeight=narrowHeader?54.f:28.f;
    const Rect header = area.takeTop(headerHeight);
    g().dl().gradient(header, t.panelLight, t.panel);
    g().dl().hline(header.x, header.right(), header.bottom() - 1, t.border);
    g().icon({header.x + 8, header.y + 7, 14, 14}, Icon::Browser, t.accent);
    g().label({header.x+28,header.y,narrowHeader?header.w-36:90.f,28},L("BROWSER"),t.textBright,t.smallFont);
    gui::Row tools(narrowHeader?Rect{header.x+4,header.y+29,header.w-8,22}:header.shrink(4,3),1);
    if (g().iconButton("browser-preview", Icon::Headphones, tools.fromRight(22), autoPreview_, L("Preview on click")))
        autoPreview_ = !autoPreview_;
    if (g().iconButton("browser-refresh", Icon::Recovery, tools.fromRight(22), false, L("Refresh")))
        refreshBrowser();
    if (g().iconButton("browser-up", Icon::Up, tools.fromRight(22), false, L("Up"), browserDirectory_.has_parent_path())) {
        browserDirectory_ = browserDirectory_.parent_path();
        refreshBrowser();
    }
    if (g().iconButton("browser-folder", Icon::FolderOpen, tools.fromRight(22), false, L("Choose folder")))
        requestFile(FileDialogKind::Folder, [this](const std::filesystem::path &dir) {
            browserDirectory_ = dir;
            refreshBrowser();
        });
    Rect body = area.cutTop(headerHeight).shrink(4, 4);
    if (g().textField("browser-path", body.takeTop(22), browserPath_, {}, true, true)) {
        browserDirectory_ = pathFromUtf8(browserPath_);
        refreshBrowser();
    }
    body = body.cutTop(26);
    g().textField("browser-search", body.takeTop(22), browserSearch_, L("Search WAV / SF2"));
    body = body.cutTop(26);
    const bool stackedButtons=area.w<260;
    const auto help=L("Drag files into Channels or onto the piano roll. Double-click to replace.");
    std::string search = browserSearch_;
    std::transform(search.begin(), search.end(), search.begin(), [](unsigned char c) {return char(std::tolower(c));});
    std::vector<const AssetEntry *> shown;
    for (const auto &entry : browserEntries_) {
        auto folded = pathToUtf8(entry.path.filename());
        std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char c) {return char(std::tolower(c));});
        if (search.empty() || folded.find(search) != std::string::npos)
            shown.push_back(&entry);
    }
    if(!selectedAsset_.empty() && std::none_of(shown.begin(),shown.end(),[&](const auto *entry){return !entry->directory && entry->path==selectedAsset_;}))selectedAsset_.clear();
    const float helpHeight=g().wrappedHeight(body.w,help,t.smallFont);
    const float buttonHeight=selectedAsset_.empty()?0.f:stackedButtons?74.f:22.f;
    const float footer=std::max(selectedAsset_.empty()?52.f:80.f,helpHeight+buttonHeight+12);
    const Rect list = body.cutBottom(footer);
    g().inset(list);
    const float rowH = 20;
    const Rect view = list.shrink(1);
    const auto origin = g().beginScroll("browser-files", view, float(shown.size()) * rowH + 4, browserScroll_);
    std::filesystem::path navigate;
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const auto &entry = *shown[i];
        const Rect row{view.x, origin.y + 2 + float(i) * rowH, view.w - (float(shown.size()) * rowH + 4 > view.h ? 10.f : 0.f), rowH};
        if (row.bottom() < view.y || row.y > view.bottom())
            continue;
        gui::Gui::Scope scope(g(), pathToUtf8(entry.path));
        const auto name = pathToUtf8(entry.path.filename());
        const auto press = g().behavior(g().id("entry"), row);
        const bool selected = selectedAsset_ == entry.path;
        if (selected) {g().dl().fill(row, t.selection);g().dl().fill({row.x, row.y, 2, row.h}, t.accent);}
        else if (press.hovered) g().dl().fill(row, t.hover);
        const bool sf2 = !entry.directory && assetKind(entry.path) == "sf2";
        g().icon({row.x + 6, row.y + 3, 14, 14}, entry.directory ? Icon::Folder : sf2 ? Icon::SoundFont : Icon::AudioFile, entry.directory ? t.accent : sf2 ? t.blue : t.green);
        g().label({row.x + 25, row.y, row.w - 28, row.h}, name, selected ? t.textBright : t.text, t.smallFont);
        if (press.hovered) g().hint(pathToUtf8(entry.path));
        if (press.pressed && !entry.directory) {
            selectedAsset_ = entry.path;
            if (autoPreview_ && assetKind(entry.path) == "sampler")
                previewAsset(entry.path);
        }
        if (press.doubleClicked) {
            if (entry.directory) navigate = entry.path;
            else useAsset(entry.path, channelIndex_);
        }
        if (!entry.directory && press.held && !g().dragging()) {
            const auto at = g().pressPosition();
            if (std::abs(g().mouse().x - at.x) + std::abs(g().mouse().y - at.y) > 6)
                g().startDrag("asset", pathToUtf8(std::filesystem::absolute(entry.path)), name);
        }
    }
    g().endScroll();
    if (shown.empty()) {
        if(!browserError_.empty()) {
            g().textWrapped(list.shrink(8),std::string(L("Folder unavailable."))+"\n"+L("Choose another folder or go up."),t.red,t.smallFont);
            if(g().hoverable(list))g().tooltip(browserError_);
        }else g().label(list, L(browserEntries_.empty() ? "Empty folder" : "No matches"), t.textDim, t.smallFont, gui::Align::Center);
    }
    if (!navigate.empty()) {
        browserDirectory_ = navigate;
        refreshBrowser();
    }
    gui::Column foot({list.x, list.bottom() + 6, list.w, footer - 6}, 4);
    if (!selectedAsset_.empty()) {
        gui::Row buttons(foot.next(stackedButtons?74.f:22.f), 4);
        const float w = (buttons.area.w - 8) / 3;
        gui::Column vertical(buttons.area,4);
        if (g().button(L("Preview"),stackedButtons?vertical.next(22):buttons.next(w)))previewAsset(selectedAsset_);
        if (g().button(L("Replace channel"),stackedButtons?vertical.next(22):buttons.next(w)))useAsset(selectedAsset_,channelIndex_);
        if (g().button(L("Add channel"),stackedButtons?vertical.next(22):buttons.next(w)))useAsset(selectedAsset_,{});
    }
    g().textWrapped(foot.rest(),help,t.textDim,t.smallFont);
}
} // namespace cw
