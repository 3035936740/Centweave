// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AutomationEdit.h"
#include "core/AssetLibrary.h"
#include "core/InstrumentNames.h"
#include "core/ArrangementRows.h"
#include "core/Paths.h"
#include "core/ChannelSolo.h"
#include "core/BeatMath.h"
#include "core/PatternClone.h"
#include "core/PatternEdit.h"
#include "core/AudioLoopRecording.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/FileDialogs.h"
#include "project/BundledAssets.h"
#include "ui/AppShell.h"
#include "ui/WaveformColumns.h"
#include "ui/TimelineRuler.h"
#include "ui/ExampleProjects.h"
#include "ui/AutomationCurveDrawing.h"
#include "ui/EditorAbout.h"
#include "ui/DragEdgeScroll.h"
#include "ui/ArrangementTrackColor.h"
#include "ui/RollMarkerTimeline.h"
#include "ui/PunchRangeView.h"
#include "project/PartStretch.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <unordered_map>
namespace cw {
using gui::Icon;
using gui::Rect;
namespace {
constexpr float playlistMinRowHeight = 18, playlistMaxRowHeight = 320;
}
Clip AppShell::makeArrangementPatternClip(const Pattern &pattern, int row, double at) const {
    Clip clip;
    clip.id = newId();
    clip.patternId = pattern.id;
    clip.start = Beat::fromDouble(at);
    clip.row = row;
    const auto meter = meterAt(document_, at);
    double length = meter.numerator * 4. / meter.denominator;
    for(const auto &note : pattern.notes)
        length = std::max(length, note.start.value() + note.duration.value());
    clip.length = Beat::fromDouble(length);
    return clip;
}

namespace {
constexpr std::array trackIcons{Icon::None,Icon::Note,Icon::Wave,Icon::Automation,Icon::PianoRoll,Icon::SoundFont,Icon::Microphone};
constexpr const char *trackIconLabels[]={"Automatic","Notes","Audio","Automation","Piano roll","SoundFont","Microphone"};
constexpr std::array audioClipIcons{Icon::Wave,Icon::AudioFile,Icon::Microphone,Icon::Note,Icon::SoundFont};
constexpr const char *audioClipIconLabels[]{"Waveform","Audio file","Microphone","Notes","SoundFont"};
static_assert(audioClipIcons.size()==AudioClipSettings::maxIcon+1);

bool pickerContains(std::span<const std::string> ids, std::string_view id) {
    return std::ranges::find(ids, id) != ids.end();
}

bool togglePickerItem(std::vector<std::string> &ids, const std::string &id) {
    if (std::erase(ids, id)) return false;
    ids.push_back(id);
    return true;
}

gui::Rgba arrangementClipText(gui::Rgba background) {
    const double brightness=.2126*gui::red(background)+.7152*gui::green(background)+.0722*gui::blue(background);
    return brightness >= 141 ? gui::rgba(16,21,25) : gui::rgba(250,250,250);
}

const Channel *audioPartChannel(const Document &document,const Clip &clip);
void eraseArrangementClips(Document &document,const std::unordered_set<std::string> &ids) {
    // Upgrade linked sources from older projects before their last placement disappears.
    for(const auto &clip:document.clips) {
        if(!ids.contains(clip.id))continue;
        const auto *channel=audioPartChannel(document,clip);
        if(!channel)continue;
        const auto pattern=std::ranges::find(document.patterns,clip.patternId,&Pattern::id);
        if(pattern->arrangementOnly && (!pattern->audioClip || pattern->audioClip->channelId.empty()))
            bindAudioClipChannel(*pattern,channel->id);
    }
    std::unordered_set<std::string> sources;
    std::erase_if(document.clips,[&](const Clip &clip) {
        if(!ids.contains(clip.id))return false;
        sources.insert(clip.patternId);
        return true;
    });
    for(const auto &source : sources)removeUnusedArrangementSource(document,source);
}

std::string copyPlaylistSource(Document &document, const Clip &clip) {
    auto copy = *std::ranges::find(document.patterns, clip.patternId, &Pattern::id);
    if (clip.channelScoped) keepPatternChannel(copy, clip.channelId);
    renewPatternIds(copy);
    copy.arrangementOnly = true;
    const auto id = copy.id;
    clonePatternMarkers(document, clip.patternId, id);
    if (clip.channelScoped) std::erase_if(document.markers, [&](const Marker &marker) {
        return marker.patternId == id && marker.channelId != clip.channelId;
    });
    document.patterns.push_back(std::move(copy));
    return id;
}

bool isAudioPart(const Clip &clip,const Pattern &pattern,const Channel &channel) {
    return channel.kind=="sampler" && !channel.asset.empty() &&
        (clip.audioSource || (pattern.audioClip && audioClipChannelId(pattern)==channel.id) ||
         isLegacyAudioPart(pattern,channel));
}
const Channel *audioPartChannel(const Document &document,const Clip &clip,const Pattern &pattern) {
    const auto id=clip.channelId.empty()?audioClipChannelId(pattern):std::string_view(clip.channelId);
    const auto channel=std::ranges::find(document.channels,id,&Channel::id);
    return channel!=document.channels.end() && isAudioPart(clip,pattern,*channel)?&*channel:nullptr;
}
const Channel *audioPartChannel(const Document &document,const Clip &clip) {
    const auto pattern=std::ranges::find(document.patterns,clip.patternId,&Pattern::id);
    return pattern==document.patterns.end()?nullptr:audioPartChannel(document,clip,*pattern);
}
const Channel *audioSourceChannel(const Document &document,const Pattern &pattern) {
    if(!pattern.arrangementOnly)return nullptr;
    const auto channel=std::ranges::find(document.channels,audioClipChannelId(pattern),&Channel::id);
    return channel!=document.channels.end() && channel->kind=="sampler" && !channel->asset.empty()?&*channel:nullptr;
}
std::string applyAudioFade(Document &document,const Channel &channel,const Clip &clip,double start,double end,bool fadeIn) {
    constexpr double floorDb=-60., guardBeats=.0001;
    if(!(start<end) || start<0 || end>1000000)throw std::invalid_argument("Invalid audio fade range");
    auto found=std::ranges::find_if(document.automation,[&](const AutomationLane &lane){
        return lane.channelId==channel.id && lane.parameter=="gainDb";
    });
    if(found==document.automation.end()){
        document.automation.push_back({newId(),channel.id,"gainDb",true,false,{}});
        found=std::prev(document.automation.end());
        found->anchorPatternId=clip.patternId;
        found->anchorClipId=clip.id;
    }
    if(!found->enabled && !found->points.empty())
        throw std::invalid_argument("Enable the track volume automation before adding a fade.");
    const auto base=std::clamp(20*std::log10(std::max(.001,channel.gain)),floorDb,12.);
    const auto original=*found;
    const auto originalAt=[&](double beat){return automationValueAtBeat(original,beat,base);};
    const auto first=recordingBeat(start), last=recordingBeat(end);
    if(first==last)throw std::invalid_argument("Invalid audio fade range");
    const auto put=[&](Beat at,double value,AutomationShape shape){
        auto point=std::ranges::lower_bound(found->points,at.value(),{},[](const AutomationPoint &p){return p.at.value();});
        if(point!=found->points.end() && point->at==at){point->value=value;point->shape=shape;}
        else found->points.insert(point,{newId(),at,value,shape});
    };
    if(start>0){
        const auto before=recordingBeat(std::max(0.,start-guardBeats));
        if(before!=first)put(before,originalAt(before.value()),AutomationShape::Hold);
    }
    const auto fadeAt=[&](Beat at){
        const auto phase=std::clamp((at.value()-first.value())/(last.value()-first.value()),0.,1.);
        const auto level=fadeIn?phase:1-phase;
        const auto value=originalAt(at.value())+20*std::log10(std::max(.001,level));
        put(at,std::clamp(value,floorDb,12.),AutomationShape::Linear);
    };
    for(const auto &point:original.points)
        if(point.at.value()>=first.value() && point.at.value()<=last.value())fadeAt(point.at);
    constexpr int segments=24;
    for(int i=0;i<=segments;++i)fadeAt(recordingBeat(std::lerp(start,end,double(i)/segments)));
    if(end<1000000){
        const auto after=recordingBeat(std::min(1000000.,end+guardBeats));
        if(after!=last)put(after,originalAt(after.value()),AutomationShape::Inherit);
    }
    found->enabled=true;
    return found->id;
}
}
double AppShell::playlistBeatAt(float x, std::optional<bool> bypassSnap) const {
    return snapPlaylistBeat(playlistFirstBeat_+(x-playlistDropRect_.x)/playlistBeatWidth_, bypassSnap.value_or(g_->alt()));
}
double AppShell::playlistBarEnd(const MeterPosition &meter) const {
    double end = meter.barStart + 4. * meter.numerator / meter.denominator;
    for (const auto &mark : document_.markers)
        if (mark.type == "meter" && mark.arrangementGlobal() && mark.at.value() > meter.barStart + 1e-7)
            end = std::min(end, mark.at.value());
    return end;
}
std::pair<double, double> AppShell::playlistSnapNeighbors(double beat) const {
    const auto meter = meterAt(document_, beat);
    const double step = timeGridStep(meter);
    const double end = std::min(1000000., playlistBarEnd(meter));
    const double cell = std::max(0., std::floor((beat - meter.barStart) / step));
    const double lower = meter.barStart + cell * step;
    return {std::min(lower, end), std::min(lower + step, end)};
}
double AppShell::snapPlaylistBeat(double beat, bool bypass) const {
    beat = std::clamp(beat, 0., 1000000.);
    if (!document_.timeSnap || bypass) return beat;
    const auto [lower, upper] = playlistSnapNeighbors(beat);
    return beat - lower < upper - beat ? lower : upper;
}
void AppShell::appendSamplePart(Document &project, std::size_t row, double at, const SampleFileInfo &sample,
                                double offsetSeconds, bool recordedTake) {
    const auto timing = audioClipTiming(TempoMap(project), at, offsetSeconds, sample.frames, sample.sampleRate, recordedTake);
    auto &channel = project.channels[row];
    channel.sampler.attack = channel.sampler.decay = channel.sampler.release = 0;
    channel.sampler.sustain = 1;
    channel.sampler.startSeconds = timing.sampleStartSeconds;
    Pattern pattern;
    pattern.id = newId();
    pattern.name = channel.name;
    pattern.arrangementOnly = true;
    bindAudioClipChannel(pattern,channel.id);
    pattern.notes.push_back({newId(), Beat{}, timing.length, Pitch{}, 1, channel.id});
    Clip clip;
    clip.id = newId();
    clip.patternId = pattern.id;
    clip.channelId = channel.id;
    clip.start = timing.start;
    clip.length = timing.length;
    clip.row = firstFreeArrangementRow(project);
    clip.audioSource = true;
    clip.channelScoped = true;
    project.patterns.push_back(std::move(pattern));
    project.clips.push_back(std::move(clip));
}
void AppShell::selectImportedAudio() {
    patternIndex_ = activeUserPatternIndex();
    clipSelection_ = document_.clips.back().id;
    playlistAudioSourceId_ = document_.clips.back().patternId;
    playlistAudioSelection_ = {playlistAudioSourceId_};
    const int visibleRows = std::max(1, int(playlistDropRect_.h / playlistRowHeight_));
    const int row = document_.clips.back().row;
    trackOffset_ = std::clamp(trackOffset_, float(std::max(0, row - visibleRows + 1)), float(row));
    status_ = L("Audio clips imported.");
}
void AppShell::invalidateWaveforms(const std::string &asset) {
    // A completed decode may still be waiting for its UI tick. Invalidate
    // that result too, even if the next project uses the same file name.
    if (asset.empty() || asset == playlistWaveformAsset_)
        playlistWaveformCancel_.store(true);
    if (asset.empty()) playlistWaveforms_.clear();
    else playlistWaveforms_.erase(asset);
    if (waveformCancel_ && (asset.empty() || asset == waveformJobAsset_))
        waveformCancel_->store(true);
    if (asset.empty() || asset == waveformAsset_) {
        waveform_.clear();
        waveformAsset_.clear();
    }
}
void AppShell::pollPlaylistWaveform() {
    if (playlistWaveformJob_.valid() &&
        playlistWaveformJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::vector<float> peaks;
        try { peaks = playlistWaveformJob_.get(); }
        catch (const std::exception &) {}
        if (!playlistWaveformCancel_.load())
            playlistWaveforms_.insert_or_assign(std::move(playlistWaveformAsset_), std::move(peaks));
    }
}
const std::vector<float> *AppShell::playlistWaveform(const std::string &asset) {
    const auto found = playlistWaveforms_.find(asset);
    if (found != playlistWaveforms_.end()) return &found->second;
    if (!playlistWaveformJob_.valid()) {
        playlistWaveformAsset_ = asset;
        auto path=pathFromUtf8(asset);
        if(path.is_relative())path=base_/path;
        // Only one decode can own the flag. It is reset after get(), never while running.
        playlistWaveformCancel_.store(false);
        playlistWaveformJob_ = std::async(std::launch::async, [path = std::move(path), cancel = &playlistWaveformCancel_] {
            return SampleAsset::waveform(path, 1024, cancel);
        });
    }
    return nullptr;
}
void AppShell::importAudioClip(const std::filesystem::path &path,double at,int,double sourceOffsetSeconds){
    importAudioClips({&path,1},at,sourceOffsetSeconds);
}
void AppShell::importAudioClips(std::span<const std::filesystem::path> paths,double at,double sourceOffsetSeconds,bool recordedTake){
    if(paths.empty())return;
    constexpr auto maxRows = std::size_t(std::numeric_limits<int>::max());
    if(paths.size()>maxRows || document_.channels.size()>maxRows-paths.size())
        throw std::runtime_error("Too many instrument tracks");
    auto before=document_;
    auto next=before;
    for(const auto &path:paths){
        const auto sample=SampleAsset::inspect(path);
        const auto row=next.channels.size();
        Channel channel;
        channel.id=newId();channel.name=uniqueInstrumentName(next.channels, pathToUtf8(path.stem()));channel.kind="sampler";
        channel.asset=pathToUtf8(std::filesystem::absolute(path));
        makeBundledAssetRelative(channel.asset,base_);
        channel.mixer=std::min(int(row+1),int(next.mixer.size()-1));
        next.channels.push_back(std::move(channel));
        appendSamplePart(next, row, at, sample, sourceOffsetSeconds, recordedTake);
    }
    // Validate the entire batch before stopping playback or editing the project.
    validate(next);
    stop();
    if(document_!=before){
        // Stop can capture live state. Keep it as the undo baseline and append
        // the validated tracks to it instead of overwriting stopped edits.
        auto stopped=document_;
        if(stopped.channels.size()>maxRows-paths.size())throw std::runtime_error("Too many instrument tracks");
        for(std::size_t i=0;i<paths.size();++i){
            auto &channel=next.channels[before.channels.size()+i];
            auto &clip=next.clips[before.clips.size()+i];
            clip.row=firstFreeArrangementRow(stopped);
            channel.mixer=std::min(int(stopped.channels.size())+1,int(stopped.mixer.size()-1));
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
    changed(before);
    selectImportedAudio();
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
    // changed() also writes transport feedback. Keep a take failure or
    // detached-clip warning visible while committing this separate edit.
    const auto takeStatus=status_;
    commitPlaylistLoopRange(range);
    status_=range.preserveTakeStatus?takeStatus:"Queued loop range applied.";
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
    if(rangeDraft_.start.value()>=rangeDraft_.end.value())return;
    if(recordingOwnsTimeline())queueRecordingLoopRange(rangeDraft_);
    else {
        nextRecordingLoopRange_.reset();
        commitPlaylistLoopRange(rangeDraft_);
        if(guide_.open && guide_.wanted=="list-bgm")
            guide_.observed=rangeDraft_.start==Beat{examples::testamentLoopStart} && rangeDraft_.end==Beat{examples::testamentLoopEnd};
        playbackAnchor_=rangeDraft_.start.value();
        if(!playing_) {
            seekBeat_=*playbackAnchor_;
            restartResumePoint_.reset();
            loop_=true;
            engine_.setLoop(true);
        }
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
    if(guide_.open && !clipResizing_ && !playlistPainting_ &&
       (guide_.wanted=="list-place" || guide_.wanted=="list-move")){
        const auto now=std::ranges::find(document_.clips,clipSelection_,&Clip::id);
        const auto old=std::ranges::find(clipBefore_.clips,clipSelection_,&Clip::id);
        if(now!=document_.clips.end() && !now->audioSource){
            if(guide_.wanted=="list-place" && old==clipBefore_.clips.end())guide_.observed=true;
            if(guide_.wanted=="list-move" && old!=clipBefore_.clips.end() &&
               (old->row!=now->row || old->start!=now->start))guide_.observed=true;
        }
    }
    clipDragging_ = false;
    clipResizing_ = false;
    playlistPainting_ = false;
    playlistDragCloned_ = false;
    playlistDragRowShift_ = 0;
    playlistDragClips_.clear();
    changed(std::move(clipBefore_));
}
static bool detachArrangementAutomation(Document &document, std::string_view id) {
    if (id.empty()) {
        document.tempoOutsideArrangement = true;
        document.tempoAutomationRow.reset();
    } else {
        const auto lane = std::ranges::find(document.automation, id, &AutomationLane::id);
        if (lane == document.automation.end()) return false;
        lane->outsideArrangement = true;
        lane->arrangementRow.reset();
    }
    return true;
}

void AppShell::deletePlaylistClips(const std::unordered_set<std::string> &ids,
                                   const std::unordered_set<std::string> &automationIds) {
    if (ids.empty() && automationIds.empty()) return;
    finishPlaylistClipDrag();
    auto before = document_;
    if (!ids.empty()) {
        eraseArrangementClips(document_, ids);
        reconcilePatternSelection(before);
    }
    for (const auto &id : automationIds) detachArrangementAutomation(document_, id);
    if (playlistAutomationSelection_ && automationIds.contains(*playlistAutomationSelection_))
        playlistAutomationSelection_.reset();
    changed(std::move(before));
}
void AppShell::removeArrangementRow(int row) {
    const std::array rows{row};
    try {removeArrangementRows(rows);}
    catch (const std::exception &error) {status_ = L(error.what());}
}

void AppShell::removeArrangementRows(std::span<const int> rows) {
    if (rows.empty()) return;
    const auto picked = [rows](int row) {return std::ranges::binary_search(rows, row);};
    auto next = document_;
    pinArrangementAutomationRows(next);
    std::unordered_set<std::string> ids;
    for (const auto &clip : next.clips)
        if (picked(clip.row)) ids.insert(clip.id);
    eraseArrangementClips(next, ids);
    std::vector<std::string> automationIds;
    for (const auto &lane : next.automation)
        if (!lane.outsideArrangement && lane.arrangementRow && picked(*lane.arrangementRow))
            automationIds.push_back(lane.id);
    if (!next.tempoOutsideArrangement && next.tempoAutomationRow && picked(*next.tempoAutomationRow))
        automationIds.emplace_back();
    for (const auto &id : automationIds) eraseAutomationClipContent(next, id);
    for (const int row : rows) eraseArrangementTrack(next, row);
    std::erase_if(next.arrangementSoloRows,picked);
    const auto remap = [rows](int source) {
        return source - int(std::ranges::lower_bound(rows, source) - rows.begin());
    };
    remapArrangementRows(next, remap);
    validate(next);
    auto before = std::exchange(document_, std::move(next));
    auto oldSelection = std::exchange(playlistTrackSelection_, {});
    for (const int row : oldSelection)
        if (!picked(row)) playlistTrackSelection_.insert(remap(row));
    reconcilePatternSelection(before);
    changed(std::move(before));
    g().requestRedraw();
}

void AppShell::playlist() {
    if (!g().dragging("arrangement-picker-group")) playlistPickerDrag_.reset();
    if (!playlistWin_.open) {
        playlistViewDrag_.reset();
        finishPlaylistClipDrag();
        playlistSelecting_ = false;
        playlistSliceStart_.reset();
        playlistEraseSweep_.reset();
        playlistRangeButton_=-1;
        rangeDragging_=false;
        playlistDragScrollVelocity_ = 0;
        playlistClipScrollSpeed_ = 0;
        playlistPanSpeed_ = {};
        playlistOwnsClipDrop_ = false;
        return;
    }
    playlistWin_.rect.w=std::max(260.f,playlistWin_.rect.w);
    playlistWin_.rect.h=std::max(160.f,playlistWin_.rect.h);
    const bool front = g().isWindowFront("playlist");
    if (!g().beginWindow("playlist", L("Playlist - Arrangement"), playlistWin_.rect, &playlistWin_.open, gui::WindowCanMaximize, Icon::Playlist,{260,160})) {
        playlistViewDrag_.reset();
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    const Rect content = g().windowContent();
    const bool compact=content.w<590;
    const float toolbarHeight=compact?64.f:32.f;
    const Rect strip = content.takeTop(toolbarHeight);
    g().dl().gradient(strip, t.panelLight, t.panel);
    g().dl().hline(strip.x, strip.right(), strip.bottom() - 1, t.border);
    gui::Row bar(strip.shrink(6,4).takeTop(24),2);
    using gui::Key;
    struct Tool { RollTool tool; Icon icon; Key key; const char *hint; };
    constexpr Tool tools[] = {{RollTool::Draw, Icon::Pencil, Key::P, "Draw (P)"},
        {RollTool::Paint, Icon::Brush, Key::B, "Paint (B)"}, {RollTool::Delete, Icon::Eraser, Key::D, "Delete (D)"},
        {RollTool::Select, Icon::Select, Key::E, "Select (E)"}, {RollTool::Slice, Icon::Slice, Key::C, "Slice (C)"},
        {RollTool::Mute, Icon::Mute, Key::T, "Mute (T)"}};
    const bool toolKeys = front && !g().keyboardCaptured() && !g().modalOpen() && !g().popupOpen() &&
        !clipDragging_ && !playlistSelecting_ && !playlistSliceStart_ && !rangeDragging_ && !automationKeyboardFocus_;
    for (const auto &tool : tools) {
        gui::Gui::Scope scope(g(), std::uint64_t(tool.tool));
        const auto toolBox=bar.next(24);
        if(tool.tool==RollTool::Draw)guideMark("list-pencil",toolBox);
        if(tool.tool==RollTool::Slice)guideMark("list-scissors",toolBox);
        if (g().iconButton("tool", tool.icon, toolBox, playlistTool_ == tool.tool, L(tool.hint)) ||
            (toolKeys && g().key(tool.key, gui::ModNone, false))) {
            finishPlaylistClipDrag();
            playlistSelecting_ = false;
            playlistSliceStart_.reset();
            automationKeyboardFocus_ = false;
            playlistTool_ = tool.tool;
        }
    }
    bar.next(2);
    const auto snapBox = bar.next(24);
    if (g().iconButton("snap", Icon::Magnet, snapBox, document_.timeSnap, L("Time snap (Alt bypasses)")))
        document_.timeSnap = !document_.timeSnap;
    if (g().controlResetMenu("snap", snapBox)) document_.timeSnap = true;
    timeGridControl(bar.next(timeGridWidth()));
    if (compact) bar = gui::Row({strip.x+6,strip.y+36,strip.w-12,24},2);
    const auto pitchBox = bar.next(24);
    if (g().iconButton("pitch-snap", Icon::Tuning, pitchBox, document_.pitchSnap, L("Snap pitch to the tuning grid (Alt bypasses)")))
        document_.pitchSnap = !document_.pitchSnap;
    if (g().controlResetMenu("pitch-snap", pitchBox)) document_.pitchSnap = false;
    if (content.w >= 340) g().label(bar.next(35), L("Zoom"), t.textDim, t.smallFont, gui::Align::Right);
    timeZoomSlider(g(), "zoom", bar.next(content.w < 340 ? 79 : 110).shrink(0, 3),
                   playlistBeatWidth_, playlistMinBeatWidth, playlistMaxBeatWidth, 36);
    bar.next(4);
    if (g().iconButton("automation", Icon::Automation, bar.next(24), automationVisible_, L("Automation")))
        automationVisible_ = !automationVisible_;
    if (g().iconButton("import", Icon::Wave, bar.next(24), false, L("Import audio clip"), !recordingOwnsTimeline() && !exportFuture_.valid()))
        requestFile(FileDialogKind::AudioClip, [this](const std::filesystem::path &file) {
            try {importAudioClip(file, seekBeat_, 0);} catch (const std::exception &e) {status_ = e.what();}
        });
    if (g().iconButton("tempo", Icon::Tempo, bar.next(24), tempoOpen_, L("Tempo map"))) {
        tempoEditBeat_=playbackBeat();
        tempoEdit_=TempoMap(document_).bpmAt(tempoEditBeat_);
        togglePanel("tempo",tempoOpen_);
    }
    if(g().iconButton("cross-track-notes",Icon::Link,bar.next(24),rollCrossTrackNotes_,L("Show notes from other arrangement tracks")))
        setRollCrossTrackNotes(!rollCrossTrackNotes_);
    const bool hasClip = std::any_of(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {return c.id == clipSelection_;});
    const auto properties=bar.next(24);
    if(hasClip)guideMark("list-properties",properties);
    if (g().iconButton("part", Icon::Gear, properties, partPropertiesOpen_, L("Part properties"), hasClip))
        togglePanel("part-properties",partPropertiesOpen_);
    editorAbout(g(),bar.next(24),false,language_);
    bar.next(6);
    if (document_.loopRange && bar.remaining() > 260) {
        char text[96];
        std::snprintf(text, sizeof(text), "%s %.2f - %.2f", L("Loop range"), document_.loopStart.value(), document_.loopEnd.value());
        g().label(bar.next(150), text, t.accent, t.smallFont);
        if (g().button(L("Use arrangement"), bar.next(110)))
            document_.loopRange = false;
    }
    auto editor = content.cutTop(toolbarHeight);
    const bool pickerFits=editor.w>=420.f;
    if(guide_.open && (guide_.wanted=="list-new-pattern" || guide_.wanted=="list-picker") &&
       (!pickerFits || editor.h<96.f))
        guide_.prompt="Click Playlist below to make room for the pattern list and tracks.";
    if(playlistPickerOpen_ && pickerFits) {
        const float automatic = std::clamp(editor.w * .19f, language_ == Language::Chinese ? 170.f : 208.f, 222.f);
        const float pickerWidth = resizeSidePane(editor, "playlist-picker-divider", playlistPickerWidth_,
                                                 automatic, 140.f, std::min(550.f, editor.w - 205.f));
        const auto picker = editor.takeLeft(pickerWidth);
        playlistPicker(picker);
        const Rect divider{editor.x + pickerWidth, editor.y, 4, editor.h};
        g().dl().fill(divider, t.panelInset);
        const bool dragging = g().active() == g().id("playlist-picker-divider");
        g().dl().vline(divider.cx(), divider.y, divider.bottom(), dragging ? t.accent : t.border);
        editor = editor.cutLeft(pickerWidth + divider.w);
    }
    playlistEditor(editor, front);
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
            const auto disableRepeat = [&] {
                selected->repeat = false;
                if (selected->repeatPhase.numerator)
                    selected->sourceOffset = combineBeat(selected->sourceOffset, selected->repeatPhase, 1);
                selected->repeatPhase = {};
                selected->sliceGroup.clear();
            };
            if (f->checkbox(L("Repeat part"), selected->repeat) && !selected->repeat) disableRepeat();
            double source = selected->sourceOffset.value(), period = selected->loopLength.value(), length = selected->length.value();
            if (f->number(L("Source beat"), source, 0, 1000000 - selected->repeatPhase.value(), .25, "%.3f"))
                selected->sourceOffset = Beat::fromDouble(source);
            if (f->number(L("Loop beats"), period, std::max(.25, length / 4096), 1000000, .25, "%.3f")) {
                selected->loopLength = Beat::fromDouble(period);
                if (selected->repeatPhase.value() >= selected->loopLength.value()) selected->repeatPhase = {};
                selected->sliceGroup.clear();
            }
            const double repeatLimit = selected->loopLength.value() * 4096 - selected->repeatPhase.value();
            if (f->number(L("Part beats"), length, .25, selected->repeat ? repeatLimit : 1000000., .25, "%.3f"))
                selected->length = Beat::fromDouble(length);
            if (selected->repeat && selected->length.value() > repeatLimit) disableRepeat();
            f->checkbox(L("Mute part"), selected->muted);
            f->dim(L("The source window repeats; trimming never deletes original notes."));
            if(const auto *source=audioPartChannel(document_,*selected)){
                f->separator();
                f->heading(L("Audio fades"));
                f->number(L("Fade length (beats)"),audioFadeBeats_,.001,1000000,.25,"%.3f",{},1.);
                const bool fadeIn=f->button(L("Create fade in"));
                if(!busy)guideMark("part-fade",f->lastRect());
                f->sameLine();
                const bool fadeOut=f->button(L("Create fade out"));
                const Clip *outgoing=nullptr,*incoming=nullptr;
                if(playlistClipSelection_.size()==2 && playlistClipSelection_.contains(selected->id)){
                    const auto other=std::ranges::find_if(document_.clips,[&](const Clip &clip){
                        return clip.id!=selected->id && playlistClipSelection_.contains(clip.id);
                    });
                    if(other!=document_.clips.end()){
                        const auto *otherSource=audioPartChannel(document_,*other);
                        if(otherSource && otherSource!=source){
                            outgoing=other->start.value()<selected->start.value()?&*other:&*selected;
                            incoming=outgoing==&*selected?&*other:&*selected;
                            const auto outEnd=outgoing->start.value()+outgoing->length.value();
                            const auto inEnd=incoming->start.value()+incoming->length.value();
                            if(std::min(outEnd,inEnd)<=incoming->start.value())
                                outgoing=incoming=nullptr;
                        }
                    }
                }
                f->pushDisabled(!outgoing);
                const bool crossfade=f->button(L("Crossfade selected audio"));
                f->popDisabled();
                f->dim(L("Creates editable track volume automation. Crossfade uses two overlapping audio clips on separate tracks."));
                if(fadeIn || fadeOut || (crossfade && outgoing)){
                    try {
                        auto before=document_,next=document_;
                        std::string laneId;
                        if(crossfade && outgoing){
                            const auto begin=incoming->start.value();
                            const auto end=std::min(outgoing->start.value()+outgoing->length.value(),
                                                    incoming->start.value()+incoming->length.value());
                            applyAudioFade(next,*audioPartChannel(document_,*outgoing),*outgoing,begin,end,false);
                            laneId=applyAudioFade(next,*audioPartChannel(document_,*incoming),*incoming,begin,end,true);
                        }else{
                            const auto start=selected->start.value(), end=start+selected->length.value();
                            const auto length=std::min(audioFadeBeats_,selected->length.value());
                            laneId=applyAudioFade(next,*source,*selected,fadeIn?start:end-length,fadeIn?start+length:end,fadeIn);
                        }
                        validate(next);
                        document_.automation=std::move(next.automation);
                        changed(before);
                        openAutomationEditor(0);
                        automationLaneId_=std::move(laneId);
                        if(guide_.open && guide_.lesson=="audio-fade" && document_.automation!=before.automation)
                            guide_.observed=true;
                        g().requestRedraw();
                    }catch(const std::exception &error){status_=L(error.what());}
                }
            }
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
void AppShell::moveInstrumentTrack(std::size_t from, std::size_t to) {
    if(from == to || from >= document_.channels.size() || to >= document_.channels.size())return;
    auto before = document_;
    auto &channels = document_.channels;
    const auto low = std::min(from, to), high = std::max(from, to);
    std::rotate(channels.begin() + low, channels.begin() + (from < to ? from + 1 : from), channels.begin() + high + 1);
    const auto rowAfter = [&](int row) {
        if(row == int(from))return int(to);
        if(row < int(low) || row > int(high))return row;
        return row + (from < to ? -1 : 1);
    };
    channelIndex_ = std::size_t(rowAfter(int(channelIndex_)));
    changed(std::move(before));
    g().requestRedraw();
}

void AppShell::revealPlaylistPosition(int row, double start, double end) {
    const int visibleRows = std::max(1, int(playlistDropRect_.h / playlistRowHeight_));
    trackOffset_ = std::clamp(trackOffset_, float(std::max(0, row - visibleRows + 1)), float(row));
    const double visibleBeats = playlistDropRect_.w / playlistBeatWidth_;
    if(end <= playlistFirstBeat_ || start >= playlistFirstBeat_ + visibleBeats)
        playlistFirstBeat_ = float(start);
    g().requestRedraw();
}

void AppShell::playlistPicker(Rect area) {
    const auto &t = g().theme();
    g().dl().fill(area,t.panelDark);
    g().dl().vline(area.right() - 1, area.y, area.bottom(),t.border);
    const auto header = area.shrink(5,4).takeTop(25);
    const std::array<std::string_view,3> tabs{L("Pattern"), L("Audio clip"), language_ == Language::English ? "Auto" : L("Auto##Playlist")};
    if(playlistPickerTab_!=PlaylistPickerTab::Patterns) {
        const auto patternTab=header.takeLeft(header.w/float(tabs.size()));
        guideMark("list-picker",patternTab);
        guideMark("list-new-pattern",patternTab);
    }
    const auto tab=static_cast<PlaylistPickerTab>(g().segmented("playlist-picker-mode",header,tabs,int(playlistPickerTab_)));
    if(tab!=playlistPickerTab_)playlistPickerScroll_=0;
    playlistPickerTab_=tab;
    const bool automation=tab==PlaylistPickerTab::Automation;
    auto view = area.cutTop(34).shrink(4,0);
    const bool editable = !recordingOwnsTimeline() && !recordingOpen_ && !exportFuture_.valid();
    const bool patternManagementEditable = editable && !clipDragging_ && !dragging_ && !velocityDragging_;
    if(tab==PlaylistPickerTab::Audio) {
        playlistAudioPicker(view,patternManagementEditable);
        return;
    }
    if(!automation) {
        const auto footer = view.takeBottom(24);
        g().dl().hline(footer.x,footer.right(),footer.y,t.border);
        if(patternManagementEditable)guideMark("list-new-pattern",footer.shrink(1,1));
        if(g().iconButton("picker-add-pattern",Icon::Plus,footer.shrink(1,1),false,
                          L("New pattern..."),patternManagementEditable)) {
            playlistPatternSelection_.clear();
            beginRackPatternCreate();
        }
        view = view.cutBottom(26);
    }
    const auto activePattern = document_.patterns[activeUserPatternIndex()].id;
    std::vector<const AutomationLane *> lanes;
    std::vector<const Pattern *> patterns;
    if(automation)lanes = orderedAutomationClips();
    else {
        for(const auto &pattern : document_.patterns)if(!pattern.arrangementOnly)patterns.push_back(&pattern);
    }
    auto &selection = automation ? playlistAutomationAssetSelection_ : playlistPatternSelection_;
    std::erase_if(selection, [&](const std::string &id) {
        if (automation)
            return std::ranges::none_of(lanes, [&](const AutomationLane *lane) {
                return lane ? lane->id == id : id.empty();
            });
        return std::ranges::none_of(patterns, [&](const Pattern *pattern) {return pattern->id == id;});
    });
    const auto overrides=arrangementTrackOverrides(document_,t);
    std::unordered_map<std::string_view,int> patternRows;
    for(const auto &clip : document_.clips) {
        if(clip.id==clipSelection_)patternRows.insert_or_assign(clip.patternId,clip.row);
        else patternRows.try_emplace(clip.patternId,clip.row);
    }
    const int emptyRow=firstFreeArrangementRow(document_);
    const auto count = automation ? lanes.size() : patterns.size();
    constexpr float height = 27;
    const float listHeight = height * float(count);
    const auto origin = g().beginScroll("playlist-picker",view,listHeight,playlistPickerScroll_);
    const float width = view.w - (listHeight > view.h + .5f ? 10.f : 0.f);
    const Rect visibleItems = Rect{origin.x, origin.y, width, listHeight}.intersect(view);
    if (g().pressed(0) && g().hoverable({view.x, view.y, width, view.h}) &&
        !visibleItems.contains(g().leftPressPosition()))
        selection.clear();
    if(!count)g().label(view.shrink(4,0).takeTop(24),L("No automation yet"),t.textDim,t.smallFont);
    const auto selectPattern = [&](const Pattern &pattern) {
        rackPatternId_ = pattern.id;
        patternIndex_ = std::size_t(&pattern - document_.patterns.data());
        selected_.clear();
        noteSelection_.clear();
        midiEventSelected_.clear();
    };
    std::optional<Document> patternEdit;
    std::string newPattern;
    std::optional<std::size_t> removedEmptyPatterns;
    for(std::size_t i = 0; i < count; ++i) {
        const Rect row{origin.x,origin.y + height * float(i),width,height - 1};
        if(row.bottom() <= view.y || row.y >= view.bottom())continue;
        if(!automation && row.cy()>=view.y && row.cy()<view.bottom())guideMark("list-picker",row);
        const auto *lane = automation ? lanes[i] : nullptr;
        const auto id = automation ? lane ? lane->id : std::string{} : patterns[i]->id;
        const auto name = automation ? lane ? automationLabel(*lane) : document_.tempoAutomationName.empty() ?
            std::string(L("Tempo automation")) : document_.tempoAutomationName : patterns[i]->name;
        gui::Gui::Scope scope(g(),id);
        const auto press = g().behavior(g().id("asset"),row);
        const bool active = automation ? (lane ? automationLaneId_ == lane->id :
            automationLaneId_.empty() && automationParameter_ == 6) : activePattern == id;
        if (press.clicked && !g().dragging()) {
            bool picked = true;
            if (g().leftPressMods() & gui::ModCtrl) picked = togglePickerItem(selection, id);
            else selection = {id};
            if (picked) {
                if (automation) {
                    if (!(g().leftPressMods() & gui::ModCtrl)) openAutomationClip(lane);
                } else {
                    selectPattern(*patterns[i]);
                    if(guide_.open && guide_.wanted=="list-picker")guide_.observed=true;
                }
            }
        }
        if (press.rightClicked) {
            if (!pickerContains(selection, id)) selection = {id};
            g().openPopup(selection.size() > 1 ? "picker-batch-menu" :
                          automation ? "automation-asset-menu" : "picker-pattern-menu");
        }
        const bool selected = pickerContains(selection, id);
        if (selected || active || press.hovered)
            g().dl().roundFill(row, 3, selected ? t.accentDim : t.hover);
        auto iconColor=automation ? automationClipColor(lane) : active ? t.accent : t.textDim;
        if(automation) {
            if(selected)g().dl().roundFill(row, 3, gui::mix(t.panelAlt, iconColor, .33f));
            g().dl().roundFill({row.x + 2, row.y + 4, 3, row.h - 8}, 1, iconColor);
        }
        if(!automation) {
            const auto placed=patternRows.find(id);
            const int sourceRow=placed==patternRows.end()?emptyRow:placed->second;
            iconColor=arrangementPatternColor(*patterns[i],arrangementTrackColor(overrides,t,sourceRow));
            g().dl().roundFill({row.x + 2,row.y + 4,3,row.h - 8},1,iconColor);
        }
        g().icon({row.x + 7,row.cy() - 6,12,12},automation ? Icon::Automation : Icon::PianoRoll,iconColor);
        g().label(row.cutLeft(23).cutRight(3),name,t.text,t.smallFont);
        if(press.hovered)g().tooltip(name);
        if (selected && selection.size() > 1) playlistPickerBatchMenu(row, tab, selection, editable);
        if(automation) {
            automationClipMenu(row, lane, name, editable);
        } else {
            const auto &pattern = *patterns[i];
            if(g().beginPopup("picker-pattern-menu", row, 252, 0, gui::Side::Cursor)) {
                g().menuLabel(name);
                const auto findEmpty = [&](std::size_t from) {
                    for(std::size_t offset = 0; offset < patterns.size(); ++offset) {
                        const auto index = (from + offset) % patterns.size();
                        if(patternHasEvents(*patterns[index]))continue;
                        selectPattern(*patterns[index]);
                        playlistPickerScroll_ = std::clamp(playlistPickerScroll_,
                            std::max(0.f, (index + 1) * height - view.h), index * height);
                        return;
                    }
                    if(editable)beginRackPatternCreate();
                };
                if(g().menuItem(L("Find first empty pattern")))findEmpty(0);
                if(g().menuItem(L("Find next empty pattern")))findEmpty(i + 1);
                if(g().menuItem(L("Select in arrangement"), {}, false, patternRows.contains(id))) {
                    selectPattern(pattern);
                    playlistClipSelection_.clear();
                    const Clip *earliest = nullptr;
                    for(const auto &clip : document_.clips) {
                        if(clip.patternId != id)continue;
                        playlistClipSelection_.insert(clip.id);
                        if(!earliest || clip.start.value() < earliest->start.value())earliest = &clip;
                    }
                    if(earliest) {
                        clipSelection_ = earliest->id;
                        revealPlaylistPosition(earliest->row, earliest->start.value(),
                                               earliest->start.value() + earliest->length.value());
                    }
                }
                if(g().menuItem(L("Piano roll"), {}, false, !document_.channels.empty(), Icon::PianoRoll)) {
                    selectPattern(pattern);
                    showPianoRoll();
                }
                if(g().menuItem(L("Rename pattern..."), {}, false, editable, Icon::Pencil))
                    rackPatternNameDraft_ = PatternNameDraft{id, name};
                arrangementColorMenu({-1,id},iconColor,pattern.clipColor,editable);
                if(g().menuItem(L("Random pattern color"), {}, false, editable)) {
                    auto choice = std::hash<std::string>{}(newId()) % t.clipColors.size();
                    if(t.clipColors[choice] == iconColor)choice = (choice + 1) % t.clipColors.size();
                    setArrangementColor({-1,id}, t.clipColors[choice] & 0xffffffu);
                }
                g().menuSeparator();
                if(g().menuItem(L("Insert pattern before..."), {}, false, editable, Icon::Plus))
                    beginRackPatternCreate(id);
                if(g().menuItem(L("Clone pattern"), {}, false, editable, Icon::Duplicate)) {
                    auto next = document_;
                    auto clone = pattern;
                    renewPatternIds(clone);
                    clone.name += std::string(" - ") + L("Copy");
                    const auto cloneId = clone.id;
                    next.patterns.insert(next.patterns.begin() + (&pattern - document_.patterns.data()) + 1, std::move(clone));
                    clonePatternMarkers(next, id, cloneId);
                    try {
                        validate(next);
                        patternEdit = std::move(next);
                        newPattern = cloneId;
                    } catch(const std::exception &error) {status_ = L(error.what());}
                }
                if(g().menuItem(L("Delete selected pattern..."), {}, false, editable, Icon::Trash))
                    rackPatternDeleteId_ = id;
                const auto move = [&](std::size_t to) {
                    patternEdit = document_;
                    std::swap(patternEdit->patterns[&pattern - document_.patterns.data()],
                              patternEdit->patterns[patterns[to] - document_.patterns.data()]);
                };
                if(g().menuItem(L("Move up"), {}, false, editable && i > 0))move(i - 1);
                if(g().menuItem(L("Move down"), {}, false, editable && i + 1 < count))move(i + 1);
                g().menuSeparator();
                const bool onlyDefault=patterns.size()==1 && patterns.front()->name==Pattern{}.name;
                const bool canClean=patternManagementEditable && !onlyDefault &&
                    std::ranges::any_of(patterns,[&](const Pattern *entry){return isEmptyUnusedPattern(document_,*entry);});
                if(g().menuItem(L("Remove empty unused patterns"),{},false,canClean,Icon::Trash)) {
                    patternEdit=document_;
                    removedEmptyPatterns=removeEmptyUnusedPatterns(*patternEdit,
                        [](const Pattern &entry){return !entry.arrangementOnly;});
                }
                g().endPopup();
            }
        }
        if(press.held && editable && !g().dragging()) {
            const auto mouse = g().mouse(), start = g().pressPosition();
            if(std::abs(mouse.x - start.x) + std::abs(mouse.y - start.y) > 6) {
                startPlaylistPickerDrag(tab, selection, id, name);
            }
        }
    }
    g().endScroll();
    if(patternEdit)commitPatternList(std::move(*patternEdit), std::move(newPattern));
    if(removedEmptyPatterns) {
        char message[160];
        std::snprintf(message,sizeof(message),L("Removed %zu empty unused patterns. Ctrl+Z restores them."),*removedEmptyPatterns);
        status_=message;
    }
}

void AppShell::startPlaylistPickerDrag(PlaylistPickerTab tab, std::vector<std::string> &selection,
                                           const std::string &id, const std::string &name) {
    if (!pickerContains(selection, id)) selection = {id};
    playlistAutomationDragOffset_ = 0;
    if (selection.size() > 1) {
        playlistPickerDrag_ = PlaylistPickerDrag{tab, selection};
        g().startDrag("arrangement-picker-group", {}, L("Selection") + std::string(" (") +
                      std::to_string(selection.size()) + ")");
    } else {
        const auto *type = tab == PlaylistPickerTab::Automation ? "arrangement-automation" :
            tab == PlaylistPickerTab::Audio ? "arrangement-audio" : "arrangement-pattern";
        g().startDrag(type, id, name);
    }
}

void AppShell::playlistPickerBatchMenu(Rect row, PlaylistPickerTab tab,
                                       const std::vector<std::string> &ids, bool editable) {
    if (!g().beginPopup("picker-batch-menu", row, 260, 0, gui::Side::Cursor)) return;
    g().menuLabel(L("Selection") + std::string(" (") + std::to_string(ids.size()) + ")");
    const bool automation = tab == PlaylistPickerTab::Automation;
    const bool audio = tab == PlaylistPickerTab::Audio;
    ArrangementColorTarget target;
    target.audio = audio;
    target.pickerIds = ids;
    if (automation) {
        target.automationId = ids.front();
        std::vector<AutomationLane *> lanes;
        bool allEnabled = true;
        for (const auto &id : ids) {
            if (id.empty()) {
                allEnabled &= document_.tempoAutomationEnabled;
                continue;
            }
            const auto lane = std::ranges::find(document_.automation, id, &AutomationLane::id);
            if (lane != document_.automation.end()) {
                lanes.push_back(&*lane);
                allEnabled &= lane->enabled;
            }
        }
        const auto first = std::ranges::find(document_.automation, ids.front(), &AutomationLane::id);
        const auto *lane = first == document_.automation.end() ? nullptr : &*first;
        arrangementColorMenu(target, automationClipColor(lane),
                             lane ? lane->clipColor : document_.tempoAutomationColor, editable);
        if (g().menuItem(L("Read automation"), {}, allEnabled, editable)) {
            auto before = document_;
            for (auto *item : lanes) item->enabled = !allEnabled;
            if (pickerContains(ids, {})) document_.tempoAutomationEnabled = !allEnabled;
            changed(std::move(before));
        }
    } else {
        target.patternId = ids.front();
        const auto first = std::ranges::find(document_.patterns, ids.front(), &Pattern::id);
        if (first != document_.patterns.end())
            arrangementColorMenu(target, arrangementPatternColor(*first, g().theme().accent),
                                 first->clipColor, editable);
        const auto chosen = [&](const Clip &clip) {return pickerContains(ids, clip.patternId);};
        if (g().menuItem(L("Select in arrangement"), {}, false, std::ranges::any_of(document_.clips, chosen))) {
            playlistAutomationSelection_.reset();
            automationKeyboardFocus_ = false;
            playlistClipSelection_.clear();
            const Clip *earliest = nullptr;
            for (const auto &clip : document_.clips) {
                if (!chosen(clip)) continue;
                playlistClipSelection_.insert(clip.id);
                if (!earliest || clip.start.value() < earliest->start.value()) earliest = &clip;
            }
            if (earliest) {
                clipSelection_ = earliest->id;
                revealPlaylistPosition(earliest->row, earliest->start.value(),
                                       earliest->start.value() + earliest->length.value());
            }
        }
        if (audio) {
            std::vector<Pattern *> sources;
            for (auto &pattern : document_.patterns)
                if (pickerContains(ids, pattern.id)) sources.push_back(&pattern);
            if (g().beginMenu(L("Group audio clips"), editable, 220)) {
                if (g().menuItem(L("New group..."), {}, false, true, Icon::Folder))
                    audioClipDraft_ = AudioClipDraft{AudioClipDraft::Action::Group, ids, {}};
                std::vector<std::string> groups;
                for (const auto &pattern : document_.patterns)
                    if (pattern.audioClip && !pattern.audioClip->group.empty() &&
                        !pickerContains(groups, pattern.audioClip->group))
                        groups.push_back(pattern.audioClip->group);
                const auto setGroup = [&](const std::string &group) {
                    auto before = document_;
                    for (auto *source : sources) {
                        if (!source->audioClip) source->audioClip.emplace();
                        source->audioClip->group = group;
                    }
                    changed(std::move(before));
                };
                for (const auto &group : groups)
                    if (g().menuItem(group)) setGroup(group);
                if (g().menuItem(L("Ungroup audio clips"))) setGroup({});
                g().endMenu();
            }
            if (g().beginMenu(L("Audio clip icon"), editable, 220)) {
                for (std::size_t i = 0; i < audioClipIcons.size(); ++i) {
                    if (g().menuItem(L(audioClipIconLabels[i]), {}, false, true, audioClipIcons[i])) {
                        auto before = document_;
                        for (auto *source : sources) {
                            if (!source->audioClip) source->audioClip.emplace();
                            source->audioClip->icon = int(i);
                        }
                        changed(std::move(before));
                    }
                }
                g().endMenu();
            }
        }
    }
    g().menuSeparator();
    const bool canDelete = editable && (!audio || std::ranges::none_of(ids, [&](const auto &id) {
        return patternHasLiveAudioOutput(document_, id);
    }));
    if (g().menuItem(L(tab == PlaylistPickerTab::Patterns ? "Delete selected patterns..." : "Delete selected clips..."),
                     {}, false, canDelete, Icon::Trash)) {
        using Kind = BatchDeleteDraft::Kind;
        batchDeleteDraft_ = BatchDeleteDraft{automation ? Kind::Automation : audio ? Kind::Audio : Kind::Patterns, ids};
    }
    g().endPopup();
}

const Pattern *AppShell::playlistAudioSource(std::string_view id) const {
    const auto pattern=std::ranges::find(document_.patterns,id,&Pattern::id);
    if(pattern==document_.patterns.end() || !audioSourceChannel(document_,*pattern))return nullptr;
    if(pattern->audioClip || std::ranges::any_of(document_.clips,[&](const Clip &clip){
        return clip.patternId==id && audioPartChannel(document_,clip);
    }))return &*pattern;
    return nullptr;
}

void AppShell::channelAudioClipRollButton(Form &form,const Channel &channel,bool busy) {
    if(channel.asset.empty())return;
    const auto matches=[&](const Pattern &pattern){
        return pattern.audioClip && audioClipChannelId(pattern)==channel.id;
    };
    Pattern *source=patternIndex_<document_.patterns.size() && matches(document_.patterns[patternIndex_])?
        &document_.patterns[patternIndex_]:nullptr;
    const Clip *placement=nullptr;
    const auto selected=std::ranges::find(document_.clips,clipSelection_,&Clip::id);
    if(selected!=document_.clips.end() && (!source || source->id==selected->patternId)){
        const auto pattern=std::ranges::find(document_.patterns,selected->patternId,&Pattern::id);
        if(pattern!=document_.patterns.end() && audioPartChannel(document_,*selected,*pattern)==&channel){
            source=&*pattern;
            placement=&*selected;
        }
    }
    if(!source){
        const auto pattern=std::ranges::find_if(document_.patterns,matches);
        if(pattern==document_.patterns.end())return;
        source=&*pattern;
    }
    if(!placement){
        placement=rollArrangementClip(document_,source->id,channel.id,clipSelection_,playbackBeat());
        if(placement && audioPartChannel(document_,*placement,*source)!=&channel)placement=nullptr;
    }
    form.pushDisabled(busy || recordingOwnsTimeline() || patternHasLiveAudioOutput(document_,source->id));
    if(form.button(L("Edit audio clip in piano roll"),gui::ButtonStyle::Normal,0,source->name))
        openAudioClipRoll(*source,channel,placement);
    const Note defaults;
    const Pitch neutralPitch{PitchBinding::AbsoluteHz,channel.sampler.rootHz,{}};
    const auto needsPitchReset=[&](const Note &note){
        return note.channelId==channel.id &&
            (note.pitch!=neutralPitch || note.glideCents!=defaults.glideCents ||
             note.glideBeats!=defaults.glideBeats || !note.pitchCurve.empty());
    };
    form.sameLine();
    form.pushDisabled(!std::ranges::any_of(source->notes,needsPitchReset));
    if(form.button(L("Restore default pitch"))) {
        auto before=document_;
        for(auto &note:source->notes){
            if(!needsPitchReset(note))continue;
            note.pitch=neutralPitch;
            note.glideCents=defaults.glideCents;
            note.glideBeats=defaults.glideBeats;
            note.pitchCurve.clear();
        }
        changed(std::move(before));
    }
    form.popDisabled();
    if(source->notes.size()==1 && source->notes.front().channelId==channel.id){
        auto &note=source->notes.front();
        double cents=1200.*std::log2(note.pitch.hz(document_.referenceHz)/channel.sampler.rootHz);
        const double limit=channel.sampler.tempoSync?2400.:9600.;
        const auto center=channel.sampler.tempoSync?-channel.sampler.fineCents:0.;
        const double low=std::max(center-limit,1200.*std::log2(1e-6/channel.sampler.rootHz));
        const double high=std::min(center+limit,1200.*std::log2(1e9/channel.sampler.rootHz));
        if(pitchOffsetField(form,"Audio clip pitch",cents,low,high,1,"%.2f","cent",0.)){
            const auto hz=std::clamp(channel.sampler.rootHz*std::exp2(cents/1200.),1e-6,1e9);
            note.pitch.value=note.pitch.binding==PitchBinding::RelativeToReference?
                std::log2(hz/document_.referenceHz):hz;
            note.pitch.exactRatio.reset();
        }
    }
    form.popDisabled();
}

Clip AppShell::makeArrangementAudioClip(const Pattern &pattern,int row,double beat) const {
    Clip clip;
    clip.id=newId();
    clip.patternId=pattern.id;
    clip.channelId=audioClipChannelId(pattern);
    clip.audioSource=true;
    clip.channelScoped=true;
    clip.row=row;
    clip.start=Beat::fromDouble(beat);
    double length=0;
    for(const auto &note:pattern.notes)
        if(note.channelId==clip.channelId)length=std::max(length,note.start.value()+note.duration.value());
    if(length==0){
        const auto meter=meterAt(document_,beat);
        length=4.*meter.numerator/meter.denominator;
    }
    clip.length=pattern.notes.size()==1 && pattern.notes.front().channelId==clip.channelId &&
        pattern.notes.front().start==Beat{}?pattern.notes.front().duration:Beat::fromDouble(std::max(1e-6,length));
    return clip;
}

void AppShell::playlistAudioPicker(Rect view,bool editable) {
    const auto &t=g().theme();
    const auto footer=view.takeBottom(24);
    g().dl().hline(footer.x,footer.right(),footer.y,t.border);
    if(g().iconButton("picker-add-audio",Icon::Plus,footer.shrink(1,1),false,L("Import audio clip..."),editable)) {
        playlistAudioSelection_.clear();
        requestFile(FileDialogKind::AudioClip,[this](const std::filesystem::path &path){
            try{importAudioClip(path,seekBeat_,0);}
            catch(const std::exception &error){status_=L(error.what());}
        });
    }
    view=view.cutBottom(26);
    struct Source {const Pattern *pattern; const Channel *channel; const Clip *placement; std::string_view group;};
    std::vector<Source> sources;
    std::unordered_map<std::string_view,const Clip *> placements;
    for(const auto &clip:document_.clips){
        const auto [entry,added]=placements.try_emplace(clip.patternId,&clip);
        if(!added && (clip.id==clipSelection_ ||
           (entry->second->id!=clipSelection_ && clip.start.value()<entry->second->start.value())))entry->second=&clip;
    }
    for(const auto &pattern:document_.patterns) {
        const auto *channel=audioSourceChannel(document_,pattern);
        if(!channel)continue;
        const auto part=placements.find(pattern.id);
        const auto *placement=part==placements.end()?nullptr:part->second;
        if(!pattern.audioClip && (!placement || !isAudioPart(*placement,pattern,*channel)))continue;
        sources.push_back({&pattern,channel,placement,pattern.audioClip?std::string_view(pattern.audioClip->group):std::string_view{}});
    }
    std::ranges::stable_sort(sources,{},&Source::group);
    if(sources.empty()) {
        g().label(view.shrink(5,0).takeTop(25),L("No audio clips yet"),t.textDim,t.smallFont);
        playlistAudioSourceId_.clear();
        playlistAudioSelection_.clear();
        return;
    }
    const auto hasSource = [&](std::string_view id) {
        return std::ranges::any_of(sources, [&](const Source &source) {return source.pattern->id == id;});
    };
    std::erase_if(playlistAudioSelection_, [&](const std::string &id) {return !hasSource(id);});
    if (!hasSource(playlistAudioSourceId_)) {
        playlistAudioSourceId_ = sources.front().pattern->id;
        if (playlistAudioSelection_.empty()) playlistAudioSelection_ = {playlistAudioSourceId_};
    }
    std::vector<std::string> groups;
    for(const auto &source:sources)
        if(!source.group.empty() && (groups.empty() || groups.back()!=source.group))groups.emplace_back(source.group);
    constexpr float rowHeight=27, groupHeight=21;
    const float height=rowHeight * float(sources.size()) + groupHeight * float(groups.size());
    auto at=g().beginScroll("playlist-audio-picker",view,height,playlistPickerScroll_);
    const float width=view.w-(height>view.h+.5f?10.f:0.f);
    const Rect visibleItems = Rect{at.x, at.y, width, height}.intersect(view);
    if (g().pressed(0) && g().hoverable({view.x, view.y, width, view.h}) &&
        !visibleItems.contains(g().leftPressPosition()))
        playlistAudioSelection_.clear();
    const auto overrides=arrangementTrackOverrides(document_,t);
    std::string_view group;
    std::optional<std::pair<std::vector<std::string>,std::string>> groupEdit;
    std::optional<Document> clonedDocument;
    std::string clonedId;
    for(const auto &source:sources) {
        if(group!=source.group) {
            group=source.group;
            const Rect heading{at.x,at.y,width,groupHeight};
            g().icon({heading.x+5,heading.y+4,13,13},Icon::Folder,t.textDim);
            g().label(heading.cutLeft(23).cutRight(4),group,t.textDim,t.smallFont);
            at.y+=groupHeight;
        }
        const Rect row{at.x,at.y,width,rowHeight-1};
        at.y+=rowHeight;
        if(row.bottom()<=view.y || row.y>=view.bottom())continue;
        const auto &pattern=*source.pattern;
        const auto &channel=*source.channel;
        gui::Gui::Scope scope(g(),pattern.id);
        const auto press=g().behavior(g().id("audio-source"),row);
        const auto color=arrangementPatternColor(pattern,arrangementTrackColor(overrides,t,source.placement?source.placement->row:0));
        const auto icon=audioClipIcons[pattern.audioClip?std::size_t(pattern.audioClip->icon):0];
        const bool selected=pickerContains(playlistAudioSelection_, pattern.id);
        if(selected || press.hovered)
            g().dl().roundFill(row,3,selected?gui::mix(t.panelAlt,color,.38f):t.hover);
        g().dl().roundFill({row.x+2,row.y+4,3,row.h-8},1,color);
        g().icon({row.x+8,row.cy()-6,12,12},icon,color);
        const auto wave=row.takeRight(40).shrink(4,5);
        if(const auto *peaks=playlistWaveform(channel.asset);peaks && !peaks->empty()){
            for(int x=0;x<int(wave.w);x+=2){
                const auto bin=std::size_t(x*peaks->size()/wave.w);
                const float size=std::max(.5f,std::min(1.f,(*peaks)[bin])*.5f*wave.h);
                g().dl().vline(wave.x+x,wave.cy()-size,wave.cy()+size,gui::withAlpha(color,.80f));
            }
        }
        g().label(row.cutLeft(24).cutRight(43),pattern.name,t.text,t.smallFont);
        if(press.hovered)g().tooltip(pattern.name);
        const auto editSample=[&] {
            selectChannel(std::size_t(source.channel-document_.channels.data()),false);
            patternIndex_=std::size_t(&pattern-document_.patterns.data());
            openChannelSettings();
            if(waveformAsset_!=channel.asset)startWaveform();
        };
        if((press.clicked || press.doubleClicked) && !g().dragging()) {
            playlistAudioSourceId_=pattern.id;
            const bool toggle = g().leftPressMods() & gui::ModCtrl;
            if (toggle) {
                if (press.clicked) togglePickerItem(playlistAudioSelection_, pattern.id);
            } else {
                playlistAudioSelection_ = {pattern.id};
                if (press.doubleClicked) editSample();
            }
        }
        if(press.rightClicked) {
            playlistAudioSourceId_=pattern.id;
            if(!selected)playlistAudioSelection_={pattern.id};
            g().openPopup(playlistAudioSelection_.size() > 1 ? "picker-batch-menu" : "audio-source-menu");
        }
        if (pickerContains(playlistAudioSelection_, pattern.id) && playlistAudioSelection_.size() > 1)
            playlistPickerBatchMenu(row, PlaylistPickerTab::Audio, playlistAudioSelection_, editable);
        if(g().beginPopup("audio-source-menu",row,245,0,gui::Side::Cursor)) {
            g().menuLabel(pattern.name);
            const bool live=patternHasLiveAudioOutput(document_,pattern.id);
            auto path=pathFromUtf8(channel.asset);
            if(path.is_relative())path=base_/path;
            if(g().menuItem(L("Preview"),{},false,true,Icon::Play))previewAsset(path);
            if(g().menuItem(L("Select in arrangement"),{},false,source.placement!=nullptr,Icon::Playlist)){
                playlistAutomationSelection_.reset();
                automationKeyboardFocus_=false;
                playlistClipSelection_.clear();
                for(const auto &part:document_.clips)
                    if(part.patternId==pattern.id)playlistClipSelection_.insert(part.id);
                clipSelection_=source.placement->id;
                revealPlaylistPosition(source.placement->row,source.placement->start.value(),
                    source.placement->start.value()+source.placement->length.value());
            }
            g().menuSeparator();
            const auto groupIds = [&] {return playlistAudioSelection_;};
            if(g().beginMenu(L("Group audio clips"),editable,220)) {
                if(g().menuItem(L("New group..."),{},false,true,Icon::Folder))
                    audioClipDraft_=AudioClipDraft{AudioClipDraft::Action::Group,groupIds(),{}};
                for(const auto &name:groups) {
                    if(g().menuItem(name,{},name==group)){
                        groupEdit.emplace(groupIds(),name);
                    }
                }
                g().endMenu();
            }
            if(g().menuItem(L("Rename group..."),{},false,editable && !group.empty())) {
                std::vector<std::string> ids;
                for(const auto &entry:sources)if(entry.group==group)ids.push_back(entry.pattern->id);
                audioClipDraft_=AudioClipDraft{AudioClipDraft::Action::RenameGroup,std::move(ids),std::string(group)};
            }
            const bool canUngroup=std::ranges::any_of(sources,[&](const Source &entry){
                return !entry.group.empty() && pickerContains(playlistAudioSelection_, entry.pattern->id);
            });
            if(g().menuItem(L("Ungroup audio clips"),{},false,editable && canUngroup)){
                groupEdit.emplace(groupIds(),std::string{});
            }
            g().menuSeparator();
            if(g().menuItem(L("Rename audio clip..."),{},false,editable,Icon::Pencil))
                audioClipDraft_=AudioClipDraft{AudioClipDraft::Action::Rename,{pattern.id},pattern.name};
            arrangementColorMenu({-1,pattern.id,{},true},color,pattern.clipColor,editable);
            if(g().menuItem(L("Random audio clip color"),{},false,editable)) {
                auto choice=std::hash<std::string>{}(newId())%t.clipColors.size();
                if(t.clipColors[choice]==color)choice=(choice+1)%t.clipColors.size();
                setArrangementColor({-1,pattern.id,{},true},t.clipColors[choice]&0xffffffu);
            }
            if(g().beginMenu(L("Audio clip icon"),editable,220)){
                for(std::size_t i=0;i<audioClipIcons.size();++i) {
                    if(g().menuItem(L(audioClipIconLabels[i]),{},icon==audioClipIcons[i],true,audioClipIcons[i])){
                        auto before=document_;
                        auto &entry=document_.patterns[&pattern-document_.patterns.data()];
                        if(!entry.audioClip)entry.audioClip.emplace();
                        entry.audioClip->icon=int(i);
                        changed(std::move(before));
                    }
                }
                g().endMenu();
            }
            g().menuSeparator();
            if(g().menuItem(L("Load sample..."),{},false,editable && !live && !channel.recordedTakes,Icon::Open)) {
                requestFile(FileDialogKind::AudioClip,[this,id=pattern.id](const std::filesystem::path &file){
                    const auto *entry=playlistAudioSource(id);
                    if(!entry || recordingOwnsTimeline() || exportFuture_.valid())return;
                    const auto *track=audioSourceChannel(document_,*entry);
                    if(track->recordedTakes || patternHasLiveAudioOutput(document_,id))return;
                    try {
                        if(assetKind(file)!="sampler")throw std::invalid_argument("Select an existing audio file");
                        const auto sample=SampleAsset::inspect(file);
                        auto before=document_;
                        auto next=before;
                        const auto row=std::size_t(track-document_.channels.data());
                        assignAsset(next,file,row);
                        makeBundledAssetRelative(next.channels[row].asset,base_);
                        auto &replacement=*std::ranges::find(next.patterns,id,&Pattern::id);
                        bindAudioClipChannel(replacement,next.channels[row].id);
                        if(replacement.notes.size()==1 && replacement.notes.front().start==Beat{}) {
                            const auto oldLength=replacement.notes.front().duration;
                            const auto first=std::ranges::find(next.clips,id,&Clip::patternId);
                            const double beat=first==next.clips.end()?0.:first->start.value();
                            const TempoMap tempo(next);
                            const double rate=next.channels[row].sampler.playbackRate;
                            const double seconds=double(sample.frames)/sample.sampleRate/rate;
                            const auto length=audioClipTiming(tempo,beat,0,sample.frames,sample.sampleRate,false).length;
                            const auto duration=rate==1.?length:Beat::fromDouble(std::max(1./480.,tempo.beatAt(tempo.secondsAt(beat)+seconds)-beat));
                            replacement.notes.front().duration=duration;
                            for(auto &part:next.clips)
                                if(part.patternId==id && !part.repeat && part.sliceGroup.empty() && part.sourceOffset==Beat{} && part.length==oldLength)
                                    part.length=duration;
                        }
                        validate(next);
                        document_=std::move(next);
                        invalidateWaveforms(document_.channels[row].asset);
                        if(channelIndex_==row)sfPath_=pathToUtf8(sf2Path());
                        changed(std::move(before));
                    }catch(const std::exception &error){status_=L(error.what());}
                });
            }
            if(g().menuItem(L("Edit sample..."),{},false,true,Icon::Wave))editSample();
            const auto tempoSource = [&](bool fit) {
                auto file = pathFromUtf8(channel.asset);
                startAudioTempo(file.is_absolute() ? file : base_ / file, &channel, fit);
            };
            if(g().menuItem(L("Detect tempo..."), {}, false, !channel.asset.empty(), Icon::Tempo)) tempoSource(false);
            if(g().menuItem(L("Fit to tempo..."), {}, false, editable && !channel.asset.empty())) tempoSource(true);
            const bool cutSelf=pattern.audioClip && pattern.audioClip->cutSelf;
            if(g().menuItem(L("Cut itself"),{},cutSelf,editable && !live)){
                auto before=document_;
                auto &entry=document_.patterns[&pattern-document_.patterns.data()];
                if(!entry.audioClip)entry.audioClip.emplace();
                entry.audioClip->cutSelf=!cutSelf;
                changed(std::move(before));
            }
            g().menuSeparator();
            if(g().menuItem(L("Clone audio clip"),{},false,editable && !live && !channel.recordedTakes,Icon::Duplicate)){
                auto clone=pattern;
                auto instrument=channel;
                renewPatternIds(clone);
                clone.name+=std::string(" - ")+L("Copy");
                instrument.id=newId();
                instrument.name=uniqueInstrumentName(document_.channels, instrumentNameBase(channel.name));
                instrument.solo=false;
                keepPatternChannel(clone,channel.id);
                retargetPattern(clone,instrument.id);
                bindAudioClipChannel(clone,instrument.id);
                auto next=document_;
                next.channels.push_back(std::move(instrument));
                clonePatternMarkers(next,pattern.id,clone.id);
                for(auto &marker:next.markers)
                    if(marker.patternId==clone.id && marker.channelId==channel.id)marker.channelId=next.channels.back().id;
                clonedId=clone.id;
                next.patterns.push_back(std::move(clone));
                try{validate(next);clonedDocument=std::move(next);}
                catch(const std::exception &error){status_=L(error.what());}
            }
            if(g().menuItem(L("Delete audio clip..."),{},false,editable && !live,Icon::Trash))
                audioClipDraft_=AudioClipDraft{AudioClipDraft::Action::Delete,{pattern.id},pattern.name};
            g().endPopup();

        }
        if(press.held && editable && !g().dragging()){
            const auto mouse=g().mouse(), start=g().pressPosition();
            if(std::abs(mouse.x-start.x)+std::abs(mouse.y-start.y)>6){
                playlistAudioSourceId_=pattern.id;
                startPlaylistPickerDrag(PlaylistPickerTab::Audio, playlistAudioSelection_, pattern.id, pattern.name);
            }
        }
    }
    g().endScroll();
    if(groupEdit){
        auto before=document_;
        const auto &[ids,name]=*groupEdit;
        for(const auto &id:ids){
            auto &pattern=*std::ranges::find(document_.patterns,id,&Pattern::id);
            if(!pattern.audioClip)pattern.audioClip.emplace();
            pattern.audioClip->group=name;
        }
        changed(std::move(before));
    }
    if(clonedDocument){
        auto before=document_;
        document_=std::move(*clonedDocument);
        playlistAudioSourceId_=std::move(clonedId);
        playlistAudioSelection_={playlistAudioSourceId_};
        changed(std::move(before));
    }
}

void AppShell::audioClipEditPanel() {
    if(!audioClipDraft_)return;
    auto &draft=*audioClipDraft_;
    using Action=AudioClipDraft::Action;
    if(recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid() || pendingProjectPopup_ ||
       !playlistAudioSource(draft.ids.front())){
        audioClipDraft_.reset();
        return;
    }
    const bool remove=draft.action==Action::Delete;
    const bool grouping=draft.action==Action::Group || draft.action==Action::RenameGroup;
    const char *title=L(remove?"Delete audio clip":draft.action==Action::Group?"Group audio clips":
        draft.action==Action::RenameGroup?"Rename group...":"Rename audio clip");
    bool open=true, applied=false;
    if(g().beginModal("edit-audio-clip",title,420,remove?142:120,&open)){
        const auto content=g().windowContent().shrink(12);
        bool enter=false;
        if(remove){
            g().label(content.takeTop(25),draft.text);
            g().label(content.cutTop(26).takeTop(22),L("All placements of this audio clip will be removed."),g().theme().textDim);
        }else{
            gui::Row field(content.takeTop(25));
            g().label(field.next(74),L("Name"));
            if(draft.focus){g().focus(g().id("name"));draft.focus=false;}
            enter=g().keyDownAny(gui::Key::Enter);
            enter=g().textField("name",field.rest(),draft.text,{},open,true) && enter;
        }
        if(g().keyDownAny(gui::Key::Escape))open=false;
        gui::Row buttons(content.takeBottom(25));
        if(g().button(L("Cancel"),buttons.fromRight(84),gui::ButtonStyle::Normal,open))open=false;
        const bool valid=open && (remove || (draft.text.size()<=256 &&
            draft.text.find_first_not_of(" \t\r\n")!=std::string::npos));
        const bool clicked=g().button(L(remove?"Delete":grouping?"Apply":"Rename"),buttons.fromRight(100),
                                      remove?gui::ButtonStyle::Danger:gui::ButtonStyle::Accent,valid);
        applied=valid && (clicked || enter);
    }
    g().endModal();
    if(applied){
        auto before=document_;
        if(remove){
            if(!patternHasLiveAudioOutput(document_,draft.ids.front())){
                removePattern(document_,draft.ids.front());
                reconcilePatternSelection(before);
            }
        }else{
            for(const auto &id:draft.ids){
                if(!playlistAudioSource(id))continue;
                auto &entry=*std::ranges::find(document_.patterns,id,&Pattern::id);
                if(!entry.audioClip)entry.audioClip.emplace();
                if(grouping)entry.audioClip->group=draft.text;
                else entry.name=draft.text;
            }
        }
        changed(std::move(before));
    }
    if(applied || !open){audioClipDraft_.reset();g().requestRedraw();}
}

static double automationPlacementBeat(double beat, double duration) {
    return std::clamp(beat, 0., std::max(0., 1000000. - duration));
}

void AppShell::removePlaylistAutomation(std::string_view laneId) {
    auto before = document_;
    if (!detachArrangementAutomation(document_, laneId)) return;
    if(playlistAutomationSelection_ && *playlistAutomationSelection_ == laneId)playlistAutomationSelection_.reset();
    changed(std::move(before));
    g().requestRedraw();
}

static bool placeAutomationAsset(Document &document, std::string_view laneId, int row, double beat) {
    const auto move = [&](auto &points, std::optional<int> &track) {
        if (points.empty()) return false;
        const auto origin = points.front().at;
        const double start = automationPlacementBeat(beat, points.back().at.value() - origin.value());
        const auto offset = combineAutomationBeat(Beat::fromDouble(start), origin, -1);
        for (auto &point : points) point.at = combineAutomationBeat(point.at, offset, 1);
        track = row;
        return true;
    };
    if (laneId.empty()) {
        if (!move(document.tempo, document.tempoAutomationRow)) return false;
        document.tempoOutsideArrangement = false;
    } else {
        const auto lane = std::ranges::find(document.automation, laneId, &AutomationLane::id);
        if (lane == document.automation.end() || !move(lane->points, lane->arrangementRow)) return false;
        lane->outsideArrangement = false;
    }
    return true;
}

void AppShell::placePlaylistAutomation(std::string_view laneId, int row, double beat) {
    try {
        auto next = document_;
        if (!placeAutomationAsset(next, laneId, row, beat)) return;
        validate(next);
        auto before = std::exchange(document_,std::move(next));
        changed(std::move(before));
        g().requestRedraw();
    } catch(const std::exception &error) {status_ = L(error.what());}
}

void AppShell::placePlaylistPickerGroup(int row, double beat) {
    if (!playlistPickerDrag_) return;
    auto drag = std::move(*playlistPickerDrag_);
    playlistPickerDrag_.reset();
    if (row < 0 || row > Clip::maxRow || drag.ids.size() > std::size_t(Clip::maxRow + 1 - row)) {
        status_ = L("Not enough arrangement tracks for the selection.");
        return;
    }
    try {
        auto next = document_;
        const bool automation = drag.tab == PlaylistPickerTab::Automation;
        std::vector<std::string> placed;
        placed.reserve(drag.ids.size());
        for (const auto &id : drag.ids) {
            if (automation) {
                if (!placeAutomationAsset(next, id, row, beat))
                    throw std::runtime_error("A selected clip is no longer available.");
            } else {
                const auto *pattern = drag.tab == PlaylistPickerTab::Audio ? playlistAudioSource(id) : nullptr;
                if (drag.tab == PlaylistPickerTab::Patterns) {
                    const auto found = std::ranges::find(document_.patterns, id, &Pattern::id);
                    if (found != document_.patterns.end() && !found->arrangementOnly) pattern = &*found;
                }
                if (!pattern) throw std::runtime_error("A selected clip is no longer available.");
                auto clip = drag.tab == PlaylistPickerTab::Audio ? makeArrangementAudioClip(*pattern, row, beat) :
                    makeArrangementPatternClip(*pattern, row, beat);
                placed.push_back(clip.id);
                next.clips.push_back(std::move(clip));
            }
            ++row;
        }
        validate(next);
        auto before = std::exchange(document_, std::move(next));
        playlistClipSelection_.clear();
        clipSelection_.clear();
        playlistAutomationSelection_.reset();
        if (automation) {
            playlistAutomationSelection_ = drag.ids.front();
        } else {
            clipSelection_ = placed.front();
            playlistClipSelection_.insert(placed.begin(), placed.end());
        }
        automationKeyboardFocus_ = false;
        changed(std::move(before));
        g().requestRedraw();
    } catch (const std::exception &error) {
        status_ = L(error.what());
    }
}

void AppShell::playlistTrackBatchMenu(Rect head, int row, gui::Rgba preview,
                                       std::optional<std::uint32_t> color) {
    if (!g().beginPopup("playlist-track-batch-menu", head, 258, 0, gui::Side::Cursor)) return;
    auto &selection = playlistTrackSelection_;
    g().menuLabel(L("Selection") + std::string(" (") + std::to_string(selection.size()) + ")");
    ArrangementColorTarget target;
    target.row = row;
    target.trackRows.assign(selection.begin(), selection.end());
    arrangementColorMenu(target, preview, color, true);
    const auto applyTracks = [&](auto update) {
        auto before = document_;
        for (const int trackRow : selection) {
            auto track = arrangementTrack(document_, trackRow);
            update(track);
            if (track == ArrangementTrack{}) eraseArrangementTrack(document_, trackRow);
            else storeArrangementTrack(document_, trackRow, std::move(track));
        }
        changed(std::move(before));
    };
    if (g().menuItem(L("Random track color"))) {
        const auto &colors = g().theme().clipColors;
        const auto pick = std::hash<std::string>{}(newId()) % colors.size();
        setArrangementColor(target, colors[pick] & 0xffffffu);
    }
    if (g().beginMenu(L("Track icon"), true, 172)) {
        for (std::size_t i = 0; i < trackIcons.size(); ++i)
            if (g().menuItem(L(trackIconLabels[i]), {}, false, true, trackIcons[i]))
                applyTracks([i](ArrangementTrack &track) {track.icon = ArrangementTrackIcon(i);});
        g().endMenu();
    }
    if (g().menuItem(L("Name track from clips"))) applyTracks([](ArrangementTrack &track) {track.name.clear();});
    if (g().menuItem(L("Reset track appearance"))) {
        applyTracks([](ArrangementTrack &track) {
            track.name.clear();
            track.color.reset();
            track.automaticColor = true;
            track.icon = ArrangementTrackIcon::Automatic;
        });
    }
    g().menuSeparator();
    const auto allMuted = std::ranges::all_of(selection, [&](int selected) {
        return arrangementTrack(document_, selected).muted;
    });
    if (g().menuItem(L("Mute track"), {}, allMuted, true, Icon::Mute))
        applyTracks([allMuted](ArrangementTrack &track) {track.muted = !allMuted;});
    const auto chosenClip = [&](const Clip &clip) {return selection.contains(clip.row);};
    const bool hasClips = std::ranges::any_of(document_.clips, chosenClip);
    const bool muteClips = g().menuItem(L("Mute all clips"), {}, false, hasClips);
    const bool unmuteClips = g().menuItem(L("Unmute all clips"), {}, false, hasClips);
    if (muteClips || unmuteClips) {
        auto before = document_;
        for (auto &clip : document_.clips)
            if (chosenClip(clip)) clip.muted = muteClips;
        changed(std::move(before));
    }
    const bool showingReferences = std::ranges::all_of(selection, [&](int selected) {
        return !arrangementTrack(document_, selected).hideReferenceNotes;
    });
    if (g().menuItem(L("Show this track's reference notes"), {}, showingReferences))
        applyTracks([showingReferences](ArrangementTrack &track) {track.hideReferenceNotes = showingReferences;});
    if (g().menuItem(L("Select in arrangement"), {}, false, hasClips, Icon::Playlist)) {
        playlistClipSelection_.clear();
        playlistAutomationSelection_.reset();
        automationKeyboardFocus_ = false;
        const Clip *first = nullptr;
        for (const auto &clip : document_.clips) {
            if (!chosenClip(clip)) continue;
            playlistClipSelection_.insert(clip.id);
            if (!first || clip.start.value() < first->start.value()) first = &clip;
        }
        if (first) {
            clipSelection_ = first->id;
            revealPlaylistPosition(first->row, first->start.value(), first->start.value() + first->length.value());
        }
    }
    std::vector<std::size_t> channels;
    for (std::size_t i = 0; i < document_.channels.size(); ++i) {
        if (std::ranges::any_of(document_.clips, [&](const Clip &clip) {
            return chosenClip(clip) && clip.channelId == document_.channels[i].id;
        })) channels.push_back(i);
    }
    if (g().menuItem(L("Channel settings..."), {}, false, !channels.empty(), Icon::Gear))
        for (const auto channel : channels) openChannelSettings(channel);
    g().menuSeparator();
    if (g().menuItem(L("Delete selected arrangement tracks..."), {}, false, true, Icon::Trash)) {
        std::ranges::sort(target.trackRows);
        batchDeleteDraft_ = BatchDeleteDraft{BatchDeleteDraft::Kind::ArrangementRows, {}, std::move(target.trackRows)};
    }
    g().endPopup();
}

void AppShell::batchDeletePanel() {
    if (!batchDeleteDraft_) return;
    if (pendingProjectPopup_ || recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid()) {
        batchDeleteDraft_.reset();
        return;
    }
    const auto &draft = *batchDeleteDraft_;
    const auto count = draft.rows.empty() ? draft.ids.size() : draft.rows.size();
    bool open = true, remove = false;
    if (g().beginModal("delete-selection", L("Delete selection?"), 440, 154, &open)) {
        const auto content = g().windowContent().shrink(12);
        g().label(content.takeTop(24), L("Selection") + std::string(" (") + std::to_string(count) + ")");
        g().textWrapped(content.cutTop(28).takeTop(42),
            L("The selected items and their associated content will be removed. Ctrl+Z restores them."));
        gui::Row buttons(content.takeBottom(25), 7);
        if (g().button(L("Cancel"), buttons.fromRight(84), gui::ButtonStyle::Normal, open)) open = false;
        remove = open && g().button(L("Delete"), buttons.fromRight(92), gui::ButtonStyle::Danger);
    }
    g().endModal();
    if (remove) {
        auto request = std::move(*batchDeleteDraft_);
        batchDeleteDraft_.reset();
        using Kind = BatchDeleteDraft::Kind;
        try {
            if (request.kind == Kind::ArrangementRows) {
                removeArrangementRows(request.rows);
            } else if (request.kind == Kind::Instruments) {
                deleteInstrumentTracks(request.ids);
            } else {
                auto next = document_;
                for (const auto &id : request.ids) {
                    if (request.kind == Kind::Automation) eraseAutomationClipContent(next, id);
                    else {
                        if (request.kind == Kind::Audio && patternHasLiveAudioOutput(document_, id))
                            throw std::runtime_error("A selected clip is no longer available.");
                        removePattern(next, id);
                    }
                }
                validate(next);
                if (request.kind == Kind::Automation) {
                    auto before = std::exchange(document_, std::move(next));
                    if (pickerContains(request.ids, {})) {tempoPoint_.clear(); tempoAll_ = false;}
                    if (pickerContains(request.ids, automationLaneId_)) {
                        automationLaneId_.clear(); automationClipDrag_.reset();
                        automationPoint_.clear(); automationAll_ = false;
                    }
                    if (playlistAutomationSelection_ && pickerContains(request.ids, *playlistAutomationSelection_))
                        playlistAutomationSelection_.reset();
                    playlistAutomationAssetSelection_.clear();
                    changed(std::move(before));
                } else {
                    if (request.kind == Kind::Audio) playlistAudioSelection_.clear();
                    else playlistPatternSelection_.clear();
                    commitPatternList(std::move(next));
                }
            }
            g().requestRedraw();
        } catch (const std::exception &error) {status_ = L(error.what());}
    } else if (!open) {
        batchDeleteDraft_.reset();
    }
}

void AppShell::playlistEditor(Rect area, bool front) {
    const auto &t = g().theme();
    auto &dl = g().dl();
    if (automationVisible_) {
        const float maximum = std::max(0.f, area.h - 78);
        const float minimum = std::min(116.f, maximum);
        float height = std::clamp(automationHeight_, minimum, maximum);
        const Rect grip{area.x, area.bottom() - height - 5, area.w, 7};
        const auto resize = g().behavior(g().id("automation-splitter"), grip);
        if (resize.hovered || resize.held) g().setCursor(gui::Cursor::ResizeV);
        if (resize.held) {
            height = std::clamp(area.bottom() - g().mouse().y, minimum, maximum);
            automationHeight_ = height;
        }
        automationPanel({area.x, area.bottom() - height, area.w, height});
        if (automationVisible_) {
            const float separator = area.bottom() - height;
            dl.hline(area.x, area.right(), separator, resize.hovered || resize.held ? t.accent : t.border, 2);
            dl.hline(area.cx() - 15, area.cx() + 15, separator, resize.hovered || resize.held ? t.accent : t.textDim, 2);
            area = area.cutBottom(height + 4);
        }
    } else {
        automationClipDrag_.reset();
        automationKeyboardFocus_ = false;
    }
    const auto navigationRow = area.takeTop(editorNavigationSize);
    const auto verticalBar = area.cutTop(editorNavigationSize).takeRight(editorNavigationSize);
    area = area.cutTop(editorNavigationSize).cutRight(editorNavigationSize);
    const float header = 126, ruler = 42;
    const Rect rulerRect{area.x + header, area.y, area.w - header, ruler};
    const Rect headers{area.x, area.y + ruler, header, area.h - ruler};
    const Rect grid{area.x + header, area.y + ruler, area.w - header, area.h - ruler};
    playlistDropRect_ = grid;
    // The first loop lesson starts at the right resize handle of the new
    // project's two-bar clip. Fit it once on entry, including on narrow grids.
    if(guide_.open && guide_.position && guide_.wanted=="list-repeat" &&
       guide_.practiceProject==midiInputProject_ && !document_.clips.empty() && grid.w>24) {
        const auto &clip=document_.clips.front();
        if(clip.start==Beat{} && clip.length==Beat{8} && clip.length.value()*playlistBeatWidth_>grid.w-12){
            playlistFirstBeat_=0;
            playlistBeatWidth_=std::clamp((grid.w-12)/float(clip.length.value()),playlistMinBeatWidth,playlistMaxBeatWidth);
        }
    }
    const auto mouse = g().mouse();
    const float dragX = std::clamp(mouse.x, grid.x, std::max(grid.x, grid.right() - 1.f));
    const bool recordingRange = recordingOwnsTimeline();
    const bool trackEditing = !recordingRange && !recordingOpen_ && !exportFuture_.valid();
    const auto pressMods=g().leftPressMods();
    const bool ctrlBoxPress=g().pressed(0) && (pressMods & gui::ModCtrl) &&
        !(pressMods & (gui::ModShift | gui::ModAlt)) && trackEditing && g().hoverable(grid);
    if (playlistRangeButton_ >= 0 && !rangeDragging_ && std::abs(mouse.x - playlistRulerPress_.x) >= 4.f) {
        rangeDragging_ = true;
        bool compatibleSources = bool(preparedDocument_);
        if (preparedDocument_) for (const auto &source : preparedDocument_->channels)
            compatibleSources &= isBuiltinInstrument(source) || isPluginKind(source.kind);
        if (!recordingRange && (!playing_ || !compatibleSources || playlistLoopPreview_)) stop();
    }

    const bool pickerGroupDrop = g().dragging("arrangement-picker-group") && playlistPickerDrag_.has_value();
    const bool arrangementDrop = trackEditing && (g().dragging("arrangement-pattern") ||
        g().dragging("arrangement-audio") || g().dragging("arrangement-automation") || pickerGroupDrop);
    const float dragY = std::clamp(mouse.y, grid.y, std::max(grid.y, grid.bottom() - 1.f));
    const bool pointerInTimeArea = mouse.x >= grid.x && mouse.x < grid.right();
    const bool pointerInTrackArea = mouse.y >= grid.y && mouse.y < grid.bottom();
    const bool canFollow = !grid.empty() && !g().focusLost() && !g().modalOpen() && !g().popupOpen();
    if (playlistEraseSweep_ && (!canFollow || !trackEditing || g().down(0) || g().down(2) ||
                                (!g().down(1) && !g().released(1))))
        playlistEraseSweep_.reset();
    if (playlistEraseSweep_) {
        const auto start = playlistEraseSweep_->press;
        playlistEraseSweep_->moved |= std::abs(mouse.x - start.x) + std::abs(mouse.y - start.y) >= 4;
    }
    const bool followErase = playlistEraseSweep_ && playlistEraseSweep_->moved && g().down(1);
    if (!canFollow || g().down(0) || g().down(1) || g().pressed(0) || g().pressed(1) ||
        (!g().down(2) && !g().released(2)))
        playlistViewDrag_.reset();
    const auto zoomTime = [&](float width, double anchor, double offset) {
        playlistBeatWidth_ = std::clamp(width, playlistMinBeatWidth, playlistMaxBeatWidth);
        playlistFirstBeat_ = float(std::max(0., anchor - offset / playlistBeatWidth_));
    };
    const auto scrollHint = L("Drag the center to scroll or the edges to zoom.");
    const auto cornerHint = L("Drag horizontally or vertically to zoom that axis.");
    const ViewportRange timeView{playlistFirstBeat_, grid.w / playlistBeatWidth_};
    const ViewportRange trackView{trackOffset_, grid.h / playlistRowHeight_};
    const double minTimeSpan = grid.w / playlistMaxBeatWidth, maxTimeSpan = grid.w / playlistMinBeatWidth;
    const double minTrackSpan = grid.h / playlistMaxRowHeight, maxTrackSpan = grid.h / playlistMinRowHeight;
    const auto applyTimeViewport = [&](ViewportRange range) {
        playlistFirstBeat_ = float(std::clamp(range.start, 0., std::max(0., 1000000. - range.size)));
        playlistBeatWidth_ = std::clamp(float(grid.w / range.size), playlistMinBeatWidth, playlistMaxBeatWidth);
    };
    const auto setTrackViewport = [&](ViewportRange range, float maxStart) {
        trackOffset_ = float(std::clamp(range.start, 0., double(maxStart)));
        playlistRowHeight_ = float(grid.h / range.size);
    };
    std::optional<ViewportRange> cornerTrackChange;
    if (!grid.empty()) {
        double end = playbackCursorLimit();
        if (!document_.tempo.empty()) end = std::max(end, document_.tempo.back().at.value());
        for (const auto &lane : document_.automation)
            if (!lane.points.empty()) end = std::max(end, lane.points.back().at.value());
        for (const auto &marker : document_.markers) end = std::max(end, marker.at.value());
        if (const auto range = playlistNavigation_.horizontal.draw(g(), "playlist-viewport-time",
                navigationRow.cutLeft(header).cutRight(editorNavigationSize), timeView,
                timelineScrollbarExtent(end, timeView), minTimeSpan, maxTimeSpan, false, scrollHint))
            applyTimeViewport(*range);
        if (const auto update = playlistNavigation_.corner.draw(g(), navigationRow.takeRight(editorNavigationSize),
                timeView, trackView, cornerHint)) {
            if (update->vertical) cornerTrackChange = update->zoom(minTrackSpan, maxTrackSpan);
            else applyTimeViewport(update->zoom(minTimeSpan, maxTimeSpan));
        }
    }
    using ViewDrag = EditorViewDrag::Kind;
    const auto panDt=std::clamp(float(g().time()-playlistDragScrollTime_),0.f,.05f);
    if(!canFollow || g().pressed(0) || g().pressed(1) || g().pressed(2) || g().wheel().x || g().wheel().y) {
        playlistPanSpeed_={};
    }
    float panY=0;
    const auto panPlaylist=[&](float dx) {
        const float lastBeat=std::max(0.f,1000000.f-grid.w/playlistBeatWidth_);
        const float desired=playlistFirstBeat_-dx/playlistBeatWidth_;
        playlistFirstBeat_=std::clamp(desired,0.f,lastBeat);
        if(playlistFirstBeat_!=desired)playlistPanSpeed_.x=0;
    };
    const bool arrowOverTimeline = g().hoverable(grid) || g().hoverable(rulerRect);
    const auto arrowPan = editorArrowPan(g(), playlistArrowSpeed_, panDt,
                                        canFollow && arrowOverTimeline && !playlistViewDrag_ && !g().dragging());
    if (arrowPan.x || arrowPan.y) {
        playlistPanSpeed_ = {};
        panPlaylist(-arrowPan.x);
        panY = -arrowPan.y;
    }
    const bool continueViewDrag = playlistViewDrag_.has_value();
    if (continueViewDrag) {
        const auto &view = *playlistViewDrag_;
        const float dx = g().mouseDelta().x;
        if (view.kind == ViewDrag::HorizontalZoom && dx != 0)
            zoomTime(playlistBeatWidth_ * std::exp2(dx / 144.f), view.anchor, view.fraction * grid.w);
        else if (view.kind == ViewDrag::Pan) {
            panY=g().mouseDelta().y;
            const bool released=!g().down(2);
            playlistPanSpeed_.x=editorPanSpeed(playlistPanSpeed_.x,dx,panDt,released);
            playlistPanSpeed_.y=editorPanSpeed(playlistPanSpeed_.y,panY,panDt,released);
            panPlaylist(dx);
        }
    } else if (canFollow && g().pressed(2) && g().down(2) && !g().anyActive() && !g().dragging() &&
               !g().down(0) && !g().down(1) && !clipDragging_ && playlistRangeButton_ < 0) {
        if (g().hoverable(rulerRect)) {
            const float offset = mouse.x - grid.x;
            playlistViewDrag_ = EditorViewDrag{ViewDrag::HorizontalZoom, 2,
                playlistFirstBeat_ + offset / playlistBeatWidth_, offset / grid.w};
            if (playbackScroll_ == PlaybackScroll::Continuous)
                playlistScrollAnchor_ = float(playlistViewDrag_->fraction);
        } else if (g().hoverable(headers)) {
            const float offset = mouse.y - grid.y;
            playlistViewDrag_ = EditorViewDrag{ViewDrag::VerticalZoom, 2,
                trackOffset_ + offset / playlistRowHeight_, offset / grid.h};
        } else if (g().hoverable(grid)) {
            playlistViewDrag_ = EditorViewDrag{ViewDrag::Pan, 2};
        }
    }
    if(!playlistViewDrag_ && (playlistPanSpeed_.x!=0 || playlistPanSpeed_.y!=0)) {
        panPlaylist(editorCoast(playlistPanSpeed_.x,panDt));
        panY=editorCoast(playlistPanSpeed_.y,panDt);
        g().requestRedraw(1./60);
    }
    if (playlistViewDrag_) g().consumeWheel();
    const bool outsideGrid = !pointerInTimeArea || !pointerInTrackArea;
    const bool capturedEdgeDrop = canFollow && arrangementDrop && playlistOwnsClipDrop_ && outsideGrid &&
        (pointerInTimeArea || pointerInTrackArea || grid.grow(48.f).contains(mouse));
    const bool overClipDrop = canFollow && arrangementDrop && (capturedEdgeDrop || g().hoverable(grid));
    playlistOwnsClipDrop_ = overClipDrop && g().down(0);

    const bool movingClip = clipDragging_ && !playlistPainting_ && g().isActive(g().id("arrangement"));
    const bool followClip = movingClip && g().down(0);
    const bool clipRowLocked = g().shift() && !playlistDragCloned_;
    // The last bar of the fitted example ends within the edge-scroll zone.
    const bool bgmLesson=guide_.open && guide_.wanted=="list-bgm" && !guide_.observed && !recordingRange;
    const auto nearCue=[&](float px,int beat) {
        return bgmLesson && playlistRangeShift_ && !g().alt() &&
            std::abs(px-grid.x-(beat-playlistFirstBeat_)*playlistBeatWidth_)<=6.f;
    };
    const bool guidedRangeVisible=bgmLesson && playlistRangeShift_ && playlistFirstBeat_<=examples::testamentLoopStart &&
        (examples::testamentLoopEnd-playlistFirstBeat_)*playlistBeatWidth_<grid.w;
    const bool followRange = rangeDragging_ && playlistRangeButton_ >= 0 && g().down(playlistRangeButton_) && !guidedRangeVisible;
    const double time = g().time();
    const double elapsed = time - playlistDragScrollTime_;
    playlistDragScrollTime_ = time;
    const auto rulerSeekId = g().id("playlist-ruler-seek");
    const bool cursorCaptured = g().isActive(rulerSeekId);
    const bool draggingCursor = canFollow && !recordingRange && cursorCaptured && g().down(0);
    const float scrollDt = elapsed > .15 ? 1.f / 60 : std::clamp(float(elapsed), 0.f, .05f);
    bool cursorScrolled = false;
    const bool edgeBlocked = !canFollow || playlistViewDrag_ || g().pressed(0) || g().pressed(1) ||
        g().pressed(2) || g().wheel().x || g().wheel().y;
    if (edgeBlocked) {
        playlistDragScrollVelocity_ = 0;
    } else if (draggingCursor) {
        cursorScrolled = scrollTimelineForCursor(playlistFirstBeat_, playlistDragScrollVelocity_, mouse.x,
            grid.x, grid.right(), playlistBeatWidth_, std::min(1000000., playbackCursorLimit()), scrollDt);
    } else if (cursorCaptured) {
        playlistDragScrollVelocity_ = 0;
    } else {
        const bool moved = followRange || followErase || playlistOwnsClipDrop_ ||
            (followClip && (std::abs(mouse.x - playlistDragOrigin_.x) >= 2.f || playlistDragScrollVelocity_ != 0.f));
        playlistDragScrollVelocity_ = dragEdgeScrollVelocity(mouse.x, grid.x, grid.right(),
                                                             playlistDragScrollVelocity_, scrollDt, moved);
        if (playlistDragScrollVelocity_ != 0.f) {
            const float lastBeat = std::max(0.f, 1000000.f - grid.w / playlistBeatWidth_);
            const float desired = playlistFirstBeat_ + playlistDragScrollVelocity_ * scrollDt / playlistBeatWidth_;
            playlistFirstBeat_ = std::clamp(desired, 0.f, lastBeat);
            if (playlistFirstBeat_ != desired) playlistDragScrollVelocity_ = 0;
            g().requestRedraw(1. / 60);
        }
    }
    if (cursorScrolled) g().requestRedraw(1. / 60);

    const double cursor = playheadBeat();
    const bool rulerInteracting=cursorCaptured || playlistRangeButton_>=0 ||
        ((g().pressed(0) || g().pressed(1)) && g().hoverable(rulerRect));
    const bool zoomFollowing = playing_ && playbackScroll_ == PlaybackScroll::Continuous &&
        playlistViewDrag_ && playlistViewDrag_->kind == ViewDrag::HorizontalZoom;
    std::optional<float> lockedX;
    if (zoomFollowing) {
        zoomTime(playlistBeatWidth_, cursor, playlistScrollAnchor_ * grid.w);
        if(playlistFirstBeat_>0)lockedX=grid.x+playlistScrollAnchor_*grid.w;
        g().requestRedraw(1. / 60);
    } else if (playing_ && !rulerInteracting && !playlistViewDrag_ && !playlistNavigation_.horizontalActive() &&
               playlistPanSpeed_.x == 0.f && playlistPanSpeed_.y == 0.f &&
               !arrowPan.x && !arrowPan.y && !playlistEraseSweep_ && !followClip && !playlistOwnsClipDrop_ &&
               (!automationVisible_ || (automationGraphView_.panSpeed.x == 0.f && automationGraphView_.arrowSpeed.x == 0.f)))
        lockedX=followPlaybackCursor(playlistFirstBeat_, grid, playlistBeatWidth_, cursor, playlistScrollAnchor_);

    const auto rawBeatAt = [&](float px) {
        return double(playlistFirstBeat_) + (px - grid.x) / double(playlistBeatWidth_);
    };
    if (rangeDragging_ && playlistRangeButton_ >= 0) {
        const double pos = nearCue(dragX,examples::testamentLoopEnd)?examples::testamentLoopEnd:playlistBeatAt(dragX);
        rangeDraft_ = {Beat::fromDouble(std::min(pos, rangeAnchor_)), Beat::fromDouble(std::max(pos, rangeAnchor_))};
    }
    if (followClip) g().setCursor(clipResizing_ ? gui::Cursor::ResizeH : gui::Cursor::Move);
    auto x = [&](double beat) {return grid.x + float(beat - playlistFirstBeat_) * playlistBeatWidth_;};
    auto beatAt = [&](float px) {return playlistBeatAt(px);};
    const auto activePatternIndex = activeUserPatternIndex();
    const auto &sourcePattern = document_.patterns[activePatternIndex];
    const auto clipRow = [](const Clip &clip) {return clip.row;};
    std::array<const Clip *, Clip::maxRow + 1> rowClips{};
    int contentRows = 0;
    for (const auto &clip : document_.clips) contentRows = std::max(contentRows, clip.row + 1);
    struct AutomationPart {const AutomationLane *lane; int row;};
    std::vector<AutomationPart> automationParts;
    const auto automationRows=arrangementAutomationRows(document_);
    const auto addAutomationPart = [&](const AutomationLane *lane, std::optional<int> row) {
        if(!row)return;
        automationParts.push_back({lane,*row});
        contentRows=std::max(contentRows,*row+1);
    };
    addAutomationPart(nullptr,automationRows.tempo);
    for(std::size_t i=0;i<document_.automation.size();++i)addAutomationPart(&document_.automation[i],automationRows.lanes[i]);
    if(!document_.arrangementTracks.empty())contentRows=std::max(contentRows,document_.arrangementTracks.back().row+1);
    if(!document_.arrangementSoloRows.empty())contentRows=std::max(contentRows,*document_.arrangementSoloRows.rbegin()+1);
    if(document_.tempoAutomationRow)contentRows=std::max(contentRows,*document_.tempoAutomationRow+1);
    for(const auto &lane : document_.automation)
        if(lane.arrangementRow)contentRows=std::max(contentRows,*lane.arrangementRow+1);
    // Leave one view of empty tracks available beyond the last populated row.
    const float lastScrollableTrack=float(std::min(Clip::maxRow,
        std::max(0,contentRows-1)+std::max(1,int(std::ceil(grid.h/playlistRowHeight_)))));
    if (!grid.empty()) {
        if (const auto range = playlistNavigation_.vertical.draw(g(), "playlist-viewport-tracks",
                {verticalBar.x, grid.y, verticalBar.w, grid.h}, trackView,
                lastScrollableTrack + trackView.size, minTrackSpan, maxTrackSpan, true, scrollHint))
            setTrackViewport(*range, lastScrollableTrack);
        if (cornerTrackChange) setTrackViewport(*cornerTrackChange, lastScrollableTrack);
    }
    if(panY!=0) {
        const float desired=trackOffset_-panY/playlistRowHeight_;
        trackOffset_=std::clamp(desired,0.f,lastScrollableTrack);
        if(trackOffset_!=desired)playlistPanSpeed_.y=0;
    }
    if(playlistSelecting_ && g().down(0) && g().isActive(g().id("arrangement")) && canFollow && trackEditing) {
        const float dt=elapsed>.15 ? 1.f/60 : std::clamp(float(elapsed),0.f,.05f);
        playlistSelectionScrollSpeed_=dragEdgeScrollVelocity(mouse.y,grid.y,grid.bottom(),
            playlistSelectionScrollSpeed_,dt,std::abs(mouse.y-playlistSelectOrigin_.y)>=2.f);
        const float previous=trackOffset_;
        const float desired=previous+playlistSelectionScrollSpeed_*dt/playlistRowHeight_;
        trackOffset_=std::clamp(desired,0.f,lastScrollableTrack);
        playlistSelectOrigin_.y-=(trackOffset_-previous)*playlistRowHeight_;
        if(trackOffset_!=desired)playlistSelectionScrollSpeed_=0;
        if(playlistSelectionScrollSpeed_!=0)g().requestRedraw(1./60);
    } else playlistSelectionScrollSpeed_=0;
    if (followErase) {
        auto &speed = playlistEraseSweep_->verticalSpeed;
        speed = dragEdgeScrollVelocity(mouse.y, grid.y, grid.bottom(), speed, scrollDt, true);
        const float desired = trackOffset_ + speed * scrollDt / playlistRowHeight_;
        trackOffset_ = std::clamp(desired, 0.f, lastScrollableTrack);
        if (trackOffset_ != desired) speed = 0;
        if (speed != 0) g().requestRedraw(1. / 60);
    }
    const bool followClipRows = followClip && !clipResizing_ && !clipRowLocked;
    if (!edgeBlocked && trackEditing && (followClipRows || playlistOwnsClipDrop_)) {
        const bool moved = playlistOwnsClipDrop_ || std::abs(mouse.y - playlistDragOrigin_.y) >= 2.f;
        playlistClipScrollSpeed_ = dragEdgeScrollVelocity(mouse.y, grid.y, grid.bottom(),
            playlistClipScrollSpeed_, scrollDt, moved);
        if (playlistClipScrollSpeed_ != 0.f) {
            const float previous = trackOffset_;
            const float desired = previous + playlistClipScrollSpeed_ * scrollDt / playlistRowHeight_;
            trackOffset_ = std::clamp(desired, 0.f, lastScrollableTrack);
            if (followClipRows) playlistDragOrigin_.y -= (trackOffset_ - previous) * playlistRowHeight_;
            if (trackOffset_ != desired) playlistClipScrollSpeed_ = 0;
            if (trackOffset_ != previous || playlistClipScrollSpeed_ != 0.f) g().requestRedraw(1. / 60);
        }
    } else playlistClipScrollSpeed_ = 0;
    if (movingClip && (g().down(0) || g().released(0))) {
        const auto anchor = std::ranges::find(playlistDragClips_, clipSelection_, &PlaylistClipDrag::id);
        if (anchor != playlistDragClips_.end()) {
            const double dx = rawBeatAt(dragX) - playlistDragOriginBeat_;
            if (clipResizing_) {
                const auto clip = std::ranges::find(document_.clips, anchor->id, &Clip::id);
                if (clip != document_.clips.end()) {
                    const double start = anchor->start.value(), end = start + anchor->length.value();
                    const double trim = dx == 0 ? end : snapPlaylistBeat(end + dx, g().alt());
                    const double minimum = document_.timeSnap && !g().alt() ? std::min(.25, timeGridStep(meterAt(document_, start))) : 1. / 480;
                    const double limit = clip->repeat ? clip->loopLength.value()*4096 - clip->repeatPhase.value() : 1000000.;
                    clip->length = dx == 0 ? anchor->length : Beat::fromDouble(std::clamp(trim - start, std::min(minimum, limit), limit));
                }
            } else {
                const auto [top,bottom] = std::ranges::minmax(playlistDragClips_,{},&PlaylistClipDrag::row);
                if(clipRowLocked)
                    playlistDragOrigin_.y=dragY-float(playlistDragRowShift_)*playlistRowHeight_;
                else playlistDragRowShift_ = std::clamp(int(std::round((dragY - playlistDragOrigin_.y) / playlistRowHeight_)),
                                                       -top.row,Clip::maxRow - bottom.row);
                const double start = anchor->start.value();
                const double first = std::ranges::min_element(playlistDragClips_, {}, [](const auto &clip) { return clip.start.value(); })->start.value();
                const double delta = dx == 0 ? 0 : std::max(-first, snapPlaylistBeat(start + dx, g().alt()) - start);
                for (const auto &source : playlistDragClips_) {
                    const auto clip = std::ranges::find(document_.clips, source.id, &Clip::id);
                    if (clip == document_.clips.end()) continue;
                    clip->start = delta == 0 ? source.start : Beat::fromDouble(source.start.value() + delta);
                    clip->row = source.row + playlistDragRowShift_;
                }
            }
        }
    }
    for(const auto &clip : document_.clips) {
        contentRows = std::max(contentRows,clip.row + 1);
        auto &representative = rowClips[std::size_t(clip.row)];
        if(!representative || clip.id == clipSelection_ ||
           (representative->id != clipSelection_ && clip.start.value() < representative->start.value()))
            representative = &clip;
    }
    const auto trackOverrides=arrangementTrackOverrides(document_,t);
    const auto rowAt = [&](float y) {return int(std::floor(trackOffset_ + (y - grid.y) / playlistRowHeight_));};
    // Browser actions can add a channel earlier in this same frame.
    playlistTrackDropRects_.resize(document_.channels.size());
    if (!clipSelection_.empty() && !playlistClipSelection_.contains(clipSelection_)) playlistClipSelection_.clear();
    if (!playlistClipSelection_.empty() && !playlistSelecting_) {
        std::unordered_set<std::string_view> current;
        for (const auto &clip : document_.clips) if (playlistClipSelection_.contains(clip.id)) current.insert(clip.id);
        std::erase_if(playlistClipSelection_, [&](const auto &id) { return !current.contains(id); });
        if (clipSelection_.empty() && !playlistClipSelection_.empty()) clipSelection_ = *playlistClipSelection_.begin();
    }
    if(g().hoverable(area) && g().alt() && !g().ctrl() && g().wheel().y != 0 &&
       !g().anyActive() && !g().dragging() && playlistRangeButton_<0) {
        const float cursorY=std::max(0.f,mouse.y-grid.y);
        const float row=trackOffset_+cursorY/playlistRowHeight_;
        playlistRowHeight_=std::clamp(playlistRowHeight_*float(std::pow(1.15,g().wheel().y)),playlistMinRowHeight,playlistMaxRowHeight);
        trackOffset_=std::clamp(row-cursorY/playlistRowHeight_,0.f,lastScrollableTrack);
        g().consumeWheel();
        g().requestRedraw();
    }
    if (continueViewDrag && playlistViewDrag_->kind == ViewDrag::VerticalZoom && g().mouseDelta().y != 0) {
        const auto &view = *playlistViewDrag_;
        playlistRowHeight_ = std::clamp(playlistRowHeight_ * std::exp2(-g().mouseDelta().y / 144.f),
                                        playlistMinRowHeight, playlistMaxRowHeight);
        const float target = float(view.anchor - view.fraction * grid.h / playlistRowHeight_);
        trackOffset_ = std::clamp(target, 0.f, lastScrollableTrack);
    }
    if (playlistViewDrag_) {
        if (!g().down(2)) playlistViewDrag_.reset();
        g().requestRedraw();
    }
    const float rowHeight=playlistRowHeight_;
    const float captionHeight = std::min(15.f, (rowHeight - 5.f) * .58f);
    const auto trackColor = [&](int row) {return arrangementTrackColor(trackOverrides,t,row);};
    const auto openPart = [&](const Clip &clip,bool editPitch=false) {
        const auto pattern = std::ranges::find(document_.patterns,clip.patternId,&Pattern::id);
        if(pattern == document_.patterns.end())return;
        if(editPitch) {
            if(const auto *source=audioPartChannel(document_,clip,*pattern);
               source && !patternHasLiveAudioOutput(document_,pattern->id)) {
                openAudioClipRoll(*pattern,*source,&clip);
                return;
            }
        }
        patternIndex_ = std::size_t(pattern - document_.patterns.begin());
        clipSelection_ = clip.id;
        playlistClipSelection_ = {clip.id};
        if(document_.channels.empty())return;
        auto track = std::ranges::find(document_.channels,clip.channelId,&Channel::id);
        if(track == document_.channels.end() && !pattern->notes.empty() &&
           std::ranges::find(pattern->notes,document_.channels[channelIndex_].id,&Note::channelId) == pattern->notes.end())
            track = std::ranges::find(document_.channels,pattern->notes.front().channelId,&Channel::id);
        if(track != document_.channels.end())selectChannel(std::size_t(track - document_.channels.begin()),false);
        firstBeat_ = 0;
        if(const auto *source=audioPartChannel(document_,clip,*pattern)){
            if(track==document_.channels.end() || &*track!=source)
                selectChannel(std::size_t(source-document_.channels.data()),false);
            openChannelSettings();
            if(waveformAsset_!=source->asset)startWaveform();
        }else showPianoRoll();
    };
    std::optional<std::pair<int, int>> moveTrack;
    std::optional<int> insertTrack, cloneTrack;
    std::optional<std::string> detachFromRow;
    trackOffset_ = std::clamp(trackOffset_, 0.f, lastScrollableTrack);
    const int firstVisibleRow = int(std::floor(trackOffset_));
    const int pastVisibleRow = int(std::ceil(trackOffset_ + grid.h / rowHeight));
    const auto rowY = [&](int row) {return grid.y + (float(row) - trackOffset_) * rowHeight;};
    dl.fill(area, t.gridBg);
    // ----- track headers and row backgrounds
    dl.pushClip({area.x, grid.y, area.w, grid.h});
    for (int row = firstVisibleRow; row < pastVisibleRow; ++row) {
        const float yy = rowY(row);
        const Rect head{area.x, yy, header, rowHeight};
        dl.fill({grid.x, yy, grid.w, rowHeight}, row % 2 ? t.gridRowBlack : t.gridRowWhite);
        dl.hline(area.x, area.right(), std::floor(yy + rowHeight - 1), t.gridBar);
        if (row > Clip::maxRow) {
            if (g().pressed(0) && g().hoverable(head.intersect(headers))) playlistTrackSelection_.clear();
            continue;
        }
        const auto *part = rowClips[std::size_t(row)];
        const auto pattern = part ? std::ranges::find(document_.patterns,part->patternId,&Pattern::id) : document_.patterns.end();
        const auto automation = std::ranges::find(automationParts,row,&AutomationPart::row);
        const auto track = part ? std::ranges::find(document_.channels,part->channelId,&Channel::id) : document_.channels.end();
        const bool bound = track != document_.channels.end();
        const auto channel = bound ? std::size_t(track - document_.channels.begin()) : std::size_t{};
        const bool trackSelected = playlistTrackSelection_.contains(row);
        const bool selected = trackSelected || (part && part->id == clipSelection_);
        const auto rowStyle=arrangementTrack(document_,row);
        const std::string name = !rowStyle.name.empty() ? rowStyle.name :
            pattern != document_.patterns.end() ? pattern->name :
            automation != automationParts.end() ? (automation->lane ? automationLabel(*automation->lane) :
            document_.tempoAutomationName.empty() ? std::string(L("Tempo automation")) : document_.tempoAutomationName) :
            std::string(L("Track")) + " " + std::to_string(row + 1);
        gui::Gui::Scope scope(g(),std::uint64_t(row));
        if(part || automation != automationParts.end() || rowStyle!=ArrangementTrack{}) {
            dl.gradient(head, selected ? gui::lighten(t.panel, .06f) : t.panel, t.panelAlt);
            dl.fill({head.x,head.y + 2,4,head.h - 4},trackColor(row));
        } else dl.fill(head, trackSelected ? t.accentDim : t.panelDark);
        if (trackSelected) dl.stroke(head.shrink(1), t.accent);
        dl.vline(head.right()-1,head.y,head.bottom(),t.border);
        const bool solo=std::ranges::binary_search(document_.arrangementSoloRows,row);
        const bool showLight=part || solo || rowStyle.muted;
        auto title=head.shrink(9,0).cutRight(showLight?25.f:0.f);
        if(rowStyle.icon!=ArrangementTrackIcon::Automatic) {
            g().icon(title.takeLeft(14).centered(14,14),trackIcons[std::size_t(rowStyle.icon)],trackColor(row));
            title=title.cutLeft(19);
        }
        g().label(title,name,selected ? t.textBright : part ? t.text : t.textDim,t.smallFont);
        const bool toggleTrack = g().leftPressMods() & gui::ModCtrl;
        const Rect handle = head.cutRight(showLight && !toggleTrack ? 28.f : 0.f).intersect(headers);
        const auto press = g().behavior(g().id("header"),handle);
        if(press.hovered)g().tooltip(name);
        if (press.pressed) {
            if (toggleTrack) {
                if (!playlistTrackSelection_.erase(row)) playlistTrackSelection_.insert(row);
            } else {
                if (!trackSelected) playlistTrackSelection_ = {row};
                if (part) {
                    clipSelection_ = part->id;
                    if (pattern != document_.patterns.end()) patternIndex_ = std::size_t(pattern - document_.patterns.begin());
                    if (bound) selectChannel(channel, false);
                }
            }
        }
        if (press.clicked && !toggleTrack && !g().dragging()) playlistTrackSelection_ = {row};
        if(press.doubleClicked && !toggleTrack) {
            if(part)openPart(*part,g().alt());
            else if(automation != automationParts.end())openAutomationClip(automation->lane);
        }
        if(trackEditing && press.held && !toggleTrack && !g().dragging() && std::abs(mouse.y - g().pressPosition().y) > 5.f)
            g().startDrag("arrangement-row",std::to_string(row),name);
        std::string reordered;
        if(trackEditing && g().dropTarget(head.intersect(headers),"arrangement-row",&reordered)) {
            int from = -1;
            const auto parsed = std::from_chars(reordered.data(),reordered.data()+reordered.size(),from);
            if(parsed.ec == std::errc{} && from >= 0 && from <= Clip::maxRow && from != row)
                moveTrack = std::pair{from,row};
        }
        bool soloGesture=false;
        if(showLight) {
            const gui::Rect light{head.right()-24,head.cy()-8,16,16};
            if((document_.arrangementSoloRows.empty() || solo) && headers.contains(light.cx(),light.cy()))
                guideMark("list-light", light);
            bool on=arrangementRowAudible(document_,row);
            // Only rows with a track light participate, including off-screen rows.
            const auto setAllMuted=[&](bool mute) {
                document_.arrangementSoloRows.clear();
                for(int i=0;i<=Clip::maxRow;++i) {
                    auto style=arrangementTrack(document_,i);
                    if(style.muted==mute || (mute && !rowClips[i] && i!=row))continue;
                    style.muted=mute;
                    if(style==ArrangementTrack{})eraseArrangementTrack(document_,i);
                    else storeArrangementTrack(document_,i,std::move(style));
                }
            };
            const bool left=g().led("mute",light,on,L("Click to mute this track. Right-click to toggle solo."),t.green);
            soloGesture=g().pressed(1) && g().hoverable(light);
            if(trackEditing && (left || soloGesture)) {
                auto &solos=document_.arrangementSoloRows;
                const bool allOff=solos.empty() && rowStyle.muted && std::ranges::none_of(rowClips,[&](const Clip *clip) {
                    return clip && !arrangementTrack(document_,clip->row).muted;
                });
                const bool lastSolo=solo && solos.size()==1;
                if(allOff || soloGesture || lastSolo) {
                    auto before=document_;
                    if(lastSolo && left)setAllMuted(true);
                    else if(lastSolo)solos.clear();
                    else {
                        if(allOff)setAllMuted(false);
                        solos.assign(1,row);
                    }
                    changed(std::move(before));
                    g().requestRedraw();
                } else if(!solos.empty())toggleArrangementSolo(row);
                else {
                    auto draft=rowStyle;
                    draft.muted=!draft.muted;
                    setArrangementTrack(row,std::move(draft));
                }
            }
        }
        if (trackEditing && !soloGesture && g().hoverable(head.intersect(headers)) && g().pressed(1)) {
            if (!playlistTrackSelection_.contains(row)) playlistTrackSelection_ = {row};
            g().openPopup(playlistTrackSelection_.size() > 1 ? "playlist-track-batch-menu" : "playlist-track-menu");
        }
        if (trackEditing && playlistTrackSelection_.size() > 1 && playlistTrackSelection_.contains(row))
            playlistTrackBatchMenu(head, row, trackColor(row), trackOverrides[std::size_t(row)]);
        if(g().beginPopup("playlist-track-menu",head,252,0,gui::Side::Cursor)) {
            g().menuLabel(name);
            if(g().menuItem(L("Rename arrangement track..."),{},false,trackEditing,Icon::Pencil))
                arrangementRenameDraft_=ArrangementRenameDraft{row, name};
            arrangementColorMenu({row,{}},trackColor(row),trackOverrides[std::size_t(row)],trackEditing);
            if(g().menuItem(L("Random track color"),{},false,trackEditing)) {
                const auto current=trackColor(row);
                const auto seed=std::hash<std::string>{}(newId());
                const auto index=seed % t.clipColors.size();
                auto color=t.clipColors[index];
                if(color==current)color=t.clipColors[(index+1)%t.clipColors.size()];
                setArrangementColor({row,{}},color & 0xffffffu);
            }
            if(g().beginMenu(L("Track icon"),trackEditing,172)) {
                for(std::size_t i=0;i<trackIcons.size();++i) {
                    if(!g().menuItem(L(trackIconLabels[i]),{},std::size_t(rowStyle.icon)==i,true,trackIcons[i]))continue;
                    auto draft=rowStyle;
                    draft.icon=ArrangementTrackIcon(i);
                    setArrangementTrack(row,std::move(draft));
                }
                g().endMenu();
            }
            if(g().menuItem(L("Name track from clips"),{},false,trackEditing && !rowStyle.name.empty())) {
                auto draft=rowStyle;draft.name.clear();setArrangementTrack(row,std::move(draft));
            }
            if(g().menuItem(L("Reset track appearance"),{},false,trackEditing &&
                    (!rowStyle.name.empty() || trackOverrides[std::size_t(row)] || rowStyle.icon!=ArrangementTrackIcon::Automatic))) {
                auto draft=rowStyle;
                draft.name.clear();draft.color.reset();draft.automaticColor=true;draft.icon=ArrangementTrackIcon::Automatic;
                setArrangementTrack(row,std::move(draft));
            }
            g().menuSeparator();
            if(part && g().menuItem(L("Open part"),{},false,trackEditing && !document_.channels.empty(),Icon::PianoRoll))
                openPart(*part);
            if(bound && g().menuItem(L("Channel settings..."),{},false,trackEditing,Icon::Gear)) {
                selectChannel(channel,false);
                openChannelSettings();
            }
            if(g().menuItem(L("Mute track"),{},rowStyle.muted,trackEditing && (part || rowStyle.muted),Icon::Mute)) {
                auto draft=rowStyle;draft.muted=!draft.muted;setArrangementTrack(row,std::move(draft));
            }
            if(g().menuItem(L("Solo track"),{},solo,trackEditing && (part || solo)))
                toggleArrangementSolo(row);
            const bool muteClips=g().menuItem(L("Mute all clips"),{},false,trackEditing && part);
            const bool unmuteClips=g().menuItem(L("Unmute all clips"),{},false,trackEditing && part);
            if(muteClips || unmuteClips) {
                const auto before=document_;
                for(auto &clip : document_.clips)if(clip.row==row)clip.muted=muteClips;
                changed(before);
            }
            if(g().menuItem(L("Show this track's reference notes"),{},!rowStyle.hideReferenceNotes,trackEditing)) {
                auto draft=rowStyle;draft.hideReferenceNotes=!draft.hideReferenceNotes;setArrangementTrack(row,std::move(draft));
            }
            g().menuSeparator();
            const bool room=contentRows <= Clip::maxRow;
            if(g().menuItem(L("Insert track above"),{},false,trackEditing && room,Icon::Plus)) {
                playlistTrackSelection_.clear();
                insertTrack = row;
            }
            if(g().menuItem(L("Clone track below"),{},false,trackEditing && part && row<Clip::maxRow && room &&
                            automation==automationParts.end(),Icon::Duplicate))cloneTrack=row;
            if(automation != automationParts.end() && g().beginMenu(L("Remove automation from arrangement"), trackEditing, 230)) {
                for(const auto &part : automationParts) {
                    if(part.row != row)continue;
                    gui::Gui::Scope scope(g(), part.lane ? std::string_view(part.lane->id) : std::string_view{});
                    const auto label = part.lane ? automationLabel(*part.lane) : document_.tempoAutomationName.empty() ?
                        std::string(L("Tempo automation")) : document_.tempoAutomationName;
                    if(g().menuItem(label, {}, false, true, Icon::Trash))
                        detachFromRow = part.lane ? part.lane->id : std::string{};
                }
                g().endMenu();
            }
            if(g().menuItem(L("Delete arrangement track..."),{},false,trackEditing && row<contentRows,Icon::Trash))
                arrangementDeleteRow_=row;
            g().menuSeparator();
            if(g().menuItem(L("Move track up"),{},false,trackEditing && row>0))moveTrack=std::pair{row,row-1};
            if(g().menuItem(L("Move track down"),{},false,trackEditing && row<Clip::maxRow))moveTrack=std::pair{row,row+1};
            g().endPopup();
        }
        if(bound) {
            playlistTrackDropRects_[channel] = head.intersect(headers);
            if(assetDropTarget(head,channel)){dl.popClip();return;}
        }
    }
    dl.popClip();
    if(detachFromRow) {removePlaylistAutomation(*detachFromRow);return;}
    if(insertTrack || cloneTrack || moveTrack) {
        const auto before=document_;
        pinArrangementAutomationRows(document_);
        if (moveTrack) {
            const auto [from, to] = *moveTrack;
            const bool group = playlistTrackSelection_.size() > 1 && playlistTrackSelection_.contains(from);
            std::vector<int> moved, remaining;
            for (int i = 0; i <= Clip::maxRow; ++i) {
                const bool picked = group ? playlistTrackSelection_.contains(i) : i == from;
                (picked ? moved : remaining).push_back(i);
            }
            const auto destination = std::min(std::size_t(to), remaining.size());
            remaining.insert(remaining.begin() + destination, moved.begin(), moved.end());
            std::array<int, Clip::maxRow + 1> newRows{};
            for (std::size_t i = 0; i < remaining.size(); ++i) newRows[remaining[i]] = int(i);
            remapArrangementRows(document_, [&](int source) {return newRows[source];});
            auto oldSelection = std::exchange(playlistTrackSelection_, {});
            for (const int selected : oldSelection) playlistTrackSelection_.insert(newRows[selected]);
        } else {
            const int row=insertTrack ? *insertTrack : *cloneTrack + 1;
            const auto remap = [row](int source) {return source >= row ? source + 1 : source;};
            remapArrangementRows(document_, remap);
            auto oldSelection = std::exchange(playlistTrackSelection_, {});
            for (const int selected : oldSelection)
                if (remap(selected) <= Clip::maxRow) playlistTrackSelection_.insert(remap(selected));
            if(insertTrack)storeArrangementTrack(document_,row,{});
            if(cloneTrack) {
                const auto style=arrangementTrack(document_,*cloneTrack);
                if(style!=ArrangementTrack{})storeArrangementTrack(document_,row,style);
                for(const auto &clip : before.clips) {
                    if(clip.row!=*cloneTrack)continue;
                    auto copy=clip;
                    copy.id=newId();copy.row=row;copy.sliceGroup.clear();
                    document_.clips.push_back(std::move(copy));
                }
            }
        }
        changed(before);
        g().requestRedraw();
        return;
    }
    gui::drawSkin(dl, grid, t, gui::SkinSurface::Arrangement);
    // ----- time grid
    const double right = playlistFirstBeat_ + grid.w / playlistBeatWidth_;
    std::vector<TimelineBarLabel> bars;
    dl.pushClip(grid);
    forEachTimelineBar(document_, firstRulerBeat(g(), playlistFirstBeat_, playlistBeatWidth_), right, playlistBeatWidth_,
        [&](const MeterPosition &meter, double next, bool meterChange) {
            const double bar = meter.barStart;
            const double beatStep=4./meter.denominator;
            bars.push_back({x(bar), meter.bar, meter.numerator * beatStep * playlistBeatWidth_, meterChange});
            const double gridStep=timeGridStep(meter);
            if (document_.timeSnap && playlistBeatWidth_*gridStep >= 7)
                for (int division = std::max(1, int(std::ceil((playlistFirstBeat_ - bar) / gridStep)));
                     bar+division*gridStep < next-1e-8 && bar+division*gridStep <= right; ++division) {
                    const double relative = division*gridStep;
                    if (std::abs(relative - std::round(relative/beatStep)*beatStep) > 1e-8)
                        dl.vline(std::floor(x(bar+relative)),grid.y,grid.bottom(),gui::withAlpha(t.gridBeat,.45f));
                }
            if(playlistBeatWidth_*beatStep>=4)
                for(int beat=1;beat<meter.numerator && bar+beat*beatStep<next-1e-8;++beat)
                    dl.vline(std::floor(x(bar+beat*beatStep)),grid.y,grid.bottom(),t.gridBeat);
        });
    for (const auto &bar : bars)
        dl.vline(std::floor(bar.x), grid.y, grid.bottom(), t.gridBar);
    dl.popClip();
    // Mark clips that share visible time on a row before painting their fills.
    struct VisibleClip {std::size_t index; int row; float left, right;};
    std::vector<VisibleClip> visibleClips;
    std::vector<bool> overlapping(document_.clips.size());
    std::vector<float> titleEnds(document_.clips.size(), grid.right());
    for(std::size_t i = 0; i < document_.clips.size(); ++i) {
        const auto &clip = document_.clips[i];
        const int row = clipRow(clip);
        if(row < firstVisibleRow || row >= pastVisibleRow)continue;
        const float left = x(clip.start.value());
        const float end = x(clip.start.value() + clip.length.value());
        if(left < grid.right() && end > grid.x)
            visibleClips.push_back({i, row, std::max(left, grid.x), std::min(end, grid.right())});
    }
    std::ranges::sort(visibleClips, {}, [](const VisibleClip &clip) {return std::pair{clip.row, clip.left};});
    for(std::size_t i = 1; i < visibleClips.size(); ++i) {
        const auto &previous = visibleClips[i - 1];
        const auto &current = visibleClips[i];
        if(previous.row == current.row && current.left > previous.left)
            titleEnds[previous.index] = current.left;
    }
    const VisibleClip *furthest = nullptr;
    for(const auto &clip : visibleClips) {
        if(furthest && furthest->row == clip.row && clip.left < furthest->right) {
            overlapping[furthest->index] = true;
            overlapping[clip.index] = true;
        }
        if(!furthest || furthest->row != clip.row || clip.right > furthest->right)furthest = &clip;
    }
    // Follow the visible arrangement, including scrolling, zoom and actual clip hit areas.
    if(guide_.open && !guide_.observed && trackEditing && (guide_.wanted=="list-place" ||
       guide_.wanted=="list-move" || guide_.wanted=="list-cut")){
        // A practice copy must not cover an existing part, including a hidden
        // segment off to the right or an automation lane with no notes.
        const auto emptyRow=[&](int row) {
            return row>=0 && row<=Clip::maxRow && !rowClips[std::size_t(row)] &&
                std::ranges::none_of(automationParts,[&](const auto &a){return a.row==row;});
        };
        if(guide_.wanted=="list-place"){
            for(int row=firstVisibleRow;row<pastVisibleRow && row<=Clip::maxRow;++row){
                if(!emptyRow(row) || rowY(row)<grid.y || rowY(row+1)>grid.bottom())continue;
                const float width=std::min(24.f,grid.w);
                guideMark("list-place",{grid.x,rowY(row)+4,width,rowHeight-8});
                guide_.prompt="Click once in the small box on the empty row. A copy of the selected pattern will appear.";
                break;
            }
            if(!guide_.layer){
                guide_.rollCue=RollCue::Pan;
                guide_.prompt="Scroll down in the playlist until you see an empty row below the existing tracks.";
                guideMark("list-place",verticalBar);
            }
        }else{
            const bool cut=guide_.wanted=="list-cut";
            // Prefer the clip just placed, then a fully accessible pattern.
            for(bool selected:{true,false}){
                for(const auto &visible:visibleClips){
                    const auto &clip=document_.clips[visible.index];
                    if((clip.id==clipSelection_)!=selected || clip.audioSource || overlapping[visible.index] ||
                       visible.right-visible.left<22 || rowY(visible.row)<grid.y || rowY(visible.row+1)>grid.bottom())continue;
                    const float cx=(visible.left+visible.right)*.5f;
                    if(cut){
                        const auto at=playlistBeatAt(cx);
                        if(at<=clip.start.value() || at>=clip.start.value()+clip.length.value())continue;
                        guide_.prompt="Drag down the narrow box from top to bottom. Stay inside this row so only one clip is cut.";
                        guideMark("list-cut",{cx-5,rowY(visible.row)+3,10,rowHeight-6});
                    }else{
                        guide_.prompt="Hold the left button in the box. Drag the block to a free row, then release. Keep away from its right edge.";
                        guideMark("list-move",{cx-9,rowY(visible.row)+4,18,rowHeight-8});
                    }
                    if(guide_.layer)break;
                }
                if(guide_.layer)break;
            }
        }
    }
    if(guide_.open && guide_.wanted=="list-wave" && trackEditing) {
        for(const auto &visible:visibleClips) {
            const auto &clip=document_.clips[visible.index];
            if(!clip.audioSource || clip.channelId!=guide_.laneId || overlapping[visible.index])continue;
            const Rect bounds{visible.left,rowY(visible.row)+2,visible.right-visible.left,rowHeight-5};
            const auto part=bounds.intersect(grid);
            if(part.w<8 || part.h<6)continue;
            guideMark("list-wave",part.centered(std::min(100.f,part.w-2),part.h-2));
            break;
        }
    }
    if(guide_.open && trackEditing && guide_.wanted=="list-open-clip" &&
       (playlistTool_==RollTool::Draw || playlistTool_==RollTool::Select)) {
        for(const auto &visible:visibleClips) {
            const auto &clip=document_.clips[visible.index];
            if(overlapping[visible.index] || audioPartChannel(document_,clip))continue;
            const Rect bounds{visible.left,rowY(visible.row)+2,visible.right-visible.left,rowHeight-5};
            guideMark("list-open-clip",bounds.intersect(grid));
            if(guide_.layer)break;
        }
    }
    if(guide_.open && trackEditing && guide_.wanted=="list-repeat" && !document_.clips.empty() &&
       playlistTool_==RollTool::Draw && playlistPickerTab_==PlaylistPickerTab::Patterns) {
        const auto &first=document_.clips.front();
        const auto meter=meterAt(document_,0);
        const double barEnd=playlistBarEnd(meter);
        if(first.start==Beat{} && first.patternId==sourcePattern.id && !first.audioSource) {
            const float top=rowY(first.row)+2;
            // First aim inside the 9 px resize handle. While dragging, show the
            // destination. After release aim just outside the clip to insert.
            Rect target{x(barEnd),top,8,rowHeight-5};
            if(clipResizing_ && clipSelection_==first.id && !playlistDragClips_.empty()) {
                target.x=x(barEnd+playlistDragOriginBeat_-playlistDragClips_.front().length.value())-4;
            } else if(first.length.value()!=barEnd) {
                target.x=x(first.length.value())-8;
            } else {
                // Only the first half-cell after the bar line snaps to the
                // downbeat. Never prompt a second insertion over an existing clip.
                target.w=std::min(8.f,playlistBeatWidth_*float(timeGridStep(meter))*.48f);
                for(const auto &part:visibleClips)
                    if(part.row==first.row && part.right>target.x && part.left<target.right())target.w=0;
            }
            guideMark("list-repeat",target.intersect(grid));
        }
    }
    // ----- clips
    int hit = -1;
    std::unordered_map<std::string_view,std::vector<const Marker *>> patternMarkers;
    for(const auto &mark:document_.markers)
        if(!mark.patternId.empty())patternMarkers[mark.patternId].push_back(&mark);
    dl.pushClip(grid);
    bool automationHovered = g().dragging("arrangement-automation");
    const bool sliceTool = playlistTool_ == RollTool::Slice;
    const bool moveAutomation = playlistTool_ == RollTool::Draw || playlistTool_ == RollTool::Paint ||
        playlistTool_ == RollTool::Select;
    const bool startEraseSweep = canFollow && trackEditing && !g().anyActive() && !g().down(0) && !g().down(2) &&
        g().pressed(1) && !g().shift() && !g().ctrl() && !g().alt() && g().hoverable(grid.cutBottom(9));
    std::optional<std::string> clickedAutomation;
    std::optional<std::string> eraseAutomation;
    std::optional<std::string> muteAutomation;
    std::optional<std::pair<gui::Vec2, gui::Vec2>> eraseSegment;
    if (playlistEraseSweep_ && playlistEraseSweep_->moved) {
        auto &sweep = *playlistEraseSweep_;
        if (!sweep.clicked.empty()) sweep.clips.insert(sweep.clicked);
        if (sweep.clickedAutomation) sweep.automation.insert(*sweep.clickedAutomation);
        eraseSegment.emplace(gui::Vec2{x(sweep.beat), grid.y + float(sweep.row - trackOffset_) * rowHeight},
                             gui::Vec2{dragX, dragY});
        sweep.beat = rawBeatAt(dragX);
        sweep.row = trackOffset_ + (dragY - grid.y) / rowHeight;
    }
    struct AutomationDrop {int row; double beat;};
    std::optional<AutomationDrop> automationDrop;
    const int dropRow = rowAt(dragY);
    if(overClipDrop && automationHovered && dropRow >= 0 && dropRow <= Clip::maxRow) {
        const float anchor = dragX - float(playlistAutomationDragOffset_) * playlistBeatWidth_;
        automationDrop = AutomationDrop{dropRow, beatAt(anchor)};
    }
    const std::string tempoId;
    const auto drawAutomationPart = [&](const AutomationPart &part, bool moving, bool background) {
        const auto *lane = part.lane;
        const double start = lane ? lane->points.front().at.value() : document_.tempo.front().at.value();
        const double end = lane ? lane->points.back().at.value() : document_.tempo.back().at.value();
        const double shownStart = moving ? automationPlacementBeat(automationDrop->beat, end - start) : start;
        const int shownRow = moving ? automationDrop->row : part.row;
        const float y = rowY(shownRow) + 2;
        const Rect box{x(shownStart), y, std::max(8.f, x(end) - x(start)), rowHeight - 5};
        const auto &id = lane ? lane->id : tempoId;
        if (playlistEraseSweep_ && !moving) {
            if (background && eraseSegment && sliceIntersectionX(eraseSegment->first, eraseSegment->second, box))
                playlistEraseSweep_->automation.insert(id);
            if (playlistEraseSweep_->automation.contains(id)) return;
        }
        const auto visible = box.intersect(grid);
        if(visible.empty())return;
        const std::string label = lane ? automationLabel(*lane) : document_.tempoAutomationName.empty() ?
            std::string(L("Tempo automation")) : document_.tempoAutomationName;
        const bool enabled = lane ? lane->enabled : document_.tempoAutomationEnabled;
        const auto color = enabled ? automationClipColor(lane) : t.textDim;
        const bool selected = (playlistAutomationSelection_ && *playlistAutomationSelection_ == id) ||
            (automationVisible_ && (lane ? automationLaneId_ == lane->id :
                                    automationLaneId_.empty() && automationParameter_ == 6));
        const auto title = box.takeTop(captionHeight);
        const float captionWidth = std::min(title.w, g().font().measure(label, t.smallFont) + 10.f);
        if(background) {
            const auto fill = gui::mix(t.panelInset, color, .24f);
            dl.roundFill(box, 3, gui::withAlpha(fill, .26f));
            dl.roundFill(title.takeLeft(captionWidth), 3, gui::withAlpha(fill, .62f));
            dl.roundStroke(box, 3, selected || moving ? color : gui::withAlpha(color, .65f), selected || moving ? 2 : 1);
            return;
        }
        dl.pushClip(visible);
        if(captionHeight >= 10)g().label(title.shrink(5, 0), label, t.textBright, t.smallFont);
        const auto drawCurve = [&](const auto &points, auto value, auto shape) {
            double lowValue = std::invoke(value, points.front()), highValue = lowValue;
            const auto include = [&](double level) {
                lowValue = std::min(lowValue, level);
                highValue = std::max(highValue, level);
            };
            for (std::size_t i = 1; i < points.size(); ++i) {
                include(std::invoke(value, points[i]));
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(points[i])>, AutomationPoint>) {
                    // Only these shapes can retain a peak outside both new knots.
                    const auto &a = points[i - 1];
                    if (a.shape != AutomationShape::Pulse && a.shape != AutomationShape::Wave) continue;
                    if (const auto *section = a.sectionTo(points[i]))
                        visitAutomationInterior(a.shape, section, [&](double, double level) {
                            include(std::lerp(section->from, section->to, level));
                        });
                }
            }
            const auto mid = (lowValue + highValue) * .5;
            const auto range = std::max(1e-8,highValue - lowValue);
            const auto curveY = [&](double v) {return title.bottom() + 1 + float(.5 - (v - mid) / range * .82) * std::max(1.f, box.h - captionHeight - 4);};
            // Anchor every segment to its actual beats. View-relative sampling
            // can miss short pedal releases as the playback view scrolls.
            const auto px=[&](const auto &p){return x(p.at.value()+(shownStart-start));};
            const auto pos=[&](const auto &p){return gui::Vec2{px(p),curveY(std::invoke(value,p))};};
            auto it=std::ranges::lower_bound(points,visible.x,{},px);
            if(it!=points.begin())--it;
            auto previous=pos(*it);
            const auto line=[&](gui::Vec2 a,gui::Vec2 b){dl.line(a,b,color,1.5f);};
            while(previous.x<visible.right() && std::next(it)!=points.end()){
                const auto mode=shape(*it);
                const auto next=pos(*++it);
                if constexpr(std::is_same_v<std::remove_cvref_t<decltype(*it)>,AutomationPoint>)
                    visitAutomationPointSegment(previous,next,*std::prev(it),*it,mode,curveY,line);
                else visitAutomationSegment(previous,next,mode,line);
                previous=next;
            }
            if(previous.x<visible.right())line(previous,{visible.right(),previous.y});
        };
        if(lane)drawCurve(lane->points,&AutomationPoint::value,[&](const AutomationPoint &point) {
            if(point.shape!=AutomationShape::Inherit)return point.shape;
            return lane->step?AutomationShape::Hold:AutomationShape::Linear;
        });
        else drawCurve(document_.tempo,&TempoPoint::bpm,tempoPointShape);
        dl.popClip();
        gui::Gui::Scope scope(g(), id);
        // The title is the automation handle where a pattern and curve overlap.
        const auto handle = hit >= 0 ? title.intersect(visible) : visible;
        if(guide_.open && !moving && lane && id==guide_.laneId) {
            guideMark("list-volume",handle.takeLeft(std::min(140.f,handle.w)));
            if(guide_.wanted=="list-pedal") {
                // Track the actual reading position, including scrolled and partially visible clips.
                const float w=std::min(90.f,visible.w);
                const float cx=std::clamp(x(cursor),visible.x+w*.5f,visible.right()-w*.5f);
                guideMark("list-pedal",{cx-w*.5f,visible.y,w,visible.h});
            }
        }
        const auto interaction = g().behavior(g().id("automation-clip"), handle,
                                               !sliceTool && !clipDragging_ && !playlistSelecting_ && !ctrlBoxPress);
        if(interaction.hovered && trackEditing) {
            if(moveAutomation)g().setCursor(gui::Cursor::Move);
            if(playlistTool_ == RollTool::Delete)g().setCursor(gui::Cursor::NotAllowed);
        }
        if(moveAutomation && interaction.pressed) {
            playlistAutomationSelection_ = std::string(id);
            clipSelection_.clear();
            playlistClipSelection_.clear();
            automationKeyboardFocus_ = false;
        }
        if(moveAutomation && (interaction.clicked || interaction.doubleClicked) && !g().dragging()) {
            openAutomationClip(lane);
            automationKeyboardFocus_ = false;
        }
        const bool rightClick = interaction.rightClicked || (sliceTool && g().pressed(1) && g().hoverable(handle));
        if (rightClick && startEraseSweep)
            clickedAutomation = id;
        else if(trackEditing && (rightClick || (interaction.pressed && playlistTool_ == RollTool::Delete)))
            eraseAutomation = id;
        if(trackEditing && interaction.pressed && playlistTool_ == RollTool::Mute)
            muteAutomation = id;
        if(moveAutomation && interaction.held && trackEditing && !g().dragging()) {
            const auto press = g().pressPosition();
            if(std::abs(mouse.x - press.x) + std::abs(mouse.y - press.y) > 6) {
                playlistAutomationDragOffset_ = std::max(0., (press.x - box.x) / double(playlistBeatWidth_));
                g().startDrag("arrangement-automation", std::string(id), {});
                playlistOwnsClipDrop_ = true;
            }
        }
        automationHovered |= interaction.hovered || interaction.held;
    };
    const AutomationPart *moving = nullptr;
    for(auto part = automationParts.rbegin(); part != automationParts.rend(); ++part) {
        if(automationDrop && (part->lane ? part->lane->id == g().dragPayload() : g().dragPayload().empty()))
            moving = &*part;
    }
    std::optional<AutomationPart> detachedPreview;
    if(!moving && automationDrop) {
        const auto &id = g().dragPayload();
        const auto lane = std::ranges::find(document_.automation, id, &AutomationLane::id);
        if(id.empty() && !document_.tempo.empty())
            detachedPreview = AutomationPart{nullptr, automationDrop->row};
        else if(lane != document_.automation.end() && !lane->points.empty())
            detachedPreview = AutomationPart{&*lane, automationDrop->row};
        if(detachedPreview)moving = &*detachedPreview;
    }
    const auto drawAutomationLayer = [&](bool background) {
        for(auto part = automationParts.rbegin(); part != automationParts.rend(); ++part)
            if(&*part != moving)drawAutomationPart(*part, false, background);
        if(moving)drawAutomationPart(*moving, true, background);
    };
    const auto drawPatternLayer = [&](bool background) {
        for (std::size_t i = 0; i < document_.clips.size(); ++i) {
            const auto &clip = document_.clips[i];
            const int row = clipRow(clip);
            const float left = x(clip.start.value()), rightX = x(clip.start.value() + clip.length.value());
            const float top = rowY(row) + 2, bottom = top + rowHeight - 5;
            const Rect box{left, top, std::max(4.f, rightX - left), bottom - top};
            if (playlistEraseSweep_) {
                if (background && eraseSegment &&
                    sliceIntersectionX(eraseSegment->first, eraseSegment->second, box))
                    playlistEraseSweep_->clips.insert(clip.id);
                if (playlistEraseSweep_->clips.contains(clip.id)) continue;
            }
            const auto pat = std::find_if(document_.patterns.begin(), document_.patterns.end(), [&](auto &p) {return p.id == clip.patternId;});
            if (pat == document_.patterns.end() || rightX < grid.x || left > grid.right() || bottom < grid.y || top > grid.bottom())
                continue;
            const bool selected = clipSelection_ == clip.id || playlistClipSelection_.contains(clip.id);
            const auto *source=audioPartChannel(document_,clip,*pat);
            const bool muted=clip.muted || !arrangementRowAudible(document_,row);
            const gui::Rgba base=muted?t.panelLight:arrangementPatternColor(*pat,trackColor(row));
            if(background) {
                const float opacity = overlapping[i] ? (muted ? .20f : .32f) : (muted ? .5f : .92f);
                dl.roundFill(box, 2, gui::withAlpha(gui::darken(base, .45f), opacity));
                dl.roundFill(box.takeTop(captionHeight), 2, gui::withAlpha(base, overlapping[i] ? .54f : 1.f));
                continue;
            }
            const auto border = overlapping[i] ? gui::withAlpha(base, .58f) : gui::darken(base, .55f);
            dl.roundStroke(box, 2, selected ? t.textBright : border, selected ? 2.f : 1.f);
            dl.pushClip(box.intersect(grid));
            const auto title = box.takeTop(captionHeight).intersect({grid.x, box.y, titleEnds[i] - grid.x, captionHeight});
            if(captionHeight >= 10 && !title.empty()) {
                dl.pushClip(title);
                dl.text(g().font(), box.x + 5, box.y + 1, pat->name, arrangementClipText(base), t.smallFont);
                dl.popClip();
            }
            std::vector<ClipNote> preview;
            try {preview = clipNotes(clip, *pat);} catch (const std::exception &e) {status_ = e.what();}
            if (source) {
                if (const auto *peaks = playlistWaveform(source->asset); peaks && !peaks->empty()) {
                    const auto color = gui::lighten(base, .55f);
                    const float center = (box.y + captionHeight + box.bottom()) * .5f;
                    const float amplitude = std::max(0.f, (box.h - captionHeight - 4) * .5f);
                    for (const auto &instance : preview) {
                        const double zoom=playlistBeatWidth_;
                        const double from=grid.x+(clip.start.value()+instance.start-playlistFirstBeat_)*zoom;
                        waveformColumns(*peaks,from,(instance.end-instance.start)*zoom,instance.elapsed*zoom,
                                        instance.note->duration.value()*zoom,grid.x,grid.right(),
                                        source->sampler.reverse,[&](double px,double width,float peak){
                            const float height=std::max(.5f,amplitude*peak);
                            dl.vline(float(px),center-height,center+height,color,float(width));
                        });
                    }
                }
            } else if (!preview.empty()) {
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
                    const float yy = box.y + captionHeight + 1 +
                        (1 - (midi - low) / (high - low)) * std::max(1.f, box.h - captionHeight - 4);
                    dl.fill({a + 1, std::round(yy), std::max(1.5f, b - a - 1), 2}, gui::lighten(base, .35f));
                }
            }
            if (clip.repeat)
                for (double boundary = clip.loopLength.value() - clip.repeatPhase.value(); boundary < clip.length.value(); boundary += clip.loopLength.value())
                    dl.vline(left + float(boundary) * playlistBeatWidth_, box.y + captionHeight, box.bottom(), gui::withAlpha(t.yellow, .7f));
            if(const auto marks=patternMarkers.find(clip.patternId);marks!=patternMarkers.end() && box.h >= 28) {
                const auto start=clip.start.value(), length=clip.length.value(), source=clip.sourceOffset.value();
                const auto period=clip.repeat?clip.loopLength.value():length;
                const auto cycles=clipCycleCount(clip);
                const Rect visible=box.intersect(grid);
                const float flagY=box.bottom()-14;
                std::vector<TimelineBadge> flags;
                const float cycleWidth=float(period*playlistBeatWidth_);
                const bool labels=!clip.repeat || cycleWidth>24.f;
                // Spacing depends on at most two neighbors. In a repeating
                // clip, two complete cycles already include both of them.
                const float margin=labels?6.f+TimelineBadge::compactLimit*marks->second.size()+timelineBadgeShift:6.f;
                const float lookAround=clip.repeat?std::min(2*margin,2*cycleWidth+6.f):margin;
                const float firstFlag=visible.x-lookAround;
                for(const auto *mark:marks->second) {
                    const double offset=mark->at.value()-source;
                    if(offset<0 || offset>=period)continue;
                    if(!clip.channelId.empty()) {
                        if(mark->channelId!=clip.channelId)continue;
                    } else if(std::ranges::none_of(pat->notes,[&](const Note &n){return n.channelId==mark->channelId;}))continue;
                    const auto label=timelineMarkerLabel(*mark);
                    if(label.empty())continue;
                    float lastFlag=firstFlag-8;
                    for(unsigned cycle=0;cycle<cycles;++cycle) {
                        const double relative=offset+cycle*period-clip.repeatPhase.value();
                        if(relative<0)continue;
                        if(relative>=length)break;
                        const float flagX=x(start+relative);
                        if(flagX>=visible.right()+lookAround)break;
                        if(flagX<firstFlag || flagX-lastFlag<7)continue;
                        lastFlag=flagX;
                        if(labels)flags.push_back({mark,relative,flagX,label});
                        if(flagX>=visible.right() || flagX+6<=visible.x)continue;
                        const auto color=timelineMarkerColor(t,*mark);
                        dl.vline(flagX,flagY,box.bottom(),color);
                        dl.triangle({flagX,flagY},{flagX+5,flagY},{flagX,flagY+5},color);
                        if(!labels && g().hoverable(Rect{flagX,flagY,6,14}.intersect(visible)))
                            g().tooltip(std::string(L("Track marker"))+" · "+label);
                    }
                }
                layoutTimelineBadges(flags,{visible.x,flagY,visible.w,13},g().font(),10,true,box.right());
                for(const auto &flag:flags) {
                    if(flag.rect.w>=12) {
                        dl.fill(flag.rect,t.panelDark);
                        dl.vline(flag.rect.x,flagY,flag.rect.bottom(),timelineMarkerColor(t,*flag.mark));
                        g().label(flag.rect.shrink(3,0),flag.text,t.text,10);
                    }
                    if(g().hoverable(flag.rect.intersect(visible)))
                        g().tooltip(std::string(L("Track marker"))+" · "+flag.text);
                }
            }
            dl.popClip();
            if (mouse.x >= std::max(left, grid.x) && mouse.x < rightX && mouse.y >= top && mouse.y <= bottom)
                hit = int(i);
        }
    };
    drawPatternLayer(true);
    drawAutomationLayer(true);
    drawPatternLayer(false);
    drawAutomationLayer(false);
    if(moving)g().setCursor(gui::Cursor::Move);
    const float cx = lockedX.value_or(x(cursor));
    const float anchorX = playbackAnchor_ ? x(*playbackAnchor_) : cx;
    const float cursorCenter = timelinePlayheadX(cx, playing_);
    const float anchorCenter = playbackAnchor_ ? timelinePlayheadX(anchorX) : cursorCenter;
    if(std::abs(anchorCenter-cursorCenter)>=1)
        drawPlayheadLine(dl, grid, anchorCenter, gui::withAlpha(t.playhead, .55f));
    drawPlayheadLine(dl, grid, cursorCenter, t.playhead, playing_ ? 2.f : 1.f);
    dl.popClip();
    if(eraseAutomation) {
        removePlaylistAutomation(*eraseAutomation);
        return;
    }
    if(muteAutomation) {
        auto before = document_;
        if(muteAutomation->empty())document_.tempoAutomationEnabled = !document_.tempoAutomationEnabled;
        else {
            const auto lane = std::ranges::find(document_.automation, *muteAutomation, &AutomationLane::id);
            if(lane != document_.automation.end())lane->enabled = !lane->enabled;
        }
        changed(std::move(before));
        g().requestRedraw();
        return;
    }
    if (recordingPunchEnabled_)
        drawPunchRange(dl, {grid.x, area.y}, grid.w, area.h, ruler, playlistFirstBeat_, playlistBeatWidth_, punchInBeat_, punchOutBeat_);
    // ----- ruler
    dl.gradient(rulerRect, t.rulerTop, t.rulerBottom);
    dl.fill({area.x, area.y, header, ruler}, t.panelDark);
    const Rect pickerToggle{area.x+6,area.y+7,24,24};
    if(!playlistPickerOpen_) {
        guideMark("list-picker",pickerToggle);
        guideMark("list-new-pattern",pickerToggle);
    }
    if(g().iconButton("arrangement-picker", Icon::Browser, pickerToggle,
                      playlistPickerOpen_,L("Arrangement clip picker")))
        playlistPickerOpen_ = !playlistPickerOpen_;
    dl.hline(area.x, area.right(), rulerRect.bottom() - 1, t.border);
    dl.pushClip(rulerRect);
    if(guide_.open && (guide_.wanted=="list-unloop" || guide_.wanted=="list-bgm-clear") && document_.loopRange)
        guideClearRange(rulerRect,x(document_.loopStart.value()),x(document_.loopEnd.value()));
    if(document_.loopRange || (rangeDragging_ && !recordingRange)){
        const auto range=rangeDragging_ && !recordingRange?rangeDraft_:PlaylistLoopRange{document_.loopStart,document_.loopEnd};
        const float a=x(range.start.value()),b=x(range.end.value());
        dl.fill({a,rulerRect.y,b-a,rulerRect.h},t.loopRange);
        dl.vline(a,rulerRect.y,rulerRect.bottom(),t.selectionBorder);
        dl.vline(b,rulerRect.y,rulerRect.bottom(),t.selectionBorder);
    }
    const auto queued=rangeDragging_ && recordingRange?std::optional{rangeDraft_}:nextRecordingLoopRange_;
    if(queued){
        const float a=x(queued->start.value()),b=x(queued->end.value()),top=rulerRect.y+1;
        dl.hline(a,b,top,t.marker,2);
        dl.vline(a,top,top+7,t.marker);
        dl.vline(b,top,top+7,t.marker);
    }
    if(guide_.open && (bgmLesson || guide_.wanted=="list-midway" || guide_.wanted=="list-loop" || guide_.wanted=="list-ruler")) {
        const bool loop=bgmLesson || guide_.wanted=="list-loop";
        const auto first=bgmLesson?10:guide_.wanted=="list-ruler"?2:5;
        const auto start=std::ranges::find(bars,first,&TimelineBarLabel::bar);
        const auto end=loop?std::ranges::find(bars,bgmLesson?66:9,&TimelineBarLabel::bar):start;
        // Check both ends *before* asking for a drag. With wider localized
        // headers the last bar may fall only a few pixels outside the ruler.
        const bool left=(!bars.empty() && bars.front().bar>first) || (start!=bars.end() && start->x<rulerRect.x);
        if(left || start==bars.end() || end==bars.end() || end->x>=rulerRect.right()-1) {
            guide_.prompt=left?"Hold Shift and scroll up here to bring earlier bars back into view.":
                "Hold Ctrl and scroll down here to zoom out until the arrow moves to the bar number.";
            guideMark(guide_.wanted,rulerRect.takeLeft(56).shrink(3));
        } else {
            const auto &bar=loop && playlistRangeButton_>=0?*end:*start;
            guideMark(guide_.wanted,Rect{bar.x-6,rulerRect.y,12,bgmLesson?16.f:rulerRect.h}.intersect(rulerRect));
        }
    }
    drawTimelineRuler(g(), rulerRect, bars, 2);
    if(bgmLesson && !guide_.prompt) {
        // The overview labels every fourth bar (9, 13, ... 65). Show the
        // actual boundaries under the cue even at the right edge.
        const auto labelBoundary=[&](int beat,const char *label) {
            const float px=x(beat);
            const float width=g().font().measure(label,t.smallFont);
            const float center=std::clamp(px,rulerRect.x+width*.5f+3,rulerRect.right()-width*.5f-3);
            dl.fill({center-width*.5f-3,rulerRect.y,width+6,16},t.panelDark);
            dl.text(g().font(),center-width*.5f,rulerRect.y+2,label,t.accent,t.smallFont);
            dl.vline(px,rulerRect.y+16,rulerRect.bottom(),t.accent);
        };
        labelBoundary(examples::testamentLoopStart,"10");
        labelBoundary(examples::testamentLoopEnd,"66");
    }
    // Start before the left edge so the ruler clip can trim individual digits.
    // Keep a dense run anchored to its first point, not to the scrolling viewport.
    const auto &tempo = document_.tempo;
    constexpr int tempoSize = 9;
    const double lookback = rulerNumberSpan(g().font(), tempoSize, int(Document::maxBpm)) / playlistBeatWidth_;
    auto point = std::ranges::lower_bound(tempo, playlistFirstBeat_ - lookback, {},
                                          [](const TempoPoint &p) { return p.at.value(); });
    while (point != tempo.begin() && point != tempo.end() && point->at.value() - (point - 1)->at.value() < lookback)
        --point;
    double nextTempoBeat = 0;
    for (; point != tempo.end(); ++point) {
        const double at = point->at.value();
        if (at < nextTempoBeat) continue;
        const float px = x(at) + 4;
        if (px >= rulerRect.right()) break;
        char label[32];
        std::snprintf(label, sizeof(label), "%.0f", point->bpm);
        const auto width = g().font().measure(label, tempoSize);
        nextTempoBeat = at + (width + 4) / playlistBeatWidth_;
        if (px + width + 2 > rulerRect.x)
            dl.text(g().font(), px, rulerRect.y + 12, label, t.marker, tempoSize);
    }
    const auto [markerHit, markerCaptured]=rulerMarkers(rulerRect,document_.markers,false,playlistFirstBeat_,playlistBeatWidth_,
        [&](double at){return beatAt(x(at));});
    dl.triangle({anchorCenter - 6, rulerRect.bottom() - 10}, {anchorCenter + 6, rulerRect.bottom() - 10}, {anchorCenter, rulerRect.bottom() - 2}, t.playhead);
    dl.popClip();
    // ----- ruler input: left seeks, modified left drag selects, right click marks
    const auto rulerPress = g().behavior(g().id("playlist-ruler"), rulerRect, !markerCaptured);
    const bool rangeModifier=g().shift() || g().ctrl();
    const bool canClearLoop=document_.loopRange && !recordingRange && !recordingOpen_ && !exportFuture_.valid();
    const bool onLoopCursor=document_.loopRange && (std::abs(mouse.x-anchorX)<=7 || std::abs(mouse.x-cx)<=7 ||
        std::abs(mouse.x-x(document_.loopStart.value()))<=7);
    const auto clearRange=[&] {
        if(playing_ && (loop_ || loopRangeActivation_))stopAtPlaybackAnchor();
        const auto before=document_;
        clearLoopRangeActivation();
        loop_=false;
        engine_.setLoop(false);
        document_.loopRange=false;
        changed(before);
        g().requestRedraw();
    };
    // Only a ruler gesture can clear the loop. The first clip's caption
    // starts exactly at rulerRect.bottom(), even directly under the cursor.
    if (canClearLoop && onLoopCursor && !rangeModifier && rulerPress.doubleClicked) {
        clearRange();
        return;
    }
    if (rulerPress.hovered)
        g().hint(L(recordingRange?"Shift+drag queues a loop for after this take.":markerHit.empty()?
            "Shift+drag selects a loop range. Shift+click clears it.":"Drag the marker to move it. Right-click to edit it."));
    if(playlistRangeButton_<0 && rulerPress.hovered && (g().pressed(1) || (rulerPress.pressed && rangeModifier))) {
        playlistRangeButton_=g().pressed(1)?1:0;
        playlistRulerPress_=mouse;
        playlistRangeShift_=playlistRangeButton_==0 && g().shift();
        rangeAnchor_=nearCue(mouse.x,examples::testamentLoopStart)?examples::testamentLoopStart:
            std::clamp(beatAt(mouse.x),0.,1000000.);
    }
    bool markerClick=false;
    if(playlistRangeButton_>=0){
        if(!g().down(playlistRangeButton_)) {
            markerClick=playlistRangeButton_==1 && !rangeDragging_ && rulerRect.contains(mouse) && !recordingRange;
            if(playlistRangeShift_ && g().released(0) && !rangeDragging_ && std::abs(mouse.y-playlistRulerPress_.y)<4.f &&
               rulerRect.contains(mouse) && canClearLoop)clearRange();
            playlistRangeButton_=-1;
            finishPlaylistRangeDrag();
        }
    } else if (!recordingRange && rulerPress.pressed && !rangeModifier) {
        g().setActive(rulerSeekId);
        const float pressX=std::clamp(g().leftPressPosition().x,grid.x,std::max(grid.x,grid.right()-1.f));
        setPlaybackCursor(beatAt(pressX));
    }
    const auto cursorDrag = g().behavior(rulerSeekId, rulerRect, false);
    if (draggingCursor && cursorDrag.held && (cursorScrolled || g().mouseDelta().x != 0)) {
        const double target = std::min(beatAt(dragX), playbackCursorLimit());
        if (target != playbackAnchor_.value_or(seekBeat_)) setPlaybackCursor(target);
    }
    rulerMarkerMenu(rulerRect,Beat::fromDouble(std::clamp(markerClick?rangeAnchor_:beatAt(mouse.x),0.,1000000.)),
                    false,markerHit,markerClick);
    // ----- drops: audio files become clips, channels become empty note parts
    if (startEraseSweep) {
        const auto *clip = hit < 0 || clickedAutomation ? nullptr : &document_.clips[std::size_t(hit)];
        const auto pattern = clip ? std::ranges::find(document_.patterns, clip->patternId, &Pattern::id) :
            document_.patterns.end();
        const auto *source = pattern == document_.patterns.end() ? nullptr : audioPartChannel(document_, *clip, *pattern);
        const bool audioMenuOnClick = source && !source->asset.empty() && mouse.y < rowY(clip->row) + 16;
        playlistEraseSweep_ = PlaylistEraseSweep{mouse, rawBeatAt(mouse.x),
            trackOffset_ + (mouse.y - grid.y) / rowHeight, clip ? clip->id : std::string{},
            std::move(clickedAutomation), audioMenuOnClick};
    }
    if (playlistEraseSweep_) {
        if (!g().released(1)) return;
        auto sweep = std::move(*playlistEraseSweep_);
        playlistEraseSweep_.reset();
        if (!sweep.moved && sweep.audioMenuOnClick) {
            audioTempoMenuClip_ = std::move(sweep.clicked);
            g().openPopup("audio-clip-tempo");
        } else {
            if (!sweep.clicked.empty()) sweep.clips.insert(sweep.clicked);
            if (sweep.clickedAutomation) sweep.automation.insert(*sweep.clickedAutomation);
            if (!sweep.clips.empty() || !sweep.automation.empty()) deletePlaylistClips(sweep.clips, sweep.automation);
            else if (!sweep.moved && playbackScroll_ == PlaybackScroll::Continuous)
                playlistScrollAnchor_ = std::clamp((sweep.press.x - grid.x) / grid.w, 0.f, 1.f);
            g().requestRedraw();
            return;
        }
    }

    if (trackEditing) {
        std::string payload;
        const int targetRow = rowAt(dragY);
        if(targetRow >= 0 && targetRow <= Clip::maxRow) {
            if (overClipDrop && pickerGroupDrop) {
                const double beat = beatAt(dragX);
                if (playlistPickerDrag_->ids.size() <= std::size_t(Clip::maxRow + 1 - targetRow)) {
                    g().pushClip(grid);
                    for (std::size_t i = 0; i < playlistPickerDrag_->ids.size(); ++i)
                        dl.roundStroke({x(beat), rowY(targetRow + int(i)) + 2, playlistBeatWidth_, rowHeight - 4},
                                       2, t.accent);
                    g().popClip();
                } else g().hint(L("Not enough arrangement tracks for the selection."));
                if (g().dropTarget(grid, "arrangement-picker-group", nullptr, capturedEdgeDrop))
                    placePlaylistPickerGroup(targetRow, beat);
                return;
            }
            if(automationDrop && g().dropTarget(grid,"arrangement-automation",&payload,capturedEdgeDrop)) {
                placePlaylistAutomation(payload, automationDrop->row, automationDrop->beat);
                playlistAutomationSelection_ = payload;
                clipSelection_.clear();
                playlistClipSelection_.clear();
                automationKeyboardFocus_ = false;
                return;
            }
            if(overClipDrop && g().dropTarget(grid,"arrangement-audio",&payload,capturedEdgeDrop)) {
                if(const auto *source=playlistAudioSource(payload)) {
                    auto before=document_;
                    document_.clips.push_back(makeArrangementAudioClip(*source,targetRow,beatAt(dragX)));
                    clipSelection_=document_.clips.back().id;
                    playlistClipSelection_={clipSelection_};
                    playlistAutomationSelection_.reset();
                    automationKeyboardFocus_=false;
                    changed(std::move(before));
                }
                return;
            }
            if(overClipDrop && g().dropTarget(grid,"arrangement-pattern",&payload,capturedEdgeDrop)) {
                const auto pattern = std::ranges::find(document_.patterns,payload,&Pattern::id);
                if(pattern != document_.patterns.end() && !pattern->arrangementOnly) {
                    auto before = document_;
                    document_.clips.push_back(makeArrangementPatternClip(*pattern,targetRow,beatAt(dragX)));
                    clipSelection_ = document_.clips.back().id;
                    patternIndex_ = std::size_t(pattern - document_.patterns.begin());
                    changed(std::move(before));
                    return;
                }
            }
        }
        if (g().dropTarget(grid, "midi-file", &payload)) {
            beginPlaylistMidiImport(pathFromUtf8(payload),mouse);
            return;
        }
        if (g().dropTarget(grid, "asset", &payload)) {
            try {importAudioClip(pathFromUtf8(payload), beatAt(mouse.x), 0);}
            catch (const std::exception &e) {status_ = e.what();}
            return;
        }
        if (g().dropTarget(grid, "channel", &payload)) {
            const auto track = std::find_if(document_.channels.begin(), document_.channels.end(), [&](auto &c) {return c.id == payload;});
            if (track != document_.channels.end()) {
                stop();
                const auto selected = std::ranges::find(document_.channels, payload, &Channel::id);
                if (selected != document_.channels.end()) {
                    const auto before = document_;
                    const auto row = std::size_t(selected - document_.channels.begin());
                    selectChannel(row);
                    if(targetRow < 0 || targetRow > Clip::maxRow)return;
                    document_.clips.push_back(makeArrangementPatternClip(document_.patterns[patternIndex_],targetRow,beatAt(mouse.x)));
                    clipSelection_ = document_.clips.back().id;
                    changed(before);
                }
            }
            return;
        }
    }
    // ----- clip editing
    if (playlistTool_ == RollTool::Slice && !ctrlBoxPress && !playlistSelecting_) {
        playlistSlice(grid, rowHeight, trackOffset_, contentRows, trackEditing && !automationHovered);
    }
    {
        using gui::Key;
        const auto press = g().behavior(g().id("arrangement"), grid,
            !automationHovered && (!sliceTool || ctrlBoxPress || playlistSelecting_));
        if (press.pressed || press.rightClicked) automationKeyboardFocus_ = false;
        if (press.pressed && !g().ctrl() && hit < 0 && !automationHovered)
            playlistTrackSelection_.clear();
        const int mouseRow = rowAt(mouse.y);
        const bool inGrid = press.hovered && mouseRow >= 0 && mouseRow <= Clip::maxRow;
        const bool editKeys = front && trackEditing && !clipDragging_ && !playlistSelecting_ && !rangeDragging_ && !playlistSliceStart_ &&
            !g().keyboardCaptured() && !g().modalOpen() && !g().popupOpen() && !automationKeyboardFocus_;
        if (editKeys && g().key(Key::A, gui::ModCtrl, false)) {
            playlistAutomationSelection_.reset();
            for (const auto &clip : document_.clips) playlistClipSelection_.insert(clip.id);
            if (clipSelection_.empty() && !document_.clips.empty()) clipSelection_ = document_.clips.front().id;
        }
        if (editKeys && g().key(Key::Escape, gui::ModNone, false)) {
            playlistAutomationSelection_.reset();
            clipSelection_.clear();
            playlistClipSelection_.clear();
        }
        const bool edge = hit >= 0 && mouse.x > x(document_.clips[std::size_t(hit)].start.value() +
            document_.clips[std::size_t(hit)].length.value()) - 9;
        if (inGrid && trackEditing) {
            if (playlistTool_ == RollTool::Delete && hit >= 0) g().setCursor(gui::Cursor::NotAllowed);
            else if (playlistTool_ == RollTool::Select && hit < 0) g().setCursor(gui::Cursor::Crosshair);
            else if (playlistTool_ == RollTool::Draw && hit >= 0) g().setCursor(edge ? gui::Cursor::ResizeH : gui::Cursor::Move);
            else if (playlistTool_ == RollTool::Select && hit >= 0) g().setCursor(gui::Cursor::Move);
        }

        const auto makeSelectedClip = [&](int row,double beat)->std::optional<Clip> {
            if(playlistPickerTab_!=PlaylistPickerTab::Audio)
                return makeArrangementPatternClip(sourcePattern,row,beat);
            const auto *source=playlistAudioSource(playlistAudioSourceId_);
            if(!source)return {};
            return makeArrangementAudioClip(*source,row,beat);
        };
        auto activate = [&](const Clip &clip) {
            const auto pattern = std::ranges::find(document_.patterns, clip.patternId, &Pattern::id);
            if(pattern!=document_.patterns.end()) {
                patternIndex_=std::size_t(pattern-document_.patterns.begin());
                if(const auto *source=audioPartChannel(document_,clip,*pattern);
                   source && document_.channels[channelIndex_].id!=source->id)
                    selectChannel(std::size_t(source-document_.channels.data()),false);
            }
            clipSelection_ = clip.id;
            playlistAutomationSelection_.reset();
        };
        auto beginMove = [&](const Clip &clip, bool resize) {
            activate(clip);
            if (!playlistClipSelection_.contains(clip.id)) playlistClipSelection_ = {clip.id};
            playlistDragClips_.clear();
            for (const auto &part : document_.clips) {
                if ((resize && part.id != clip.id) || !playlistClipSelection_.contains(part.id)) continue;
                const int row = clipRow(part);
                if (row < 0 || row > Clip::maxRow) continue;
                playlistDragClips_.push_back({part.id,part.start,part.length,row});
            }
            playlistDragOrigin_ = {mouse.x, dragY};
            playlistDragOriginBeat_ = rawBeatAt(dragX);
            clipResizing_ = resize;
            clipDragging_ = !playlistDragClips_.empty();
        };
        if(editKeys) {
            if(g().key(Key::I,gui::ModCtrl,false) || g().key(Key::I,gui::ModShift,false)) {
                playlistAutomationSelection_.reset();
                for(const auto &clip:document_.clips) {
                    if(!playlistClipSelection_.erase(clip.id) && clip.id!=clipSelection_)
                        playlistClipSelection_.insert(clip.id);
                }
                clipSelection_=playlistClipSelection_.empty()?std::string{}:*playlistClipSelection_.begin();
            }
            const auto selected=[&](const Clip &clip) {
                return playlistClipSelection_.empty()?clip.id==clipSelection_:playlistClipSelection_.contains(clip.id);
            };
            const int shiftTime = int(g().key(Key::Right, gui::ModShift)) - int(g().key(Key::Left, gui::ModShift));
            const int shiftRow = int(g().key(Key::Down, gui::ModShift)) - int(g().key(Key::Up, gui::ModShift));
            if (shiftTime || shiftRow) {
                const bool hasSelectedClip = std::ranges::any_of(document_.clips, selected);
                const bool moveAll = !hasSelectedClip && !playlistAutomationSelection_;
                const auto includesClip = [&](const Clip &clip) {
                    return moveAll || (!playlistAutomationSelection_ && selected(clip));
                };
                const auto includesAutomation = [&](const AutomationPart &part) {
                    return moveAll || (playlistAutomationSelection_ &&
                        (part.lane ? *playlistAutomationSelection_ == part.lane->id : playlistAutomationSelection_->empty()));
                };
                double first = 1000000., last = 0.;
                int top = Clip::maxRow, bottom = 0;
                bool found = false;
                const auto include = [&](double start, double end, int row) {
                    first = std::min(first, start);
                    last = std::max(last, end);
                    top = std::min(top, row);
                    bottom = std::max(bottom, row);
                    found = true;
                };
                for (const auto &clip : document_.clips)
                    if (includesClip(clip)) include(clip.start.value(), clip.start.value() + clip.length.value(), clip.row);
                for (const auto &part : automationParts) if (includesAutomation(part))
                    include(part.lane ? part.lane->points.front().at.value() : document_.tempo.front().at.value(),
                            part.lane ? part.lane->points.back().at.value() : document_.tempo.back().at.value(), part.row);
                if (found) try {
                    const double gridBeat = shiftTime < 0 ? std::max(0., first - 1e-7) : first;
                    const double step = document_.timeSnap ? timeGridStep(meterAt(document_, gridBeat)) : 1. / 480;
                    const double delta = std::clamp(shiftTime * step, -first, std::max(0., 1000000. - last));
                    const int rowDelta = std::clamp(shiftRow, -top, Clip::maxRow - bottom);
                    if (delta || rowDelta) {
                        auto next = document_;
                        for (auto &clip : next.clips) if (includesClip(clip)) {
                            if (delta) clip.start = Beat::fromDouble(std::max(0., clip.start.value() + delta));
                            clip.row += rowDelta;
                        }
                        for (const auto &part : automationParts) if (includesAutomation(part)) {
                            const int row = part.row + rowDelta;
                            if (delta) {
                                placeAutomationAsset(next, part.lane ? part.lane->id : std::string{}, row,
                                    delta + (part.lane ? part.lane->points.front().at.value() : document_.tempo.front().at.value()));
                            } else if (part.lane) {
                                next.automation[std::size_t(part.lane - document_.automation.data())].arrangementRow = row;
                            } else next.tempoAutomationRow = row;
                        }
                        validate(next);
                        auto before = std::exchange(document_, std::move(next));
                        changed(std::move(before));
                        return;
                    }
                } catch (const std::exception &e) {status_ = L(e.what());}
            }
            const auto collect=[&] {
                std::vector<Clip> clips;
                for(const auto &clip:document_.clips)if(selected(clip)){
                    auto copy=clip;
                    copy.row=clipRow(clip);
                    clips.push_back(std::move(copy));
                }
                return clips;
            };
            const bool copy=g().key(Key::C,gui::ModCtrl,false);
            const bool cut=g().key(Key::X,gui::ModCtrl,false);
            if(copy || cut) {
                auto clips=collect();
                if(!clips.empty()) {
                    std::unordered_set<std::string> sources, ids;
                    for(const auto &clip:clips){sources.insert(clip.patternId);ids.insert(clip.id);}
                    playlistClipboard_={std::move(clips),{},{}};
                    for(const auto &pattern:document_.patterns)
                        if(sources.contains(pattern.id))playlistClipboard_.sources.push_back(pattern);
                    for(const auto &marker:document_.markers)
                        if(sources.contains(marker.patternId))playlistClipboard_.markers.push_back(marker);
                    if(cut){deletePlaylistClips(ids);return;}
                }
            }
            const bool duplicate=g().key(Key::D,gui::ModCtrl,false) || g().key(Key::B,gui::ModCtrl,false);
            const bool paste=g().key(Key::V,gui::ModCtrl,false);
            const bool pasteAtCursor=g().key(Key::V,gui::ModCtrl | gui::ModShift,false);
            if(duplicate || paste || pasteAtCursor) {
                auto clips=duplicate?collect():playlistClipboard_.clips;
                if(!clips.empty())try {
                    auto next=document_;
                    const double first=std::ranges::min(clips,{},[](const Clip &clip){return clip.start.value();}).start.value();
                    double target=std::max(0.,playbackBeat());
                    if(duplicate) {
                        target=first;
                        for(const auto &clip:clips)target=std::max(target,clip.start.value()+clip.length.value());
                    } else if(pasteAtCursor && g().hoverable(grid))target=beatAt(mouse.x);
                    if(!duplicate) {
                        std::unordered_set<std::string> restored;
                        for(const auto &source:playlistClipboard_.sources) {
                            if(std::ranges::find(next.patterns,source.id,&Pattern::id)!=next.patterns.end())continue;
                            next.patterns.push_back(source);
                            restored.insert(source.id);
                        }
                        for(const auto &marker:playlistClipboard_.markers)if(restored.contains(marker.patternId)) {
                            auto instance=marker;
                            instance.id=newId();
                            next.markers.push_back(std::move(instance));
                        }
                    }
                    std::unordered_set<std::string> ids;
                    const auto firstId=newId();
                    for(auto &clip:clips) {
                        clip.id=ids.empty()?firstId:newId();
                        clip.start=Beat::fromDouble(target+(clip.start.value()-first));
                        clip.sliceGroup.clear();
                        ids.insert(clip.id);
                        next.clips.push_back(std::move(clip));
                    }
                    validate(next);
                    auto before=std::exchange(document_,std::move(next));
                    playlistAutomationSelection_.reset();
                    playlistClipSelection_=std::move(ids);
                    clipSelection_=firstId;
                    changed(std::move(before));
                    return;
                } catch(const std::exception &e){status_=L(e.what());}
            }
            const bool mute=g().key(Key::M,gui::ModAlt,false);
            if(mute || g().key(Key::M,gui::ModAlt | gui::ModShift,false))
                for(auto &clip:document_.clips)if(selected(clip))clip.muted=mute;
            if(g().key(Key::Q,gui::ModCtrl,false))
                for(auto &clip:document_.clips)if(selected(clip))
                    clip.start=Beat::fromDouble(std::min(snapPlaylistBeat(clip.start.value(),false),1000000.-clip.length.value()));
            const bool trackUp=!arrowOverTimeline && g().key(Key::Up,gui::ModNone);
            const bool trackDown=!arrowOverTimeline && g().key(Key::Down,gui::ModNone);
            if(trackUp || trackDown) {
                const int step=trackUp?-1:1;
                const auto clips=collect();
                if(std::ranges::all_of(clips,[&](const Clip &clip) {
                    return clip.row>=0 && clip.row+step>=0 && clip.row+step<=Clip::maxRow;
                }))for(const auto &clip:clips) {
                    const auto part=std::ranges::find(document_.clips,clip.id,&Clip::id);
                    if(part!=document_.clips.end())part->row=clip.row+step;
                }
            }
            const bool zoomIn=g().key(Key::PageUp);
            if(zoomIn || g().key(Key::PageDown))
                zoomTime(playlistBeatWidth_*(zoomIn?1.25f:.8f),rawBeatAt(grid.cx()),grid.w*.5);
            const bool home=g().key(Key::Home,gui::ModNone,false);
            const bool endKey=g().key(Key::End,gui::ModNone,false);
            if(home || endKey) {
                double beat=0.;
                if(endKey)for(const auto &clip:document_.clips)beat=std::max(beat,clip.start.value()+clip.length.value());
                try {setPlaybackCursor(beat);playlistFirstBeat_=float(std::max(0.,beat-grid.w*.8/playlistBeatWidth_));}
                catch(const std::exception &e){status_=L(e.what());}
            }
            const bool loopSelection=g().key(Key::Enter,gui::ModCtrl,false);
            const bool zoomSelection=g().key(Key::Z,gui::ModNone,false);
            if(loopSelection || zoomSelection) {
                double start=1000000., end=0.;
                for(const auto &clip:document_.clips)if(selected(clip)) {
                    start=std::min(start,clip.start.value());
                    end=std::max(end,clip.start.value()+clip.length.value());
                }
                if(start<end) {
                    if(loopSelection)commitPlaylistLoopRange({Beat::fromDouble(start),Beat::fromDouble(end)});
                    else zoomTime(grid.w/float(end-start+.5),std::max(0.,start-.25),0.);
                }
            }
        }
        const bool cloneDrag=press.pressed && inGrid && trackEditing && hit>=0 &&
            (pressMods & gui::ModShift) && !(pressMods & (gui::ModCtrl | gui::ModAlt)) &&
            (playlistTool_==RollTool::Draw || (playlistTool_==RollTool::Select &&
             playlistClipSelection_.contains(document_.clips[std::size_t(hit)].id)));
        const bool overBrowser = browserVisible_ && !g().layerHovered() &&
            Rect{0, workspace_.y, browserWidth_, workspace_.h}.contains(mouse);
        const bool deleteKey = editKeys && !cloneDrag && !overBrowser && !g().anyActive() &&
            g().key(Key::Delete, gui::ModNone, false);
        if(cloneDrag) {
            clipBefore_=document_;
            const auto anchor=document_.clips[std::size_t(hit)].id;
            std::vector<Clip> copies;
            for(const auto &clip:document_.clips) {
                if(clip.id!=anchor && (!playlistClipSelection_.contains(anchor) ||
                                      !playlistClipSelection_.contains(clip.id)))continue;
                auto copy=clip;
                copy.id=newId();
                copy.row=clipRow(clip);
                copy.sliceGroup.clear();
                copies.push_back(std::move(copy));
                if(clip.id==anchor)clipSelection_=copies.back().id;
            }
            playlistClipSelection_.clear();
            for(const auto &copy:copies)playlistClipSelection_.insert(copy.id);
            document_.clips.insert(document_.clips.end(),copies.begin(),copies.end());
            beginMove(*std::ranges::find(document_.clips,clipSelection_,&Clip::id),false);
            playlistDragCloned_=true;
        } else if (deleteKey || (editKeys && g().key(Key::Backspace, gui::ModNone, false))) {
            if(playlistAutomationSelection_) {
                const auto id = *playlistAutomationSelection_;
                const bool isPlaced = std::ranges::any_of(automationParts, [&](const AutomationPart &part) {
                    return part.lane ? part.lane->id == id : id.empty();
                });
                if (isPlaced) {
                    removePlaylistAutomation(id);
                    return;
                }
                playlistAutomationSelection_.reset();
            }
            auto ids = playlistClipSelection_;
            if (ids.empty() && !clipSelection_.empty() &&
                std::ranges::find(document_.clips, clipSelection_, &Clip::id) != document_.clips.end())
                ids.insert(clipSelection_);
            std::unordered_set<std::string> automationIds;
            if (deleteKey && ids.empty()) {
                ids.reserve(document_.clips.size());
                for (const auto &clip : document_.clips) ids.insert(clip.id);
                for (const auto &part : automationParts)
                    automationIds.insert(part.lane ? part.lane->id : std::string{});
            }
            deletePlaylistClips(ids, automationIds);
            return;
        } else if (trackEditing && hit >= 0 && press.rightClicked) {
            const auto &clip = document_.clips[std::size_t(hit)];
            const auto pattern = std::ranges::find(document_.patterns, clip.patternId, &Pattern::id);
            const auto *source = pattern == document_.patterns.end() ? nullptr : audioPartChannel(document_, clip, *pattern);
            const float top = rowY(mouseRow) + 2;
            if (source && !source->asset.empty() && (mouse.y < top + 14 || g().alt())) {
                audioTempoMenuClip_ = clip.id;
                g().openPopup("audio-clip-tempo");
            } else deletePlaylistClips({clip.id});
        } else if (inGrid && ctrlBoxPress && press.pressed) {
            playlistAutomationSelection_.reset();
            playlistSelectionBase_=playlistClipSelection_;
            if(!clipSelection_.empty())playlistSelectionBase_.insert(clipSelection_);
            playlistSelectOrigin_=g().leftPressPosition();
            playlistSelecting_=true;
            playlistCtrlBoxClick_=true;
        } else if (inGrid && trackEditing && hit >= 0 && press.doubleClicked &&
                   (playlistTool_ == RollTool::Draw || playlistTool_ == RollTool::Select)) {
            finishPlaylistClipDrag();
            if(std::size_t(hit)<document_.clips.size())openPart(document_.clips[std::size_t(hit)],g().alt());
        } else if (trackEditing && press.pressed && (inGrid || (playlistTool_ == RollTool::Select && press.hovered))) {
            if(inGrid && hit < 0 && playlistPickerTab_==PlaylistPickerTab::Automation &&
               (playlistTool_ == RollTool::Draw || playlistTool_ == RollTool::Paint)) {
                const auto choices = orderedAutomationClips();
                if(choices.empty())return;
                const auto selected = std::ranges::find_if(choices, [&](const AutomationLane *lane) {
                    return lane ? lane->id == automationLaneId_ : automationLaneId_.empty() && automationParameter_ == 6;
                });
                const auto *lane = selected == choices.end() ? choices.front() : *selected;
                playlistAutomationDragOffset_ = 0;
                g().startDrag("arrangement-automation", lane ? lane->id : std::string{}, {});
                playlistOwnsClipDrop_ = true;
            } else if (playlistTool_ == RollTool::Select) {
                if (hit < 0) {
                    if(!g().ctrl() && !g().shift())playlistAutomationSelection_.reset();
                    playlistSelectOrigin_ = mouse;
                    playlistCtrlBoxClick_=false;
                    if (g().ctrl() || g().shift()) {
                        playlistSelectionBase_ = playlistClipSelection_;
                        if (!clipSelection_.empty()) playlistSelectionBase_.insert(clipSelection_);
                    } else playlistSelectionBase_.clear();
                    playlistSelecting_ = true;
                } else {
                    const auto &clip = document_.clips[std::size_t(hit)];
                    const auto previous = clipSelection_;
                    activate(clip);
                    if (g().ctrl() || g().shift()) {
                        if (!previous.empty()) playlistClipSelection_.insert(previous);
                        if (g().ctrl() && playlistClipSelection_.erase(clip.id)) {
                            clipSelection_ = playlistClipSelection_.empty() ? std::string{} : *playlistClipSelection_.begin();
                        } else playlistClipSelection_.insert(clip.id);
                    } else {
                        clipBefore_ = document_;
                        beginMove(clip, false);
                    }
                }
            } else if (playlistTool_ == RollTool::Delete && hit >= 0) {
                const auto id = document_.clips[std::size_t(hit)].id;
                deletePlaylistClips(playlistClipSelection_.contains(id) ? playlistClipSelection_ : std::unordered_set{id});
            } else if (playlistTool_ == RollTool::Mute && hit >= 0) {
                const auto &clip = document_.clips[std::size_t(hit)];
                const bool mute = !clip.muted;
                const bool group = playlistClipSelection_.contains(clip.id);
                auto before = document_;
                for (auto &part : document_.clips)
                    if ((group && playlistClipSelection_.contains(part.id)) || part.id == clip.id) part.muted = mute;
                changed(before);
            } else if (playlistTool_ == RollTool::Paint) {
                stop();
                clipBefore_ = document_;
                patternIndex_ = activeUserPatternIndex();
                playlistClipSelection_.clear();
                playlistPaintAt_ = mouse;
                playlistBrushStart_ = beatAt(mouse.x);
                const auto meter = meterAt(document_, playlistBrushStart_);
                playlistBrushSize_ = meter.numerator * 4. / meter.denominator;
                clipDragging_ = playlistPainting_ = true;
            } else if (playlistTool_ == RollTool::Draw) {
                if (hit < 0 || pluginLoopPreview_) stop();
                clipBefore_ = document_;
                if (hit < 0) {
                    auto clip=makeSelectedClip(mouseRow,beatAt(mouse.x));
                    if(!clip)return;
                    document_.clips.push_back(std::move(*clip));
                    hit = int(document_.clips.size() - 1);
                } else if (g().ctrl()) {
                    auto copy = document_.clips[std::size_t(hit)];
                    copy.id = newId();
                    copy.sliceGroup.clear();
                    copy.patternId = copyPlaylistSource(document_, copy);
                    document_.clips.push_back(std::move(copy));
                    hit = int(document_.clips.size() - 1);
                }
                const auto &clip = document_.clips[std::size_t(hit)];
                beginMove(clip, edge);
            }
        }

        if (playlistSelecting_) {
            if (g().focusLost()) playlistSelecting_ = false;
            else {
                const float endX=std::clamp(mouse.x,grid.x,grid.right()), endY=std::clamp(mouse.y,grid.y,grid.bottom());
                const auto left = std::min(endX, playlistSelectOrigin_.x), right = std::max(endX, playlistSelectOrigin_.x);
                const auto top = std::min(endY, playlistSelectOrigin_.y), bottom = std::max(endY, playlistSelectOrigin_.y);
                const bool moved=right-left>=2.f || bottom-top>=2.f;
                if(moved)playlistCtrlBoxClick_=false;
                const Rect selection=moved ? Rect{left, top, std::max(1.f,right-left), std::max(1.f,bottom-top)} : Rect{};
                playlistClipSelection_ = playlistSelectionBase_;
                if(playlistCtrlBoxClick_ && !g().down(0) && inGrid && hit>=0) {
                    const auto &clip=document_.clips[std::size_t(hit)];
                    if(playlistTool_==RollTool::Draw) {
                        auto before=document_;
                        auto copy=clip;
                        copy.id=newId();
                        copy.sliceGroup.clear();
                        copy.patternId=copyPlaylistSource(document_,copy);
                        document_.clips.push_back(std::move(copy));
                        activate(document_.clips.back());
                        playlistClipSelection_={clipSelection_};
                        changed(std::move(before));
                    } else if(!playlistClipSelection_.erase(clip.id)) {
                        activate(clip);
                        playlistClipSelection_.insert(clip.id);
                    }
                }
                if (!selection.empty()) {
                    for (const auto &clip : document_.clips) {
                        const auto row = clipRow(clip);
                        if(row<0)continue;
                        const float y = rowY(row);
                        const float start = x(clip.start.value()), end = x(clip.start.value() + clip.length.value());
                        if (!selection.intersect({start, y + 2, std::max(4.f, end - start), rowHeight - 7}).empty())
                            playlistClipSelection_.insert(clip.id);
                    }
                    dl.pushClip(grid);
                    const auto visibleSelection=selection.intersect(grid);
                    dl.fill(visibleSelection, gui::withAlpha(t.accent, .14f));
                    dl.stroke(visibleSelection, t.accent);
                    dl.popClip();
                }
                if (!playlistClipSelection_.contains(clipSelection_)) {
                    clipSelection_.clear();
                    for (const auto &clip : document_.clips) if (playlistClipSelection_.contains(clip.id)) {
                        activate(clip);
                        break;
                    }
                }
                if (!g().down(0)) playlistSelecting_ = false;
                g().requestRedraw();
            }
        }
        if (clipDragging_ && playlistPainting_ && (g().down(0) || g().released(0))) {
            const auto from = playlistPaintAt_;
            const auto dx = mouse.x - from.x, dy = mouse.y - from.y;
            const int samples = std::clamp(int(std::ceil(std::max(std::abs(dx)/6.f, std::abs(dy)/(rowHeight*.5f)))), 1, 512);
            for (int step = 1; step <= samples; ++step) {
                const float fraction = float(step) / samples;
                const gui::Vec2 at{from.x + dx*fraction, from.y + dy*fraction};
                const auto row = rowAt(at.y);
                if (!grid.contains(at) || row < 0 || row > Clip::maxRow) continue;
                double beat = beatAt(at.x);
                if (document_.timeSnap && !g().alt())
                    beat = playlistBrushStart_ + std::floor((beat - playlistBrushStart_) / playlistBrushSize_ + 1e-8) * playlistBrushSize_;
                if (beat < 0) continue;
                auto clip=makeSelectedClip(row,beat);
                if(!clip)break;
                const double start=clip->start.value(), end=start+clip->length.value();
                if (std::ranges::any_of(document_.clips, [&](const Clip &other) {
                    return clipRow(other) == row && start < other.start.value() + other.length.value() - 1e-8 &&
                        other.start.value() < end - 1e-8;
                })) continue;
                clipSelection_=clip->id;
                document_.clips.push_back(std::move(*clip));
            }
            playlistPaintAt_ = mouse;
        }
        if (clipDragging_ && !g().down(0)) finishPlaylistClipDrag();
    }
    if (g().beginPopup("audio-clip-tempo", grid, 234, 0, gui::Side::Cursor)) {
        const auto clip = std::ranges::find(document_.clips, audioTempoMenuClip_, &Clip::id);
        if (clip != document_.clips.end()) {
            const auto pattern = std::ranges::find(document_.patterns, clip->patternId, &Pattern::id);
            if (const auto *source = pattern == document_.patterns.end() ? nullptr : audioPartChannel(document_, *clip, *pattern)) {
                const auto file = pathFromUtf8(source->asset);
                const auto path = file.is_absolute() ? file : base_ / file;
                if (g().menuItem(L("Detect tempo..."), {}, false, true, Icon::Tempo)) startAudioTempo(path, source, false);
                if (g().menuItem(L("Fit to tempo..."), {}, false, trackEditing)) startAudioTempo(path, source, true);
            }
            if (g().menuItem(L("Remove from arrangement"), {}, false, trackEditing, Icon::Trash))
                deletePlaylistClips({clip->id});
        }
        g().endPopup();
    }
    // Alt-wheel changes row height before the rows are laid out.
    const bool over = g().hoverable(area);
    if (over && g().wheel().y != 0) {
        const float wheel = g().wheel().y;
        if (g().ctrl()) {
            const double anchor = playlistFirstBeat_ + (mouse.x - grid.x) / playlistBeatWidth_;
            zoomTime(playlistBeatWidth_ * float(std::pow(1.15, wheel)), anchor, mouse.x - grid.x);
            // At minimum zoom a narrow ruler can fit the loop, but not the
            // intro as well. Keep both drag handles reachable in this lesson.
            if(bgmLesson && wheel<0 && playlistBeatWidth_==playlistMinBeatWidth) {
                const float span=grid.w/playlistBeatWidth_;
                if(span>examples::testamentLoopEnd-examples::testamentLoopStart+2 &&
                   (playlistFirstBeat_>examples::testamentLoopStart || playlistFirstBeat_+span<=examples::testamentLoopEnd+1))
                    playlistFirstBeat_=std::max(0.f,(examples::testamentLoopStart+examples::testamentLoopEnd-span)*.5f);
            }
        } else if(g().shift() && !g().alt()) {
            playlistFirstBeat_=std::max(0.f,playlistFirstBeat_-wheel*160.f/playlistBeatWidth_);
        } else if(!g().alt()) {
            trackOffset_ = std::clamp(trackOffset_ - wheel * 36.f / rowHeight, 0.f, lastScrollableTrack);
        }
        g().consumeWheel();
        g().requestRedraw();
    }
    if (over && g().wheel().x != 0) {
        playlistFirstBeat_ = std::max(0.f, playlistFirstBeat_ + g().wheel().x * 80 / playlistBeatWidth_);
        g().consumeWheel();
    }
}
} // namespace cw
