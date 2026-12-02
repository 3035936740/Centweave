// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "core/PatternClone.h"
#include "core/AudioLoopRecording.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/FileDialogs.h"
#include "ui/AppShell.h"
#include "ui/PunchRangeView.h"
#include "project/PartStretch.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
using gui::Icon;
using gui::Rect;
double AppShell::playlistBeatAt(float x, std::optional<bool> bypassSnap) const {
    const double beat=std::max(0.,double(playlistFirstBeat_+(x-playlistDropRect_.x)/playlistBeatWidth_));
    return document_.timeSnap && !bypassSnap.value_or(g_->alt())?std::round(beat*4)/4:beat;
}
void AppShell::importAudioClip(const std::filesystem::path &path,double at,int,double sourceOffsetSeconds){
    importAudioClips({&path,1},at,sourceOffsetSeconds);
}
void AppShell::importAudioClips(std::span<const std::filesystem::path> paths,double at,double sourceOffsetSeconds,bool recordedTake){
    if(paths.empty())return;
    if(paths.size()>32 || document_.channels.size()>32-paths.size())
        throw std::runtime_error("32 instrument channel limit");
    const TempoMap tempo(document_);
    auto before=document_;
    auto next=before;
    for(const auto &path:paths){
        const auto sample=SampleAsset::inspect(path);
        const auto timing=audioClipTiming(tempo,at,sourceOffsetSeconds,sample.frames,sample.sampleRate,recordedTake);
        const auto row=next.channels.size();
        Channel channel;
        channel.id=newId();channel.name=pathToUtf8(path.stem());channel.kind="sampler";channel.asset=pathToUtf8(path);
        channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
        channel.sampler.sustain=1;
        channel.sampler.startSeconds=timing.sampleStartSeconds;
        channel.mixer=std::min(int(row+1),int(document_.mixer.size()-1));
        Pattern pattern;
        pattern.id=newId();pattern.name=channel.name;
        pattern.notes.push_back({newId(),Beat{},timing.length,Pitch{},1,channel.id});
        Clip clip;
        clip.id=newId();clip.patternId=pattern.id;clip.start=timing.start;clip.length=timing.length;clip.row=int(row);clip.channelId=channel.id;
        next.channels.push_back(std::move(channel));next.patterns.push_back(std::move(pattern));next.clips.push_back(std::move(clip));
    }
    // Validate the entire batch before stopping playback or editing the project.
    validate(next);
    stop();
    if(document_!=before){
        // Stop can capture live state. Keep it as the undo baseline and append
        // the validated tracks to it instead of overwriting stopped edits.
        auto stopped=document_;
        if(stopped.channels.size()>32-paths.size())throw std::runtime_error("32 instrument channel limit");
        for(std::size_t i=0;i<paths.size();++i){
            auto &channel=next.channels[before.channels.size()+i];
            auto &clip=next.clips[before.clips.size()+i];
            clip.row=int(stopped.channels.size());
            channel.mixer=std::min(clip.row+1,int(stopped.mixer.size()-1));
            stopped.channels.push_back(std::move(channel));
            stopped.patterns.push_back(std::move(next.patterns[before.patterns.size()+i]));
            stopped.clips.push_back(std::move(clip));
        }
        validate(stopped);
        before=document_;
        next=std::move(stopped);
    }
    document_=std::move(next);
    channelIndex_=document_.channels.size()-1;
    patternIndex_=document_.patterns.size()-1;
    changed(before);
}
bool AppShell::recordingOwnsTimeline() const noexcept {
    return midiTake_ || recorder_ || pluginTake_ || pluginLoopPreview_ || recordingFuture_.valid();
}
void AppShell::queueRecordingLoopRange(PlaylistLoopRange range){
    nextRecordingLoopRange_=std::move(range);
    status_="Loop range queued for after this take.";
}
void AppShell::applyQueuedRecordingLoopRange(){
    if(recordingOwnsTimeline() || rangeDragging_)return;
    nextRecordingLoopEditor_.reset();
    if(!nextRecordingLoopRange_)return;
    const auto range=*nextRecordingLoopRange_;
    nextRecordingLoopRange_.reset();
    commitPlaylistLoopRange(range);
    status_="Queued loop range applied.";
}
void AppShell::commitPlaylistLoopRange(PlaylistLoopRange range){
    const auto before=document_;
    document_.loopRange=true;
    document_.loopStart=range.start;
    document_.loopEnd=range.end;
    if(loopRangeActivation_ && !loopRangeActivation_->targets(document_))clearLoopRangeActivation();
    if(!playing_ || (preparedDocument_ && preparedDocument_->loopRange && !engine_.hasPreparedProgramSources() &&
        preparedDocument_->loopStart==document_.loopStart && preparedDocument_->loopEnd==document_.loopEnd)){
        clearLoopRangeActivation();
        loop_=true;
        engine_.setLoop(true);
    }else if(const auto token=engine_.loopModeToken();!(token&1)){
        loopRangeActivation_=LoopRangeActivation{token,true,document_.loopStart,document_.loopEnd};
        if(before==document_ && preparedDocument_)updatePlaybackAfterEdit(*preparedDocument_);
    }
    changed(before);
}
void AppShell::finishPlaylistRangeDrag(){
    if(!rangeDragging_)return;
    rangeDragging_=false;
    if(recordingOwnsTimeline())queueRecordingLoopRange(rangeDraft_);
    else {
        nextRecordingLoopRange_.reset();
        commitPlaylistLoopRange(rangeDraft_);
    }
}
void AppShell::recordingLoopRangeControls(Form &form){
    if(nextRecordingLoopRange_){
        char beats[64];
        std::snprintf(beats,sizeof beats,"%.3f - %.3f",
            nextRecordingLoopRange_->start.value(),nextRecordingLoopRange_->end.value());
        form.valueRow(L("Queued loop range"),beats);
    }
    if(form.smallButton(L(nextRecordingLoopEditor_?"Hide loop range editor":"Next loop range..."))){
        if(nextRecordingLoopEditor_)nextRecordingLoopEditor_.reset();
        else if(nextRecordingLoopRange_)
            nextRecordingLoopEditor_.emplace(nextRecordingLoopRange_->start.value(),nextRecordingLoopRange_->end.value());
        else nextRecordingLoopEditor_.emplace(document_.loopStart.value(),document_.loopEnd.value());
    }
    if(nextRecordingLoopEditor_){
        auto &[start,end]=*nextRecordingLoopEditor_;
        form.number(L("Loop start / beats"),start,0,1000000,.25);
        form.number(L("Loop end / beats"),end,0,1000000,.25);
        const PlaylistLoopRange range{Beat::fromDouble(start),Beat::fromDouble(end)};
        form.pushDisabled(range.start.value()>=range.end.value());
        if(form.smallButton(L("Queue loop range"))){
            queueRecordingLoopRange(range);
            nextRecordingLoopEditor_.reset();
        }
        form.popDisabled();
    }
    if(nextRecordingLoopRange_ && form.smallButton(L("Cancel queued loop range"))){
        nextRecordingLoopRange_.reset();
        status_="Queued loop range canceled.";
    }
}
void AppShell::finishPlaylistClipDrag() {
    if (!clipDragging_)
        return;
    clipDragging_ = false;
    clipResizing_ = false;
    changed(clipBefore_);
}
void AppShell::playlist() {
    if (!playlistWin_.open)
        return;
    playlistWin_.rect.w=std::max(260.f,playlistWin_.rect.w);
    playlistWin_.rect.h=std::max(160.f,playlistWin_.rect.h);
    if (!g().beginWindow("playlist", L("Playlist - Arrangement"), playlistWin_.rect, &playlistWin_.open, gui::WindowCanMaximize, Icon::Playlist,{260,160})) {
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    const Rect content = g().windowContent();
    const bool compact=content.w<390;
    const float toolbarHeight=compact?64.f:32.f;
    const Rect strip = content.takeTop(toolbarHeight);
    g().dl().gradient(strip, t.panelLight, t.panel);
    g().dl().hline(strip.x, strip.right(), strip.bottom() - 1, t.border);
    gui::Row bar(strip.shrink(6,4).takeTop(24),3);
    if (g().iconButton("snap", Icon::Magnet, bar.next(24), document_.timeSnap, L("Time snap (Alt bypasses)")))
        document_.timeSnap = !document_.timeSnap;
    g().label(bar.next(36), L("Zoom"), t.textDim, t.smallFont, gui::Align::Right);
    g().slider("zoom", bar.next(110).shrink(0, 3), playlistBeatWidth_, 8.f, 180.f, "%.0f");
    bar.next(4);
    if(compact)bar=gui::Row({strip.x+6,strip.y+36,strip.w-12,24},3);
    if (g().iconButton("automation", Icon::Automation, bar.next(24), automationVisible_, L("Automation")))
        automationVisible_ = !automationVisible_;
    if (g().iconButton("import", Icon::Wave, bar.next(24), false, L("Import audio clip"), document_.channels.size() < 32))
        requestFile(FileDialogKind::AudioFile, [this](const std::filesystem::path &file) {
            try {importAudioClip(file, seekBeat_, 0);} catch (const std::exception &e) {status_ = e.what();}
        });
    if (g().iconButton("tempo", Icon::Tempo, bar.next(24), tempoOpen_, L("Tempo map"))) {
        tempoEditBeat_=seekBeat_;
        tempoEdit_ = TempoMap(document_).bpmAt(tempoEditBeat_);
        tempoOpen_ = !tempoOpen_;
    }
    const bool hasClip = std::any_of(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {return c.id == clipSelection_;});
    if (g().iconButton("part", Icon::Gear, bar.next(24), partPropertiesOpen_, L("Part properties"), hasClip))
        partPropertiesOpen_ = !partPropertiesOpen_;
    bar.next(6);
    if (document_.loopRange && bar.remaining() > 260) {
        char text[96];
        std::snprintf(text, sizeof(text), "%s %.2f - %.2f", L("Loop range"), document_.loopStart.value(), document_.loopEnd.value());
        g().label(bar.next(150), text, t.accent, t.smallFont);
        if (g().button(L("Use arrangement"), bar.next(110)))
            document_.loopRange = false;
    }
    if (bar.remaining() > 80)
        g().label(bar.rest(), L("Draw clips; drag moves; right edge trims; Ctrl copies; double click edits; ruler seeks."), t.textDim, t.smallFont, gui::Align::Right);
    playlistEditor(content.cutTop(toolbarHeight));
    g().endWindow();

    // Part properties dialog for the selected clip.
    auto f = dialog("part-properties", L("Part properties"), partPropertiesOpen_, 380);
    if (f) {
        auto selected = std::find_if(document_.clips.begin(), document_.clips.end(), [&](auto &c) {return c.id == clipSelection_;});
        if (selected == document_.clips.end())
            f->dim(L("Select a part in the playlist."));
        else {
            const bool busy=exportFuture_.valid() || recorder_ || midiTake_ || pluginTake_;
            f->pushDisabled(busy);
            f->checkbox(L("Repeat part"), selected->repeat);
            double source = selected->sourceOffset.value(), period = selected->loopLength.value(), length = selected->length.value();
            if (f->number(L("Source beat"), source, 0, 1000000, .25, "%.3f"))
                selected->sourceOffset = Beat::fromDouble(source);
            if (f->number(L("Loop beats"), period, std::max(.25, length / 4096), 1000000, .25, "%.3f"))
                selected->loopLength = Beat::fromDouble(period);
            if (f->number(L("Part beats"), length, .25, selected->repeat ? selected->loopLength.value() * 4096 : 1000000., .25, "%.3f"))
                selected->length = Beat::fromDouble(length);
            if (selected->repeat && selected->length.value() > selected->loopLength.value() * 4096)
                selected->repeat = false;
            f->checkbox(L("Mute part"), selected->muted);
            f->dim(L("The source window repeats; trimming never deletes original notes."));
            f->separator();f->heading(L("Pitch-preserving time stretch"));
            f->number(L("Beat length multiplier"),partStretchRatio_,.25,4,.01,"%.3f");
            char target[64];std::snprintf(target,sizeof(target),"%.3f",selected->length.value()*partStretchRatio_);
            f->valueRow(L("Stretched part beats"),target);
            f->dim(L("Sampler parts only. Creates a new audio track, mutes the original part and keeps mixer processing live. Undo restores the original. End release tails are excluded."));
            f->pushDisabled(!canStretchPart(document_,selected->id));
            if(f->button(L("Render stretched audio"),gui::ButtonStyle::Accent)){
                const auto id=selected->id;const auto beats=selected->length.value()*partStretchRatio_;startPartStretch(id,beats);
            }
            f->popDisabled();f->popDisabled();
            if(partStretchJob_){
                std::snprintf(target,sizeof(target),"%.0f%%",100*partStretchProgress_.load(std::memory_order_relaxed));f->valueRow(L("Stretch progress"),target);
                if(f->button(L("Cancel time stretch")))exportCancel_=true;
            }
        }
    }
    endDialog("part-properties", f);
}
void AppShell::playlistEditor(Rect area) {
    const auto &t = g().theme();
    auto &dl = g().dl();
    const float automationH = automationVisible_ ? std::min(190.f, area.h * .45f) : 0;
    if (automationVisible_)
        automationPanel({area.x, area.bottom() - automationH, area.w, automationH});
    area = area.cutBottom(automationH);
    const float header = 126, rowHeight = 46, ruler = 24;
    const Rect rulerRect{area.x + header, area.y, area.w - header, ruler};
    const Rect headers{area.x, area.y + ruler, header, area.h - ruler};
    const Rect grid{area.x + header, area.y + ruler, area.w - header, area.h - ruler};
    playlistDropRect_ = grid;
    const auto mouse = g().mouse();
    auto x = [&](double beat) {return grid.x + float(beat - playlistFirstBeat_) * playlistBeatWidth_;};
    auto beatAt = [&](float px) {return playlistBeatAt(px);};
    auto clipRow = [&](const Clip &clip) {
        const auto track = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &c) {return c.id == clip.channelId;});
        return track == document_.channels.end() ? clip.row : int(track - document_.channels.begin());
    };
    const int channels = int(document_.channels.size());
    const int visibleRows = int(std::ceil(grid.h / rowHeight));
    trackOffset_ = std::clamp(trackOffset_, 0, std::max(0, channels - 1));
    dl.fill(area, t.gridBg);
    // ----- track headers and row backgrounds
    dl.pushClip({area.x, grid.y, area.w, grid.h});
    for (int row = trackOffset_; row < trackOffset_ + visibleRows; ++row) {
        const float yy = grid.y + float(row - trackOffset_) * rowHeight;
        const Rect head{area.x, yy, header, rowHeight};
        dl.fill({grid.x, yy, grid.w, rowHeight}, row % 2 ? t.gridRowBlack : t.gridRowWhite);
        dl.hline(area.x, area.right(), std::floor(yy + rowHeight - 1), t.gridBar);
        if (row >= channels) {
            dl.fill(head, t.panelDark);
            continue;
        }
        auto &track = document_.channels[std::size_t(row)];
        gui::Gui::Scope scope(g(), track.id);
        const bool selected = row == int(channelIndex_);
        dl.gradient(head, selected ? gui::lighten(t.panel, .06f) : t.panel, t.panelAlt);
        dl.vline(head.right() - 1, head.y, head.bottom(), t.border);
        dl.fill({head.x, head.y + 2, 4, head.h - 4}, t.clipColors[std::size_t(row) % t.clipColors.size()]);
        if (selected)
            dl.stroke(head.shrink(1), t.accent);
        g().label({head.x + 10, head.y + 5, header - 40, 16}, track.name, selected ? t.textBright : t.text, t.smallFont);
        g().label({head.x + 10, head.y + 22, header - 40, 14}, track.kind, t.textDim, 10);
        bool on = !track.muted;
        if (g().led("mute", {head.right() - 26, head.y + 6, 16, 16}, on, L("Mute track"))) {
            if (!mixBefore_) mixBefore_ = document_;
            track.muted = !on;
            mixEdited_ = true;
        }
        const auto press = g().behavior(g().id("header"), {head.x, head.y, header - 32, head.h});
        if (press.pressed)
            selectChannel(std::size_t(row));
        if (press.doubleClicked)
            channelSettingsOpen_ = true;
        playlistTrackDropRects_[std::size_t(row)] = head.intersect(headers);
        if(assetDropTarget(head,std::size_t(row))){dl.popClip();return;}
    }
    dl.popClip();
    // ----- time grid
    const double right = playlistFirstBeat_ + grid.w / playlistBeatWidth_;
    dl.pushClip(grid);
    if (playlistBeatWidth_ >= 10)
        for (int i = int(std::floor(playlistFirstBeat_)); i <= int(std::ceil(right)); ++i)
            dl.vline(std::floor(x(i)), grid.y, grid.bottom(), t.gridBeat);
    dl.popClip();
    struct BarLabel {float x;int bar;};
    std::vector<BarLabel> bars;
    {
        double bar = meterAt(document_, playlistFirstBeat_).barStart;
        for (int n = 0; n < 2000 && bar <= right; ++n) {
            const auto meter = meterAt(document_, bar + 1e-8);
            bars.push_back({x(bar), meter.bar});
            double next = bar + meter.numerator * 4. / meter.denominator;
            for (auto &mark : document_.markers)
                if (mark.type == "meter" && mark.at.value() > bar + 1e-7 && mark.at.value() < next)
                    next = mark.at.value();
            bar = next;
        }
    }
    dl.pushClip(grid);
    for (const auto &bar : bars)
        dl.vline(std::floor(bar.x), grid.y, grid.bottom(), t.gridBar);
    dl.popClip();
    // ----- clips
    int hit = -1;
    dl.pushClip(grid);
    for (std::size_t i = 0; i < document_.clips.size(); ++i) {
        const auto &clip = document_.clips[i];
        const int row = clipRow(clip);
        const float left = x(clip.start.value()), rightX = x(clip.start.value() + clip.length.value());
        const float top = grid.y + float(row - trackOffset_) * rowHeight + 2, bottom = top + rowHeight - 5;
        const auto pat = std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == clip.patternId;});
        if (pat == document_.patterns.end() || rightX < grid.x || left > grid.right() || bottom < grid.y || top > grid.bottom())
            continue;
        const bool selected = clipSelection_ == clip.id;
        const gui::Rgba base = clip.muted ? t.panelLight : t.clipColors[std::size_t(std::max(0, row)) % t.clipColors.size()];
        const Rect box{left, top, std::max(4.f, rightX - left), bottom - top};
        dl.roundFill(box, 2, gui::withAlpha(gui::darken(base, .45f), clip.muted ? .5f : .92f));
        dl.roundFill({box.x, box.y, box.w, 15}, 2, clip.muted ? t.panelLight : base);
        dl.roundStroke(box, 2, selected ? t.textBright : gui::darken(base, .55f), selected ? 2.f : 1.f);
        dl.pushClip(box.intersect(grid));
        dl.text(g().font(), box.x + 5, box.y + 1, pat->name, gui::darken(base, .75f), t.smallFont);
        std::vector<ClipNote> preview;
        try {preview = clipNotes(clip, *pat);} catch (const std::exception &e) {status_ = e.what();}
        if (!preview.empty()) {
            float low = 1e9f, high = -1e9f;
            for (const auto &instance : preview) {
                const float midi = float(69 + 12 * std::log2(std::max(1e-6, instance.note->pitch.hz(document_.referenceHz)) / document_.referenceHz));
                low = std::min(low, midi);high = std::max(high, midi);
            }
            if (high - low < 12) {const float mid = (low + high) * .5f;low = mid - 6;high = mid + 6;}
            for (const auto &instance : preview) {
                const float a = left + float(instance.start) * playlistBeatWidth_, b = left + float(instance.end) * playlistBeatWidth_;
                if (b < grid.x || a > grid.right())continue;
                const float midi = float(69 + 12 * std::log2(std::max(1e-6, instance.note->pitch.hz(document_.referenceHz)) / document_.referenceHz));
                const float yy = box.y + 18 + (1 - (midi - low) / (high - low)) * (box.h - 22);
                dl.fill({a + 1, std::round(yy), std::max(1.5f, b - a - 1), 2}, gui::lighten(base, .35f));
            }
        }
        if (clip.repeat)
            for (double boundary = clip.loopLength.value(); boundary < clip.length.value(); boundary += clip.loopLength.value())
                dl.vline(left + float(boundary) * playlistBeatWidth_, box.y + 15, box.bottom(), gui::withAlpha(t.yellow, .7f));
        dl.popClip();
        if (mouse.x >= std::max(left, grid.x) && mouse.x < rightX && mouse.y >= top && mouse.y <= bottom)
            hit = int(i);
    }
    const double cursor = playbackBeat();
    const float cx = x(cursor);
    const float anchorX = x(playbackAnchor_.value_or(cursor));
    if(std::abs(anchorX-cx)>1)
        dl.vline(anchorX, grid.y, grid.bottom(), gui::withAlpha(t.playhead, .55f));
    dl.vline(cx, grid.y, grid.bottom(), t.playhead, playing_ ? 2.f : 1.f);
    dl.popClip();
    if (recordingPunchEnabled_)
        drawPunchRange(dl, {grid.x, area.y}, grid.w, area.h, ruler, playlistFirstBeat_, playlistBeatWidth_, punchInBeat_, punchOutBeat_);
    // ----- ruler
    dl.gradient(rulerRect, t.rulerTop, t.rulerBottom);
    dl.fill({area.x, area.y, header, ruler}, t.panelDark);
    dl.hline(area.x, area.right(), rulerRect.bottom() - 1, t.border);
    dl.pushClip(rulerRect);
    const bool recordingRange=recordingOwnsTimeline();
    if(document_.loopRange || (rangeDragging_ && !recordingRange)){
        const auto range=rangeDragging_ && !recordingRange?rangeDraft_:PlaylistLoopRange{document_.loopStart,document_.loopEnd};
        const float a=x(range.start.value()),b=x(range.end.value());
        dl.fill({a,rulerRect.y,b-a,rulerRect.h},t.loopRange);
    }
    const auto queued=rangeDragging_ && recordingRange?std::optional{rangeDraft_}:nextRecordingLoopRange_;
    if(queued){
        const float a=x(queued->start.value()),b=x(queued->end.value()),top=rulerRect.y+1;
        dl.hline(a,b,top,t.marker,2);
        dl.vline(a,top,top+7,t.marker);
        dl.vline(b,top,top+7,t.marker);
    }
    for (const auto &bar : bars) {
        dl.vline(std::floor(bar.x), rulerRect.y + 12, rulerRect.bottom(), t.rulerText);
        dl.text(g().font(), bar.x + 4, rulerRect.y + 2, std::to_string(bar.bar), t.rulerText, t.smallFont);
    }
    for (const auto &point : document_.tempo) {
        char label[32];
        std::snprintf(label, sizeof(label), "%.0f", point.bpm);
        dl.text(g().font(), x(point.at.value()) + 4, rulerRect.y + 12, label, t.marker, 9);
    }
    dl.triangle({anchorX - 6, rulerRect.bottom() - 10}, {anchorX + 6, rulerRect.bottom() - 10}, {anchorX, rulerRect.bottom() - 2}, t.playhead);
    dl.popClip();
    // ----- ruler input: left seeks, right drag sets the loop range
    const auto rulerPress = g().behavior(g().id("playlist-ruler"), rulerRect);
    if (rulerPress.hovered)
        g().hint(L(recordingRange?"Right-drag queues the loop range for after this take":"Click to seek; right-drag sets the loop range"));
    if (!recordingRange && rulerPress.held && (rulerPress.pressed || g().mouseDelta().x != 0))
        setPlaybackCursor(beatAt(mouse.x));
    if (rulerPress.hovered && g().pressed(1)) {
        rangeDragging_ = true;
        rangeAnchor_ = beatAt(mouse.x);
        rangeDraft_={Beat::fromDouble(rangeAnchor_),Beat::fromDouble(rangeAnchor_+.25)};
        bool compatibleSources=bool(preparedDocument_);
        if(preparedDocument_)for(std::size_t i=0;i<preparedDocument_->channels.size();++i){
            const auto &source=preparedDocument_->channels[i];
            compatibleSources&=isBuiltinInstrument(source) || source.kind=="clap" || source.kind=="vst3";
        }
        if(!recordingRange && (!playing_ || !compatibleSources || playlistLoopPreview_))stop();
    }
    if (rangeDragging_) {
        if (g().down(1) || g().released(1)) {
            const double pos = beatAt(mouse.x);
            rangeDraft_={Beat::fromDouble(std::min(pos,rangeAnchor_)),Beat::fromDouble(std::max(pos,rangeAnchor_)+.25)};
        }
        if (!g().down(1))
            finishPlaylistRangeDrag();
    }
    // ----- drops: audio files become clips, channels become empty note parts
    {
        std::string payload;
        if (g().dropTarget(grid, "asset", &payload)) {
            try {importAudioClip(pathFromUtf8(payload), beatAt(mouse.x), std::clamp(int((mouse.y - grid.y) / rowHeight), 0, 127));}
            catch (const std::exception &e) {status_ = e.what();}
        }
        if (g().dropTarget(grid, "channel", &payload)) {
            const auto track = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &c) {return c.id == payload;});
            if (track != document_.channels.end()) {
                const auto before = document_;
                stop();
                const int row = int(track - document_.channels.begin());
                Pattern part;
                part.id = newId();
                part.name = track->name + " " + std::to_string(document_.patterns.size() + 1);
                Clip clip;
                clip.id = newId();
                clip.patternId = part.id;
                clip.channelId = track->id;
                clip.start = Beat::fromDouble(beatAt(mouse.x));
                clip.row = row;
                const auto meter = meterAt(document_, clip.start.value());
                clip.length = Beat::fromDouble(meter.numerator * 4. / meter.denominator);
                document_.patterns.push_back(part);
                document_.clips.push_back(clip);
                patternIndex_ = document_.patterns.size() - 1;
                channelIndex_ = std::size_t(row);
                clipSelection_ = clip.id;
                changed(before);
            }
        }
    }
    // ----- clip editing
    const auto press = g().behavior(g().id("arrangement"), grid);
    const bool inGrid = press.hovered && int((mouse.y - grid.y) / rowHeight) + trackOffset_ < channels;
    if (press.hovered && hit >= 0) {
        const auto &c = document_.clips[std::size_t(hit)];
        g().setCursor(mouse.x > x(c.start.value() + c.length.value()) - 9 ? gui::Cursor::ResizeH : gui::Cursor::Move);
    }
    if (inGrid && hit >= 0 && press.doubleClicked) {
        auto &c = document_.clips[std::size_t(hit)];
        patternIndex_ = std::size_t(std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == c.patternId;}) - document_.patterns.begin());
        if (!c.channelId.empty()) {
            const auto track = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &tr) {return tr.id == c.channelId;});
            channelIndex_ = std::size_t(track - document_.channels.begin());
        } else if (!document_.patterns[patternIndex_].notes.empty()) {
            const auto track = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &tr) {return tr.id == document_.patterns[patternIndex_].notes.front().channelId;});
            channelIndex_ = std::size_t(track - document_.channels.begin());
        }
        channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
        firstBeat_ = 0;
        noteSelection_.clear();
        selected_.clear();
        finishPlaylistClipDrag();
        showPianoRoll();
    } else if (inGrid && press.pressed) {
        if(hit<0 || recorder_ || midiTake_ || pluginTake_ || pluginLoopPreview_)stop();
        clipBefore_ = document_;
        if (hit < 0) {
            Clip clip;
            clip.id = newId();
            const int row = std::clamp(trackOffset_ + int((mouse.y - grid.y) / rowHeight), 0, channels - 1);
            channelIndex_ = std::size_t(row);
            Pattern part;
            part.id = newId();
            part.name = document_.channels[std::size_t(row)].name + " " + std::to_string(document_.patterns.size() + 1);
            document_.patterns.push_back(part);
            patternIndex_ = document_.patterns.size() - 1;
            clip.patternId = part.id;
            clip.channelId = document_.channels[std::size_t(row)].id;
            clip.start = Beat::fromDouble(beatAt(mouse.x));
            clip.row = row;
            const auto meter = meterAt(document_, clip.start.value());
            clip.length = Beat::fromDouble(meter.numerator * 4. / meter.denominator);
            document_.clips.push_back(clip);
            hit = int(document_.clips.size() - 1);
        } else if (g().ctrl()) {
            auto copy = document_.clips[std::size_t(hit)];
            copy.id = newId();
            auto part = *std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == copy.patternId;});
            renewPatternIds(part);
            copy.patternId = part.id;
            document_.patterns.push_back(std::move(part));
            document_.clips.push_back(copy);
            hit = int(document_.clips.size() - 1);
        }
        auto &c = document_.clips[std::size_t(hit)];
        clipSelection_ = c.id;
        const auto pattern = std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == c.patternId;});
        if (pattern != document_.patterns.end())
            patternIndex_ = std::size_t(pattern - document_.patterns.begin());
        clipDragStart_ = c.start.value();
        clipDragLength_ = c.length.value();
        clipDragRow_ = clipRow(c);
        clipDragX_ = mouse.x;
        clipDragY_ = mouse.y;
        clipResizing_ = mouse.x > x(c.start.value() + c.length.value()) - 9;
        clipDragging_ = true;
    }
    if (inGrid && hit >= 0 && press.rightClicked) {
        if(recorder_ || midiTake_ || pluginTake_ || pluginLoopPreview_)stop();
        auto before = document_;
        document_.clips.erase(document_.clips.begin() + hit);
        changed(before);
        clipSelection_.clear();
    }
    if (clipDragging_) {
        auto found = std::find_if(document_.clips.begin(), document_.clips.end(), [&](auto &c) {return c.id == clipSelection_;});
        if (found != document_.clips.end() && g().down(0)) {
            const double delta = (mouse.x - clipDragX_) / playlistBeatWidth_;
            auto snap = [&](double value) {return document_.timeSnap && !g().alt() ? std::round(value * 4) / 4 : value;};
            if (clipResizing_)
                found->length = Beat::fromDouble(std::clamp(snap(clipDragLength_ + delta), .25, found->repeat ? found->loopLength.value() * 4096 : 1000000.));
            else {
                found->start = Beat::fromDouble(std::max(0., snap(clipDragStart_ + delta)));
                found->row = std::clamp(clipDragRow_ + int(std::round((mouse.y - clipDragY_) / rowHeight)), 0, channels - 1);
                const auto target = document_.channels[std::size_t(found->row)].id;
                if (target != found->channelId && (!found->channelId.empty() || found->row != clipDragRow_)) {
                    auto part = std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == found->patternId;});
                    if (std::count_if(document_.clips.begin(), document_.clips.end(), [&](auto &c) {return c.patternId == found->patternId;}) > 1) {
                        auto copy = *part;
                        renewPatternIds(copy);
                        found->patternId = copy.id;
                        document_.patterns.push_back(std::move(copy));
                        part = document_.patterns.end() - 1;
                    }
                    found->channelId = target;
                    retargetPattern(*part,document_.channels[std::size_t(found->row)]);
                }
            }
        }
        if (!g().down(0))
            finishPlaylistClipDrag();
    }
    // ----- wheel: rows; Ctrl zoom; Shift pan
    const bool over = g().hoverable(area);
    if (over && g().wheel().y != 0) {
        const float wheel = g().wheel().y;
        if (g().ctrl()) {
            const double anchor = playlistFirstBeat_ + (mouse.x - grid.x) / playlistBeatWidth_;
            playlistBeatWidth_ = std::clamp(playlistBeatWidth_ * float(std::pow(1.15, wheel)), 8.f, 180.f);
            playlistFirstBeat_ = float(std::max(0.0, anchor - (mouse.x - grid.x) / playlistBeatWidth_));
        } else if (g().shift())
            playlistFirstBeat_ = std::max(0.f, playlistFirstBeat_ - wheel * 80 / playlistBeatWidth_);
        else
            trackOffset_ = std::clamp(trackOffset_ - int(wheel), 0, std::max(0, channels - 1));
        g().consumeWheel();
    }
    if (over && g().wheel().x != 0) {
        playlistFirstBeat_ = std::max(0.f, playlistFirstBeat_ + g().wheel().x * 80 / playlistBeatWidth_);
        g().consumeWheel();
    }
    if (over && g().down(2))
        playlistFirstBeat_ = std::max(0.f, playlistFirstBeat_ - g().mouseDelta().x / playlistBeatWidth_);
    // Horizontal scrollbar across the arrangement.
    {
        double end = 32;
        for (const auto &clip : document_.clips)
            end = std::max(end, clip.start.value() + clip.length.value() + 16);
        const float view = grid.w / playlistBeatWidth_;
        float offset = playlistFirstBeat_;
        g().scrollbar("playlist-scroll", {grid.x, grid.bottom() - 9, grid.w, 9}, offset, float(std::max(end, double(offset + view))), view, false);
        playlistFirstBeat_ = std::max(0.f, offset);
    }
}
} // namespace cw
