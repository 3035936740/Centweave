// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Piano roll window: FL-style tool strip, keyboard, microtonal note grid with
// ghost notes and glides, velocity lane, and the note inspector dialog.
#include "core/NotePaste.h"
#include "core/DrumKit.h"
#include "core/NoteCopy.h"
#include "core/Fjs.h"
#include "ui/FjsControls.h"
#include "engine/PatternSourceSlot.h"
#include "core/NoteCurveEdit.h"
#include "core/NotePitchCurve.h"
#include "core/NoteSlides.h"
#include "core/NoteQuantize.h"
#include "core/NoteSlice.h"
#include "core/NoteTranspose.h"
#include "core/MarkerScales.h"
#include "core/FrameworkNotation.h"
#include "core/ScaleAppearance.h"
#include "core/PatternEdit.h"
#include "ui/AppShell.h"
#include "ui/NominalControls.h"
#include "ui/NoteColors.h"
#include "ui/MonzoPreview.h"
#include "ui/TimelineRuler.h"
#include "ui/ExampleProjects.h"
#include "ui/FirstBarGuide.h"
#include "ui/PitchSymbols.h"
#include "ui/MuseScoreGeneral.h"
#include "extensions/WorkspaceExtensions.h"
#include "core/EffectAutomationTarget.h"
#include "ui/EditorAbout.h"
#include "ui/DragEdgeScroll.h"
#include "ui/AutomationCurveDrawing.h"
#include "core/ArrangementRows.h"
#include "core/ChannelSolo.h"
#include "core/Paths.h"
#include "instruments/BuiltinFactory.h"
#include "ui/PunchRangeView.h"
#include "ui/PitchLabelCache.h"
#include "ui/ArrangementTrackColor.h"
#include "ui/RollMarkerTimeline.h"
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
namespace cw {
using gui::Icon;
using gui::Key;
using gui::Rect;
using gui::Rgba;
using gui::withAlpha;
namespace {
// Beat::fromDouble resolves one millionth of a beat. Keep adjacent knots
// distinct even when they land on the same pixel. Preserve the original
// rational time for purely vertical edits and exact note-end positions.
Beat pitchKnotTime(const Note &note, std::size_t point, Beat original, double delta, double length) {
    if (delta==0) return original;
    const auto &curve=note.pitchCurve;
    constexpr double tick=1e-6;
    const double first=point ? curve[point-1].at.value()+tick : 0.;
    const double end=std::min(length,note.duration.value());
    const double last=point+1<curve.size() ? std::min(end,curve[point+1].at.value()-tick) : end;
    if (first>last) return original;
    const double at=std::clamp(original.value()+delta,first,last);
    if (at==note.duration.value()) return note.duration;
    const auto result=Beat::fromDouble(at);
    if (result.value()>end) return Beat::fromDouble(std::floor(end/tick)*tick);
    return result;
}

constexpr float rollMinPitchSpan = 3, rollMaxPitchSpan = 262, rollDefaultPitchSpan = 17;
constexpr float rollLowestKey = Channel::firstRollKey, rollHighestKey = Channel::lastRollKey;
const MarkerScale *selectiveScaleFamily(const Marker *marker) {
    const auto *family=marker?findMarkerScale(marker->scaleId):nullptr;
    return family && std::popcount(family->pitchClasses)<12?family:nullptr;
}
std::optional<std::int64_t> tunedKeyIdentity(double hz,double referenceHz,int midi) {
    const auto pitch=tunedKeyLabelPitch(hz,referenceHz);
    if(midi>=Channel::firstRollKey && midi<=Channel::lastRollKey && pitch==(midi-69)*100000000LL)
        return {};
    return pitch;
}
const InstrumentKeyLabel *instrumentKeyLabel(const Channel &channel,int key,std::optional<std::int64_t> tuned={}) {
    if(tuned) {
        const auto label=channel.tunedKeyLabels.find(*tuned);
        return label==channel.tunedKeyLabels.end()?nullptr:&label->second;
    }
    const auto label=channel.keyLabels.find(key);
    return label==channel.keyLabels.end()?nullptr:&label->second;
}
std::string parallelReferenceName(const PitchLabel &pitch,double hz,double referenceHz,bool flats) {
    const auto alternate=describePitch(hz,referenceHz,!flats);
    if(alternate.name==pitch.name)return pitch.name;
    const auto suffix=pitch.name.find(' ');
    return pitch.name.substr(0,suffix)+" / "+alternate.name.substr(0,alternate.name.find(' '))+
        (suffix==std::string::npos?std::string{}:pitch.name.substr(suffix));
}
float rollMinimumPitchSpan(const Document &document,const PatternPitchGrid *grid,std::span<const Marker> markers) {
    double spacing=minimumTuningStepCents(grid?grid->scale:document.tuning,grid?grid->edo:document.edo);
    for (const auto &marker:markers) {
        if (!marker.scaleGrid) continue;
        const auto &pitch=*marker.scaleGrid;
        spacing=std::min(spacing,minimumTuningStepCents(pitch.scale,pitch.edo));
    }
    // At maximum zoom, give the tightest interval the height of a 12-EDO row
    // at its normal zoom limit. Leave enough precision for the float viewport.
    return std::clamp(float(spacing*rollMinPitchSpan/100.),.0001f,rollMinPitchSpan);
}
bool generalDrums(const Channel &channel, const std::filesystem::path &base) {
    return channel.kind=="drumpad" || (isGmDrumKit(channel) && general::matches(channel,base));
}
float rollPitchStart(float desired, float span, const Channel &channel, const std::filesystem::path &base) {
    // OldMarchingBass also uses MIDI 1 and 2, below the normal C0 floor.
    const float bottomEdge = generalDrums(channel,base) ? -.5f : rollLowestKey - .5f;
    constexpr float topEdge = rollHighestKey + .5f;
    if(span >= topEdge - bottomEdge)return (bottomEdge + topEdge - span) * .5f;
    return std::clamp(desired, bottomEdge, topEdge - span);
}
struct AppearanceVisual {
    AppearancePitchGrid layout;
    std::optional<FrameworkNotation> notation;
};
// Reuse the marker renderer before the first timeline change. This local
// segment never enters the timeline, the snapping list, or the document.
std::optional<Marker> baseAppearanceSegment(const Document &doc,const Pattern &pattern) {
    const auto *grid=patternTuningGrid(doc,pattern);
    if(grid && !pattern.pitchGrid)return {};
    const auto &style=grid?pattern.appearance.get():doc.appearance.get();
    if(!hasScaleAppearance(style))return {};
    Marker segment;
    segment.type="scale";
    segment.scaleGrid=grid?*grid:PatternPitchGrid{doc.tuning,doc.edo};
    segment.appearance=style;
    return segment;
}
AppearanceVisual appearanceVisual(const Marker &marker,double reference,bool flats) {
    const auto &pitch=*marker.scaleGrid;
    AppearanceVisual visual{AppearancePitchGrid(pitch,reference),{}};
    const auto &style=marker.appearance;
    if (const auto naming=(style.frameworkBackground || style.frameworkNotes || style.frameworkDegrees)?frameworkAppearanceGrid(pitch):std::nullopt) {
        const auto tonic=int(std::lround(69.+(pitch.scale.rootCents-marker.scaleRootOffsetCents)/100.));
        visual.notation.emplace(naming->scale,naming->scale.mode=="edo"?naming->edo:0,reference,flats,tonic,keyboardWart(naming->edo,style));
    }
    return visual;
}

std::optional<FrameworkPitchLabel> appearanceLabel(const Marker &marker,const AppearanceVisual &visual,double hz,double reference,const gui::Font &font) {
    const auto &appearance=marker.appearance;
    FrameworkPitchLabel label;
    if (appearance.frameworkNotes && visual.notation) label=visual.notation->label(hz);
    else if (appearance.frameworkDegrees && visual.notation) label.name=visual.notation->label(hz).name;
    if (font.hasPitchSymbols() && marker.scaleGrid->scale.mode=="edo") label.name=pitchSymbols(label.name);
    if (auto named = replacePitchOctaveLabel(appearance, label.name)) label.name = std::move(*named);
    if (!appearance.degrees.empty()) {
        if (const auto match=visual.layout.match(hz)) {
            const auto style=appearance.degrees.find(match->id);
            if (style!=appearance.degrees.end()) {
                const auto &custom=style->second;
                const auto &name=custom.noteName.empty()?custom.degreeName:custom.noteName;
                if (!name.empty()) {
                    const double degreeMidi=69.+(hzToCents(hz,reference)-match->offset)/100.;
                    const int octave=int(std::floor(std::round(degreeMidi)/12.))-1;
                    label.name = customScaleNoteName(name, scaleOctaveLabel(appearance, octave));
                    if (std::abs(match->offset) >= .005) {
                        char offset[48];
                        std::snprintf(offset,sizeof(offset)," %+.2f cent",match->offset);
                        label.name+=offset;
                    }
                }
                if (const auto rgb=appearanceColor(custom.noteColor)) label.rgb=rgb;
            }
        }
    }
    if (!appearance.degreesEnabled) label.name.clear();
    if (!appearance.noteColorsEnabled) label.rgb.reset();
    if (label.name.empty() && !label.rgb) return {};
    return label;
}
std::optional<std::uint32_t> linkSwatch(unsigned index) {
    if(!index || index>rollNoteSwatches.size())return std::nullopt;
    return rollNoteSwatches[index-1] & 0xffffffu;
}

bool blackKey(int key) {
    const int pc = ((key % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

} // namespace

gui::Rgba AppShell::noteColor(unsigned index, const gui::Theme &theme) {
    return rollNoteColor(index,theme.note);
}

void AppShell::openAudioClipRoll(const Pattern &pattern,const Channel &channel,const Clip *placement) {
    selectChannel(std::size_t(&channel-document_.channels.data()),false);
    patternIndex_=std::size_t(&pattern-document_.patterns.data());
    midiEventSelected_.clear();
    clipSelection_=placement?placement->id:std::string{};
    playlistClipSelection_.clear();
    if(placement)playlistClipSelection_.insert(placement->id);
    playlistAutomationSelection_.reset();
    automationKeyboardFocus_=false;
    const auto window=rollArrangementWindow(placement,playbackBeat());
    firstBeat_=float(window.local);
    const auto firstNote=std::ranges::find_if(pattern.notes,[&](const Note &note){
        return note.channelId==channel.id && note.start.value()+note.duration.value()>window.local;
    });
    const double hz=firstNote==pattern.notes.end()?channel.sampler.rootHz:firstNote->pitch.hz(document_.referenceHz);
    const float key=float(69+12*std::log2(hz/document_.referenceHz));
    if(key<=lowMidi_ || key>=highMidi_){
        const float span=highMidi_-lowMidi_;
        lowMidi_=rollPitchStart(key-span*.5f,span, channel,base_);
        highMidi_=lowMidi_+span;
    }
    showPianoRoll();
}

void AppShell::syncAudioClipArrangement(const Document &before) {
    if(patternIndex_>=document_.patterns.size())return;
    const auto &pattern=document_.patterns[patternIndex_];
    if(!pattern.audioClip)return;
    const auto old=std::ranges::find(before.patterns,pattern.id,&Pattern::id);
    if(old==before.patterns.end() || old->notes==pattern.notes)return;
    const auto channel=audioClipChannelId(pattern);
    if(channel.empty())return;
    const auto endOfSource=[&](const Pattern &part) {
        double end=0.;
        for(const auto &note:part.notes)
            if(note.channelId==channel)end=std::max(end,note.start.value()+note.duration.value());
        return end;
    };
    const double oldEnd=endOfSource(*old), newEnd=endOfSource(pattern);
    if(newEnd<=oldEnd || newEnd>1000000.)return;
    for(auto &clip:document_.clips){
        if(clip.patternId!=pattern.id || !clip.includesChannel(channel) || clip.repeat ||
           clip.sourceOffset!=Beat{} || !clip.sliceGroup.empty())continue;
        if(clip.length.value()+1e-6>=oldEnd && clip.length.value()<newEnd)
            clip.length=Beat::fromDouble(newEnd);
    }
}

void AppShell::syncRollArrangement(const Document &before) {
    const auto &pattern = document_.patterns[patternIndex_];
    if(pattern.audioClip)return;
    const auto &channel = document_.channels[channelIndex_];
    const auto old = std::ranges::find(before.patterns, pattern.id, &Pattern::id);
    if (old == before.patterns.end() || old->notes == pattern.notes) return;
    const auto tail = [&](const Pattern &part, bool fullPattern) {
        double end = 0;
        for (const auto &note : part.notes)
            if (fullPattern || note.channelId == channel.id) end = std::max(end, note.start.value() + note.duration.value());
        return end;
    };
    const double oldEnd = tail(*old, false), end = tail(pattern, false);
    const double oldPatternEnd = tail(*old, true), patternEnd = tail(pattern, true);
    if (end <= 0 || end > 1000000.) return;
    bool placed = false;
    for (auto &clip : document_.clips) {
        if (clip.patternId != pattern.id) continue;
        if (!clip.channelId.empty() && clip.channelId != channel.id) {
            // A pre-existing single-track clip can safely keep that track's
            // events when this pattern first receives notes on another track.
            if (!clip.channelScoped && !pattern.arrangementOnly) {
                const auto sameSource = [&](const auto &entry) { return entry.channelId == clip.channelId; };
                clip.channelScoped = std::ranges::all_of(old->notes, sameSource) &&
                    std::ranges::all_of(old->midiControls, sameSource) && std::ranges::all_of(old->midiSysEx, sameSource) &&
                    std::ranges::all_of(old->masterPitch, sameSource) && std::ranges::all_of(old->masterExpression, sameSource) &&
                    std::ranges::all_of(old->pluginInputStates, sameSource);
            }
            continue;
        }
        placed = true;
        const bool whole = clip.channelId.empty();
        const auto oldTail = whole ? oldPatternEnd : oldEnd;
        const auto updatedTail = whole ? patternEnd : end;
        if(updatedTail > oldTail && updatedTail <= 1000000. && (whole || clip.start == Beat{}) &&
           clip.sourceOffset == Beat{} && !clip.repeat && clip.length.value() + 1e-6 >= oldTail && clip.length.value() < updatedTail)
            clip.length = Beat::fromDouble(updatedTail);
    }
    // Reusable patterns enter the playlist only through explicit placement.
    if (placed || !pattern.arrangementOnly || pattern.notes.size() <= old->notes.size()) return;
    auto clip = makeArrangementPatternClip(pattern, firstFreeArrangementRow(document_), 0);
    clip.channelId = channel.id;
    clip.channelScoped = true;
    const auto meter = meterAt(document_, 0);
    clip.length = Beat::fromDouble(std::max(end, meter.numerator * 4. / meter.denominator));
    clipSelection_ = clip.id;
    document_.clips.push_back(std::move(clip));
}

void AppShell::finishRollNoteDrag() {
    if(!dragging_)return;
    dragging_=resizing_=false;
    rollCloneSources_.clear();
    keyboardOff();
    if(const auto *note=selectedNote()){
        if(guide_.open && guide_.wanted=="roll-move" && !guide_.observed && patternIndex_<dragBefore_.patterns.size()){
            const auto &before=dragBefore_.patterns[patternIndex_].notes;
            const auto old=std::ranges::find(before,note->id,&Note::id);
            if(old!=before.end()){
                if(guide_.editNote.empty() && (old->start!=note->start || old->pitch!=note->pitch))guide_.editNote=note->id;
                else if(guide_.editNote==note->id && old->duration!=note->duration)guide_.observed=true;
            }
        }
        lastNoteLength_=note->duration.value();
        lastNoteVelocity_=note->velocity;
    }
    if(painting_){
        painting_=false;
        selected_.clear();
        noteSelection_.clear();
        g().requestRedraw();
    }
    syncRollArrangement(dragBefore_);
    changed(std::move(dragBefore_), true);
}

void AppShell::finishRollVelocityDrag() {
    if(!velocityDragging_)return;
    velocityDragging_=false;
    rollCurveDrag_.reset();
    rollVelocityStroke_.reset();
    rollVelocityRamp_.reset();
    if(const auto *note=selectedNote())lastNoteVelocity_=note->velocity;
    if(guide_.open && guide_.wanted=="roll-lane" && rollControlLane_==0 &&
       patternIndex_<velocityBefore_.patterns.size() && patternIndex_<document_.patterns.size()){
        const auto &was=velocityBefore_.patterns[patternIndex_].notes;
        const auto &now=document_.patterns[patternIndex_].notes;
        if(was.size()==now.size())for(std::size_t i=0;i<was.size();++i)
            if(now[i].id==was[i].id && now[i].velocity!=was[i].velocity){guide_.observed=true;break;}
    }
    changed(std::move(velocityBefore_), true);
}

void AppShell::finishRollErase() {
    if(!erasing_)return;
    erasing_=false;
    rollErasePoint_.reset();
    changed(std::move(eraseBefore_), true);
}

bool AppShell::toggleRollPlayback() {
    if(!rollWin_.open || !g().isWindowFront("roll") || !rollTimeRange_ ||
       rollTimeRange_->patternId!=document_.patterns[patternIndex_].id)
        return false;
    const auto range=*rollTimeRange_;
    playRollRange(range,true);
    return true;
}

void AppShell::playCurrentPattern() {
    if (projectAudioLoad_ || beginAddedAudioLoad()) return;
    const auto &pattern = document_.patterns[activeUserPatternIndex()];
    if (!patternHasEvents(pattern)) {
        status_ = "The current pattern is empty.";
        return;
    }
    const double end = patternPlaybackLength(document_, pattern);
    const bool hasCursor = patternPlaybackCursor_ && patternPlaybackCursor_->patternId == pattern.id;
    if(rollEditorActive() && rollWin_.open && g().isWindowFront("roll")) {
        const auto range=rollTimeRange_ && rollTimeRange_->patternId==pattern.id?rollTimeRange_:editorSongRange(pattern);
        if(range) {
            playRollRange(*range,true,nullptr,hasCursor?patternPlaybackCursor_->beat:range->start);
            return;
        }
    }
    if (hasCursor && patternPlaybackCursor_->beat >= end) patternPlaybackCursor_->beat = 0.;
    playRollRange({pattern.id, 0., end, true}, true, nullptr,
                  hasCursor ? patternPlaybackCursor_->beat : 0.);
}

void AppShell::playRollRange(const RollTimeRange &range, bool repeat, const std::unordered_set<std::string> *selection,
                            std::optional<double> startBeat,bool continuing) {
    if(audioExportActive())return;
    if(takeRestorePending()){status_="Plugin control queue full or parameter unavailable";return;}
    if(recordingOwnsTimeline() || latencyProbe_){
        status_=L("Finish the active take or calibration before roll playback.");
        return;
    }
    if(!device_ && !headlessAudio_)throw std::runtime_error("No audio device");
    if((patternWarmupPending() || waitingForPreviewDevice()) && channelIndex_<document_.channels.size()){
        stop(nullptr,StopReason::PlaybackTransition);
        pendingPatternStart_=PendingPatternStart{range,repeat,selection?std::optional(*selection):std::nullopt,
                                                 startBeat,document_.channels[channelIndex_].id};
        status_="Preparing pattern instruments...";
        return;
    }
    Document preview=document_;
    const auto pattern=std::ranges::find(preview.patterns,range.patternId,&Pattern::id);
    if(pattern==preview.patterns.end() || range.start>=range.end)return;
    Pattern part=std::move(*pattern);
    if(selection){
        const auto &channel=document_.channels[channelIndex_].id;
        std::erase_if(part.notes,[&](const Note &note){return note.channelId!=channel || !selection->contains(note.id);});
        std::erase_if(part.midiControls,[&](const auto &event){return event.channelId!=channel;});
        std::erase_if(part.midiSysEx,[&](const auto &event){return event.channelId!=channel;});
        std::erase_if(part.masterPitch,[&](const auto &event){return event.channelId!=channel;});
        std::erase_if(part.masterExpression,[&](const auto &event){return event.channelId!=channel;});
    }
    const auto start=Beat::fromDouble(range.start);
    const auto end=Beat::fromDouble(range.end);
    const auto length=Beat::fromDouble(end.value()-start.value());
    if(length.value()<=0)return;
    preview.patterns={std::move(part)};
    if (range.wholePattern) {
        // Rack pedals run against the pattern's local beat clock in PAT.
        isolatePatternPlaybackSettings(preview, range.patternId, true);
    } else {
        preview.markers = rollMarkers(document_, range.patternId, document_.channels[channelIndex_].id,
                                     clipSelection_, playbackBeat());
        std::erase_if(preview.markers, [](const Marker &marker) { return marker.type != "meter"; });
    }
    for(auto &mark:preview.markers){
        if(mark.id.empty())mark.id=newId();
        if(mark.at.value()<0)mark.at=Beat{};
        mark.patternId.clear();mark.channelId.clear();
    }
    const auto clipId=auditionGraph_ && auditionGraph_->range?auditionGraph_->score->clips.front().id:newId();
    preview.clips={Clip{.id=clipId,.patternId=range.patternId,.start=start,.length=length,.sourceOffset=start}};
    preview.audioComps.clear();
    preview.loopRange=repeat;
    preview.loopStart=start;
    preview.loopEnd=end;
    const double requestedStart = Beat::fromDouble(startBeat.value_or(start.value())).value();
    const double playbackStart = requestedStart >= start.value() && requestedStart < end.value()
        ? requestedStart : start.value();
    startRollPreview(std::move(preview),range,repeat,playbackStart,selection,continuing);
}

void AppShell::startRollPreview(Document preview, const RollTimeRange &range, bool repeat, double resumeBeat,
                                const std::unordered_set<std::string> *selection,bool continuing) {
    stop(nullptr,StopReason::PlaybackTransition);
    // Warmups complete before the normal edit drain in tick(). Include edits
    // that arrived on the final loading frame before adopting its receiver.
    if(continuing)pluginAutomationTick();
    updatePatternPluginSnapshot(preview);
    if(!auditionDevice_ && !headlessAudio_)
        auditionDevice_=std::make_unique<MiniaudioBackend>(auditionEngine_,audioSettings_);
    const auto rate=auditionDevice_?auditionDevice_->sampleRate():48000;
    const auto bridge=auditionDevice_?auditionDevice_->pluginBridgeFrames():512;
    const auto worker=pluginWorkerExecutable();
    auditionEngine_.setLoop(repeat);
    // Capture non-transferable editors before preparing a receiver. Preparing
    // from a stale patch and then discovering a new one costs two loads.
    std::array<IInstrument *,32> owners{};
    std::uint32_t planned=0,pluginMask=0;
    for(std::size_t i=0;i<preview.channels.size() && i<owners.size();++i){
        if(isPluginKind(preview.channels[i].kind))pluginMask|=std::uint32_t(1)<<i;
        owners[i]=patternSourceOwner(preview,preview.channels[i],rate,bridge,worker);
        if(owners[i])planned|=std::uint32_t(1)<<i;
    }
    syncPatternPluginStates(preview,planned,continuing);
    bool retained=false;
    std::uint32_t cachedStateMask=0;
    bool sameGraph=auditionGraphMatches(rate,bridge,worker);
    // A change to the device, routing or MIDI program can invalidate a
    // parked layout. Never validate MIDI or parameter lanes on a layout.
    if(sameGraph){
        for(std::size_t i=0;i<preview.channels.size();++i){
            if(isPatternSourceSlot(auditionEngine_.instrument(i)) && (i>=owners.size() || !owners[i])){
                sameGraph=false;
                break;
            }
        }
    }
    if(sameGraph){
        auditionEngine_.reset();
        // A save changes the project snapshot, not the parked PAT receiver.
        // Reuse its original descriptor only when the project receiver will
        // actually take its place. The score must still match in every other way.
        const auto &cached=auditionGraph_->score->channels;
        for(std::size_t i=0;i<preview.channels.size() && i<cached.size();++i){
            auto &source=preview.channels[i];
            if(i<owners.size() && owners[i] && source.pluginState!=cached[i].pluginState &&
               pendingPatternSync_.contains(engine_.instrument(i)) && auditionEngine_.sourceMatches(i,cached[i]) &&
               canSharePatternSource(i,source)){
                source.pluginState=cached[i].pluginState;
                cachedStateMask|=std::uint32_t(1)<<i;
            }
        }
    }
    if(sameGraph && AudioEngine::canRefreshStoppedPlayback(*auditionGraph_->score,preview)){
        if(*auditionGraph_->score==preview){
            auditionEngine_.updateMix(preview);
            retained=true;
        }else retained=auditionEngine_.refreshStoppedPlayback(*auditionGraph_->score,preview);
    }
    if(!retained){
        if(sameGraph)updatePatternPluginSnapshot(preview);
        cachedStateMask=0;
        const bool reuseParked=sameGraph && auditionGraph_->range && !midiMonitoring();
        const auto parked=reuseParked?auditionGraph_->score:nullptr;
        std::vector<InitialGraphPlugin> preloaded;
        if(parked){
            for(std::size_t bus=0;bus<preview.mixer.size();++bus){
                const auto &chain=preview.mixer[bus].effects;
                for(std::size_t slot=0;slot<chain.size();++slot)
                    if(auditionEngine_.reuseStoppedPatternEffect(*parked,bus,slot,chain[slot],base_,worker))
                        preloaded.push_back({chain[slot].id,{}});
            }
        }
        if(preparedRollPlugins_ && preparedRollPlugins_->rate==rate &&
           preparedRollPlugins_->bridge==bridge && preparedRollPlugins_->worker==worker){
            for(std::size_t i=0;i<preview.channels.size();++i){
                auto &source=preview.channels[i];
                if(!isPluginKind(source.kind))continue;
                const auto &cached=preparedRollPlugins_->project->channels;
                const auto old=std::ranges::find(cached,source.id,&Channel::id);
                if(old==cached.end() || old->asset!=source.asset || old->kind!=source.kind ||
                   old->preset!=source.preset || old->bank!=source.bank)continue;
                if(old->pluginState!=source.pluginState && i<owners.size() && owners[i] &&
                   pendingPatternSync_.contains(engine_.instrument(i)) && engine_.sourceMatches(i,source)){
                    source.pluginState=old->pluginState;
                    cachedStateMask|=std::uint32_t(1)<<i;
                }
                if(reuseParked && !hasPluginInputHistory(source) &&
                   auditionEngine_.retainedInsertSource(preview,source.id,base_,worker))
                    preloaded.push_back({source.id,{}});
            }
            for(auto &entry:preparedRollPlugins_->plugins){
                if(std::ranges::find(preloaded,entry.id,&InitialGraphPlugin::id)!=preloaded.end())continue;
                const auto before=std::ranges::find(preparedRollPlugins_->project->channels,entry.id,&Channel::id);
                const auto after=std::ranges::find(preview.channels,entry.id,&Channel::id);
                if(before!=preparedRollPlugins_->project->channels.end() && after!=preview.channels.end() &&
                   sameInstrumentSource(*before,*after)) {
                    const auto index=std::size_t(after-preview.channels.begin());
                    if(!isPatternSourceSlot(entry.source.get()) || (index<owners.size() && owners[index]))
                        preloaded.push_back(std::move(entry));
                } else if (const auto oldEffect=effectLocation(*preparedRollPlugins_->project,entry.id)) {
                    const auto nextEffect=effectLocation(preview,entry.id);
                    if(!nextEffect)continue;
                    const auto &old=preparedRollPlugins_->project->mixer[oldEffect->bus].effects[oldEffect->slot];
                    const auto &next=preview.mixer[nextEffect->bus].effects[nextEffect->slot];
                    // Only accept a serialized default when the worker actually
                    // captured it. A changed editor state must still win.
                    if(old==next || (old.state.empty() && entry.inputOrigin && *entry.inputOrigin==next.state &&
                       old.asset==next.asset && old.index==next.index && old.enabled==next.enabled &&
                       old.inputRoutes==next.inputRoutes))
                        preloaded.push_back(std::move(entry));
                }
            }
            setPreparedRollPlugins();
        }
        for(std::size_t i=0;i<preview.channels.size() && i<owners.size();++i){
            const auto &id=preview.channels[i].id;
            if(owners[i] && std::ranges::find(preloaded,id,&InitialGraphPlugin::id)==preloaded.end())
                preloaded.push_back({id,std::make_unique<PatternSourceSlot>(*owners[i])});
        }
#ifdef _WIN64
        if(deferPatternLoad(preview,rate,bridge,worker,preloaded,range,repeat,resumeBeat,selection))return;
#else
        (void)selection;
#endif
        auditionGraph_.reset();
        auditionEngine_.prepare(preview,base_,rate,false,worker,bridge,false,directVst3PlaybackProtectionFrames,
                                false,{},{},preloaded);
    }
    const auto compatibleSources=[&]{
        std::uint32_t mask=0;
        for(std::size_t i=0;i<preview.channels.size() && i<document_.channels.size();++i){
            const auto &source=document_.channels[i];
            if(i<owners.size() && owners[i] && (isPatternSourceSlot(auditionEngine_.instrument(i)) ||
               pendingPatternSync_.contains(engine_.instrument(i))) && canSharePatternSource(i,source))
                mask|=std::uint32_t(1)<<i;
        }
        return mask;
    };
    auto shared=compatibleSources();
    for(std::size_t i=0;i<preview.channels.size();++i)
        if(isPatternSourceSlot(auditionEngine_.instrument(i)))cachedStateMask|=std::uint32_t(1)<<i;
    // Recompiling a score can add a MIDI program or plugin automation.
    // Never play the cached state if the new plan cannot use its live owner.
    const bool restoreSnapshot=(cachedStateMask & ~shared)!=0;
    if(restoreSnapshot)updatePatternPluginSnapshot(preview);
    if(((planned & ~shared) && syncPatternPluginStates(preview,shared,true)) || restoreSnapshot){
        auditionGraph_.reset();
        auditionEngine_.prepare(preview,base_,rate,false,worker,bridge);
        shared=compatibleSources();
    }
    // prepare() and the retained path above both reset the receivers. The
    // device has not started yet, so the project editor can travel with its DSP.
    // A direct loan must not skip the usual seek reset on unrelated
    // plug-ins in a freshly prepared, mixed PAT graph.
    // Reset on the actual SoundFont to initialize its native replay masks.
    const bool alreadyReset=!(shared & ~pluginMask) && (retained || (shared && (!worker.empty() || shared==pluginMask)));
    patternSourceMask_=shared;
    engine_.exchangeStoppedSources(auditionEngine_,shared);
    const bool restore=audioGraphEdit_ && audioGraphEdit_->stage==AudioGraphEdit::Stage::Resume && audioGraphEdit_->pattern;
    const bool held=restore && audioGraphEdit_->patternPaused;
    try{
        const auto frame=restore && audioGraphEdit_->rate==rate?audioGraphEdit_->frame:
            std::uint64_t(std::llround(TempoMap(preview).secondsAt(resumeBeat)*rate));
        auditionEngine_.seek(frame,
                            auditionDevice_?auditionDevice_->playbackServiceFrames():audioSettings_.bufferFrames,
                            alreadyReset?AudioEngine::SeekState::AlreadyReset:AudioEngine::SeekState::Reset);
        auditionGraph_=AuditionGraph{std::make_shared<const Document>(std::move(preview)),base_,worker,
            auditionEngine_.playbackGeneration(),true};
        auditionEngine_.setMetronome(metronome_ && range.wholePattern);
        rollPreview_=range;
        if(auditionDevice_){
            auditionDevice_->holdPlayback(held);
            if(inputSession_ || midiMonitoring() || recordingOwnsTimeline())auditionDevice_->start();
            else auditionDevice_->startTransport();
        }
    }catch(...){
        if(auditionDevice_ && !auditionDevice_->stop())auditionDevice_.reset();
        returnPatternSources();
        rollPreview_.reset();
        auditionGraph_.reset();
        throw;
    }
    auditioning_=!held;
    if(held){status_="Paused at the current position.";return;}
    status_=range.wholePattern ? "Playing the current pattern." :
        repeat ? "Looping the roll time range. Space stops." : "Playing selected notes.";
}

void AppShell::roll() {
    if(rollReferenceFocus_ && (!rollWin_.open || document_.channels.empty() || rollEditorActive() ||
       (!playing_ && !(rollPreview_ && auditioning_)) || playbackScroll_!=rollReferenceFocus_->mode ||
       clipSelection_!=rollReferenceFocus_->clipId || selected_!=rollReferenceFocus_->noteId ||
       !noteSelection_.contains(selected_)))
        rollReferenceFocus_.reset();
    // A new gesture takes ownership immediately, without snapping to the old target.
    if(rollReferencePan_ && (!rollWin_.open || document_.channels.empty() || g().focusLost() ||
        g().modalOpen() || g().popupOpen() || g().pressed(0) || g().pressed(1) || g().pressed(2) ||
        g().wheel().x || g().wheel().y || g().keyDownAny(Key::Escape) || g().keyDownAny(Key::Z) ||
        g().keyDownAny(Key::PageUp) || g().keyDownAny(Key::PageDown)))
        rollReferencePan_.reset();
    if(!rollWin_.open || document_.channels.empty() || g().focusLost() || g().modalOpen())
        rollPitchLinkGesture_={};
    if(document_.channels.empty()) {
        rollViewDrag_.reset();
        rollDragScrollVelocity_=0;
        rollDragTimeScrollVelocity_=0;
        rollPanSpeed_={};
        rollSlice_.reset();
        return;
    }
    if (rollViewDrag_ && (!rollWin_.open || g().modalOpen() ||
        (!g().down(rollViewDrag_->button) && !g().released(rollViewDrag_->button))))
        rollViewDrag_.reset();
    if(rollRightAudition_ && (!rollWin_.open || !g().down(1) || g().modalOpen())) {
        rollRightAudition_=false;
        keyboardOff();
    }
    if(!rollWin_.open){
        rollSlideSource_.clear();
        finishRollVelocityDrag();
        rollDragScrollVelocity_=0;
        rollDragTimeScrollVelocity_=0;
        rollPanSpeed_={};
        rollSlice_.reset();
        if(rollPlacement_){rollPlacement_.reset();keyboardOff();}
        rollRangeButton_=-1;
        rollQuantizing_=false;
        if (rollPreview_ && !rollPreview_->wholePattern) stop();
        return;
    }
    rollWin_.rect.w=std::max(380.f,rollWin_.rect.w);
    rollWin_.rect.h=std::max(240.f,rollWin_.rect.h);
    // Fit all fourteen labels on the first opening of the tutorial chain.
    // A narrow docked roll otherwise collapses the ratios into the handles.
    if(guide_.open && guide_.lesson=="roll-link" && fifthsPresentation_ && fitRollOnOpen_==examples::chainId) {
        auto &r=rollWin_.rect;
        r.w=std::max(r.w,std::min(780.f,g().width()-8));
        r.h=std::max(r.h,std::min(380.f,g().height()-8));
        r.x=std::clamp(r.x,0.f,std::max(0.f,g().width()-r.w-4));
        r.y=std::clamp(r.y,0.f,std::max(0.f,g().height()-r.h-4));
    }
    const auto &channel = document_.channels[channelIndex_];
    const auto title = std::string(L(frequencyView() ? "Frequency roll" : "Piano roll")) + " - " + document_.patterns[patternIndex_].name + " - " + channel.name;
    if(!g().beginWindow("roll", title, rollWin_.rect, &rollWin_.open, gui::WindowCanMaximize, Icon::PianoRoll,{380,240})) {
        rollViewDrag_.reset();
        rollDragScrollVelocity_=0;
        rollDragTimeScrollVelocity_=0;
        rollPanSpeed_={};
        rollSlice_.reset();
        g().endWindow();
        return;
    }
    const auto &t = g().theme();
    const Rect content = g().windowContent();
    const bool compact=content.w<930;
    const auto slideModeWidth = std::max(90.f, g().font().measure(L("Slide mode"), t.fontSize) + 30.f);
    const auto linkTitle=linkSnap_.settings.adaptiveMode?L("Adaptive JI"):L("Pitch Linking");
    const auto pitchLinkWidth=28.f+std::max(90.f,g().font().measure(linkTitle,t.fontSize)+30.f);
    // Keep both selectors accessible when the pitch controls need a separate row.
    const bool narrow = compact && content.w < 350 + slideModeWidth + pitchLinkWidth;
    const float toolbarHeight = narrow ? 96.f : compact ? 64.f : 32.f;
    const Rect strip = content.takeTop(toolbarHeight);
    g().dl().gradient(strip, t.panelLight, t.panel);
    g().dl().hline(strip.x, strip.right(), strip.bottom() - 1, t.border);
    float x = strip.x + 6;
    float y = strip.y + 4;
    const float h = 24;
    float toolbarRightSpace = compact ? 126.f : 158.f;
    auto room = [&](float w) {return x + w <= strip.right() - 6;};
    const auto practiceSetup=guide_.open && guide_.wanted=="roll-first" ?
        firstBarSetup(rollTool_==RollTool::Draw,document_.timeSnap,rollPitchSnap(),
                      rollSlideMode_,rollPitchLinkMode_,timeGridStep(MeterPosition{})) : FirstBarSetup::Ready;
    // Only count editable notes in this instrument. Outlined ghost notes and
    // selected link arrows are not targets for the note exercises.
    const bool snapLesson=guide_.open && guide_.wanted=="roll-snap";
    const auto lesson=[&]{
        if((!guide_.noteExercise() && !snapLesson) || guide_.observed ||
           (guide_.wanted=="roll-quantize" && quantizePopupOpen_))return RollCue::None;
        const auto &part=document_.patterns[patternIndex_];
        if(part.audioClip)return RollCue::PickPattern;
        if(snapLesson){
            if(!rollPitchSnap())return RollCue::None;
            if(rollPitchLinkMode_)return RollCue::LinkOff;
            if(rollSlideMode_)return RollCue::SlideOff;
            return rollTool_==RollTool::Draw?RollCue::Place:RollCue::Draw;
        }
        unsigned count=0;
        unsigned selected=0;
        bool allBlue=true;
        for(const auto &note:part.notes)if(note.channelId==channel.id){
            ++count;
            if(noteSelection_.empty()?note.id==selected_:noteSelection_.contains(note.id)){
                ++selected;
                allBlue &= note.noteColor==10;
            }
        }
        if(guide_.wanted=="roll-place"){
            if(guide_.drawingPattern!=part.id || guide_.drawingChannel!=channel.id){
                guide_.drawingPattern=part.id;
                guide_.drawingChannel=channel.id;
                guide_.notesAtStart=count;
            }
            guide_.notesAdded=count>guide_.notesAtStart?count-guide_.notesAtStart:0;
            if(guide_.notesAdded>=3){
                if(!g().down())guide_.observed=true;
                return RollCue::None;
            }
        }
        if(rollPitchLinkMode_)return RollCue::LinkOff;
        if(rollSlideMode_)return RollCue::SlideOff;
        if(guide_.wanted=="roll-place" || count<(guide_.wanted=="roll-group"?2u:1u))
            return rollTool_==RollTool::Draw?RollCue::Place:RollCue::Draw;
        if(guide_.wanted=="roll-lane")return rollControlLane_==0?RollCue::Velocity:RollCue::VelocityLane;
        if(guide_.wanted=="roll-move" || guide_.wanted=="roll-erase" || guide_.wanted=="roll-properties"){
            if(rollTool_!=RollTool::Draw)return RollCue::Draw;
            if(guide_.wanted=="roll-erase")return RollCue::Erase;
            if(guide_.wanted=="roll-properties")return RollCue::Inspect;
            if(!guide_.editNote.empty() && !std::ranges::any_of(part.notes,[&](const Note &n){
                return n.id==guide_.editNote && n.channelId==channel.id;
            }))guide_.editNote.clear();
            return guide_.editNote.empty()?RollCue::Move:RollCue::Resize;
        }
        if(!selected || selecting_ || (guide_.wanted=="roll-group" && selected<2))
            return rollTool_==RollTool::Select?RollCue::Marquee:RollCue::Select;
        if(guide_.wanted=="roll-group"){
            if(guide_.lesson!="link-adaptive")guide_.observed=true;
            return RollCue::None;
        }
        if(guide_.wanted=="roll-quantize")return RollCue::More;
        guide_.suggestedColor=allBlue?2:10;
        return RollCue::Palette;
    }();
    if(guide_.noteExercise() || snapLesson)guide_.rollCue=lesson;
    // ----- tools
    struct Tool {RollTool tool;Icon icon;const char *hint;};
    const Tool tools[] = {{RollTool::Draw,Icon::Pencil,"Draw (P)"},
                          {RollTool::Paint,Icon::Brush,"Paint (B); Alt+drag to repeat notes"},
                          {RollTool::Delete,Icon::Eraser,"Delete (D)"},
                          {RollTool::Select,Icon::Select,"Select (E)"},
                          {RollTool::Slice,Icon::Slice,"Slice (C)"},
                          {RollTool::Mute,Icon::Mute,"Mute (T)"}};
    for(std::size_t i=0;i<std::size(tools);++i) {
        gui::Gui::Scope scope(g(), std::uint64_t(i));
        if(practiceSetup==FirstBarSetup::Draw && tools[i].tool==RollTool::Draw)
            guideMark("roll-first",{x,y,h,h});
        if(guide_.open && guide_.wanted=="roll-slide" && !guide_.observed &&
           rollTool_!=RollTool::Draw && tools[i].tool==RollTool::Draw){
            guideMark("roll-slide",{x,y,h,h});
            guide_.prompt="Click the pencil to draw notes.";
        }
        if((lesson==RollCue::Draw && tools[i].tool==RollTool::Draw) ||
           (lesson==RollCue::Select && tools[i].tool==RollTool::Select))
            guideRollCue(lesson,{x,y,h,h});
        if(g().iconButton("tool", tools[i].icon, {x, y, h, h}, rollTool_ == tools[i].tool, L(tools[i].hint)))rollTool_ = tools[i].tool;
        x += h + 1;
    }
    x += 6;
    g().separator({x, y, 1, h}, true);
    x += 7;
    // ----- snap
    const Rect timeSnapControl{x, y, h, h};
    if(!document_.timeSnap)guideMark("roll-grid-size",timeSnapControl);
    if(practiceSetup==FirstBarSetup::TimeSnap)guideMark("roll-first",timeSnapControl);
    if(g().iconButton("time-snap", Icon::Magnet, timeSnapControl, document_.timeSnap, L("Time snap (Alt bypasses)")))document_.timeSnap = !document_.timeSnap;
    if(g().controlResetMenu("time-snap", timeSnapControl))document_.timeSnap = true;
    x += h + 2;
    {
        const auto gridWidth=timeGridWidth();
        timeGridControl({x,y,gridWidth,h});
        if(document_.timeSnap)guideMark("roll-grid-size", {x,y,gridWidth,h});
        if(practiceSetup==FirstBarSetup::Grid)guideMark("roll-first",{x,y,gridWidth,h});
        x+=gridWidth+4;
    }
    const auto pitchSnapToggle = [&] {
        bool &pitchSnap = rollPitchSnap();
        const Rect pitchSnapControl{x, y, 92, h};
        if(!pitchSnap && lesson==RollCue::None)guideMark("roll-snap",pitchSnapControl);
        if(practiceSetup==FirstBarSetup::PitchSnap)guideMark("roll-first",pitchSnapControl);
        g().toggle(L("Pitch snap"), pitchSnapControl, pitchSnap, true, L("Snap pitch to the tuning grid (Alt bypasses)"));
        if(g().controlResetMenu("pitch-snap", pitchSnapControl))pitchSnap = false;
        x += 98;
    };
    if (!narrow) pitchSnapToggle();
    const auto slideModeToggle = [&] {
        if(lesson==RollCue::SlideOff)guideRollCue(lesson,{x,y,slideModeWidth,h});
        if(!rollSlideMode_)guideMark("roll-slide", {x,y,slideModeWidth,h});
        if(practiceSetup==FirstBarSetup::Slide)guideMark("roll-first",{x,y,slideModeWidth,h});
        if (g().toggle(L("Slide mode"), {x, y, slideModeWidth, h}, rollSlideMode_, true,
                       L("Click a note's slide handle to start connecting."))) {
            rollSlideSource_.clear();
            if(rollSlideMode_) {
                rollPitchLinkMode_=false;
                rollPitchLinkGesture_={};
                rollPitchLinkEditor_={};
            }
            g().requestRedraw();
        }
        x += slideModeWidth + 6;
    };

    const auto pitchModeToggles=[&] {
        slideModeToggle();
        if(lesson==RollCue::LinkOff)guideRollCue(lesson,{x,y,pitchLinkWidth-28.f,h});
        if(guide_.open && (guide_.wanted=="roll-link" || (guide_.linkGestureLesson() && !manualLinkMode())))
            guideMark(guide_.wanted,linkSnap_.settings.adaptiveMode?
                      Rect{x+pitchLinkWidth-27.f,y,27.f,h}:Rect{x,y,pitchLinkWidth-28.f,h});
        if(practiceSetup==FirstBarSetup::Link)guideMark("roll-first",{x,y,pitchLinkWidth-28.f,h});
        guideMark("roll-gear", {x+pitchLinkWidth-27.f,y,27.f,h});
        guideMark("roll-adaptive",{x,y,pitchLinkWidth-28.f,h});
        if(g().toggle(linkTitle,{x,y,pitchLinkWidth-28.f,h},rollPitchLinkMode_,!rollEditorActive(),
                      linkSnap_.settings.adaptiveMode?L("Select notes to preview adaptive tuning."):
                      L("Click or drag either end of a note to link it."))) {
            rollPitchLinkGesture_={};
            if(rollPitchLinkMode_) {
                rollSlideMode_=false;
                rollSlideSource_.clear();
            }
            g().requestRedraw();
        }
        linkSnapSettings({x+pitchLinkWidth-27.f,y,27.f,h});
        x+=pitchLinkWidth+6;
    };
    const bool slideModeOnFirstRow = !compact || (!narrow && room(slideModeWidth + pitchLinkWidth + toolbarRightSpace));
    if (slideModeOnFirstRow) pitchModeToggles();
    g().separator({x, y, 1, h}, true);
    x += 7;
    // ----- pattern and channel
    if (compact) {
        if (narrow) {
            x=strip.x+6;
            y=strip.y+68;
            pitchSnapToggle();
            pitchModeToggles();
        }
        x=strip.x+6;
        y=strip.y+36;
        toolbarRightSpace=44.f;
        if (!narrow && !slideModeOnFirstRow) pitchModeToggles();
    }
    const auto wheelChoice=[&](Rect box,std::size_t current,std::size_t count,bool patterns) {
        if(!g().wheel().y || g().popupOpen() || g().anyActive() || !g().hoverable(box))return current;
        const bool previous=g().wheel().y>0;
        g().consumeWheel();
        for(auto i=current;previous?i>0:i+1<count;){
            if(previous)--i;else ++i;
            if(patterns && document_.patterns[i].arrangementOnly)continue;
            g().requestRedraw();
            return i;
        }
        return current;
    };
    if(room(130 + toolbarRightSpace)) {
        const Rect box{x,y,124,h};
        if(guide_.open && guide_.wanted=="roll-selectors"){
            const bool both=room(128 + 150 + toolbarRightSpace);
            if(!both)guide_.prompt="This box selects the pattern. Read the instrument name at the end of the piano roll title. Widen the window to show its selector.";
            const Rect selectors{x,y,both?274.f:box.w,h};
            guideMark("roll-selectors",selectors);
            if(g().hoverable(selectors) && !g().down())guide_.observed=true;
        }
        if(lesson==RollCue::PickPattern)guideRollCue(lesson,box);
        const bool practicePicker=guide_.open && (guide_.wanted=="roll-practice" || guide_.wanted=="roll-fifths");
        if(practicePicker)guideMark(guide_.wanted,box);
        if(const auto i=wheelChoice(box,patternIndex_,document_.patterns.size(),true);i!=patternIndex_){
            patternIndex_=i;selected_.clear();noteSelection_.clear();
        }
        if(g().beginCombo("pattern", box, document_.patterns[patternIndex_].name, 200, true, L("Pattern"))) {
            for(std::size_t i = 0; i < document_.patterns.size(); ++i) {
                if(document_.patterns[i].arrangementOnly && i != patternIndex_)continue;
                gui::Gui::Scope scope(g(), document_.patterns[i].id);
                const auto row=g().menuRow(22);
                const bool inspect=guide_.wanted=="roll-fifths";
                const bool guided=practicePicker && document_.patterns[i].id==(inspect?examples::chainId:examples::practiceId);
                if(g().selectable(document_.patterns[i].name, row, i == patternIndex_, true, Icon::PianoRoll)) {
                    patternIndex_ = i;selected_.clear();noteSelection_.clear();
                    if(guided){
                        firstBeat_=0;
                        if(inspect)fitRollOnOpen_=document_.patterns[i].id;
                        else beatWidth_=100.f;
                    }
                    g().closePopup();
                } else if(guided)guidePopupCue(row,inspect?"Click Pythagorean Fifths in the list.":"Click Practice in the list.");
            }
            g().endCombo();
        }
        x += 128;
    }
    if(room(150 + toolbarRightSpace)) {
        const Rect box{x, y, 146, h};
        if(const auto i=wheelChoice(box,channelIndex_,document_.channels.size(),false);i!=channelIndex_)
            selectChannel(i);
        if(g().beginCombo("channel", box, document_.channels[channelIndex_].name, 220, true, L("Instrument track"))) {
            for(std::size_t i = 0; i < document_.channels.size(); ++i) {
                gui::Gui::Scope scope(g(), std::uint64_t(i));
                if(g().selectable(document_.channels[i].name, g().menuRow(22), i == channelIndex_)) {
                    selectChannel(i);
                    g().closePopup();
                }
            }
            g().endCombo();
        }
        rollInstrumentDropRect_ = box.intersect(content);
        std::string midiFile;
        if(g().dropTarget(rollInstrumentDropRect_, "midi-file", &midiFile))
            beginMidiImport(pathFromUtf8(midiFile), channelIndex_, true);
        if(assetDropTarget(box,channelIndex_)){g().endWindow();return;}
        x += 152;
    }
    // ----- note operations
    struct Action {const char *key;Icon icon;const char *hint;int id;bool enabled;};
    const Action actions[] = {
        {"reset-roll-view", Icon::Home, "Restore default view", 11, true},
        {"transpose", Icon::Transpose, "Transpose selected", 1, true},
        {"velocity", Icon::Velocity, "Adjust selected velocity", 2, true},
        {"time", Icon::TimeStretch, "Transform selected time", 3, true},
        {"repeat", Icon::Duplicate, "Ctrl+D: repeat current-track selection after its end; exact timing and pitch are preserved.", 4, true},
        {"expression", Icon::Expression, "Note expression curves", 5, selectedNote() != nullptr},
        {"midi-events", Icon::Midi, "MIDI event editor", 9, true},
        {"inspector", Icon::Info, "Note properties", 6, true},
        {"tuning", Icon::Tuning, "Tuning", 7, true},
        {"convert-tuning", Icon::ConvertTuning, "Convert note tuning", 10,
         std::ranges::any_of(document_.patterns[patternIndex_].notes, [&](const Note &note) {
             return note.channelId == channel.id;
         })},
    };
    bool convertTuning = false;
    const auto invokeAction=[&](int action){
        switch(action){
        case 1: transposeSemitones_=0;transposeCents_=0;showPanel("transpose",transposeOpen_);break;
        case 2: velocityAdjustMode_=0;velocityAdjustPercent_=75;showPanel("velocity",velocityAdjustOpen_);break;
        case 3: showPanel("note-time",noteTimeOpen_);break;
        case 4: duplicateSelectedNotes();break;
        case 5: showPanel("expression",expressionEditorOpen_);break;
        case 6: togglePanel("note-inspector",noteInspectorOpen_);break;
        case 7: togglePanel("tuning",tuningOpen_);break;
        case 9: togglePanel("midi-events",midiEventsOpen_);break;
        case 10: convertTuning = true;break;
        case 11:
            firstBeat_=0;
            beatWidth_=100;
            lowMidi_=59.5f;
            rollDrumChannel_.clear();
            highMidi_=lowMidi_+rollDefaultPitchSpan;
            rollPanSpeed_={};
            g().requestRedraw();
            break;
        }
    };
    if(room(12 + toolbarRightSpace)) {g().separator({x, y, 1, h}, true);x += 7;}
    for(const auto &action : actions) {
        if(!room(h + toolbarRightSpace))break;
        const bool on = (action.id == 6 && noteInspectorOpen_) || (action.id == 7 && tuningOpen_) || (action.id == 9 && midiEventsOpen_);
        if(g().iconButton(action.key, action.icon, {x, y, h, h}, on, L(action.hint), action.enabled)) {
            invokeAction(action.id);
        }
        x += h + 1;
    }
    // ----- view menu (always at the right edge)
    const Rect menuButton{strip.right() - 6 - h, strip.y+4, h, h};
    guideMark("roll-menu",menuButton);
    const Rect paletteButton{menuButton.x - (compact ? 8.f : 36.f), menuButton.y + (compact ? 32.f : 0.f), 32, h};
    const Rect moreButton{menuButton.x-(compact?62.f:94.f),menuButton.y,54,h};
    if(lesson==RollCue::More)guideRollCue(lesson,moreButton);
    if(lesson==RollCue::Palette)guideRollCue(lesson,paletteButton);
    const Rect aboutButton{moreButton.x-h-4,menuButton.y,h,h};
    editorAbout(g(),aboutButton,true,language_);
    pianoToolsMenu(moreButton);
    if(g().beginCombo("note-color", paletteButton, {}, 230, true, L("Note color"))) {
        const auto ids = effectiveNoteSelection();
        auto &part = document_.patterns[patternIndex_];
        auto &notes = part.notes;
        const bool links=manualLinkMode() && !rollLinks_.slides && rollLinks_.pattern==part.id &&
            rollLinks_.channel==channel.id && !rollLinks_.selected.empty();
        const auto selectedHere = [&](const Note &note) {
            return note.channelId == channel.id && ids.contains(note.id);
        };
        const bool hasSelection = links || (!ids.empty() && std::ranges::any_of(notes, selectedHere));
        const auto needsColor = [&](const Note &note) {
            if(links)return note.channelId==channel.id && std::ranges::any_of(note.pitchLinks,[&](const PitchLink &link){
                return rollLinks_.contains(link.source,note.id) && link.arrowColor!=linkSwatch(rollNoteColor_);
            });
            return selectedHere(note) && note.noteColor != rollNoteColor_;
        };
        const auto applyColor = [&](unsigned color) {
            rollNoteColor_ = color;
            if(!hasSelection || std::ranges::none_of(notes, needsColor))return;
            auto before = document_;
            for(auto &note : notes)if(needsColor(note)) {
                if(!links)note.noteColor = color;
                else for(auto &link:note.pitchLinks)
                    if(rollLinks_.contains(link.source,note.id))link.arrowColor=linkSwatch(color);
            }
            if(lesson==RollCue::Palette && !links)guide_.observed=true;
            changed(std::move(before), true);
        };
        g().menuLabel(L(links ? "Color for selected pitch links" : hasSelection ? "Color for selected notes" : "Color for new notes"));
        constexpr unsigned columns = 4;
        for(unsigned first = 1; first <= Note::colorCount; first += columns) {
            const Rect row = g().menuRow(24);
            const float width = row.w / float(columns);
            for(unsigned column = 0; column < columns; ++column) {
                const unsigned index = first + column;
                const Rect cell{row.x + width * float(column) + 2, row.y + 2, width - 4, row.h - 4};
                const auto pick = g().behavior(g().id(std::uint64_t(index)), cell);
                const Rgba color = noteColor(index, t);
                g().dl().roundFill(cell, 2, pick.hovered ? gui::lighten(color, .18f) : color);
                g().dl().roundStroke(cell, 2, index == rollNoteColor_ ? t.textBright : t.border, index == rollNoteColor_ ? 2.f : 1.f);
                g().label(cell, std::to_string(index), t.noteText, t.smallFont, gui::Align::Center);
                if(lesson==RollCue::Palette && index==guide_.suggestedColor)guideRollCue(RollCue::Swatch,cell);
                if(pick.hovered && hasSelection)g().hint(L(links?"Right-click to choose without recoloring links":"Right-click to choose a color without recoloring notes"));
                if(pick.clicked || pick.rightClicked) {
                    if(pick.rightClicked)rollNoteColor_ = index;
                    else applyColor(index);
                    g().closePopup();
                }
            }
        }
        if(g().menuItem(L(links?"Theme link color":"Theme note color"), {}, rollNoteColor_ == 0))applyColor(0);
        g().menuSeparator();
        if(g().menuItem(L("Select by color"), "Shift+C"))selectRollByColor();
        if(g().menuItem(L(links?"Apply color to selected links":"Apply color to selected notes"), {}, false, hasSelection && std::ranges::any_of(notes, needsColor)))
            applyColor(rollNoteColor_);
        g().endCombo();
    }
    const Rect swatch{paletteButton.x + 4, paletteButton.y + 5, 11, paletteButton.h - 10};
    g().dl().roundFill(swatch, 2, noteColor(rollNoteColor_, t));
    g().dl().roundStroke(swatch, 2, t.border);
    if(g().iconButton("view", Icon::Menu, menuButton, g().isPopupOpen("roll-view"), L("View and selection")))g().togglePopup("roll-view");
    if(g().beginPopup("roll-view", menuButton, 290, 0, gui::Side::Below)) {
        if(g().beginMenu(L("Note operations"),true,340)){
            for(const auto &action:actions)if(g().menuItem(L(action.id==4?"Repeat selection":action.hint),{},false,action.enabled,action.icon))invokeAction(action.id);
            g().endMenu();
        }
        g().menuSeparator();
        auto &notes = document_.patterns[patternIndex_].notes;
        auto selectWhere = [&](auto predicate) {
            noteSelection_.clear();
            for(const auto &note : notes)
                if(note.channelId == channel.id && predicate(note))noteSelection_.insert(note.id);
            selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        };
        g().menuLabel(L("Selection"));
        if(g().menuItem(L("Select current track"), "Ctrl+A"))selectWhere([](const Note &) {return true;});
        if(g().menuItem(L("Select by color"), "Shift+C"))selectRollByColor();
        if(g().menuItem(L("Invert current track"), "Shift+I")) {
            const auto old = effectiveNoteSelection();
            selectWhere([&](const Note &note) {return !old.contains(note.id);});
        }
        if(g().menuItem(L("Clear selection"), "Esc")) {noteSelection_.clear();selected_.clear();rollLinks_={};}
        const bool hasAuditionRange = rollTimeRange_ && rollTimeRange_->patternId == document_.patterns[patternIndex_].id;
        if (g().menuItem(L("Play audition range"), {}, false, hasAuditionRange)) {
            try { playRollRange(*rollTimeRange_, true); }
            catch (const std::exception &e) { status_ = e.what(); }
        }
        if(g().menuItem(L("Clear roll loop range"), {}, false, rollTimeRange_.has_value())) {
            if (rollPreview_ && !rollPreview_->wholePattern) stop();
            rollTimeRange_.reset();
        }
        g().menuSeparator();
        g().menuLabel(L("View"));
        noteLabelMenuItems();
        if(g().beginMenu(L("Pitch link view"))) {
            for(auto view:{LinkView::Classic,LinkView::Adaptive,LinkView::Elbows}){
                if(g().menuItem(view==LinkView::Classic?L("Classic arrows"):view==LinkView::Elbows?L("Force elbows"):L("Adaptive connectors"),{},currentLinkView()==view)){
                    currentLinkView()=view;
                    savePreferences();
                    g().requestRedraw();
                }
            }
            g().endMenu();
        }
        if(g().menuItem(L("Pitch link arrows in labels"),{},currentLabelArrows())) {
            currentLabelArrows()=!currentLabelArrows();
            savePreferences();
            g().requestRedraw();
        }
        if(g().menuItem(L("Harmonics"), {}, harmonics_))harmonics_ = !harmonics_;
        keyboardConfigMenu();
        if (extensions_) extensions_->drawMenu(g(), "roll.editors");
        {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Root Hz"), t.menuText);
            g().number("harmonic-root", {row.x + 150, row.y + 2, row.w - 158, 22}, harmonicRoot_, .01, 20000, .1, "%.2f", harmonics_, {}, {110});
        }
        {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Beat width"), t.menuText);
            timeZoomSlider(g(), "beat-width", {row.x + 150, row.y + 4, row.w - 158, 18},
                           beatWidth_, rollMinBeatWidth, rollMaxBeatWidth, 100);
        }
        {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Vertical zoom"), t.menuText);
            constexpr float defaultSpan=rollDefaultPitchSpan, maxSpan=rollMaxPitchSpan;
            const auto &pattern=document_.patterns[patternIndex_];
            const auto markers=rollMarkers(document_,pattern.id,channel.id,clipSelection_,playbackBeat());
            const float minSpan=rollMinimumPitchSpan(document_,patternTuningGrid(document_,pattern),markers);
            float zoom=100*defaultSpan/std::clamp(highMidi_-lowMidi_,minSpan,maxSpan);
            if(g().slider("pitch-zoom", {row.x + 150, row.y + 4, row.w - 158, 18},
                          zoom, 100*defaultSpan/maxSpan, 100*defaultSpan/minSpan, "%.0f%%", true, {100})){
                const float span=std::clamp(100*defaultSpan/zoom,minSpan,maxSpan);
                lowMidi_=rollPitchStart((highMidi_ + lowMidi_ - span) * .5f, span, channel,base_);
                highMidi_=lowMidi_+span;
                g().requestRedraw();
            }
        }
        const auto editedClip = std::find_if(document_.clips.begin(), document_.clips.end(), [&](const auto &c) {return c.patternId == document_.patterns[patternIndex_].id;});
        if(editedClip != document_.clips.end()) {
            const Rect row = g().menuRow(26);
            g().label({row.x + 26, row.y, 120, row.h}, L("Clip beats"), t.menuText);
            double length = editedClip->length.value();
            if(g().number("clip-beats", {row.x + 150, row.y + 2, row.w - 158, 22}, length, .25, 100000, .25, "%.2f"))editedClip->length = Beat::fromDouble(length);
        }
        g().menuSeparator();
        g().menuLabel(L("Roll edit shortcuts"));
        g().menuLabel(L("Ctrl+C copy | Ctrl+X cut | Ctrl+V paste | Ctrl+D repeat"));
        g().menuLabel(L("Ctrl+Shift+V paste at playback cursor"));
        g().menuLabel(L("Home: return cursor and view to start"));
        g().menuLabel(L("End: stop and locate arrangement end"));
        g().menuLabel(L("Shift+Up/Down tuning step | Ctrl+Up/Down octave"));
        g().menuLabel(L("Z zoom to notes | Y play selected notes"));
        g().menuLabel(L("Ctrl + wheel: horizontal zoom"));
        g().menuLabel(L("Alt + wheel: vertical zoom"));
        g().menuLabel(L("Shift + wheel: scroll the timeline"));
        g().menuLabel(L("Middle-drag the note grid: pan"));
        g().menuLabel(L("Middle-drag the keys: vertical zoom"));
        g().menuLabel(L("Middle-drag the ruler: horizontal zoom"));
        g().menuLabel(L("Right-click a key to edit its instrument label."));
        g().endPopup();
    }
    const float positionWidth=72.f;
    const float positionLeft=aboutButton.x-positionWidth-6.f;
    if(!compact && positionLeft>x) {
        const auto meter = meterAt(document_, seekBeat_);
        char info[64];
        std::snprintf(info, sizeof(info), "%d/%d  |  %.2f", meter.numerator, meter.denominator, seekBeat_);
        g().label({positionLeft,y,positionWidth,h},info,t.textDim,t.smallFont,gui::Align::Right);
    }
    if(rollEditorActive())extensionRollEditor(content.cutTop(toolbarHeight));
    else {
        if(rollEditorAuditionUntil_>0.) {keyboardOff();rollEditorAuditionUntil_=0.;}
        rollEditor(content.cutTop(toolbarHeight));
    }
    g().endWindow();
    if (convertTuning) convertRollNoteTuning();
}

void AppShell::convertRollNoteTuning() {
    const auto &pattern = document_.patterns[patternIndex_];
    const auto &channelId = document_.channels[channelIndex_].id;
    const auto selection = effectiveNoteSelection();
    const auto cursor = playbackBeat();
    const double reference = document_.referenceHz;
    const auto includesNote = [&](const Note &note) {
        return note.channelId == channelId && (selection.empty() || selection.contains(note.id));
    };
    try {
        const auto markers = rollPitchSnapMarkers(document_, pattern, channelId, clipSelection_, cursor);
        const auto *patternGrid = patternTuningGrid(document_,pattern);
        std::unordered_map<const Marker *, TuningSnapGrid> snapGrids;

        struct FamilyChange {
            std::vector<Marker> previousMarkers;
            std::array<double, 12> from, to;
            unsigned scaleMask;
            double rootCents;
        };
        std::unordered_map<const Marker *, std::optional<FamilyChange>> familyChanges;
        const auto chromaticDegrees = [](const Marker &marker) {
            std::array<double, 12> result{};
            const auto grid = markerTemperamentGrid(marker);
            if (grid.scale.mode == "edo") {
                for (std::size_t degree = 0; degree < result.size(); ++degree)
                    result[degree] = 100. * degree;
            } else {
                const auto cents = scaleCents(grid.scale);
                std::copy_n(cents.begin(), result.size(), result.begin());
            }
            return result;
        };
        const auto previousFamilyChange = [&](const Marker &target) -> std::optional<FamilyChange> {
            const auto *family = findMarkerScale(target.scaleId);
            if (!family) return {};
            const auto snapshots = history_.undoSnapshots();
            // Use the last distinct temperament of the same marker. A change
            // in tonic or offset ends the search and uses nearest-pitch conversion.
            for (auto state = std::ranges::rbegin(snapshots); state != std::ranges::rend(snapshots); ++state) {
                const auto source = std::ranges::find(state->markers, target.id, &Marker::id);
                if (source == state->markers.end() || source->scaleId != target.scaleId ||
                    source->scaleRoot != target.scaleRoot || source->scaleRootOctave != target.scaleRootOctave ||
                    source->scaleRootOffsetCents != target.scaleRootOffsetCents ||
                    state->referenceHz != reference)
                    return {};
                if (source->scaleTemperament == target.scaleTemperament) continue;
                const auto oldPattern = std::ranges::find(state->patterns, pattern.id, &Pattern::id);
                if (oldPattern == state->patterns.end()) return {};
                return FamilyChange{
                    rollPitchSnapMarkers(*state, *oldPattern, channelId, clipSelection_, cursor),
                    chromaticDegrees(*source), chromaticDegrees(target), family->pitchClasses,
                    markerTemperamentGrid(target).scale.rootCents};
            }
            return {};
        };
        const auto mapDegree = [&](const Marker *marker, double beat, double hz) -> std::optional<double> {
            if (!marker) return {};
            const auto [entry, inserted] = familyChanges.try_emplace(marker);
            if (inserted) entry->second = previousFamilyChange(*marker);
            if (!entry->second) return {};
            const auto &change = *entry->second;
            const auto *source = rollPitchSnapMarkerAt(change.previousMarkers, beat);
            if (!source || source->id != marker->id) return {};
            const double cents = hzToCents(hz, reference) - change.rootCents;
            for (std::size_t degree = 0; degree < change.from.size(); ++degree) {
                if ((source->scaleSnap || source->scaleFold || marker->scaleSnap || marker->scaleFold) &&
                    !(change.scaleMask & (1u << degree))) continue;
                const double octave = std::round((cents - change.from[degree]) / 1200.);
                if (std::abs(cents - change.from[degree] - octave * 1200.) < .01)
                    return reference * std::exp2((change.rootCents + octave * 1200. + change.to[degree]) / 1200.);
            }
            return {};
        };

        auto next = document_;
        bool converted = false;
        for (auto &note : next.patterns[patternIndex_].notes) {
            if (!includesNote(note)) continue;
            const auto *marker = rollPitchSnapMarkerAt(markers, note.start.value());
            const double hz = note.pitch.hz(reference);
            auto target = mapDegree(marker, note.start.value(), hz);
            if (!target) {
                const auto *grid = marker ? &*marker->scaleGrid : patternGrid;
                const auto snap = snapGrids.try_emplace(marker, document_, grid).first;
                target = snap->second.nearest(hz);
            }
            if (std::abs(hzToCents(*target, hz)) < 1e-7) continue;
            note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? *target : std::log2(*target / reference);
            note.pitch.exactRatio.reset();
            converted = true;
        }
        if (!converted) {
            status_ = L("Notes already match the tuning grid.");
            return;
        }
        validate(next);
        auto before = std::exchange(document_, std::move(next));
        changed(std::move(before));
        status_ = L("Tuning applied. Ctrl+Z restores the notes.");
        g().requestRedraw();
    } catch (const std::exception &error) {
        status_ = L(error.what());
    }
}

void AppShell::rollKeyLabelPanel() {
    if (!rollWin_.open) rollKeyLabelFeedback_.reset();
    if (!rollKeyLabelDraft_) return;
    auto &draft = *rollKeyLabelDraft_;
    const auto channel = std::ranges::find(document_.channels, draft.channelId, &Channel::id);
    if (!rollWin_.open || channel == document_.channels.end() || pendingProjectPopup_) {
        rollKeyLabelDraft_.reset();
        return;
    }
    bool open = true, apply = false, clear = false;
    const float progress = std::clamp(float((g().time() - draft.openedAt) / .14), 0.f, 1.f);
    const float shade = progress * progress * (3.f - 2.f * progress);
    if (progress < 1.f) g().requestRedraw(1. / 60);
    const auto *hideLabel = L("Hide original note name");
    const auto *clearLabel = L("Clear key label");
    const auto *applyLabel = L("Apply");
    const auto *cancelLabel = L("Cancel");
    const auto textWidth = [&](std::string_view label) {
        return std::ceil(g().font().measure(label, g().theme().fontSize));
    };
    const float applyWidth = std::max(88.f, textWidth(applyLabel) + 18);
    const float cancelWidth = std::max(78.f, textWidth(cancelLabel) + 18);
    const bool hasLabel=draft.tunedPitch?channel->tunedKeyLabels.contains(*draft.tunedPitch):channel->keyLabels.contains(draft.key);
    const float clearWidth = hasLabel ? std::max(124.f, textWidth(clearLabel) + 18) : 0.f;
    const float footerGap = 6;
    const float dialogWidth = std::max(420.f, textWidth(hideLabel) + 24 + applyWidth + cancelWidth +
        clearWidth + (hasLabel ? 3 : 2) * footerGap + 26);
    if (g().beginModal("roll-key-label", L("Instrument key label"), dialogWidth, 150, &open, .76f * shade)) {
        const auto content = g().windowContent().shrink(12);
        const auto pitch=draft.pitchName.empty()?std::string(pitchClassName(draft.key,flatNames_))+
            std::to_string(draft.key/12-1):draft.pitchName;
        g().label(content.takeTop(20), channel->name + " / " + pitch);
        constexpr float labelColumnWidth = 78;
        const auto controls = content.cutLeft(labelColumnWidth);
        const auto nameRow = content.cutTop(24).takeTop(24);
        g().label(nameRow.takeLeft(labelColumnWidth - 8), L("Name"));
        if (draft.focus) {
            g().focusSelectAll(g().id("label"));
            draft.focus = false;
        }
        const bool enter = g().keyDownAny(Key::Enter) && !g().ctrl() && !g().alt();
        const bool finished = g().textField("label", controls.cutTop(24).takeTop(24), draft.label, {}, open, true);
        const bool valid = draft.label.empty() || Channel::validKeyLabel(draft.label);
        if (!valid)
            g().label(controls.cutTop(53).takeTop(18), L("Use one line, up to 256 bytes."), g().theme().red);
        gui::Row buttons(content.takeBottom(24), footerGap);
        if (g().button(cancelLabel, buttons.fromRight(cancelWidth))) open = false;
        apply = open && (g().button(applyLabel, buttons.fromRight(applyWidth), gui::ButtonStyle::Accent, valid) ||
                         (valid && enter && finished));
        if (hasLabel)
            clear = open && g().button(clearLabel, buttons.fromRight(clearWidth));
        g().checkbox(hideLabel, buttons.rest(), draft.hidePitchName);
    }
    g().endModal();
    if (apply || clear) {
        const auto before = document_;
        const auto assign=[&](auto &labels,auto key) {
            if(clear || (draft.label.empty() && !draft.hidePitchName))labels.erase(key);
            else labels.insert_or_assign(key,InstrumentKeyLabel{std::move(draft.label),draft.hidePitchName});
        };
        if(draft.tunedPitch)assign(channel->tunedKeyLabels,*draft.tunedPitch);
        else assign(channel->keyLabels,draft.key);
        changed(before);
    }
    if (!open || apply || clear) {
        rollKeyLabelDraft_.reset();
        g().requestRedraw();
    }
}

void AppShell::zoomRollTime(float beatWidth,double anchor,double offset) {
    beatWidth_=std::clamp(beatWidth,rollMinBeatWidth,rollMaxBeatWidth);
    firstBeat_=float(std::max(0.,anchor-offset/beatWidth_));
}

void AppShell::zoomRollPitch(float span,double anchor,double fraction,float minPitchSpan) {
    span=std::clamp(span,minPitchSpan,rollMaxPitchSpan);
    lowMidi_=rollPitchStart(float(anchor-(1-fraction)*span),span, document_.channels[channelIndex_],base_);
    highMidi_=lowMidi_+span;
}

gui::Vec2 AppShell::updateRollViewDrag(Rect grid,bool overEditor,bool overKeys,bool overRuler,
                                     float minPitchSpan,bool canStart) {
    // Capture the axis where the drag starts and keep it through mouse release.
    auto &ui=g();
    const auto mouse=ui.mouse();
    const float width=grid.w,height=grid.h;
    using ViewDrag = EditorViewDrag::Kind;
    if(ui.focusLost() || ui.modalOpen()) {
        rollViewDrag_.reset();
        rollPanSpeed_={};
        rollArrowSpeed_={};
        return {};
    }
    const auto panDt=std::clamp(float(ui.time()-rollDragScrollTime_),0.f,.05f);
    const bool wheelPan=ui.wheel().x!=0 || ui.wheel().y!=0;
    if(ui.pressed(0) || ui.pressed(1) || ui.pressed(2) || wheelPan || ui.popupOpen())
        rollPanSpeed_={};
    const auto panRoll=[&](gui::Vec2 delta) {
        firstBeat_=std::max(0.f,firstBeat_-delta.x/beatWidth_);
        const float span=highMidi_-lowMidi_;
        const float desired=lowMidi_+delta.y/height*span;
        lowMidi_=rollPitchStart(desired,span, document_.channels[channelIndex_],base_);
        highMidi_=lowMidi_+span;
        if(lowMidi_!=desired)rollPanSpeed_.y=0;
        if(firstBeat_==0 && delta.x>0)rollPanSpeed_.x=0;
    };
    const auto arrowPan = editorArrowPan(ui, rollArrowSpeed_, panDt, overEditor && !rollViewDrag_);
    if (arrowPan.x || arrowPan.y) {
        rollPanSpeed_ = {};
        panRoll({-arrowPan.x, -arrowPan.y});
    }
    if (rollViewDrag_) {
        const auto delta = ui.mouseDelta();
        const auto &drag = *rollViewDrag_;
        switch (drag.kind) {
        case ViewDrag::VerticalZoom:
            if (delta.y != 0)
                zoomRollPitch((highMidi_ - lowMidi_) * std::exp2(delta.y / 144.f), drag.anchor, drag.fraction, minPitchSpan);
            break;
        case ViewDrag::HorizontalZoom:
            if (delta.x != 0)
                zoomRollTime(beatWidth_ * std::exp2(delta.x / 144.f), drag.anchor, drag.fraction * width);
            break;
        case ViewDrag::Pan: {
            const bool releases=!ui.down(drag.button);
            rollPanSpeed_.x=editorPanSpeed(rollPanSpeed_.x,delta.x,panDt,releases);
            rollPanSpeed_.y=editorPanSpeed(rollPanSpeed_.y,delta.y,panDt,releases);
            panRoll(delta);
            break;
        }
        }
        if (drag.kind != ViewDrag::Pan) ui.consumeWheel();
        if (!ui.down(drag.button)) rollViewDrag_.reset();
        ui.requestRedraw();
    } else if (canStart && !ui.anyActive() && rollRangeButton_ < 0 && !rollPlacement_ && !ui.popupOpen()) {
        if(rollPanSpeed_.x!=0 || rollPanSpeed_.y!=0) {
            panRoll({editorCoast(rollPanSpeed_.x,panDt),editorCoast(rollPanSpeed_.y,panDt)});
            ui.requestRedraw(1./60);
        }
        if (overEditor && ui.pressed(2) && ui.down(2)) {
            if (overKeys) {
                const double fraction = std::clamp(double(mouse.y - grid.y) / height, 0., 1.);
                rollViewDrag_ = EditorViewDrag{ViewDrag::VerticalZoom, 2, highMidi_ - fraction * (highMidi_ - lowMidi_), fraction};
            } else if (overRuler) {
                const double offset = std::clamp(mouse.x - grid.x, 0.f, width);
                rollViewDrag_ = EditorViewDrag{ViewDrag::HorizontalZoom, 2, firstBeat_ + offset / beatWidth_, offset / width};
                if (playbackScroll_ == PlaybackScroll::Continuous)
                    rollScrollAnchor_ = float(rollViewDrag_->fraction);
            } else {
                rollViewDrag_ = EditorViewDrag{ViewDrag::Pan, 2};
            }
            if (rollViewDrag_->kind != ViewDrag::Pan) ui.consumeWheel();
        } else if (ui.hoverable(grid) && ui.pressed(1) && ui.down(1) &&
                   ui.shift() && !(ui.mods() & gui::ModRightShift) && !ui.alt() && !ui.ctrl()) {
            rollViewDrag_ = EditorViewDrag{ViewDrag::Pan, 1};
        }
    }
    return arrowPan;
}

AppShell::RollPitchRange AppShell::rollPitchRange(bool drums) const {
    const double reference=drums?440.:document_.referenceHz;
    const double first=drums?0.:rollLowestKey;
    return {reference*std::exp2((first-69.)/12.),reference*std::exp2((rollHighestKey-69.)/12.)};
}

bool AppShell::RollPitchRange::contains(double hz) const {
    // Allow roundoff at the exact end keys, including relative pitches converted back to Hz.
    return hz>=low*(1.-1e-12) && hz<=high*(1.+1e-12);
}

void AppShell::RollPitchRange::check(double hz) const {
    if(!contains(hz))throw std::invalid_argument("Pitch outside the piano roll. Choose a smaller interval.");
}

void AppShell::restoreRollPitch(RollPitchRange range,Pattern &pattern,const Note &target,const PitchLink &link) {
    const auto source=std::ranges::find(pattern.notes,link.source,&Note::id);
    if(source==pattern.notes.end())return;
    auto exact=resolvedInterval(link);
    exact.cents=link.nominal?link.nominal->mappedCents:0.;
    range.check(pitchLinkedFrequency(source->pitch.hz(document_.referenceHz),exact));
    if(restoreLinkedPitch(pattern,target.id,link.source,document_.referenceHz))
        rollRevealPitch_=target.id;
}

void AppShell::scrollRollView(Rect grid,float minPitchSpan) {
    auto &ui=g();
    const auto mouse=ui.mouse();
    const auto delta=ui.wheel();
    if(delta.y != 0) {
        const float wheel = delta.y;
        if(ui.ctrl()) {
            const double offset=std::clamp(mouse.x-grid.x,0.f,grid.w);
            const double anchor = firstBeat_ + offset / beatWidth_;
            zoomRollTime(beatWidth_ * float(std::pow(1.12, wheel)), anchor, offset);
        } else if(ui.alt()) {
            const double ratio=std::clamp(double(mouse.y-grid.y)/grid.h,0.,1.);
            const double span=highMidi_-lowMidi_;
            const double anchor=highMidi_-ratio*span;
            zoomRollPitch(float(span * std::pow(1.15, -wheel)), anchor, ratio, minPitchSpan);
        } else if(ui.shift()) {
            firstBeat_=std::max(0.f,firstBeat_-wheel*160.f/beatWidth_);
        } else {
            const float span = highMidi_ - lowMidi_;
            lowMidi_ = rollPitchStart(lowMidi_ + wheel * std::min(3.f,span*.18f), span, document_.channels[channelIndex_],base_);
            highMidi_ = lowMidi_ + span;
        }
    }
    if(delta.x != 0)
        firstBeat_=std::max(0.f,firstBeat_+delta.x*160.f/beatWidth_);
    if(delta.x || delta.y){
        ui.consumeWheel();
        ui.requestRedraw();
    }
}

void AppShell::rollEditor(Rect area) {
    const auto navigationRow = area.takeTop(editorNavigationSize);
    const auto verticalBar = area.cutTop(editorNavigationSize).takeRight(editorNavigationSize);
    area = area.cutTop(editorNavigationSize).cutRight(editorNavigationSize);
    const auto &t = g().theme();
    auto &pattern = document_.patterns[patternIndex_];
    auto &notes = pattern.notes;
    updateFjsCache(pattern);
    const auto &channel = document_.channels[channelIndex_];
    const bool drumKeys = generalDrums(channel,base_);
    // The pattern remembers the spelling preference even outside the linking tool.
    const bool showFjsLabels = manualLinkMode() && pattern.fjs.enabled && !drumKeys;
    // A newly selected kit normally lives an octave or two below the
    // melodic view. Only reframe on entry or when requested from a pad.
    if(channel.kind=="drumpad"){
        const bool entering=rollDrumChannel_!=channel.id;
        if(!melodicRollRange_)melodicRollRange_={{lowMidi_,highMidi_}};
        if(entering || drumRollTarget_>=0){
            const auto &kit=drumKitView(channel.pluginState);
            int low=128,high=-1;
            for(const auto &p:kit.pads)if(p.assigned()){
                low=std::min(low,p.key);
                high=std::max(high,p.key);
            }
            const int target=drumRollTarget_>=0?drumRollTarget_:low<=high?low:36;
            const float span=entering?rollDefaultPitchSpan:highMidi_-lowMidi_;
            const float center=low<=high && high-low+4<=span && target>=low && target<=high ?
                               float(low+high)*.5f:float(target);
            if(entering || target<lowMidi_+.5f || target>highMidi_-.5f){
                lowMidi_=rollPitchStart(std::floor(center-span*.5f+.5f)-.5f,span,channel,base_);
                highMidi_=lowMidi_+span;
                rollPanSpeed_.y=0;
            }
            drumRollTarget_=-1;
            rollDrumChannel_=channel.id;
        }
    }else if(melodicRollRange_){
        lowMidi_=melodicRollRange_->first;
        highMidi_=melodicRollRange_->second;
        melodicRollRange_.reset();
        rollDrumChannel_.clear();
        drumRollTarget_=-1;
    }
    const float firstKey = drumKeys ? 0.f : rollLowestKey;
    // Keep the existing file format for manual labels below C0. The tuned
    // label table already covers these pitches, referenced to MIDI A4.
    const auto drumLabelPitch = [&](int key) -> std::optional<std::int64_t> {
        if (drumKeys && key < Channel::firstRollKey)
            return tunedKeyLabelPitch(standardHz(key),440.);
        return {};
    };
    // SF2 percussion zones are addressed by MIDI key, even in an EDO or KBM project.
    const double rowReference = drumKeys ? 440. : document_.referenceHz;
    std::array<std::string,128> padNames;
    if(channel.kind=="drumpad"){
        const auto &kit=drumKitView(channel.pluginState);
        for(const auto &pad:kit.pads)if(pad.assigned()){
            auto &name=padNames[pad.key];
            name=pad.name;
            if(name.empty())name=pathToUtf8(pathFromUtf8(pad.layers[pad.layerFor(127)].asset).stem());
        }
    }
    const auto drumName = [&](int key) -> std::string_view {
        if (!drumKeys) return {};
        if(channel.kind=="drumpad")return key>=0 && key<128?std::string_view(padNames[key]):std::string_view{};
        const auto *name = general::drum(channel.preset,key);
        return *name ? L(name) : "";
    };
    const auto *pitchGrid = patternTuningGrid(document_,pattern);
    const auto &scale = pitchGrid ? pitchGrid->scale : document_.tuning;
    const auto edo = pitchGrid ? pitchGrid->edo : document_.edo;
    const bool customPitchCells=!drumKeys && (document_.pitchSnap || scale.equalRows) &&
        !(scale.mode=="edo" && scale.equalPeriod.empty() && edo==12 && std::remainder(scale.rootCents,100.)==0.);
    const auto channelId = channel.id;
    const auto &keyLabels = channel.keyLabels;
    // Use the same occurrence for the ruler, markers, cursor and reference notes.
    const auto globalBeat = playheadBeat();
    const auto *placement = rollArrangementClip(document_, pattern.id, channelId, clipSelection_, globalBeat,
                                                playing_ && !rollReferenceFocus_);
    const auto &occurrenceId=placement?placement->id:clipSelection_;
    const auto marks=rollMarkers(document_,pattern.id,channelId,occurrenceId,globalBeat);
    const std::span<const Marker> meterMarks{marks};
    const auto snapMarkers=drumKeys ? std::vector<Marker>{} : rollPitchSnapMarkers(document_,pattern,channelId,occurrenceId,globalBeat);
    const auto snapMarkerAt = [&](double beat) {return rollPitchSnapMarkerAt(snapMarkers, beat);};
    const auto keyboardMarkers=drumKeys ? std::vector<Marker>{} : rollKeyboardMarkers(pattern,channelId);
    const auto keyboardMarkerAt=[&](double beat){return rollPitchSnapMarkerAt(keyboardMarkers,beat);};
    const auto *keyboardBase=rollKeyboardBase(pattern);
    const bool tunedBase=!drumKeys && tuningKeyboardFor(keyboardBase,nullptr);
    const auto tunedAt=[&](double beat){return tunedBase || keyboardMarkerAt(beat)!=nullptr;};
    const bool hasTunedRows=tunedBase || !keyboardMarkers.empty();
    const bool hasReferenceRows=!tunedBase;
    std::unordered_map<const Marker *,KeyboardRows *> frameRows;
    if(rollRows_.size()>keyboardMarkers.size()+1)
        std::erase_if(rollRows_,[&](const auto &item){
            return !item.first.empty() && std::ranges::find(keyboardMarkers,item.first,&Marker::id)==keyboardMarkers.end();
        });
    const auto rowsAt=[&](double beat) -> KeyboardRows & {
        const auto *marker=keyboardMarkerAt(beat);
        if(auto found=frameRows.find(marker);found!=frameRows.end())return *found->second;
        auto &model=keyboardRowsFor(keyboardBase,marker);
        frameRows.emplace(marker,&model);
        return model;
    };
    const auto snapGridAt = [&](double beat) -> const PatternPitchGrid * {
        const auto *marker = snapMarkerAt(beat);
        return marker ? &*marker->scaleGrid : pitchGrid;
    };
    std::optional<TuningSnapGrid> baseSnap;
    std::vector<std::optional<TuningSnapGrid>> markerSnaps(snapMarkers.size());
    const auto snapToPitchGrid = [&](double hz, const Marker *marker) {
        if(drumKeys)return standardHz(std::round(69.+12.*std::log2(hz/440.)));
        auto &snap = marker ? markerSnaps[std::size_t(marker - snapMarkers.data())] : baseSnap;
        if (!snap) snap.emplace(document_, marker ? &*marker->scaleGrid : pitchGrid);
        return snap->nearest(hz);
    };
    std::vector<const Marker *> scaleChanges;
    for(const auto &marker:marks)if(marker.type=="scale" && marker.scaleGrid)scaleChanges.push_back(&marker);
    std::optional<TuningSnapGrid> baseAxis;
    if (!drumKeys && scale.equalRows)baseAxis.emplace(document_,pitchGrid);
    std::unordered_map<const Marker *,TuningSnapGrid> markerAxes;
    for (const auto *marker:scaleChanges)
        if (!drumKeys && marker->equalRows) {
            const auto active=marker->rollGrid();
            markerAxes.try_emplace(marker,document_,&active);
        }
    const auto markerAxisAt=[&](double beat) -> const TuningSnapGrid * {
        if (markerAxes.empty())return nullptr;
        const auto next=std::ranges::upper_bound(scaleChanges,beat+1e-8,{},[](const Marker *marker){return marker->at.value();});
        if (next!=scaleChanges.begin())
            if (const auto axis=markerAxes.find(*std::prev(next));axis!=markerAxes.end())return &axis->second;
        return nullptr;
    };
    const auto axisAt=[&](double beat) -> const TuningSnapGrid * {
        if(const auto *marker=keyboardMarkerAt(beat))
            return marker->equalRows?&rowsAt(beat).grid:nullptr;
        if (const auto *axis=markerAxisAt(beat))return axis;
        return baseAxis?&*baseAxis:nullptr;
    };
    const auto baseAppearance=baseAppearanceSegment(document_,pattern);
    if(baseAppearance && (scaleChanges.empty() || scaleChanges.front()->at.value()>0.))
        scaleChanges.insert(scaleChanges.begin(),&*baseAppearance);
    struct CachedAppearance {Marker source;double reference;bool flats;AppearanceVisual visual;};
    static thread_local std::unordered_map<std::string,CachedAppearance> appearanceCache;
    std::unordered_map<const Marker *,const AppearanceVisual *> appearances;
    for(const auto *marker:scaleChanges) {
        if(!hasScaleAppearance(marker->appearance))continue;
        auto it=appearanceCache.find(marker->id);
        if(it==appearanceCache.end() || it->second.source!=*marker ||
           it->second.reference!=document_.referenceHz || it->second.flats!=flatNames_)
            it=appearanceCache.insert_or_assign(marker->id,CachedAppearance{*marker,document_.referenceHz,flatNames_,
                appearanceVisual(*marker,document_.referenceHz,flatNames_)}).first;
        appearances.emplace(marker,&it->second.visual);
    }
    if(appearanceCache.size()>appearances.size())
        std::erase_if(appearanceCache,[&](const auto &item){
            return std::ranges::none_of(appearances,[&](const auto &entry){return entry.first->id==item.first;});
        });
    const std::string_view lanes[]{L("Velocity"), L("Volume"), L("Pitch bend"), L("Pan")};
    float automaticKeyboard=drumKeys?166.f:hasTunedRows || (rollKeyboard_.bothNames && !frequencyView())?112.f:70.f;
    for (auto label : lanes) automaticKeyboard = std::max(automaticKeyboard, std::ceil(g().font().measure(label, t.fontSize)) + 34.f);
    const float ruler = 40;
    const float maximumLaneHeight = std::max(0.f, area.h - ruler - 52.f);
    const float minimumLaneHeight = std::min(48.f, maximumLaneHeight);
    const float defaultLaneHeight = std::clamp(area.h * .2f, 48.f, 90.f);
    float laneH = std::clamp(rollControlLaneHeight_ > 0.f ? rollControlLaneHeight_ : defaultLaneHeight,
                            minimumLaneHeight, maximumLaneHeight);
    const Rect grip{area.x, area.bottom() - laneH - 4.f, area.w, 4.f};
    const auto laneResize = g().behavior(g().id("roll-lane-divider"), grip);
    if (laneResize.hovered || laneResize.held) g().setCursor(gui::Cursor::ResizeV);
    if (laneResize.held && !laneResize.pressed && g().mouseDelta().y != 0.f)
        rollControlLaneHeight_ = laneH = std::clamp(laneH - g().mouseDelta().y,
                                                   minimumLaneHeight, maximumLaneHeight);
    const float keysH = std::max(16.f, area.h - ruler - laneH - 4);
    const float keyboardMax = std::clamp(area.w - 140.f, 52.f, 320.f);
    const float keyboard = resizeSidePane({area.x, area.y + ruler + keysH + 4, area.w, laneH},
                                          "roll-keyboard-divider", rollKeyboardWidth_,
                                          automaticKeyboard, std::min(64.f, keyboardMax), keyboardMax);
    const Rect rulerRect{area.x + keyboard, area.y, area.w - keyboard, ruler};
    const Rect keys{area.x, area.y + ruler, keyboard, keysH};
    const Rect grid{area.x + keyboard, keys.y, area.w - keyboard, keys.h};
    const Rect laneLabel{area.x, grid.bottom() + 4, keyboard, laneH};
    const Rect lane{grid.x, grid.bottom() + 4, grid.w, laneH};
    const bool overEditor = g().hoverable(Rect{area.x, grid.y, area.w, grid.h + 4 + laneH}) || g().hoverable(rulerRect);
    rollDropRect_ = area;
    rollGridRect_ = grid;
    const bool fifthsChain=fifthsPresentation_ && pattern.id==examples::chainId;
    // Measure after layout. A fresh window has no previous grid and a
    // translated or resized keyboard can change the width on this frame.
    if(!fitRollOnOpen_.empty() && grid.w>0){
        if(fitRollOnOpen_==pattern.id && !notes.empty() && channel.kind!="drumpad"){
            double lo=1e9,hi=-1e9,end=0;
            // This lesson asks the user to inspect the imported melody. Fitting an
            // entire multi-track score here makes each note only a pixel wide.
            const bool focusLead=guide_.open && guide_.lesson=="midi-import" && guide_.observed &&
                std::ranges::any_of(notes,[&](const auto &n){return n.channelId==channel.id;});
            for(const auto &note:notes){
                if(focusLead && note.channelId!=channel.id)continue;
                const double key=69.+12.*std::log2(note.pitch.hz(document_.referenceHz)/rowReference);
                lo=std::min(lo,key);
                hi=std::max(hi,key);
                end=std::max(end,note.start.value()+note.duration.value());
            }
            const double margin=fifthsChain?3.:4.;
            lowMidi_=float(lo-margin);
            highMidi_=float(hi+margin);
            firstBeat_=0;
            rollPanSpeed_={};
            beatWidth_=std::clamp((grid.w-5.f)/float(std::max(1.,end+(fifthsChain?0.:1.))),
                                  rollMinBeatWidth,rollMaxBeatWidth);
            if(focusLead)beatWidth_=std::max(beatWidth_,std::clamp(grid.w/18.f,24.f,60.f));
        }
        fitRollOnOpen_.clear();
    }
    if(guide_.open && guide_.wanted=="roll-grid" && !guide_.observed)
        guideMark("roll-grid",grid.centered(38,25).intersect(grid));
    std::string midiFile;
    if(g().dropTarget(area, "midi-file", &midiFile))beginMidiImport(pathFromUtf8(midiFile), channelIndex_, true);
    if(assetDropTarget(grid,channelIndex_))return;
    auto &dl = g().dl();
    const float minPitchSpan=rollMinimumPitchSpan(document_,pitchGrid,marks);
    if(highMidi_ < lowMidi_ + minPitchSpan)highMidi_ = lowMidi_ + minPitchSpan;
    const float height = grid.h, width = grid.w;
    const auto mouse = g().mouse();
    const bool overKeys = g().hoverable(keys), overRuler = g().hoverable(rulerRect);
    const auto referenceLog=std::log2(rowReference);
    const auto positionOf=[&](double hz,const TuningSnapGrid *axis) {
        const double pitch=std::log2(hz);
        return axis?axis->equalRowLog2(pitch):pitch;
    };
    // Resolve the target on the destination's first layout. Both the keyboard
    // width and the pitch projection may change when switching instruments.
    if(rollReferencePan_ && (selected_!=rollReferencePan_->noteId || !rollRevealPitch_.empty() || grid.empty()))
        rollReferencePan_.reset();
    if(!rollRevealPitch_.empty() || (rollReferencePan_ && !rollReferencePan_->duration)) {
        const auto &id=rollReferencePan_?rollReferencePan_->noteId:rollRevealPitch_;
        const auto note=std::ranges::find(notes,id,&Note::id);
        rollRevealPitch_.clear();
        if(note==notes.end() || note->channelId!=channelId) {
            rollReferencePan_.reset();
        } else {
            const auto *axis=axisAt(note->start.value());
            const double hz=note->pitch.hz(document_.referenceHz);
            const float midi=float(69.+12.*(positionOf(hz,axis)-referenceLog));
            const float span=highMidi_-lowMidi_;
            const float margin=std::min(span*.2f,std::max(.5f,span*14.f/height));
            const auto low=rollPitchStart(std::clamp(lowMidi_,midi+margin-span,midi-margin),span,channel,base_);
            if(rollReferencePan_) {
                auto &pan=*rollReferencePan_;
                const float inset=std::min(12.f,width*.25f);
                const float x=std::clamp(pan.screenX-grid.x,inset,width-inset);
                pan.from={firstBeat_,lowMidi_};
                pan.to={float(std::max(0.,pan.sourceBeat-double(x)/beatWidth_)),low};
                const float screens=std::max(std::abs(pan.to.x-firstBeat_)*beatWidth_/width,
                                             std::abs(low-lowMidi_)/span);
                pan.duration=.14+.06*std::min(2.f,screens);
                keyboardEditBeat_=note->start.value();
                if(screens*std::max(width,height)<.5f)rollReferencePan_.reset();
            } else {
                lowMidi_=low;
                highMidi_=lowMidi_+span;
            }
        }
    }
    const bool revealingReference=rollReferencePan_.has_value();
    if(rollReferencePan_) {
        const auto &pan=*rollReferencePan_;
        const float span=highMidi_-lowMidi_;
        const float remaining=std::clamp(1.f-float((g().time()-pan.startedAt)/pan.duration),0.f,1.f);
        const float eased=1.f-remaining*remaining*remaining;
        firstBeat_=std::lerp(pan.from.x,pan.to.x,eased);
        lowMidi_=std::lerp(pan.from.y,pan.to.y,eased);
        highMidi_=lowMidi_+span;
        if(remaining>0.f)g().requestRedraw(1./60);
        else rollReferencePan_.reset();
    }
    if (!grid.empty()) {
        const auto scrollHint = L("Drag the center to scroll or the edges to zoom.");
        const auto cornerHint = L("Drag horizontally or vertically to zoom that axis.");
        const double top = rollHighestKey + .5;
        const ViewportRange timeView{firstBeat_, width / beatWidth_};
        const ViewportRange pitchView{top - highMidi_, highMidi_ - lowMidi_};
        const auto applyTime = [&](ViewportRange range) {
            firstBeat_ = float(std::clamp(range.start, 0., std::max(0., 1000000. - range.size)));
            beatWidth_ = std::clamp(float(width / range.size), rollMinBeatWidth, rollMaxBeatWidth);
        };
        const auto applyPitch = [&](ViewportRange range) {
            const float span = float(range.size);
            lowMidi_ = rollPitchStart(float(top - range.start - range.size), span, channel,base_);
            highMidi_ = lowMidi_ + span;
        };
        double end = 16.;
        for (const auto &note : notes)
            if (note.channelId == channelId) end = std::max(end, note.start.value() + note.duration.value());
        for (const auto &marker : marks) end = std::max(end, marker.at.value());
        if (const auto range = rollNavigation_.horizontal.draw(g(), "roll-viewport-time",
                navigationRow.cutLeft(keyboard).cutRight(editorNavigationSize), timeView,
                timelineScrollbarExtent(end, timeView), width / rollMaxBeatWidth, width / rollMinBeatWidth,
                false, scrollHint))
            applyTime(*range);
        if (const auto range = rollNavigation_.vertical.draw(g(), "roll-viewport-pitch",
                {verticalBar.x, grid.y, verticalBar.w, grid.h}, pitchView, rollHighestKey - firstKey + 1,
                minPitchSpan, rollMaxPitchSpan, true, scrollHint))
            applyPitch(*range);
        if (const auto update = rollNavigation_.corner.draw(g(), navigationRow.takeRight(editorNavigationSize),
                timeView, pitchView, cornerHint)) {
            if (update->vertical) applyPitch(update->zoom(minPitchSpan, rollMaxPitchSpan));
            else applyTime(update->zoom(width / rollMaxBeatWidth, width / rollMinBeatWidth));
        }
    }
    using ViewDrag = EditorViewDrag::Kind;
    const bool wheelPan=g().wheel().x!=0 || g().wheel().y!=0;
    const auto arrowPan=updateRollViewDrag(grid,overEditor,overKeys,overRuler,minPitchSpan,true);
    if(arrowPan.x || arrowPan.y)rollReferencePan_.reset();
    const bool zoomDragging = rollViewDrag_ && rollViewDrag_->kind != ViewDrag::Pan;
    const float pitchMouseY = std::clamp(mouse.y, grid.y, grid.bottom());
    const float timeMouseX = std::clamp(mouse.x, grid.x, grid.right());
    const auto gridId=g().id("roll-grid");
    auto &linkGesture=rollPitchLinkGesture_;
    const bool linking=manualLinkMode() && !linkGesture.source.empty();
    const bool linkHeld=linkGesture.press && g().isActive(gridId) && g().down(0);
    // A held grip owns the pointer outside the roll. After a click only the
    // grid and its immediate border should follow it, not other windows.
    const bool followLink=linking && !grid.empty() && !rollViewDrag_ && !g().popupOpen() &&
        !g().modalOpen() && !g().focusLost() && g().isWindowFront("roll") &&
        (linkHeld || (!g().anyActive() && !g().down(0) && g().hoverable(grid.grow(32.f))));
    // Link drags consume the normal editing path. Move the view before hit
    // testing so the snap preview and the eventual drop use the same projection.
    if(wheelPan && followLink){
        const float oldBeat=firstBeat_,oldPitch=lowMidi_;
        scrollRollView(grid,minPitchSpan);
        if(linkHeld && (firstBeat_!=oldBeat || lowMidi_!=oldPitch))linkGesture.dragging=true;
    }
    const bool linkPanX=followLink && (linkHeld ? std::abs(mouse.x-linkGesture.press->x)>=4.f :
                                      mouse.x<grid.x || mouse.x>=grid.right());
    const bool linkPanY=followLink && !g().shift() && (linkHeld ? std::abs(mouse.y-linkGesture.press->y)>=4.f :
                                      mouse.y<grid.y || mouse.y>=grid.bottom());
    const bool noteMove=dragging_ && !resizing_ && !painting_ && !rollPitchLocked_ && !g().shift();
    const bool draftHere=rollPlacement_ && rollPlacement_->pattern==pattern.id &&
        rollPlacement_->note.channelId==channelId;
    const bool draftMove=draftHere && !rollPlacement_->sizing && !g().shift();
    const bool pitchDrag=g().isActive(gridId) && g().down(0) && (noteMove || draftMove);
    const bool boxDrag=selecting_ && g().isActive(gridId) && g().down(0);
    // Reproject the press from content space after any pan, zoom or edge scroll.
    const auto selectionOrigin=[&] {
        return gui::Vec2{grid.x+float(rollSelectionBeat_-firstBeat_)*beatWidth_,
                         grid.y+float((highMidi_-rollSelectionRow_)/(highMidi_-lowMidi_))*height};
    };
    const bool noteTimeDrag=dragging_ && !painting_ && g().isActive(gridId) && g().down(0);
    const bool draftTimeDrag=draftHere && g().isActive(gridId) && g().down(0);
    const bool eraseDrag=erasing_ && (g().down(0) || g().down(1));
    const auto eraseOrigin=g().pressPosition(g().down(1) ? 1 : 0);
    const bool eraseMoved=eraseDrag &&
        std::abs(mouse.x-eraseOrigin.x)+std::abs(mouse.y-eraseOrigin.y)>=2.f;
    const int laneDragButton=rollVelocityRamp_ ? rollVelocityRamp_->button : 0;
    const bool laneDrag=velocityDragging_ && g().down(laneDragButton) && g().isWindowFront("roll");
    const bool timeDrag=noteTimeDrag || draftTimeDrag || boxDrag || eraseDrag || laneDrag || followLink;
    const bool movedVertically=(noteMove && std::abs(mouse.y-dragY_)>=2.f) ||
        (draftMove && std::abs(mouse.y-rollPlacement_->press.y)>=2.f) ||
        (boxDrag && std::abs(mouse.y-selectionOrigin().y)>=2.f);
    const double time=g().time();
    const double elapsed=time-rollDragScrollTime_;
    rollDragScrollTime_=time;
    const float edgeDt=elapsed>.15 ? 1.f/60.f : std::clamp(float(elapsed),0.f,.05f);
    const bool edgeBlocked=grid.empty() || rollViewDrag_ || g().focusLost() || g().modalOpen() ||
        g().popupOpen() || g().pressed(0) || g().pressed(1) || wheelPan ||
        (linking && (g().released(0) || g().keyDownAny(Key::Escape)));
    if(edgeBlocked || !timeDrag || (linking && !linkPanX)) {
        rollDragTimeScrollVelocity_=0;
    } else {
        const bool moved=linkPanX || eraseMoved || (noteTimeDrag && std::abs(mouse.x-dragX_)>=2.f) ||
            (draftTimeDrag && std::abs(mouse.x-(rollPlacement_->sizing ? rollPlacement_->sizingX :
                                              rollPlacement_->press.x))>=2.f) ||
            (boxDrag && std::abs(mouse.x-selectionOrigin().x)>=2.f) ||
            (laneDrag && std::abs(mouse.x-g().pressPosition(laneDragButton).x)>=2.f);
        rollDragTimeScrollVelocity_=dragEdgeScrollVelocity(mouse.x,grid.x,grid.right(),
            rollDragTimeScrollVelocity_,edgeDt,moved);
        if(rollDragTimeScrollVelocity_!=0.f) {
            const float previous=firstBeat_;
            const float desired=previous+rollDragTimeScrollVelocity_*edgeDt/beatWidth_;
            firstBeat_=std::clamp(desired,0.f,std::max(0.f,1000000.f-width/beatWidth_));
            const float offset=(firstBeat_-previous)*beatWidth_;
            if(noteTimeDrag)dragX_-=offset;
            if(draftTimeDrag && rollPlacement_->sizing)rollPlacement_->sizingX-=offset;
            if(rollErasePoint_)rollErasePoint_->x-=offset;
            if(firstBeat_!=desired)rollDragTimeScrollVelocity_=0;
            if(offset!=0.f || rollDragTimeScrollVelocity_!=0.f)g().requestRedraw(1./60);
        }
    }
    const bool allowPitchScroll=linking ? linkPanY : !g().down(0) || pitchDrag || boxDrag || eraseDrag;
    if(edgeBlocked || !allowPitchScroll)
        rollDragScrollVelocity_=0;
    else if(!selecting_ || boxDrag) {
        const float dt=edgeDt;
        rollDragScrollVelocity_ = -dragEdgeScrollVelocity(mouse.y, grid.y, grid.bottom(),
            -rollDragScrollVelocity_, dt, linkPanY || eraseMoved || ((pitchDrag || boxDrag) && movedVertically));
        if(rollDragScrollVelocity_!=0.f) {
            const float span=highMidi_-lowMidi_;
            const float previous=lowMidi_;
            const float desired=previous+rollDragScrollVelocity_*dt*span/height;
            lowMidi_=rollPitchStart(desired,span, channel,base_);
            highMidi_=lowMidi_+span;
            if(pitchDrag && noteMove)dragPitchViewOffset_+=lowMidi_-previous;
            if(rollErasePoint_)rollErasePoint_->y+=(lowMidi_-previous)*height/span;
            if(lowMidi_!=desired)rollDragScrollVelocity_=0;
        }
    }
    if(rollDragScrollVelocity_!=0.f)g().requestRedraw(1./60);

    const bool previewHere = rollPreview_ && rollPreview_->patternId == pattern.id;
    const auto window = rollArrangementWindow(placement, globalBeat);
    const double toSource = window.local - window.origin;
    const bool patternCursorHere = patternTransport_ && !pattern.arrangementOnly;
    const auto rulerSeekId = g().id("roll-ruler-seek");
    const bool draggingCursor = g().isActive(rulerSeekId) && g().down(0) && !g().focusLost() &&
        !g().modalOpen() && !g().popupOpen() && !recordingOwnsTimeline() && !grid.empty();
    double cursorLimit = 1000000.;
    if (draggingCursor && !patternCursorHere)
        cursorLimit = std::clamp(playbackCursorLimit() + toSource, 0., 1000000.);
    bool cursorScrolled = false;
    if (draggingCursor && !wheelPan) {
        const float dt = elapsed > .15 ? 1.f / 60 : std::clamp(float(elapsed), 0.f, .05f);
        cursorScrolled = scrollTimelineForCursor(firstBeat_, rollRulerScrollVelocity_, mouse.x,
            grid.x, grid.right(), beatWidth_, cursorLimit, dt);
        if (cursorScrolled) g().requestRedraw(1. / 60);
    } else {
        rollRulerScrollVelocity_ = 0.f;
    }
    const double patternAnchor = patternPlaybackCursor_ && patternPlaybackCursor_->patternId == pattern.id
        ? patternPlaybackCursor_->beat : 0.;
    const double cursorBeat = previewHere && auditionGraph_
        ? TempoMap(*auditionGraph_->score).beatAt(double(auditionEngine_.position()) /
            (auditionDevice_ ? auditionDevice_->sampleRate() : 48000))
        : patternCursorHere ? patternAnchor : playbackBeat() + toSource;
    const double visualBeat = previewHere ? previewPlayhead_.value_or(cursorBeat)
        : patternCursorHere ? patternAnchor : globalBeat + toSource;
    const bool running = playing_ || (previewHere && auditioning_);
    const bool rulerInteracting=g().isActive(rulerSeekId) || rollRangeButton_>=0 ||
        ((g().pressed(0) || g().pressed(1)) && g().hoverable(rulerRect));
    const bool followAllowed=running && !revealingReference && !rollReferenceFocus_;
    const bool zoomFollowing = followAllowed && playbackScroll_ == PlaybackScroll::Continuous &&
        rollViewDrag_ && rollViewDrag_->kind == ViewDrag::HorizontalZoom;
    std::optional<float> lockedX;
    if (zoomFollowing) {
        zoomRollTime(beatWidth_, visualBeat, rollScrollAnchor_ * width);
        if(firstBeat_>0)lockedX=grid.x+rollScrollAnchor_*width;
        g().requestRedraw(1. / 60);
    } else if (followAllowed && !rulerInteracting && !timeDrag && !rollVelocityStroke_ && !rollViewDrag_ &&
               !rollNavigation_.horizontalActive() &&
               rollPanSpeed_.x == 0.f && rollPanSpeed_.y == 0.f && !arrowPan.x && !arrowPan.y)
        lockedX=followPlaybackCursor(firstBeat_, grid, beatWidth_, visualBeat, rollScrollAnchor_);

    const auto pitchAt=[&](double position,const TuningSnapGrid *axis) {
        return std::exp2(axis?axis->pitchLog2AtEqualRow(position):position);
    };
    const auto projectY=[&](double hz,const TuningSnapGrid *axis) {
        const double midi=69+12*(positionOf(hz,axis)-referenceLog);
        return grid.y + float((highMidi_ - midi) / (highMidi_ - lowMidi_)) * height;
    };
    const auto yOf=[&](double hz) {return projectY(hz,baseAxis?&*baseAxis:nullptr);};
    const auto yAt=[&](double hz,double beat) {return projectY(hz,axisAt(beat));};
    auto xOf = [&](double beat) {return grid.x + float(beat - firstBeat_) * beatWidth_;};
    const auto frequencyAt=[&](float py,const TuningSnapGrid *axis) {
        const double midi = highMidi_ - (py - grid.y) / height * (highMidi_ - lowMidi_);
        return pitchAt(referenceLog+(midi-69)/12,axis);
    };
    const auto freqAt=[&](float py){return frequencyAt(py,baseAxis?&*baseAxis:nullptr);};
    if(!running && (g().down(0) || g().pressed(1)) && (g().hoverable(grid) || g().hoverable(rulerRect)))
        keyboardEditBeat_=firstBeat_+(mouse.x-grid.x)/beatWidth_;
    const double keyBeat=running?visualBeat:std::clamp(keyboardEditBeat_,double(firstBeat_),double(firstBeat_+width/beatWidth_));
    const bool tuningKeys=tunedAt(keyBeat);
    auto *keyRows=drumKeys?nullptr:tuningKeys || (rollNotation_!=RollNotation::TwelveTone &&
        rollNotation_!=RollNotation::Automatic && !frequencyView())?
        &keyboardFaceRowsFor(rowsAt(keyBeat),keyboardMarkerAt(keyBeat)):nullptr;
    const auto *keyAxis=axisAt(keyBeat);
    auto keyForHz = [&](double hz) {return int(std::round(69 + 12 * std::log2(hz / rowReference)));};
    const auto rollBounds=rollPitchRange(drumKeys);
    const auto [lowestPitch,highestPitch]=rollBounds;
    auto keyAt = [&](float py) {return std::clamp(keyForHz(freqAt(py)),int(firstKey),int(rollHighestKey));};
    std::set<int> soundingKeys;
    std::set<int> soundingRows;
    if (midiTarget_ == channelId)
        for (std::size_t key = 0; key < midiPressedChannels_.size(); ++key)
            if (midiPressedChannels_[key]) soundingKeys.insert(int(key));
    if (keyboardId_ && activeKey_ >= 0) soundingKeys.insert(activeKey_);
    if(tuningKeys) {
        if(midiTarget_==channelId)
            for(std::size_t k=0;k<midiPressedChannels_.size();++k) {
                if(!midiPressedChannels_[k])continue;
                const auto hz=document_.tuning.keyboardMapping?mappedKeyHz(document_.tuning,int(k)):
                    std::optional{standardHz(double(k))*document_.referenceHz/440.};
                if(hz)for(unsigned ch=0;ch<16;++ch)if(midiPressedChannels_[k]&(1u<<ch))
                    soundingRows.insert(keyRows->grid.rowIndex(*hz*std::exp2(midiPerformance_.currentPitchBendCents(ch)/1200.)));
            }
        if(keyboardId_)soundingRows.insert(keyRows->grid.rowIndex(keyboardHz_));
    }

    if (running) {
        const auto &score = previewHere && auditionGraph_ ? *auditionGraph_->score : renderedTimeline();
        auto owner = previewHere && auditionGraph_ ? auditionGraph_->score : preparedDocument_;
        if (owner.get() != &score) owner.reset();
        const double scoreBeat = previewHere ? visualBeat : globalBeat;
        const auto source = std::ranges::find(score.patterns, pattern.id, &Pattern::id);
        const auto sourceChannel = std::ranges::find(score.channels, channelId, &Channel::id);
        const auto &playbackEngine = previewHere ? auditionEngine_ : engine_;
        const auto transport = playbackEngine.playbackCursorSnapshot();
        if (source != score.patterns.end() && sourceChannel != score.channels.end() &&
            !channelMutedByMix(sourceChannel->muted, sourceChannel->solo, hasChannelSolo(score)) &&
            (!transport || transport->mode != PlaybackCursorMode::CountIn)) {
            if (!owner || owner != rollPlaybackScore_.lock() || source->id != rollPlaybackPatternId_) {
                rollPlaybackIndex_.sync(source->notes);
                rollPlaybackScore_ = owner;
                rollPlaybackPatternId_ = source->id;
            }
            for (const auto &clip : score.clips) {
                if (clip.patternId != source->id || clip.muted || !arrangementRowAudible(score, clip.row) ||
                    (!clip.channelId.empty() && clip.channelId != channelId) ||
                    scoreBeat < clip.start.value() || scoreBeat >= clip.start.value() + clip.length.value()) continue;
                const auto occurrence = rollArrangementWindow(&clip, scoreBeat);
                const double beat = occurrence.local + scoreBeat - occurrence.origin;
                for (const auto index : rollPlaybackIndex_.query(beat, beat)) {
                    const auto &note = source->notes[index];
                    if (!clip.includesChannel(note.channelId) || (clip.channelId.empty() && note.channelId != channelId) ||
                        note.muted || note.velocity <= 0. || beat >= note.start.value() + note.duration.value()) continue;
                    soundingKeys.insert(keyForHz(note.pitch.hz(score.referenceHz)));
                    if(tuningKeys)soundingRows.insert(keyRows->grid.rowIndex(note.pitch.hz(score.referenceHz)));
                }
            }
        }
    }
    const auto showPitchLabel = [&](int key) { return !drumKeys && blackKey(key) ? showBlackNoteLabels_ : showWhiteNoteLabels_; };
    const auto keyButton = g().behavior(g().id("roll-keys"), keys, !zoomDragging);
    if (rollKeyLabelFeedback_ && (rollKeyLabelFeedback_->channelId != channelId || g().focusLost()))
        rollKeyLabelFeedback_.reset();
    if (keyButton.hovered && !rollKeyLabelDraft_) {
        int key=keyAt(mouse.y);
        auto tuned=drumLabelPitch(key);
        std::string pitchName;
        bool playable=true;
        if(tuningKeys) {
            const double hz=frequencyAt(mouse.y,keyAxis);
            const auto &row=keyRows->at(hz);
            playable=hz>=row.lower && hz<=row.upper;
            if(playable) {
                key=keyForHz(row.frequency);
                tuned=tunedKeyIdentity(row.frequency,document_.referenceHz,key);
                pitchName=displayPitch(g().font(),row,row.name)+"  ·  "+describePitch(row.frequency,document_.referenceHz,flatNames_).frequency;
            }
        }
        g().hint(L("Right-click a key to edit its instrument label."));
        if(playable && keyButton.rightClicked && !g().down(2) && !g().modalOpen()) {
            rollKeyLabelFeedback_=RollKeyLabelFeedback{channelId,key,true,time,.2f,tuned,pitchName};
        } else if(playable && !g().down(1) && !(rollKeyLabelFeedback_ && rollKeyLabelFeedback_->awaitingRelease)) {
            const auto *label=drumKeys && drumName(key).empty() ? nullptr : instrumentKeyLabel(channel,key,tuned);
            if(label && !label->name.empty())
                g().tooltip(pitchName.empty() || label->hidePitchName?label->name:label->name+"\n"+pitchName);
            else if(!label && !drumName(key).empty())g().tooltip(drumName(key));
            else if(!pitchName.empty() && !(label && label->hidePitchName))g().tooltip(pitchName);
        }
    }
    int rightKey = -1;
    std::optional<std::int64_t> rightTunedKey;
    float rightKeyGlow = 0.f;
    if (rollKeyLabelFeedback_) {
        auto &feedback = *rollKeyLabelFeedback_;
        if (feedback.awaitingRelease && (g().released(1) || !g().down(1) || g().down(2) || g().modalOpen())) {
            feedback.awaitingRelease = false;
            if (g().released(1) && keyButton.hovered && !g().down(2) && !g().modalOpen()) {
                const auto *label=instrumentKeyLabel(channel,feedback.key,feedback.tunedPitch);
                const auto entry=label?*label:InstrumentKeyLabel{};
                rollKeyLabelDraft_=RollKeyLabelDraft{channelId,feedback.key,entry.name,entry.hidePitchName,true,time,
                    feedback.tunedPitch,feedback.pitchName};
            }
        }
        const bool active = feedback.awaitingRelease ||
            (rollKeyLabelDraft_ && rollKeyLabelDraft_->channelId == channelId && rollKeyLabelDraft_->key == feedback.key &&
             rollKeyLabelDraft_->tunedPitch==feedback.tunedPitch);
        const auto dt = float(std::clamp(time - feedback.frameTime, 0., .05));
        feedback.frameTime = time;
        feedback.level = std::clamp(feedback.level + dt * (active ? 1.f / .085f : -1.f / .16f), 0.f, 1.f);
        if (feedback.level != (active ? 1.f : 0.f)) g().requestRedraw(1. / 60);
        if (active || feedback.level > 0.f) {
            rightKey = feedback.key;
            rightTunedKey=feedback.tunedPitch;
            rightKeyGlow = feedback.level * feedback.level * (3.f - 2.f * feedback.level);
        } else rollKeyLabelFeedback_.reset();
    }
    auto auditionNote = [&](double hz, const Note *note = nullptr, double velocity = .8) {
        if(note && adaptiveCurve(*note))hz*=std::exp2(adaptiveOffset(*note,0.)/1200.);
        if(note && isPluginKind(channel.kind))velocity=note->velocity;
        if (velocity > 0. && keyboardId_ && keyboardHz_ == hz) return;
        keyboardOn(hz, velocity, !note);
        activeKey_ = keyboardId_ ? keyForHz(hz) : -1;
    };
    auto nextMeter=[&](double start,double end){
        for(const auto &mark:marks)if(mark.type=="meter" && mark.at.value()>start+1e-7 && mark.at.value()<end)
            end=mark.at.value();
        return end;
    };
    auto snapBeat = [&](double b) {
        b = std::max(0.0, b);
        if(!document_.timeSnap || g().alt())return b;
        const auto meter=meterAt(meterMarks,b);
        const double end=nextMeter(meter.barStart,meter.barStart+meter.numerator*4./meter.denominator);
        const auto step=timeGridStep(meter);
        const auto snapped=meter.barStart+std::round((b-meter.barStart)/step)*step;
        return std::clamp(snapped,0.,end);
    };
    auto snapHz = [&](double hz,double beat) {
        const double target=document_.pitchSnap && !g().alt() ? snapToPitchGrid(hz, snapMarkerAt(beat)) : hz;
        return std::clamp(target,lowestPitch,highestPitch);
    };
    const auto practice=guide_.open && guide_.wanted=="roll-first" ?
        firstBarGuide(document_,patternIndex_,channelIndex_) : FirstBarGuide{};
    if(practice.supported && !practice.extra && practice.next<4) {
        // Show only the part of the pitch row which snaps to this beat.
        const auto beat=practice.next;
        const float x=xOf(beat);
        const auto hz=standardHz(practice.midi)*rowReference/440.;
        const float y=yAt(hz,beat);
        const float halfWidth=std::min(12.f,beatWidth_*float(timeGridStep(meterAt(meterMarks,beat)))*.45f);
        const float halfHeight=height/(highMidi_-lowMidi_)*.45f;
        if(grid.contains({x,y}) && !g().alt() && std::abs(hzToCents(snapHz(hz,beat),hz))<.01)
            guideMark("roll-first",Rect{x-halfWidth,y-halfHeight,2*halfWidth,2*halfHeight}.intersect(grid));
    }
    // ----- background rows and keyboard
    dl.fill(area, t.gridBg);
    dl.pushClip({area.x, grid.y, area.w, grid.h});
    const auto editBlack = gui::darken(t.blue, .25f);
    std::vector<std::pair<float, Rgba>> basePitchLines;
    const bool teachAudition=guide_.open && guide_.wanted=="roll-keys" && !guide_.observed;
    Rect auditionFace{};
    bool middleC=false;
    // Folded scales and scrolled keyboards may have no visible C4. Use a real
    // playable face near the centre instead of sending a learner off-screen.
    const auto offerKey=[&](Rect face,bool c4){
        face=face.intersect(keys);
        if(face.h<2 || face.w<2)return;
        const bool prefer=c4 && face.h>=6;
        if(auditionFace.empty() || (prefer && !middleC) ||
           (prefer==middleC && std::abs(face.cy()-keys.cy())<std::abs(auditionFace.cy()-keys.cy()))) {
            middleC=prefer;
            auditionFace=face;
        }
    };
    const auto drawTuningRows=[&](double beat,Rect region,bool keyboardFace) {
        auto &model=keyboardFace?*keyRows:rowsAt(beat);
        const auto *axis=axisAt(beat);
        const auto *family=selectiveScaleFamily(keyboardMarkerAt(beat));
        // Snap and fold can reduce the active keyboard to only the marked
        // degrees. An all-over tint adds no pitch information in that view.
        const bool highlightFamily=family && model.count()>std::popcount(family->pitchClasses);
        const int first=model.grid.rowIndex(frequencyAt(region.bottom(),axis));
        const int last=model.grid.rowIndex(frequencyAt(region.y,axis));
        const int stride=std::max(1,int(std::ceil((last-first+1)/std::max(1.f,region.h))));
        struct KeyLabel {
            Rect box;
            std::string name;
            Rgba ink;
            int size;
            bool compact;
        };
        std::array<std::vector<KeyLabel>,4> labels;
        auto &font=g().font();
        const int compactFont=std::min(t.smallFont,9);
        const float compactLine=float(font.lineHeight(compactFont));
        dl.pushClip(region);
        for(int index=first;index<=last;index+=stride) {
            const auto &row=model.row(index);
            const float rowBottom=std::floor(projectY(row.lower,axis));
            const int upper=std::min(last,index+stride-1);
            const double upperHz=upper==index?row.upper:model.grid.rowBounds(model.grid.rowFrequency(upper)).second;
            const float rowTop=std::floor(projectY(upperHz,axis));
            const float bottom=std::min(region.bottom(),rowBottom);
            const float top=std::max(region.y,rowTop);
            const float h=bottom-top;
            if(h<=0)continue;
            Rect cell{region.x,top,region.w,h};
            if(keyboardFace) {
                dl.fill(cell,keyboardFaceColor(row,true));
                drawKeyboardGreyShoulder(row,cell,false);
                cell.w*=row.width;
                if(teachAudition)offerKey(cell,std::abs(hzToCents(row.frequency,standardHz(60)*rowReference/440.))<.01);
                const auto face=keyboardFaceColor(row);
                const InstrumentKeyLabel *label=nullptr;
                bool flashing=false;
                if(rightKey>=0 || !keyLabels.empty() || !channel.tunedKeyLabels.empty()) {
                    const int midi=keyForHz(row.frequency);
                    const auto tuned=tunedKeyIdentity(row.frequency,document_.referenceHz,midi);
                    label=instrumentKeyLabel(channel,midi,tuned);
                    flashing=rightKey==midi && rightTunedKey==tuned;
                }
                dl.fill(cell,soundingRows.contains(index)?t.keyWhiteDown:
                    flashing?gui::mix(face,t.blue,rightKeyGlow*.7f):face);
                const bool marked=label && !label->name.empty();
                const auto brightness=299*gui::red(face)+587*gui::green(face)+114*gui::blue(face);
                const auto ink=brightness>=128000?t.keyBlack:t.keyWhite;
                if(marked && h>=5)dl.fill({cell.x+2,top+2,2,h-4},withAlpha(ink,.55f));
                const bool showPitch=!(label && label->hidePitchName) &&
                    (row.face==KeyFace::White?showWhiteNoteLabels_:showBlackNoteLabels_);
                const int priority=row.periodBoundary?0:row.groupBoundary?1:row.spelling.natural || marked?2:3;
                const bool compact=stride>1 || rowBottom-rowTop<compactLine+1;
                if((showPitch || marked) && (!compact || priority<3)) {
                    int size=compact?compactFont:t.smallFont;
                    while(size>compactFont && font.lineHeight(size)+1>h)--size;
                    const float line=float(font.lineHeight(size));
                    const float above=float(font.ascent(size)-font.centerBaseline(size));
                    const float center=(rowTop+rowBottom)*.5f;
                    // Keep the label inside a visible key at high zoom. Compact
                    // labels may cross a key seam, but never the viewport edge.
                    if(compact || h>=line+1) {
                        const float labelTop=compact?std::floor(center)-above:
                            std::floor(std::clamp(center-above,top,bottom-line-1));
                        const float labelBottom=labelTop+line;
                        if(labelTop>=region.y && labelBottom<region.bottom()) {
                            auto pitchName=displayPitch(font,row,row.name);
                            if(rollDegreeNumbers_ && !compact && h>=24)pitchName+=" ["+std::to_string(row.degree)+"]";
                            const auto name=marked?(showPitch?label->name+" · "+pitchName:label->name):pitchName;
                            const float labelWidth=compact?std::min(cell.w,font.measure(name,size)+8):cell.w;
                            labels[std::size_t(priority)].push_back({{cell.right()-labelWidth,labelTop,labelWidth,line},name,
                                compact?t.textBright:ink,size,compact});
                        }
                    }
                }
            } else {
                dl.fill(cell,keyboardGridColor(row));
                if(row.background)dl.fill(cell,withAlpha(0xff000000u|*row.background,.18f));
                else if(row.markedDegree && highlightFamily)dl.fill(cell,withAlpha(t.accent,.12f));
            }
            if(h>=3 || row.periodBoundary || row.groupBoundary)
                dl.hline(region.x,region.right(),bottom,row.periodBoundary?t.gridOctave:row.groupBoundary?t.gridTuning:t.gridStep);
        }
        if(keyboardFace) {
            std::map<float,float> occupied;
            for(const auto &group:labels)for(const auto &label:group) {
                const auto &box=label.box;
                const auto next=occupied.lower_bound(box.y);
                if((next!=occupied.end() && next->first<box.bottom()+1) ||
                   (next!=occupied.begin() && std::prev(next)->second+1>box.y))continue;
                occupied.emplace(box.y,box.bottom());
                if(label.compact)dl.fill(box,withAlpha(t.panelDark,.8f));
                // Match the reference key's right inset without re-centering the fitted line vertically.
                const auto text=font.ellipsize(label.name,label.size,std::max(0.f,box.w-8));
                const float x=std::floor(box.right()-4-font.measure(text,label.size));
                dl.pushClip(box);
                dl.text(font,x,box.y,text,label.ink,label.size);
                dl.popClip();
            }
        }
        dl.popClip();
    };
    if(tuningKeys)drawTuningRows(keyBeat,keys,true);
    if(hasReferenceRows || !tuningKeys)for(int key = int(std::floor(lowMidi_)); key <= int(std::ceil(highMidi_)); ++key) {
        const float bottom = yOf(rowReference * std::exp2((key - 69 - .5) / 12.0));
        const float top = yOf(rowReference * std::exp2((key - 69 + .5) / 12.0));
        const bool black = !drumKeys && blackKey(key);
        const int pc = ((key % 12) + 12) % 12;
        if(hasReferenceRows) {
            dl.fill({grid.x,top,width,bottom-top},black?t.gridRowBlack:t.gridRowWhite);
            if(!customPitchCells)basePitchLines.emplace_back(std::floor(bottom),pc==0?t.gridOctave:t.gridStep);
        }
        if(tuningKeys)continue;
        // Keyboard: white keys full width, black keys shortened, FL style.
        const bool down = soundingKeys.contains(key);
        const float keyHeight = bottom - top;
        const float blackWidth = keys.w * .62f;
        const float glow = rightKey == key && !rightTunedKey ? rightKeyGlow : 0.f;
        if(black) {
            dl.fill({keys.x, top, keys.w, keyHeight}, t.keyWhite);
            const auto face = down ? t.keyBlackDown : t.keyBlack;
            dl.roundFill({keys.x, top, blackWidth, keyHeight}, 1.5f, glow > 0.f ? gui::mix(face, editBlack, glow * .9f) : face);
        } else {
            const auto face = down ? t.keyWhiteDown : t.keyWhite;
            dl.fill({keys.x, top, keys.w, bottom - top}, glow > 0.f ? gui::mix(face, t.blue, glow * .65f) : face);
        }
        dl.hline(keys.x, keys.right(), std::floor(bottom), pc == 0 || pc == 5 ? t.keyEdge : withAlpha(t.keyEdge, .45f));
        const auto sound = drumName(key);
        const bool silent = drumKeys && sound.empty();
        if(teachAudition && !silent && !black)offerKey({keys.x,top,keys.w,keyHeight},!drumKeys && key==60);
        const auto *mark = silent ? nullptr : instrumentKeyLabel(channel,key,drumLabelPitch(key));
        const auto name = mark ? std::string_view(mark->name) : sound;
        const bool marked = !name.empty();
        const bool blackKeyName = black && !frequencyView();
        const bool showPitch = keyHeight > (blackKeyName ? 11 : 8) && showPitchLabel(key) &&
                               (!silent || channel.kind=="drumpad") && !(mark && mark->hidePitchName);
        const int fontSize = int(std::clamp(keyHeight - 2, 8.f, float(t.smallFont)));
        std::string pitch;
        if (showPitch) {
            const double hz=standardHz(key)*rowReference/440.;
            if(frequencyView()) {char buffer[32];std::snprintf(buffer,sizeof(buffer),"%.1f",hz);pitch=buffer;}
            else if(keyRows)pitch=displayPitch(g().font(),*keyRows,hz);
            else if(rollKeyboard_.bothNames)pitch=parallelReferenceName(
                describePitch(hz,document_.referenceHz,flatNames_),hz,document_.referenceHz,flatNames_);
            else pitch=std::string(pitchClassName(pc,flatNames_))+std::to_string((key-pc)/12-1);
        }
        if (!name.empty()) {
            const auto ink = black ? t.keyWhite : t.keyBlack;
            if (keyHeight >= 5)
                dl.roundFill({keys.x + 3, top + 2, 2, keyHeight - 4}, 1, withAlpha(ink, .52f));
            if (keyHeight > 8) {
                const float pitchWidth = showPitch ? std::ceil(g().font().measure(pitch, fontSize)) + 8 : 0;
                const float space = black ? std::min(blackWidth, keys.w - pitchWidth) : keys.w - pitchWidth;
                if (space > 12)
                    dl.textIn(g().font(), {keys.x + 8, top, space - 11, keyHeight}, name, ink, fontSize);
            }
        }
        if (showPitch) {
            const bool pitchOnBlack = blackKeyName && !marked;
            const float faceWidth = pitchOnBlack ? blackWidth : keys.w;
            const float faceLeft = marked && black ? keys.x + blackWidth : keys.x;
            const auto color = pitchOnBlack ? (down && glow > 0.f ? gui::mix(t.textOnAccent, t.keyWhite, glow) : down ? t.textOnAccent : t.keyWhite) :
                !marked && pc == 0 ? t.keyBlack : t.keyLabel;
            dl.textIn(g().font(), {faceLeft + 4, top, keys.x + faceWidth - faceLeft - 8, keyHeight},
                      pitch, color, fontSize, gui::Align::Right);
        }
    }
    if(teachAudition && !auditionFace.empty()) {
        guideMark("roll-keys",auditionFace);
        if(!middleC || tuningKeys || frequencyView() || !showPitchLabel(60))
            guide_.prompt="Hold the highlighted key with the left mouse button. Release it to stop. You can try the keys above and below it too.";
    }
    dl.vline(keys.right() - 1, keys.y, keys.bottom(), t.border);
    dl.popClip();
    gui::drawSkin(dl, grid, t, gui::SkinSurface::PianoRoll);
    dl.pushClip(grid);
    const double pitchPadding=2.;
    const auto minHz=freqAt(grid.bottom())/pitchPadding,maxHz=freqAt(grid.y)*pitchPadding;
    std::vector<double> pitchDegrees;
    std::vector<float> pitchBoundaries;
    if(!drumKeys && hasReferenceRows && (document_.pitchSnap || baseAxis)) pitchDegrees=tuningGrid(document_,minHz,maxHz,pitchGrid);
    if(customPitchCells){
        pitchBoundaries.reserve(pitchDegrees.size());
        for(std::size_t i=pitchDegrees.size();i>1;--i){
            const auto boundary=yOf(std::exp2((std::log2(pitchDegrees[i-1])+std::log2(pitchDegrees[i-2]))*.5));
            pitchBoundaries.push_back(boundary);
            if(boundary>=grid.y && boundary<=grid.bottom())
                basePitchLines.emplace_back(std::floor(boundary), t.gridTuning);
        }
    }
    const double endBeat = firstBeat_ + width / beatWidth_;
    struct MarkerPitchCells {TuningSnapGrid tuning;std::vector<float> boundaries;};
    std::optional<TuningSnapGrid> baseDisplayTuning;
    if(!drumKeys && hasReferenceRows && (document_.pitchSnap || baseAxis))baseDisplayTuning.emplace(document_,pitchGrid);
    const auto makePitchCells = [&](const PatternPitchGrid &pitch,const TuningSnapGrid *axis) {
        MarkerPitchCells cells{TuningSnapGrid(document_,&pitch),{}};
        const auto degrees=tuningGrid(document_,frequencyAt(grid.bottom(),axis)/pitchPadding,
                                      frequencyAt(grid.y,axis)*pitchPadding,&pitch);
        cells.boundaries.reserve(degrees.size());
        for (std::size_t n = degrees.size(); n > 1; --n)
            cells.boundaries.push_back(projectY(std::exp2((std::log2(degrees[n-1])+std::log2(degrees[n-2]))*.5),axis));
        return cells;
    };
    struct MarkerDisplayRows {
        std::optional<PatternPitchGrid> grid;
        std::optional<MarkerPitchCells> cells;
    };
    std::vector<MarkerDisplayRows> markerRows;
    markerRows.reserve(snapMarkers.size());
    for (const auto &marker : snapMarkers)
        markerRows.push_back({marker.scaleFold || !marker.disabledDegrees.empty() ? marker.scaleGrid : markerChromaticGrid(marker), {}});
    const auto displayRows = [&](const Marker *snapMarker,const TuningSnapGrid *axis) -> const MarkerPitchCells * {
        if (snapMarker) {
            auto &rows = markerRows[std::size_t(snapMarker - snapMarkers.data())];
            if (rows.grid) {
                if (!rows.cells) rows.cells.emplace(makePitchCells(*rows.grid,axis));
                return &*rows.cells;
            }
        }
        return nullptr;
    };
    const auto pitchCell = [&](double hz, const TuningSnapGrid &tuning,const TuningSnapGrid *axis) {
        const auto [lower,upper]=tuning.rowBounds(hz);
        return std::pair{projectY(upper,axis),projectY(lower,axis)};
    };
    constexpr double pitchTolerance = .01;
    const auto isOutsideNamedScale = [&](double hz, const Marker *marker) {
        if (!marker || (!marker->scaleSnap && !marker->scaleFold) || !findMarkerScale(marker->scaleId)) return false;
        if (!marker->scaleTemperament.empty()) {
            const auto temperament = markerTemperamentGrid(*marker);
            return std::abs(hzToCents(hz, tuningSnap(hz, document_, &temperament))) < pitchTolerance;
        }
        const double root = document_.referenceHz * std::exp2(marker->scaleGrid->scale.rootCents / 1200.);
        return std::abs(hzToCents(hz, edoSnap(hz, 12, root))) < pitchTolerance;
    };
    const auto drawBasePitchLines = [&](float left, float right) {
        for (const auto &[y, color] : basePitchLines) dl.hline(left, right, y, color);
    };
    const double firstScaleBeat = scaleChanges.empty() ? endBeat :
        std::min(endBeat, scaleChanges.front()->at.value());
    if(hasTunedRows) {
        double from=firstBeat_;
        for(const auto &marker:keyboardMarkers) {
            const double boundary=marker.at.value();
            if(boundary<=from || boundary>=endBeat)continue;
            if(tunedAt(from))drawTuningRows(from,{xOf(from),grid.y,xOf(boundary)-xOf(from),height},false);
            from=boundary;
        }
        if(tunedAt(from))drawTuningRows(from,{xOf(from),grid.y,grid.right()-xOf(from),height},false);
    }
    if(hasReferenceRows && !tunedAt(firstBeat_) && firstScaleBeat>firstBeat_)
        drawBasePitchLines(grid.x,xOf(firstScaleBeat));
    if(hasReferenceRows)for(std::size_t i=0;i<scaleChanges.size();++i){
        const auto *marker=scaleChanges[i];
        const double start=std::max(double(firstBeat_),marker->at.value());
        const double end=std::min(endBeat,i+1<scaleChanges.size()?scaleChanges[i+1]->at.value():endBeat);
        if(start>=end)continue;
        const auto *axis=axisAt(start);
        const auto activeGrid=marker->rollGrid();
        const auto degrees=tuningGrid(document_,frequencyAt(grid.bottom(),axis)/pitchPadding,
                                     frequencyAt(grid.y,axis)*pitchPadding,&activeGrid);
        const bool highlightFamily=selectiveScaleFamily(marker) && !marker->scaleFold;
        const auto drawHighlights = [&](double from, double to, const Marker *snapMarker) {
            if(tunedAt(from))return;
            const float x = xOf(from);
            const float edgeX = xOf(to);
            const float w = edgeX - x;
            const auto background = [&](double hz) -> std::optional<Rgba> {
                if (!marker->appearance.backgroundEnabled) return {};
                if (const auto found=appearances.find(marker);found!=appearances.end()) {
                    const auto &visual=*found->second;
                    if (!marker->appearance.degrees.empty()) {
                        if (const auto match=visual.layout.match(hz)) {
                            const auto style=marker->appearance.degrees.find(match->id);
                            if (style!=marker->appearance.degrees.end())
                                if (const auto rgb=appearanceColor(style->second.background))
                                    return withAlpha(0xff000000u|*rgb,.18f);
                        }
                    }
                    if (marker->appearance.frameworkBackground && visual.notation)
                        if (const auto rgb=visual.notation->label(hz).rgb)
                            return withAlpha(0xff000000u|*rgb,.15f);
                }
                if(highlightFamily)return withAlpha(t.accent,.12f);
                return {};
            };
            const auto *cells = displayRows(snapMarker,axis);
            const auto equal=markerAxes.find(marker);
            if(document_.pitchSnap || axis) {
                const auto &tuning=equal!=markerAxes.end()?equal->second:cells?cells->tuning:*baseDisplayTuning;
                std::optional<std::pair<float, float>> previous;
                for(const double degree : degrees) {
                    const auto cell = pitchCell(degree,tuning,axis);
                    if(cell == previous) continue;
                    previous = cell;
                    const auto [top, bottom] = cell;
                    if(bottom > grid.y && top < grid.bottom())
                        if (const auto color=background(degree)) dl.fill({x, top, w, bottom - top}, *color);
                }
                if (equal!=markerAxes.end()) {
                    for (const auto degree:degrees) {
                        const auto [top,bottom]=pitchCell(degree,tuning,axis);
                        if(top>=grid.y && top<=grid.bottom())dl.hline(x,edgeX,std::floor(top),t.gridTuning);
                        if(degree==degrees.front() && bottom>=grid.y && bottom<=grid.bottom())
                            dl.hline(x,edgeX,std::floor(bottom),t.gridTuning);
                    }
                    return;
                }
                if (cells) {
                    for (const float boundary : cells->boundaries)
                        if (boundary >= grid.y && boundary <= grid.bottom())
                            dl.hline(x, edgeX, std::floor(boundary), t.gridTuning);
                } else drawBasePitchLines(x, edgeX);
                return;
            }
            const TuningSnapGrid markerTuning(document_,&activeGrid);
            for (const double degree:degrees) {
                if (const auto color=background(degree)) {
                    const bool styled=marker->appearance.frameworkBackground || *color!=withAlpha(t.accent,.12f);
                    const auto [top,bottom]=pitchCell(degree,markerTuning,axis);
                    if (bottom<=grid.y || top>=grid.bottom()) continue;
                    if (styled)dl.fill({x,top,w,bottom-top},*color);
                    else {
                        const auto center=yOf(degree);
                        const auto half=std::clamp(std::min(center-top,bottom-center)*.75f,1.f,7.f);
                        dl.fill({x,center-half,w,half*2},*color);
                    }
                }
            }
            drawBasePitchLines(x, edgeX);
        };
        double from = start;
        const auto *active = snapMarkerAt(from);
        for(const auto &snapMarker : snapMarkers) {
            const double boundary = snapMarker.at.value();
            if(boundary <= start || boundary >= end) continue;
            if(boundary > from) drawHighlights(from, boundary, active);
            from = boundary;
            active = &snapMarker;
        }
        drawHighlights(from, end, active);
    }
    // Root-relative background labels are independent of the directed
    // interval under the pointer. Draw beneath notes, once per visible region.
    if(!drumKeys && !document_.intervalMappings.empty()) {
        std::vector<double> boundaries{firstBeat_,endBeat};
        for(const auto &m:document_.markers) {
            if(m.type!="scale" || (!m.channelId.empty() && m.channelId!=channelId) ||
                (!m.patternId.empty() && m.patternId!=pattern.id))continue;
            const double at=m.at.value()+(m.patternId.empty()?window.local-window.origin:0.);
            if(at>firstBeat_ && at<endBeat)boundaries.push_back(at);
        }
        std::ranges::sort(boundaries);
        const Marker *last=nullptr;
        MappingView mappings;
        for(std::size_t i=1;i<boundaries.size();++i) {
            const double from=boundaries[i-1];
            const auto *active=mappings.at(document_,pattern.id,channelId,from,window.origin+from-window.local);
            if(active==last || boundaries[i]<=from)continue;
            last=active;
            const float x=std::max(grid.x,xOf(from))+5.f;
            const float w=std::min(90.f,xOf(boundaries[i])-x-3);
            if(w<28.f || !active || !active->mapping.get().active())continue;
            const auto &s=active->mapping.get();
            if(!s.snap.autoLabel && s.spellings.empty())continue;
            const auto *candidates=markerCandidates(active);
            if(!candidates)continue;
            auto &labels=nominalGridCache_->labels;
            const auto &axis=candidates->grid();
            if(labels.empty() && s.snap.autoLabel)labels=candidates->degrees();
            const double low=hzToCents(frequencyAt(grid.bottom(),axisAt(from)),document_.referenceHz);
            const double high=hzToCents(frequencyAt(grid.y,axisAt(from)),document_.referenceHz);
            float previous=grid.bottom()+t.smallFont;
            const int first=axis.bounded?0:std::clamp(int(std::floor((low-axis.root)/axis.period))-1,-10000,10000);
            const int final=axis.bounded?0:std::clamp(int(std::ceil((high-axis.root)/axis.period))+1,-10000,10000);
            for(int cycle=first;cycle<=final && cycle-first<128;++cycle)
                for(std::size_t j=0;j<axis.rows.size();++j) {
                    const auto &row=axis.rows[j];
                    const double cents=row.cents+cycle*axis.period;
                    if(cents<low || cents>high)continue;
                    const auto y=yAt(document_.referenceHz*std::exp2(cents/1200.),from);
                    if(y<grid.y+t.smallFont*.5f || previous-y<t.smallFont+1)continue;
                    const auto *confirmed=confirmedDegree(s,row.degree);
                    const bool suggested=s.snap.autoLabel && !labels[j].choices.empty();
                    if(!suggested && !confirmed)continue;
                    const auto ratio=confirmed?confirmed->primary:labels[j].choices.front().ratio;
                    const auto label=displayedRatio(ratio,row.cents-axis.root,confirmed || labels[j].choices.front().named());
                    dl.text(g().font(),x,y-t.smallFont*.5f,label,withAlpha(confirmed?t.accent:t.textDim,.79f),t.smallFont,w);
                    previous=y;
                }
        }
    }
    // ----- time grid
    std::vector<TimelineBarLabel> bars;
    dl.popClip();
    dl.fill(lane, t.panelInset);
    dl.pushClip({grid.x, grid.y, grid.w, lane.bottom() - grid.y});
    const auto laneBar = gui::mix(t.panelInset, t.text, .20f);
    const auto laneBeatLine = gui::mix(t.panelInset, t.text, .13f);
    const auto laneStep = gui::mix(t.panelInset, t.text, .07f);
    const auto drawTimeLine = [&](double at, gui::Rgba gridColor, gui::Rgba laneColor) {
        const float px = std::floor(xOf(at));
        dl.vline(px, grid.y, grid.bottom(), gridColor);
        dl.vline(px, lane.y, lane.bottom(), laneColor);
    };
    forEachTimelineBar(meterMarks, firstRulerBeat(g(), firstBeat_, beatWidth_), endBeat, beatWidth_,
        [&](const MeterPosition &meter, double next, bool meterChange) {
            const double bar = meter.barStart;
            const double step=timeGridStep(meter);
            if(timeGridMode_==TimeGridMode::Fraction && step*beatWidth_>=6)
                for(int division = std::max(1, int(std::ceil((firstBeat_ - bar) / step)));
                    bar+division*step < next-1e-8 && bar+division*step <= endBeat; ++division)
                    drawTimeLine(bar+division*step, t.gridStep, laneStep);
            const double beatStep = 4. / meter.denominator;
            drawTimeLine(bar, t.gridBar, laneBar);
            if (beatStep * beatWidth_ >= 4)
                for (int beat = 1; beat < meter.numerator && bar + beat * beatStep < next - 1e-8; ++beat)
                    drawTimeLine(bar + beat * beatStep, t.gridBeat, laneBeatLine);
            bars.push_back({xOf(bar), meter.bar, meter.numerator * beatStep * beatWidth_, meterChange});
        });
    dl.popClip();
    dl.pushClip(grid);
    if(harmonics_ && std::isfinite(harmonicRoot_) && harmonicRoot_ > 0) {
        const int count = int(std::min(512.0, std::floor(freqAt(grid.y) / harmonicRoot_)));
        for(int k = 1; k <= count; ++k) {
            const float py = yOf(k * harmonicRoot_);
            if(py < grid.y || py > grid.bottom())continue;
            dl.hline(grid.x, grid.right(), py, withAlpha(t.yellow, .6f));
            char label[48];
            std::snprintf(label, sizeof(label), "H%d %.2f Hz", k, k * harmonicRoot_);
            dl.text(g().font(), grid.x + 6, py - 13, label, withAlpha(t.yellow, .85f), t.smallFont);
        }
    }
    bool rangeHere = rollTimeRange_ && rollTimeRange_->patternId == pattern.id;
    const bool rangeModifier = g().shift() || g().ctrl();
    const float rangeCursor = rangeHere ? xOf(rollTimeRange_->start) : rulerRect.x;
    const Rect rangeCursorHit = Rect{rangeCursor - 8, rulerRect.bottom() - 14, 16, 22}
        .intersect({rulerRect.x, rulerRect.bottom() - 14, rulerRect.w, 22});
    const bool canClearRange = rangeHere && !zoomDragging && !rangeModifier && !recordingOwnsTimeline();
    const auto clearRollRange = [&] {
        if (rollPreview_ && !rollPreview_->wholePattern) stop();
        rollTimeRange_.reset();
        rangeHere = false;
        g().requestRedraw();
    };
    // Take the second click anywhere in the ruler before the seek or marker
    // widgets see it. The triangle also extends into the note grid.
    const bool rulerDoubleClick=g().doubleClicked() && rulerRect.contains(g().leftPressPosition());
    dl.popClip();
    const auto rangeHandle=g().behavior(g().id("roll-range-cursor"),
        rulerDoubleClick?rulerRect:rangeCursorHit.intersect(grid),canClearRange);
    dl.pushClip(grid);
    const bool rangeClearedByDoubleClick=rangeHandle.doubleClicked;
    if (rangeClearedByDoubleClick) clearRollRange();
    if (rangeHandle.hovered) g().hint(L("Double-click to clear the audition range."));
    if(rangeHere){
        const float start=xOf(rollTimeRange_->start),end=xOf(rollTimeRange_->end);
        dl.fill({start,grid.y,end-start,grid.h},withAlpha(t.selection,.12f));
        dl.vline(start,grid.y,grid.bottom(),withAlpha(t.playhead,.7f));
        dl.vline(end,grid.y,grid.bottom(),withAlpha(t.playhead,.7f));
    }
    const auto press = g().behavior(gridId, grid, !zoomDragging && !rangeClearedByDoubleClick);
    const bool inside = press.hovered;
    const bool tool = !g().ctrl() && !(adaptiveMode() && !pattern.audioClip);
    const bool rightShiftAtPress=(g().leftPressMods() & gui::ModRightShift)!=0;
    const bool startSlice=press.pressed && tool && rollTool_==RollTool::Slice && !rightShiftAtPress &&
        !selecting_ && !erasing_ && !dragging_ && !g().modalOpen();
    if(startSlice)rollSlice_=RollSlice{g().leftPressPosition(),pattern.id,channelId,{}};
    if(rollSlice_ && (rollSlice_->pattern!=pattern.id || rollSlice_->channel!=channelId ||
       rollTool_!=RollTool::Slice || g().focusLost() || g().modalOpen() ||
       g().key(Key::Escape,gui::ModNone,false) || (!g().isActive(gridId) && !press.released))) {
        if(g().isActive(gridId))g().clearActive();
        rollSlice_.reset();
        g().requestRedraw();
    }
    const bool slicing=rollSlice_.has_value();
    if(slicing) {
        const auto deltaX=mouse.x-rollSlice_->origin.x,deltaY=mouse.y-rollSlice_->origin.y;
        rollSlice_->moved|=deltaX*deltaX+deltaY*deltaY>=16.f;
    }
    const bool drawSlice=slicing && rollSlice_->moved;
    const auto sliceBeat=[&](double x) {return snapBeat(firstBeat_+(x-grid.x)/beatWidth_);};
    const auto canSplit=[](const Note &note,double beat) {
        return beat-note.start.value()>=.001 && note.start.value()+note.duration.value()-beat>=.001;
    };
    std::vector<std::pair<std::size_t,double>> sliceCuts;
    const bool linkMode=(manualLinkMode() || rollSlideMode_) && !pattern.audioClip;
    if(!rollLinks_.pattern.empty() && (!linkMode || rollLinks_.pattern!=pattern.id ||
       rollLinks_.channel!=channelId || rollLinks_.slides!=rollSlideMode_ ||
       (!selecting_ && (!noteSelection_.empty() || !selected_.empty()))))rollLinks_={};
    if(!linking && press.pressed && !erasing_ && ((rollTool_ == RollTool::Select && !rightShiftAtPress) || !tool)) {
        selecting_ = true;
        const auto origin=g().leftPressPosition();
        rollSelectionBeat_=firstBeat_+double(origin.x-grid.x)/beatWidth_;
        rollSelectionRow_=highMidi_-double(origin.y-grid.y)/height*(highMidi_-lowMidi_);
        const auto modifiers=g().leftPressMods();
        const bool ctrl=modifiers & gui::ModCtrl;
        const bool shift=modifiers & gui::ModShift;
        // Latch the target on press. Releasing Alt before the mouse must
        // not turn a link marquee into a note selection (or vice versa).
        const bool pitchBox=linkMode && !rollSlideMode_;
        const bool selectEdges=linkMode && (rollSlideMode_ || (ctrl && (modifiers & gui::ModAlt)));
        if(linkMode) {
            rollSlideSource_.clear();
            rollPitchLinkGesture_={};
            if(selectEdges)rollLinks_.begin(pattern.id,channelId,rollSlideMode_,shift,ctrl);
            else rollLinks_={};
        }
        rollSelectionToggle_=ctrl && (shift || pitchBox);
        rollSelectionBase_=shift && !(pitchBox && selectEdges)?effectiveNoteSelection():std::unordered_set<std::string>{};
        if(pitchBox && selectEdges)noteSelection_.clear();
        else if(pitchBox && ctrl)noteSelection_=effectiveNoteSelection();
        selected_.clear();
    } else if(!selecting_ && (press.pressed || (inside && g().pressed(1) && !rollSlideMode_)))rollLinks_={};
    std::optional<Rect> selectionBox;
    const bool selectingLinks=selecting_ && linkMode && !rollLinks_.pattern.empty();
    const bool pitchLinksOnly=selectingLinks && !rollSlideMode_;
    if(selecting_) {
        const float x=std::clamp(mouse.x,grid.x,grid.right());
        const float y=std::clamp(mouse.y,grid.y,grid.bottom());
        const auto origin=selectionOrigin();
        const float width=std::abs(x-origin.x), height=std::abs(y-origin.y);
        if(width>=2 || height>=2) {
            selectionBox=Rect{std::min(origin.x,x),std::min(origin.y,y),std::max(1.f,width),std::max(1.f,height)};
            if(g().down(0))dl.fill(selectionBox->intersect(grid),t.selection);
        }
        // Ctrl-click toggles one note. A real box starts afresh unless
        // Shift was held, matching normal piano-roll box selection.
        if(selectionBox || !manualLinkMode() || !rollSelectionToggle_)noteSelection_=rollSelectionBase_;
    }
    const auto linkBox=selectingLinks?selectionBox:std::nullopt;
    const bool clickLink=selectingLinks && !selectionBox && !g().down(0) && grid.contains(mouse);
    const bool previewLinks=selectingLinks && !rollLinks_.selected.empty();
    if(selectingLinks)rollLinks_.updateBox();
    // ----- notes
    rollTimeIndex_.sync(notes);
    const auto visibleNotes=rollTimeIndex_.query(double(firstBeat_)-6./beatWidth_,double(firstBeat_)+(grid.w+6)/beatWidth_);
    const float noteHalf = std::clamp(height / (highMidi_ - lowMidi_) * .45f, 4.f, 10.f);
    Rect lessonNotes{};
    // Offer an empty spot near each successive beat, even when the user
    // starts the exercise in a populated pattern. Never aim at a note edge.
    std::array<Rect,15> lessonCells{};
    std::array<Rect,15> pairedCells{};
    const Marker *compareAt=nullptr;
    const bool compareSnap=guide_.open && guide_.wanted=="roll-snap" && guide_.rollCue==RollCue::Place;
    if(compareSnap){
        // Reserve an empty place on both sides of a real scale change. Prefer
        // the C4 +50 marker from the preceding lesson, even in a busy project.
        for(const auto &m:snapMarkers)if(m.at.value()>0) {
            if(!compareAt)compareAt=&m;
            if(m.scaleRoot==0 && m.scaleRootOctave==4 && std::abs(m.scaleRootOffsetCents-50.)<.0001){
                compareAt=&m;
                break;
            }
        }
        if(!compareAt)guide_.rollCue=RollCue::None;
        else {
            const double boundary=compareAt->at.value();
            const auto prior=std::ranges::find(notes,guide_.editNote,&Note::id);
            guide_.armed=prior!=notes.end() && prior->channelId==channelId && prior->start.value()<boundary;
            if(!guide_.armed)guide_.editNote.clear();
            const auto y=guide_.armed?yAt(prior->pitch.hz(document_.referenceHz),prior->start.value()):grid.cy();
            const auto right=grid.right()-16.f;
            const auto left=grid.x+16.f;
            const auto edge=xOf(boundary);
            const auto before=edge-std::max(32.f,beatWidth_*float(lastNoteLength_));
            const auto after=std::min(right,edge+std::max(24.f,beatWidth_*.5f));
            for(int i=0;i<int(lessonCells.size());++i) {
                const auto cy=guide_.armed?y:y+float((i+1)/2)*(i%2==0?1:-1)*std::max(16.f,2.5f*noteHalf);
                const auto ax=std::max(left,before);
                const auto bx=after+(guide_.armed?float(i)*26.f:0.f);
                if(bx>right || bx<left || cy<grid.y+8 || cy>grid.bottom()-8 ||
                   snapBeat(firstBeat_+(bx-grid.x)/beatWidth_)<boundary-1e-8)continue;
                const Rect b{bx-9,cy-6,18,12};
                if(guide_.armed)lessonCells[i]=b;
                else if(ax<edge-10 && snapBeat(firstBeat_+(ax-grid.x)/beatWidth_)<boundary-1e-8){
                    lessonCells[i]={ax-9,cy-6,18,12};
                    pairedCells[i]=b;
                }
            }
        }
    } else if(guide_.rollCue==RollCue::Place){
        constexpr float rows[]{.58f,.46f,.34f,.72f,.22f};
        for(std::size_t i=0;i<lessonCells.size();++i){
            const auto col=(guide_.notesAdded+i/5)%3;
            const auto cx=grid.x+grid.w*(.20f+.24f*float(col));
            const auto cy=grid.y+grid.h*rows[(i+col)%5];
            lessonCells[i]=Rect{cx-11,cy-7,22,14}.intersect(grid.shrink(2));
        }
    }
    int lessonCount=0;
    const auto noteHalfAt = [&](float y) {
        const auto lower = std::upper_bound(pitchBoundaries.begin(), pitchBoundaries.end(), y);
        if(lower == pitchBoundaries.begin() || lower == pitchBoundaries.end())return noteHalf;
        // Use the cell height so an off-grid pitch near an edge keeps a visible body.
        return std::clamp((*lower - *std::prev(lower)) * .42f, 3.5f, noteHalf);
    };
    int hit = -1, ghostHit = -1;
    const Marker *hitSnapMarker = nullptr;
    bool hitOffPitchGrid = false;
    float nearest = std::numeric_limits<float>::infinity();
    float nearestGhost = nearest;
    static thread_local PitchLabelCache labels;
    const auto appearanceMarker = [&](const Note &note) -> const Marker * {
        if (appearances.empty() || note.channelId != channelId) return nullptr;
        const auto next=std::ranges::upper_bound(scaleChanges,note.start.value()+1e-8,{},[](const Marker *m){return m->at.value();});
        return next == scaleChanges.begin() ? nullptr : *std::prev(next);
    };
    const auto frameworkLabel = [&](const Note &note, double hz) -> std::optional<FrameworkPitchLabel> {
        const auto *marker = appearanceMarker(note);
        const auto found = appearances.find(marker);
        auto label=found==appearances.end()?std::optional<FrameworkPitchLabel>{}:
            appearanceLabel(*marker,*found->second,hz,document_.referenceHz,g().font());
        if(rollNotation_==RollNotation::Color && note.channelId==channelId &&
           (!marker || marker->appearance.noteColorsEnabled) && !(label && label->rgb)) {
            auto &rows=rowsAt(note.start.value());
            if(rows.resolved()==RollNotation::Color) {
                const auto &row=rows.at(hz);
                if(std::abs(hzToCents(hz,row.frequency))<.005)return row.spelling;
            }
        }
        return label;
    };
    const auto displayNoteColor = [&](const Note &note, Rgba fallback) {
        if (note.noteColor) return noteColor(note.noteColor, t);
        if (const auto label = frameworkLabel(note, note.pitch.hz(document_.referenceHz)); label && label->rgb)
            return Rgba{0xff000000u | *label->rgb};
        return fallback;
    };
    std::string customNoteLabel;
    const auto noteChannel=[&](const Note &note) -> const Channel * {
        if(note.channelId==channelId)return &channel;
        const auto found=std::ranges::find(document_.channels,note.channelId,&Channel::id);
        return found==document_.channels.end()?nullptr:&*found;
    };
    const auto noteLabelAt = [&](const Note &note, double hz, const FrameworkPitchLabel *framework = nullptr) -> std::string_view {
        const bool noteTuned=tunedAt(note.start.value());
        if(drumKeys && note.channelId==channelId) {
            const int key=keyForHz(hz);
            const auto sound=drumName(key);
            if(sound.empty())return {};
            if(const auto *mark=instrumentKeyLabel(channel,key,drumLabelPitch(key));mark && !mark->name.empty())return mark->name;
            return sound;
        }
        if(!drumKeys && (tunedNoteNotation(noteTuned) || (noteTuned && frequencyView()))) {
            auto &model=rowsAt(note.start.value());
            const auto &row=model.at(hz);
            if(noteTuned && !frequencyView())if(const auto *source=noteChannel(note);
                source && (!source->tunedKeyLabels.empty() || !source->keyLabels.empty())) {
                const int midi=keyForHz(row.frequency);
                if(const auto *mark=instrumentKeyLabel(*source,midi,tunedKeyIdentity(row.frequency,document_.referenceHz,midi));
                    mark && mark->hidePitchName)
                    return mark->name.empty()?labels.get(hz,document_.referenceHz,flatNames_).frequency:mark->name;
            }
            if(!(row.face==KeyFace::White?showWhiteNoteLabels_:showBlackNoteLabels_))return {};
            customNoteLabel=displayPitch(g().font(),row,model.label(hz));
            return customNoteLabel;
        }
        const auto key = keyForHz(hz);
        if (!showPitchLabel(key)) return {};
        if (frequencyView()) return labels.get(hz, document_.referenceHz, flatNames_).frequency;
        if (framework && !framework->name.empty()) return framework->name;
        if (const auto *source=noteChannel(note)) {
            const auto mark = source->keyLabels.find(key);
            if (mark != source->keyLabels.end() && mark->second.hidePitchName) {
                const auto &name = mark->second.name;
                const auto &pitch = labels.get(hz, document_.referenceHz, flatNames_);
                if (name.empty()) return pitch.frequency;
                if (pitch.cents == 0) return name;
                const auto suffix = std::string_view(pitch.name).find(' ');
                if (suffix == std::string_view::npos) return name;
                customNoteLabel = name;
                customNoteLabel.append(std::string_view(pitch.name).substr(suffix));
                return customNoteLabel;
            }
        }
        const auto &label = labels.get(hz, document_.referenceHz, flatNames_);
        if (const auto *marker = appearanceMarker(note))
            if (auto named = replacePitchOctaveLabel(marker->appearance, label.name)) {
                customNoteLabel = std::move(*named);
                return customNoteLabel;
            }
        if(rollKeyboard_.bothNames) {
            customNoteLabel=parallelReferenceName(label,hz,document_.referenceHz,flatNames_);
            return customNoteLabel;
        }
        return label.name;
    };
    const gui::Vec2 erasePoint{
        std::clamp(mouse.x,grid.x,std::max(grid.x,grid.right()-1.f)),
        std::clamp(mouse.y,grid.y,std::max(grid.y,grid.bottom()-1.f))};
    const auto hitPoint = press.pressed ? g().leftPressPosition() : eraseDrag ? erasePoint : mouse;
    std::unordered_set<std::string> sweptNotes;
    Rect hitNoteBody{};
    const auto resizeHandle = [&](Rect body) {
        const float width = rollSlideMode_ && !pattern.audioClip ? std::clamp(body.w * .28f, 3.f, 7.f) : 7.f;
        return body.takeRight(width);
    };
    const auto slideHandle = [&](Rect body) {
        if (!rollSlideMode_ || pattern.audioClip || body.w < 7.f || body.h < 6.f) return Rect{};
        return body.cutRight(resizeHandle(body).w).takeRight(std::min(body.w * .5f, std::clamp(body.h * .9f, 18.f, 24.f)));
    };
    const auto findSlideNote = [&](const std::string &id) -> Note * {
        if (id.empty()) return nullptr;
        const auto it = std::ranges::find(notes, id, &Note::id);
        return it != notes.end() && it->channelId == channelId ? &*it : nullptr;
    };
    auto *pendingSlide = rollSlideMode_ ? findSlideNote(rollSlideSource_) : nullptr;
    if (!pendingSlide || !pendingSlide->slide) {
        pendingSlide = nullptr;
        rollSlideSource_.clear();
    }
    const bool pickSlideTarget = pendingSlide && inside && !g().popupOpen();
    const bool showSlides = !pattern.audioClip && std::ranges::any_of(notes, [&](const Note &n) {
        return n.channelId == channelId && n.slide && !n.slide->target.empty();
    });
    const auto slideDestinations=showSlides?noteSlideDestinations(pattern,false):std::vector<std::size_t>{};
    const auto slideEntries=noteSlideEntries(pattern,slideDestinations);
    const auto slideEntry=[&](std::size_t index) {return slideEntries.empty()?NoteSlideEntry{}:slideEntries[index];};
    std::unordered_map<std::string_view, const Note *> slideNotes;
    std::unordered_set<std::string_view> pitchLinkedIds;
    std::unordered_map<const Note *, float> pitchLinkCenters;
    for(const auto &note:notes)if(!note.pitchLinks.empty()) {
        pitchLinkedIds.insert(note.id);
        for(const auto &link:note.pitchLinks)pitchLinkedIds.insert(link.source);
    }
    std::unordered_set<std::string_view> linkedSlideSources;
    std::unordered_set<std::string_view> occupiedSlideTargets;
    const bool teachSlide=guide_.open && guide_.wanted=="roll-slide" && !guide_.observed &&
                          rollSlideMode_ && rollTool_==RollTool::Draw && !guide_.layer;
    if (showSlides) {
        for (const auto &note : notes)
            if (note.channelId == channelId) slideNotes.emplace(note.id, &note);
        if (rollSlideMode_) {
            for (const auto &note : notes) {
                if (note.channelId != channelId || !note.slide || note.slide->target.empty()) continue;
                const auto target = slideNotes.find(note.slide->target);
                if (target == slideNotes.end() || !canLinkNoteSlide(note, *target->second)) continue;
                linkedSlideSources.insert(note.id);
                if ((pickSlideTarget || teachSlide) && &note != pendingSlide) occupiedSlideTargets.insert(target->first);
            }
        }
    }
    const Note *slideTarget = nullptr;
    float slideTargetDistance = 100.f; // Ten logical pixels outside the note body.
    float slideTargetCenterDistance = std::numeric_limits<float>::infinity();
    // Use the handles after pitch/keyboard mapping. The next note can be
    // offscreen or already occupied, even when two notes exist in the pattern.
    const Note *slideExample=nullptr,*lastAvailable=nullptr;
    Rect slideExampleHandle,slideExampleEnd;
    // At laptop sizes, keep names on the bars and put cents on the
    // outside of the zigzag. Leave the space between notes for ratios.
    const bool separateOffsets=fifthsChain && manualLinkMode() && beatWidth_>=40.f &&
        (beatWidth_<g().font().measure("G#6+25.42c",9)+30.f || grid.h/(highMidi_-lowMidi_)<12.f);
    struct NoteBand {
        float y,h,previewY;
        bool offGrid;
    };
    // Neighbouring scale steps can have different sizes. The center of the
    // rendered row then differs from the projected pitch. Use one rectangle
    // for linked and unlinked notes, including the pending link target.
    const auto noteBand=[&](double noteHz,double beat,const Marker *marker) {
        const auto *localAxis=markerAxisAt(beat);
        const auto *axis=axisAt(beat);
        const float py = projectY(noteHz,axis);
        const bool noteTuned=tunedAt(beat);
        const auto *keyboardMarker=keyboardMarkerAt(beat);
        const bool keyboardSetsNoteRows=noteTuned && (!marker || (keyboardMarker && keyboardMarker->id==marker->id));
        const auto *cells=keyboardSetsNoteRows?nullptr:displayRows(marker,axis);
        const bool fold=marker && marker->scaleFold;
        const bool detuned=(document_.pitchSnap || fold) &&
            std::abs(hzToCents(noteHz,snapToPitchGrid(noteHz,marker)))>=pitchTolerance;
        const bool outsidePitchGrid=document_.pitchSnap && detuned;
        double rowHz = noteHz;
        if (fold && detuned && isOutsideNamedScale(noteHz,marker)) {
            // Keep the accidental on the natural key indicated by its spelling.
            const int key = int(std::floor(69 + 12 * std::log2(noteHz / document_.referenceHz) + .5 - 1e-10));
            if (blackKey(key)) {
                const int natural = key + (flatNames_ ? 1 : -1);
                rowHz = document_.referenceHz * std::exp2((natural - 69) / 12.);
            }
        }
        const auto *rows=keyboardSetsNoteRows?&rowsAt(beat).grid:localAxis?localAxis:cells?&cells->tuning:baseDisplayTuning?&*baseDisplayTuning:nullptr;
        float top=py-noteHalf,bottom=py+noteHalf;
        bool betweenRows=false;
        if(rows) {
            // Both keyboard and reference layouts use the same rule. Fold
            // suppresses only the visual offset. Pitch snap controls input.
            double lower,upper,centerHz;
            if(keyboardSetsNoteRows) {
                const auto &row=rowsAt(beat).at(rowHz);
                lower=row.lower;upper=row.upper;centerHz=row.frequency;
            } else {
                centerHz=rows->nearest(rowHz);
                std::tie(lower,upper)=rows->rowBounds(centerHz);
            }
            betweenRows=!fold && std::abs(hzToCents(noteHz,centerHz))>=pitchTolerance;
            const double offset=betweenRows?noteHz/centerHz:1.;
            top=projectY(upper*offset,axis);
            bottom=projectY(lower*offset,axis);
        }
        const bool roomForBorder=std::floor(bottom)-std::floor(top)>=3.f;
        const float noteTop = rows ? (roomForBorder?std::floor(top)+1:top) : std::round(top);
        const float noteHeight = rows ? (roomForBorder?std::floor(bottom):bottom)-noteTop : std::round(noteHalf * 2);
        // Free-pitch previews must track subpixel pointer movement. Only
        // a snapped row has a rendered cell to center the preview on.
        const float previewY=rows && !betweenRows?noteTop+noteHeight*.5f:py;
        return NoteBand{noteTop,noteHeight,previewY,outsidePitchGrid};
    };
    const auto drawNote = [&](const Note &n, std::size_t i) {
        const bool draft = i == notes.size();
        const float left = xOf(n.start.value()), right = xOf(n.start.value() + n.duration.value());
        const bool offscreen=right < grid.x || left > grid.right();
        if(offscreen && (draft || (!manualLinkMode() && !selectionBox) || n.channelId!=channelId))return;
        const double noteHz = n.pitch.hz(document_.referenceHz);
        const bool ghost = n.channelId != channelId;
        const auto *marker=snapMarkerAt(n.start.value());
        const auto band=noteBand(noteHz,n.start.value(),marker);
        const bool outside=band.y+band.h<grid.y || band.y>grid.bottom();
        if(outside && (draft || ghost || !selectionBox))return;
        const bool pitchLinked=!draft && pitchLinkedIds.contains(n.id);
        if (band.h<=0) return;
        const Rect r{left, band.y, std::max(3.f, right - left - 1), band.h};
        if(practice.extra && !draft && i==practice.mistake)guideMark("roll-first",r.intersect(grid));
        if(!draft && !ghost && !pitchLinksOnly && selectionBox && selectionBox->overlaps(r))noteSelection_.insert(n.id);
        if(offscreen){
            if(manualLinkMode())pitchLinkCenters.emplace(&n,r.cy());
            return;
        }
        if(!draft && !ghost && eraseDrag && !edgeBlocked && rollErasePoint_ &&
           (rollErasePoint_->x!=erasePoint.x || rollErasePoint_->y!=erasePoint.y) &&
           sliceIntersectionX(*rollErasePoint_,erasePoint,r.intersect(grid)))
            sweptNotes.insert(n.id);
        if(outside)return;
        if(!draft && !ghost && guide_.open && guide_.wanted=="roll-note" && r.w>12)
            guideMark("roll-note",r.shrink(5,0).intersect(grid));
        const auto cue=guide_.rollCue;
        if(!draft && !ghost && !guide_.layer &&
           (cue==RollCue::Move || cue==RollCue::Inspect || cue==RollCue::Erase ||
            (cue==RollCue::Resize && guide_.editNote==n.id))){
            auto box=(cue==RollCue::Resize?resizeHandle(r):r.cutRight(resizeHandle(r).w)).intersect(grid);
            if(box.w>=4 && box.h>=3)guideRollCue(cue,box.centered(std::min(30.f,box.w),box.h));
        }
        if(guide_.rollCue==RollCue::Place && !draft && !ghost)
            for(std::size_t j=0;j<lessonCells.size();++j)if(!lessonCells[j].empty() &&
               (r.overlaps(lessonCells[j].grow(3)) || (!pairedCells[j].empty() && r.overlaps(pairedCells[j].grow(3)))))
                lessonCells[j]={};
        if(guide_.rollCue==RollCue::Marquee && !draft && !ghost && lessonCount<2) {
            auto box=r.intersect(grid);
            if(box.w>=2 && box.h>=2) {
                // Point at real note bodies even when a long note crosses the viewport.
                box.w=std::min(box.w,64.f);
                if(!lessonCount)lessonNotes=box;
                else {
                    const auto x=std::min(lessonNotes.x,box.x), y=std::min(lessonNotes.y,box.y);
                    lessonNotes={x,y,std::max(lessonNotes.right(),box.right())-x,std::max(lessonNotes.bottom(),box.bottom())-y};
                }
                ++lessonCount;
            }
        }
        // Row placement and pixel rounding can shift the body away from the exact pitch.
        if(!draft && !ghost && (rollPitchLinkMode_ || pitchLinked))
            pitchLinkCenters.emplace(&n,r.cy());
        const bool selected = !ghost && !previewLinks && (draft ? !g().released(0) : n.id == selected_ || noteSelection_.contains(n.id));
        const bool offGrid = !ghost && band.offGrid;
        const auto handle = !draft && !ghost ? slideHandle(r) : Rect{};
        const bool showTriangle = !handle.empty() && !linkedSlideSources.contains(n.id);
        if(teachSlide && !draft && !ghost && grid.contains(r.cx(),r.cy())){
            if(!pendingSlide && showTriangle && grid.contains(handle.cx(),handle.cy()) &&
               (!slideExample || n.start.value()<slideExample->start.value())){
                slideExample=&n;
                slideExampleHandle=handle;
            }
            if(!occupiedSlideTargets.contains(n.id) && (!lastAvailable || n.start.value()>lastAvailable->start.value()))
                lastAvailable=&n;
            if(pendingSlide && canLinkNoteSlide(*pendingSlide,n) && !occupiedSlideTargets.contains(n.id) &&
               (slideExampleEnd.empty() || r.x<slideExampleEnd.x))
                slideExampleEnd=r.cutRight(resizeHandle(r).w).intersect(grid);
        }
        const auto framework = frameworkLabel(n, noteHz);
        if(ghost) {
            dl.roundFill(r, 2, t.noteGhost);
        } else {
            const float v = float(std::clamp(n.velocity, 0., 1.));
            const bool customColor=!n.noteColor && framework && framework->rgb;
            const Rgba color = customColor ? (0xff000000u | *framework->rgb) : noteColor(n.noteColor, t);
            Rgba body = gui::mix(gui::darken(color, .35f), color, .35f + .65f * v);
            if(n.muted)body = gui::mix(body, t.gridBg, .76f);
            const Rgba border = n.muted ? t.textDim : n.noteColor ? gui::darken(color, .55f) : t.noteBorder;
            const float cut = offGrid ? std::min({std::clamp(r.h * .3f, 7.f, 14.f),
                                                  r.w * .65f, r.h * .6f}) : 0.f;
            dl.roundGradient(r, 2, gui::lighten(body, .15f), body, cut);
            dl.roundStroke(r, 2, selected ? t.textBright : border, selected ? 2.f : 1.f, cut);
            if (showTriangle) {
                const bool hovered = inside && handle.contains(mouse);
                const float x = handle.cx(), y = handle.cy();
                const float radius = std::min(customColor ? 3.5f : 2.5f, handle.w * .27f);
                const float rise = std::min(customColor ? 3.f : 2.25f, r.h * .26f);
                auto ink = gui::withAlpha(t.noteText, hovered || n.id == rollSlideSource_ ? 1.f : .68f);
                if (customColor) {
                    const auto brightness = 299 * gui::red(body) + 587 * gui::green(body) + 114 * gui::blue(body);
                    ink = brightness >= 128000 ? 0xff171922u : 0xfff7f7f7u;
                }
                dl.triangle({x - radius, y - rise}, {x + radius, y}, {x - radius, y + rise}, ink);
            }
            if (!draft && inside && tool && (rollTool_ == RollTool::Draw || rollTool_ == RollTool::Paint) &&
                r.h > 4.f && resizeHandle(r).contains(mouse)) {
                dl.vline(r.right() - (selected ? 3.f : 2.f), r.y + 2.f, r.bottom() - 2.f,
                         gui::lighten(body, .83f), 1.5f);
            }
        }
        if(n.glideCents != 0) {
            const float tx = xOf(n.start.value() + std::min(n.glideBeats, n.duration.value()));
            const float ty = yAt(noteHz * std::exp2(n.glideCents / 1200),n.start.value());
            dl.line({left, r.cy()}, {tx, ty}, withAlpha(t.accent, ghost ? .4f : .95f), 2);
            dl.circle({tx, ty}, 3, withAlpha(t.accent, ghost ? .4f : .95f));
        }
        if(showFjsLabels && !ghost && !draft) {
            drawFjsLabel(n,showTriangle?r.takeLeft(handle.x-r.x):r,n.muted?t.text:t.noteText);
        } else if(r.w > 14 && (r.h >= 9 || separateOffsets)) {
            auto text = noteLabelAt(n, noteHz, framework ? &*framework : nullptr);
            int size = int(std::clamp(r.h - 2, 8.f, float(t.smallFont)));
            const bool linkGrips=!draft && !ghost && manualLinkMode();
            const auto labelArea=showTriangle?r.takeLeft(handle.x-r.x):
                (linkGrips?r.cutRight(13.f):r);
            const Rgba textColor = ghost ? withAlpha(t.text, .5f) : n.muted ? t.text : t.noteText;
            const bool split=separateOffsets && linkGrips && r.w>=38.f;
            const float inset=linkGrips?14.f:3.f;
            // Keep both decimals visible between the two pitch-link handles.
            // Only abbreviate the generated cents suffix, never custom names.
            const float available=labelArea.w-inset-2;
            std::string compact;
            if(linkGrips && text.ends_with(" cent") && text==labels.get(noteHz,document_.referenceHz,flatNames_).name
               && (split || g().font().measure(text,size)>available)) {
                const auto name=text.substr(0,text.find(' '));
                compact=text.substr(name.size()+1,text.size()-name.size()-6);
                compact+='c';
                if(split) {
                    const bool high=i && noteHz>notes[i-1].pitch.hz(document_.referenceHz);
                    if(r.h<9)compact=std::string(name)+" "+compact;
                    const Rect offset{r.x,high?r.y-17:r.bottom()+1,r.w,16};
                    int offsetSize=10;
                    while(offsetSize>8 && g().font().measure(compact,offsetSize)>offset.w)--offsetSize;
                    dl.textIn(g().font(),offset,compact,t.textBright,offsetSize,gui::Align::Center);
                    text=r.h<9?std::string_view{}:name;
                } else {
                    compact.insert(0,name);
                    int small=size;
                    while(small>8 && g().font().measure(compact,small)>available)--small;
                    if(g().font().measure(compact,small)>available)compact.pop_back();
                    if(g().font().measure(compact,small)<=available){text=compact;size=small;}
                    else text=name;
                }
            }
            dl.pushClip(labelArea.shrink(2, 0));
            const float labelX=split?std::floor(r.cx()-g().font().measure(text,size)*.5f):r.x+inset;
            dl.text(g().font(), labelX, r.y + std::floor((r.h - float(g().font().lineHeight(size))) * .5f), text, textColor, size);
            dl.popClip();
        }
        if(drawSlice && !draft && !ghost) {
            const auto body=Rect{left,r.y,right-left,r.h}.intersect(grid);
            if(const auto crossing=sliceIntersectionX(rollSlice_->origin,mouse,body)) {
                const auto beat=sliceBeat(*crossing);
                if(canSplit(n,beat)) {
                    dl.vline(xOf(beat),body.y,body.bottom(),t.textBright,2);
                    if(press.released)sliceCuts.emplace_back(i,beat);
                }
            }
        }
        if (pickSlideTarget && !draft && !ghost && canLinkNoteSlide(*pendingSlide, n)) {
            const auto body = r.intersect(grid);
            if (!body.empty()) {
                const auto dx = hitPoint.x - std::clamp(hitPoint.x, body.x, body.right());
                const auto dy = hitPoint.y - std::clamp(hitPoint.y, body.y, body.bottom());
                const auto distance = dx * dx + dy * dy;
                const auto centerDistance = std::abs(hitPoint.y - r.cy());
                if ((distance < slideTargetDistance ||
                     (distance == slideTargetDistance && centerDistance <= slideTargetCenterDistance)) &&
                    !occupiedSlideTargets.contains(n.id)) {
                    slideTarget = &n;
                    slideTargetDistance = distance;
                    slideTargetCenterDistance = centerDistance;
                }
            }
        }
        if(draft || !r.grow(1).contains(hitPoint))return;
        const float distance=std::abs(hitPoint.y-r.cy());
        if(!ghost && distance<=nearest) {
            hit=int(i);
            hitNoteBody=r;
            nearest=distance;
            hitSnapMarker=marker;
            hitOffPitchGrid=offGrid;
        }
        if(ghost && distance<=nearestGhost) {ghostHit=int(i);nearestGhost=distance;}
    };
    for(const auto i : visibleNotes)if(notes[i].channelId != channelId)drawNote(notes[i],i);
    struct CrossTrackHit {
        const Clip *clip=nullptr;
        const Pattern *pattern=nullptr;
        const Note *note=nullptr;
        double sourceBeat=0;
    };
    CrossTrackHit crossHit;
    if(rollCrossTrackNotes_) {
        if(const auto *anchor = placement) {
            const double origin = -toSource;
            const double viewStart = origin + firstBeat_, viewEnd = origin + endBeat;
            const auto trackColors=arrangementTrackOverrides(document_,t);
            std::unordered_map<std::string_view,const Pattern *> sources;
            for(const auto &part : document_.patterns)sources.emplace(part.id,&part);
            std::unordered_set<std::string_view> synced;
            float closest = noteHalf + 1;
            for(const auto &clip : document_.clips) {
                if(clip.row == anchor->row || clip.audioSource || clip.muted || arrangementTrack(document_,clip.row).hideReferenceNotes)continue;
                const double start = clip.start.value(), end = start + clip.length.value();
                if(start >= viewEnd || end <= viewStart)continue;
                const auto source = sources.find(clip.patternId);
                if(source == sources.end() || source->second->notes.empty())continue;
                const auto &part = *source->second;
                auto &index = rollCrossTrackIndices_[part.id];
                if(synced.insert(part.id).second)index.sync(part.notes);
                const double offset = clip.sourceOffset.value();
                const double phase = clip.repeatPhase.value();
                const double period = clip.repeat ? clip.loopLength.value() : clip.length.value();
                if(period <= 0)continue;
                const int first = std::clamp(int(std::floor((std::max(viewStart,start) - start + phase) / period)),0,4095);
                const int last = std::clamp(int(std::floor((std::min(viewEnd,end) - start + phase) / period)),0,4095);
                const auto color=arrangementPatternColor(part,arrangementTrackColor(trackColors,t,clip.row));
                for(int cycle = first; cycle <= last; ++cycle) {
                    const double base = start + cycle * period - phase;
                    const double from = std::max({start,viewStart,base}), to = std::min({end,viewEnd,base + period});
                    if(from >= to)continue;
                    const auto indices = index.query(offset + from - base, offset + to - base);
                    for(const auto i : indices) {
                        const auto &note = part.notes[i];
                        if(note.muted || note.velocity == 0 || !clip.includesChannel(note.channelId))continue;
                        const double noteStart = base + note.start.value() - offset;
                        const double a = std::max(from,noteStart), b = std::min(to,noteStart + note.duration.value());
                        if(a >= b)continue;
                        const double hz = note.pitch.hz(document_.referenceHz);
                        const float py = yAt(hz,noteStart-origin);
                        if(py < grid.y - noteHalf || py > grid.bottom() + noteHalf)continue;
                        const float left = xOf(a - origin);
                        const float half = noteHalfAt(py);
                        const Rect box{left,std::round(py - half),std::max(2.f,xOf(b - origin)-left-1),std::round(half*2)};
                        dl.roundFill(box,2,withAlpha(color,.07f));
                        dl.roundStroke(box,2,withAlpha(color,.36f));
                        if(box.w >= 13.f)dl.vline(box.x + 3,box.y + 2,box.bottom() - 2,withAlpha(color,.46f));
                        if(box.w >= 24 && box.h >= 9) {
                            g().label(box.cutLeft(7).cutRight(2),noteLabelAt(note, hz),t.textDim,t.smallFont);
                        }
                        const float distance = std::abs(mouse.y - py);
                        if(box.contains(mouse) && distance <= closest) {
                            closest = distance;
                            // Invert this exact occurrence, including a trimmed
                            // beginning or a partial first cycle of a split loop.
                            const double songBeat=viewStart+double(mouse.x-grid.x)/beatWidth_;
                            crossHit = {&clip,&part,&note,offset+(std::clamp(songBeat,a,b)-base)};
                        }
                    }
                }
            }
            std::erase_if(rollCrossTrackIndices_,[&](const auto &entry) {return !synced.contains(entry.first);});
        }
    }
    // Selection spans the full drag. Keep drawing and pointer hits clipped to the viewport.
    const float pad=manualLinkMode()?256.f:6.f;
    const bool extendLayout=manualLinkMode() || selectionBox.has_value();
    const auto paddedNotes=extendLayout?rollTimeIndex_.query(
        (selectionBox?std::min(double(firstBeat_),rollSelectionBeat_):firstBeat_)-pad/beatWidth_,
        std::max(double(firstBeat_)+grid.w/beatWidth_,selectionBox?rollSelectionBeat_:0.)+pad/beatWidth_)
        :std::vector<std::size_t>{};
    const auto &layoutNotes=extendLayout?paddedNotes:visibleNotes;
    const auto noteLayer=dl.mark();
    for(const auto i : layoutNotes)if(notes[i].channelId == channelId)drawNote(notes[i],i);
    if(lessonCount)guideRollCue(RollCue::Marquee,lessonNotes.grow(7).intersect(grid.shrink(2)));
    if(guide_.rollCue==RollCue::Place)for(const auto &cell:lessonCells)
        if(!cell.empty()){guideRollCue(RollCue::Place,cell);break;}
    if(teachSlide && g().isWindowFront("roll")){
        if(pendingSlide && !slideExampleEnd.empty()){
            guideMark("roll-slide",slideExampleEnd);
            guide_.prompt="Click the body of the later note once. Avoid its right edge. Esc cancels the connection.";
        }else if(!pendingSlide && slideExample && lastAvailable && canLinkNoteSlide(*slideExample,*lastAvailable)){
            guideMark("roll-slide",slideExampleHandle);
            guide_.prompt="Click the small triangle just inside the end of this note. Keep the mouse still and release.";
        }else if(pendingSlide)guide_.prompt="No later note is available here. Press Esc to cancel, then zoom out or add a later note.";
        else guide_.needsLinkExample=true;
    }
    const auto hitSlideHandle = hit >= 0 ? slideHandle(hitNoteBody) : Rect{};
    const bool atSlideHandle = hitSlideHandle.contains(hitPoint);
    const bool atResizeHandle = hit >= 0 && hitPoint.x >= resizeHandle(hitNoteBody).x;
    // A short note's outgoing triangle may overlap the incoming dot's hit area.
    const bool atSlideTriangle = atSlideHandle && !linkedSlideSources.contains(notes[std::size_t(hit)].id);
    const auto slideY = [&](const Note &note,double elapsed,double initialBend) {
        const auto hz=note.pitch.hz(document_.referenceHz)*std::exp2(authoredNotePitchOffset(note,elapsed,initialBend)/1200.);
        return yAt(hz,note.start.value());
    };
    const bool pickSlideCurve = rollSlideMode_ && inside && !g().popupOpen() && !g().modalOpen() &&
                                !pendingSlide && !dragging_ && !linkBox;
    const bool slideMenuOpen=rollSlideMode_ && g().isPopupOpen("automation-point-menu");
    const auto slideHighlight=gui::mix(t.accent,t.textBright,.6f);
    gui::Vec2 slideCurveStart{},slideCurveEnd{};
    const Note *slideCurveHit = nullptr;
    float slideCurveDistance = 25.f;
    Note *slideGripSource = nullptr;
    gui::Vec2 slideGripPoint{};
    float slideGripDistance = 100.f;
    const auto drawSlideDot = [&](gui::Vec2 point, float radius, Rgba fill) {
        dl.circle(point, radius + 1.25f, gui::darken(t.accent, .78f));
        dl.circle(point, radius, fill);
    };
    const auto drawSlide = [&](Note &from, const Note &to, bool preview) {
        const auto start = noteSlideStart(from, to);
        const auto elapsed=start-from.start.value();
        const auto fromBend=slideEntry(std::size_t(&from-notes.data())).bend;
        const auto toBend=preview?notePitchCurveAt(from,elapsed,fromBend):slideEntry(std::size_t(&to-notes.data())).bend;
        const gui::Vec2 a{xOf(start),slideY(from,elapsed,fromBend)};
        const gui::Vec2 b{xOf(to.start.value()),slideY(to,0.,toBend)};
        const bool clipped=a.x > grid.right() || b.x < grid.x;
        const bool selectable=rollSlideMode_ && !preview;
        const bool testBox=selectable && linkBox && b.x>=linkBox->x && a.x<=linkBox->right();
        if(clipped && !testBox)return;
        const bool testMouse=pickSlideCurve && selectable && mouse.x>=a.x-5.f && mouse.x<=b.x+5.f;
        bool crossed=false;
        if(testBox || testMouse)visitAutomationSegment(a,b,from.slide->shape,[&](gui::Vec2 first,gui::Vec2 last) {
            if(testBox && !crossed)crossed=rollLinkCrosses(*linkBox,first,last);
            if(!testMouse)return;
            const auto dx = last.x - first.x, dy = last.y - first.y;
            const auto lengthSquared = dx * dx + dy * dy;
            const auto mx = mouse.x - first.x, my = mouse.y - first.y;
            const auto along = lengthSquared > 0.f ? std::clamp((mx * dx + my * dy) / lengthSquared, 0.f, 1.f) : 0.f;
            const auto ex = mx - along * dx, ey = my - along * dy;
            const auto distance = ex * ex + ey * ey;
            if (distance < slideCurveDistance) {
                slideCurveDistance = distance;
                slideCurveHit = &from;
                slideCurveStart=a;
                slideCurveEnd=b;
            }
        });
        if(crossed)rollLinks_.selected[to.id].insert(from.id);
        if(clipped)return;
        const bool selected=selectable && rollLinks_.contains(from.id,to.id);
        const bool editing=selectable && slideMenuOpen && rollSlideMenuNote_==from.id;
        const auto color=editing?slideHighlight:selected?t.textBright:
            gui::withAlpha(t.accent,preview?.72f:from.muted || to.muted?.38f:.95f);
        visitAutomationSegment(a,b,from.slide->shape,[&](gui::Vec2 first,gui::Vec2 last) {
            dl.line(first,last,color,selected || editing?3.f:2.f);
        });
        if (rollSlideMode_) {
            drawSlideDot(a, 4.f, color);
            drawSlideDot(b, preview ? 6.f : 4.f, color);
        }
        if (preview) dl.circle(b, 2.5f, t.textBright);
        if (rollSlideMode_ && !preview && !pendingSlide && inside && !atSlideTriangle && !g().popupOpen()) {
            for (const auto point : {a, b}) {
                const auto dx = hitPoint.x - point.x, dy = hitPoint.y - point.y;
                const auto distance = dx * dx + dy * dy;
                if (distance <= slideGripDistance) {
                    slideGripSource = &from;
                    slideGripPoint = point;
                    slideGripDistance = distance;
                }
            }
        }
    };
    if (showSlides) {
        for (auto &note : notes) {
            if (&note == pendingSlide || note.channelId != channelId || !note.slide || note.slide->target.empty()) continue;
            const auto target = slideNotes.find(note.slide->target);
            if (target != slideNotes.end() && canLinkNoteSlide(note, *target->second)) drawSlide(note, *target->second, false);
        }
    }
    if(slideCurveHit && hit<0 && !slideGripSource) {
        if(clickLink)rollLinks_.click(slideCurveHit->id,slideCurveHit->slide->target);
        visitAutomationSegment(slideCurveStart,slideCurveEnd,slideCurveHit->slide->shape,[&](gui::Vec2 a,gui::Vec2 b) {
            dl.line(a,b,slideHighlight,3.f);
        });
    }
    if (slideGripSource) {
        drawSlideDot(slideGripPoint, 6.f, t.accent);
        dl.circle(slideGripPoint, 2.5f, t.textBright);
    }
    if (pickSlideTarget) {
        const auto duration = pendingSlide->duration.value();
        const auto end = xOf(pendingSlide->start.value() + duration);
        if (slideTarget) drawSlide(*pendingSlide, *slideTarget, true);
        else if (mouse.x > end)
            drawAutomationSegment(dl,grid,{end,slideY(*pendingSlide,duration,slideEntry(std::size_t(pendingSlide-notes.data())).bend)},mouse,
                                  pendingSlide->slide->shape, gui::withAlpha(t.accent, .55f));
    }
    if(slicing && startSlice && hit>=0)rollSlice_->clickedNote=notes[std::size_t(hit)].id;
    if(drawSlice) {
        dl.line(rollSlice_->origin,mouse,t.accent,2);
        g().setCursor(gui::Cursor::Crosshair);
    }
    // The draft belongs to the spelling dialog, never to the live note or
    // hit-test list. Project its solved pitch through the same axis as notes.
    if(fjsDraft_ && fjsDraft_->result && fjsDraft_->candidate && fjsDraft_->pattern==pattern.id &&
       fjsDraft_->target.channelId==channelId) {
        const auto &target=fjsDraft_->target;
        const double beat=target.start.value();
        const float y=yAt(fjsDraft_->candidate->targetHz,beat),x=xOf(beat);
        const float right=std::max(x+4.f,xOf(beat+target.duration.value())-1.f);
        if(y>=grid.y && y<grid.bottom() && right>=grid.x && x<grid.right()) {
            dl.hline(grid.x,grid.right(),y,withAlpha(t.accent,.36f));
            dl.fill({x,y-3.f,right-x,6.f},withAlpha(t.accent,.38f));
            dl.stroke({x,y-3.f,right-x,6.f},t.accent);
        }
    }

    // ----- playhead and selection box
    const float cursorX=lockedX.value_or(timelinePlayheadX(xOf(visualBeat),running));
    const float anchorX = rangeHere && !(previewHere && rollPreview_->wholePattern)
        ? timelinePlayheadX(xOf(rollTimeRange_->start))
        : patternCursorHere ? timelinePlayheadX(xOf(patternAnchor))
        : playbackAnchor_ ? timelinePlayheadX(xOf(*playbackAnchor_ + toSource)) : cursorX;
    if(std::abs(anchorX-cursorX)>=1)
        drawPlayheadLine(dl, grid, anchorX, withAlpha(t.playhead, .55f));
    const bool frontCursor=running && manualLinkMode();
    if(!frontCursor)
        drawPlayheadLine(dl, grid, cursorX, running ? t.playhead : withAlpha(t.playhead, .55f), running ? 2.f : 1.f);
    if(selectionBox && g().down(0))dl.stroke(selectionBox->intersect(grid),t.selectionBorder);
    if(selecting_ && !g().down(0)) {
        rollDragScrollVelocity_=rollDragTimeScrollVelocity_=0;
        if(!selectionBox && hit>=0 && !pitchLinksOnly) {
            const auto &id=notes[std::size_t(hit)].id;
            lastNoteVelocity_=notes[std::size_t(hit)].velocity;
            if(!rollSelectionToggle_ || !noteSelection_.erase(id))noteSelection_.insert(id);
        } else if(!selectionBox && manualLinkMode())noteSelection_=rollSelectionBase_;
        selecting_=false;
        rollSelectionBase_.clear();
        if(!noteSelection_.empty())selected_=*noteSelection_.begin();
        g().requestRedraw();
    }
    dl.popClip();
    if(recordingPunchEnabled_)drawPunchRange(dl, {grid.x, area.y}, width, ruler + height, ruler, firstBeat_, beatWidth_, punchInBeat_, punchOutBeat_);

    // ----- ruler
    dl.gradient(rulerRect, t.rulerTop, t.rulerBottom);
    const Rect keyHeader{area.x,area.y,keyboard,ruler};
    dl.fill(keyHeader,t.panelDark);
    std::array<std::string,3> heldKeys;
    if(tuningKeys) {
        const auto *marker=keyboardMarkerAt(keyBeat);
        const auto &current=marker?marker->scaleGrid->scale:keyboardBase?keyboardBase->scale:scale;
        const auto tuningName=keyRows->activeReferenceEdo()?std::to_string(keyRows->activeReferenceEdo())+" EDO":
            tuningDisplayName(current,keyRows->tuningSize());
        const auto tuningHeader=navigationRow.takeLeft(keyboard);
        dl.fill(tuningHeader,t.panelDark);
        g().label(tuningHeader.cutLeft(3).cutRight(3),tuningName,t.accent,t.smallFont);
        if(!tuningName.empty() && g().hoverable(tuningHeader))
            g().tooltip(current.mode=="scala" && current.name!=tuningName?tuningName+" · "+current.name:tuningName);
        for(int i:soundingRows) {
            const auto &row=keyRows->row(i);
            const auto below=projectY(row.lower,keyAxis),above=projectY(row.upper,keyAxis);
            auto &names=heldKeys[below<=keys.y?0:above>=keys.bottom()?2:1];
            if(!names.empty())names+=' ';
            names+=displayPitch(g().font(),row,row.name);
        }
    } else for (const int key : soundingKeys) {
        const double pitch=double(key);
        auto &names=heldKeys[pitch-.5>=highMidi_?0:pitch+.5<=lowMidi_?2:1];
        if(!names.empty())names+=' ';
        const int pitchClass = (key % 12 + 12) % 12;
        names += pitchClassName(pitchClass, flatNames_);
        names += std::to_string((key - pitchClass) / 12 - 1);
    }
    constexpr std::array<std::string_view,3> directions{"↑ ","– ","↓ "};
    std::string heldKeysTooltip;
    const float keyLineHeight=(keyHeader.h-1)/3;
    for(std::size_t row=0;row<heldKeys.size();++row){
        if(heldKeys[row].empty())continue;
        const auto label=std::string(directions[row])+heldKeys[row];
        g().label({keyHeader.x+3,keyHeader.y+keyLineHeight*float(row),keyHeader.w-6,keyLineHeight},
            label,row==1?t.textBright:t.accent,t.smallFont);
        if(!heldKeysTooltip.empty())heldKeysTooltip+='\n';
        heldKeysTooltip+=label;
    }
    if(!heldKeysTooltip.empty() && g().hoverable(keyHeader))g().tooltip(heldKeysTooltip);
    dl.hline(area.x, area.right(), rulerRect.bottom() - 1, t.border);
    dl.pushClip(rulerRect);
    if(guide_.open && guide_.wanted=="roll-unloop" && rangeHere)
        guideClearRange(rulerRect,xOf(rollTimeRange_->start),xOf(rollTimeRange_->end));
    if(rangeHere)dl.fill({xOf(rollTimeRange_->start),rulerRect.y,
                         xOf(rollTimeRange_->end)-xOf(rollTimeRange_->start),rulerRect.h},t.loopRange);
    const bool cueRuler=guide_.open && (guide_.wanted=="roll-ruler" || guide_.wanted=="roll-loop");
    int cueBar=guide_.wanted=="roll-loop" && rollRangeButton_<0 ? 1 : 2;
    if(cueRuler && guide_.wanted=="roll-ruler" && guide_.markerLesson!=MarkerLesson::Origin) {
        // Offer the first free visible bar for a new exercise. Leave
        // markers created by the previous exercise in place.
        const auto freeBar=std::ranges::find_if(bars,[&](const auto &line) {
            return line.bar>=2 && line.x>=rulerRect.x+4 && line.x<=rulerRect.right()-4 &&
                std::ranges::none_of(marks,[&](const auto &m){
                    return m.type=="scale" && std::abs(xOf(m.at.value())-line.x)<1.f;
                });
        });
        if(freeBar!=bars.end())cueBar=freeBar->bar;
    }
    if (cueRuler) {
        const auto bar = std::ranges::find(bars, cueBar, &TimelineBarLabel::bar);
        if (bar != bars.end()) {
            // Land inside the same snap cell as the numbered bar line.
            const float radius=std::clamp(beatWidth_*float(timeGridStep(meterAt(meterMarks,firstBeat_)))*.45f,3.f,10.f);
            guideMark(guide_.wanted,Rect{bar->x-radius,rulerRect.y,2*radius,std::min(16.f,rulerRect.h)}.intersect(rulerRect));
        }
    }
    drawTimelineRuler(g(), rulerRect, bars, 3);
    const auto [markerHit, markerCaptured]=rulerMarkers(rulerRect,marks,true,firstBeat_,beatWidth_,snapBeat);
    dl.triangle({anchorX - 6, rulerRect.bottom() - 10}, {anchorX + 6, rulerRect.bottom() - 10}, {anchorX, rulerRect.bottom() - 2}, t.playhead);
    if(frontCursor && std::abs(cursorX-anchorX)>10)
        dl.triangle({cursorX-4,rulerRect.bottom()-6},{cursorX+4,rulerRect.bottom()-6},{cursorX,rulerRect.bottom()},t.playhead);
    dl.popClip();
    if(keyRows && (keyRows->warning() || (tuningKeys && keyRows->layoutWarning()))) {
        std::string message;
        if(keyRows->warning())message=std::string(L(keyRows->warning()))+" "+L("Showing scale degrees.");
        if(tuningKeys && keyRows->layoutWarning())message+=" "+std::string(L(keyRows->layoutWarning()));
        const Rect warning{grid.x+4,grid.y+2,std::min(grid.w-4,g().font().measure(message,t.smallFont)+12),18};
        dl.fill(warning,t.panelDark);
        dl.textIn(g().font(),warning.cutLeft(4),message,t.yellow,t.smallFont);
        if(g().hoverable(warning))g().tooltip(message);
    }
    {
        const auto press = g().behavior(g().id("roll-ruler"), rulerRect,
                                        !markerCaptured && !zoomDragging && !rangeClearedByDoubleClick);
        const double at=std::clamp(snapBeat(firstBeat_+(mouse.x-grid.x)/beatWidth_),0.,1000000.);
        bool markerClick=false;
        if(press.hovered)g().hint(L(markerHit.empty()?"Shift+drag selects a loop range. Middle-drag zooms time.":"Drag the marker to move it. Right-click to edit it."));
        if(!recordingOwnsTimeline() && press.hovered && (g().pressed(1) || (press.pressed && rangeModifier))){
            rollRangeButton_=g().pressed(1)?1:0;
            rollRangeAnchor_=at;
            rollRangePress_=mouse;
            rollRangeMoved_=false;
            rollRangeShift_=rollRangeButton_==0 && g().shift();
        }
        if(rollRangeButton_>=0){
            if(!rollRangeMoved_ && std::abs(mouse.x-rollRangePress_.x)>=4.f){
                if (rollPreview_ && !rollPreview_->wholePattern) stop();
                rollRangeMoved_=true;
            }
            if(rollRangeMoved_ && at!=rollRangeAnchor_)
                rollTimeRange_=RollTimeRange{pattern.id,std::min(at,rollRangeAnchor_),std::max(at,rollRangeAnchor_)};
            if(!g().down(rollRangeButton_)){
                markerClick=rollRangeButton_==1 && !rollRangeMoved_ && rulerRect.contains(mouse);
                if(rollRangeShift_ && g().released(0) && !rollRangeMoved_ && std::abs(mouse.y-rollRangePress_.y)<4.f &&
                   rulerRect.contains(mouse) && rangeHere && !recordingOwnsTimeline()) {
                    clearRollRange();
                }
                rollRangeButton_=-1;
            }
        }else if(press.pressed && !rangeModifier && !recordingOwnsTimeline()) {
            g().setActive(rulerSeekId);
            const auto x=std::clamp(g().leftPressPosition().x,grid.x,grid.right());
            const auto start=std::clamp(snapBeat(firstBeat_+(x-grid.x)/beatWidth_),0.,1000000.);
            try {seekRollPlayback(start,std::max(0.,start-toSource));} catch(const std::exception &e) {status_ = e.what();}
        }
        const auto cursorDrag = g().behavior(rulerSeekId, rulerRect, false);
        if (draggingCursor && cursorDrag.held && (cursorScrolled || g().mouseDelta().x != 0)) {
            const float dragX = std::clamp(mouse.x, grid.x, grid.right());
            const double localBeat = std::clamp(snapBeat(firstBeat_ + (dragX - grid.x) / beatWidth_), 0., cursorLimit);
            const double songBeat = std::max(0., localBeat - toSource);
            if (patternCursorHere ? localBeat != patternAnchor : songBeat != playbackAnchor_.value_or(seekBeat_)) {
                try {seekRollPlayback(localBeat, songBeat);} catch(const std::exception &e) {status_ = e.what();}
            }
        }
        rulerMarkerMenu(rulerRect,Beat::fromDouble(markerClick?rollRangeAnchor_:at),true,markerHit,markerClick);
    }

    // ----- velocity lane
    dl.fill(laneLabel, t.panelDark);
    const bool resizingLane=laneResize.hovered || laneResize.held;
    dl.hline(area.x, area.right(), lane.y - 2, resizingLane ? t.accent : t.border, 2);
    dl.hline(area.cx() - 15.f, area.cx() + 15.f, lane.y - 2, resizingLane ? t.accent : t.textDim, 2);
    const bool resizingKeyboard = g().active() == g().id("roll-keyboard-divider");
    dl.vline(lane.x - 1, lane.y, lane.bottom(), resizingKeyboard ? t.accent : t.border);
    const Rect laneBox{laneLabel.x + 4, laneLabel.y + 6, laneLabel.w - 10, 22};
    if(guide_.rollCue==RollCue::VelocityLane)guideRollCue(RollCue::VelocityLane,laneBox);
    g().combo("roll-control-lane", laneBox, rollControlLane_, lanes, !velocityDragging_, {}, 0);
    const bool panLane = rollControlLane_ == 3;
    const bool curveLane = rollControlLane_ == 1 || rollControlLane_ == 2;
    const bool volumeLane = rollControlLane_ == 1;
    const bool velocityLane = !curveLane && !panLane;
    const auto curveType = volumeLane ? NoteCurveType::Volume : NoteCurveType::Pitch;
    const double pitchRange = std::clamp(expressionPitchRange_, 1., 25600.);
    const auto &kind = document_.channels[channelIndex_].kind;
    const bool pluginLane=isPluginKind(kind);
    const bool panSupported = pluginLane || canEditNotePan(channelIndex_);
    const bool curveSupported = !volumeLane || pluginLane || isBuiltinInstrument(document_.channels[channelIndex_]);
    auto curveValue = [&](const Note &note,double beat,NoteSlideEntry entry) {
        return volumeLane?noteExpressionCurveAt(note.volumeCurve,beat,entry.volume):notePitchCurveAt(note,beat,entry.bend);
    };
    auto normalized = [&](double value) {
        return volumeLane ? value : std::clamp(.5 + value / (2 * pitchRange), 0., 1.);
    };
    std::optional<std::size_t> curveHit;
    struct KnotHit { std::size_t note, point; Beat at; double value; };
    std::optional<KnotHit> knotHit;
    double closestCurve = std::numeric_limits<double>::infinity();
    double closestKnot = 49;
    bool anyCurve = false;
    const auto inNoteSelection=[&](const Note &note){
        return noteSelection_.empty()?note.id==selected_:noteSelection_.contains(note.id);
    };
    const auto noSlide = notes.size();
    std::vector<std::size_t> slideHeads(slideDestinations.size(), noSlide);
    std::vector<std::pair<std::size_t, double>> slideSpans;
    std::unordered_set<std::size_t> selectedSlideHeads;
    auto primarySlideHead = noSlide;
    if (!slideDestinations.empty()) {
        std::vector<bool> incoming(noSlide);
        for (const auto target : slideDestinations) if (target != noSlide) incoming[target] = true;
        for (std::size_t root = 0; root < noSlide; ++root) {
            if (notes[root].channelId != channelId || incoming[root] || slideDestinations[root] == noSlide) continue;
            auto last = root;
            for (auto index = root; index != noSlide; index = slideDestinations[index]) {
                slideHeads[index] = root;
                if (inNoteSelection(notes[index])) selectedSlideHeads.insert(root);
                if (notes[index].id == selected_) primarySlideHead = root;
                last = index;
            }
            slideSpans.emplace_back(root, notes[last].start.value() + notes[last].duration.value());
        }
    }
    const auto slideHead = [&](std::size_t index) { return slideHeads.empty() ? noSlide : slideHeads[index]; };
    const auto controlSelected = [&](std::size_t index) {
        return inNoteSelection(notes[index]) || selectedSlideHeads.contains(slideHead(index));
    };
    const auto curveLength = [&](std::size_t index) {
        const auto &note = notes[index];
        const auto target = slideHead(index) != noSlide ? slideDestinations[index] : noSlide;
        return target == noSlide ? note.duration.value() : noteSlideStart(note, notes[target]) - note.start.value();
    };
    const auto *primaryNote = !selected_.empty() && noteSelection_.empty() ? selectedNote() : nullptr;
    const bool hasLaneSelection = !noteSelection_.empty() || (primaryNote && primaryNote->channelId == channelId);
    const auto applyToCoincidentNotes = [&](std::size_t index, auto apply) {
        if (hasLaneSelection) {
            apply(notes[index]);
            return;
        }
        const auto start = notes[index].start;
        for (const auto i : rollTimeIndex_.queryStarts(start.value(), start.value()))
            if (notes[i].channelId == channelId && notes[i].start == start &&
                (curveLane || slideHead(i) == noSlide || slideHead(i) == i)) apply(notes[i]);
    };
    const float velocityBottom=lane.bottom()-4, velocityHeight=lane.h-10;
    const auto velocityY=[&](double value){return velocityBottom-float(value)*velocityHeight;};
    const auto velocityAt=[&](float y){return std::clamp(double(velocityBottom-y)/velocityHeight,0.,1.);};
    const auto levelOf = [&](const Note &note) {return panLane ? (note.pan + 1.) * .5 : note.velocity;};
    const auto levelField = panLane ? &Note::pan : &Note::velocity;
    const auto writeLevel = [&](Note &note, double fraction) {
        note.*levelField = panLane ? 2. * fraction - 1. : fraction;
    };
    const auto curveLevel = [&](double fraction) {return volumeLane ? fraction : (2. * fraction - 1.) * pitchRange;};
    const auto fractionAt = [&](float y) {
        return std::clamp(double(lane.bottom() - 5 - y) / (lane.h - 10), 0., 1.);
    };
    const auto laneBeat=[&](float x){return double(firstBeat_)+(x-lane.x)/beatWidth_;};
    const auto isVelocityOnset = [&](std::size_t index) {
        const auto root = slideHead(index);
        return notes[index].channelId == channelId && (root == noSlide || root == index);
    };
    const auto velocityEditEnd = [&](double start) {
        auto next = rollTimeIndex_.nextStartAfter(start, isVelocityOnset);
        if (!next) {
            next = start;
            for (const auto index : rollTimeIndex_.queryStarts(start, start))
                if (isVelocityOnset(index)) *next = std::max(*next, start + notes[index].duration.value());
            for (const auto &[root, end] : slideSpans)
                if (notes[root].start.value() == start) *next = std::max(*next, end);
        }
        return std::lerp(start, *next, 7. / 8.);
    };
    // For volume, resolve overlapping tails by onset before comparing their heights.
    const bool overLane = lane.contains(mouse);
    std::optional<std::size_t> volumeTailHit;
    std::tuple<double, float, bool> volumeTailPriority;
    const auto hitVolumeTail = [&](std::size_t index, float levelY) {
        const auto &note = notes[index];
        const double start = note.start.value();
        if (!overLane || mouse.x < xOf(start) || mouse.x > xOf(start + note.duration.value())) return;
        const auto priority = std::tuple{-start, std::abs(mouse.y - levelY), note.id != selected_};
        if (!volumeTailHit || priority < volumeTailPriority) {
            volumeTailHit = index;
            volumeTailPriority = priority;
        }
    };
    struct VelocityHit {std::size_t index;std::tuple<bool,bool,float,bool> priority;};
    std::optional<VelocityHit> velocityHit;
    dl.pushClip(lane);
    for(int q = 1; q < 4; ++q)dl.hline(lane.x, lane.right(), std::floor(lane.bottom() - 4 - (lane.h - 10) * q / 4.f), t.gridStep);
    if(curveLane) {
        if (curveSupported) for (const auto index : visibleNotes) {
            const auto &note = notes[index];
            const bool selected = controlSelected(index);
            if (note.channelId != channelId || (hasLaneSelection && !selected)) continue;
            anyCurve = true;
            const double start = note.start.value(), length = curveLength(index);
            const double localBeat = firstBeat_ + (double(mouse.x) - grid.x) / beatWidth_ - start;
            const Rgba color = displayNoteColor(note, t.accent);
            const auto entry=slideEntry(index);
            const auto point=[&](double at,double value){return gui::Vec2{xOf(start+at),lane.bottom()-5-float(normalized(value))*(lane.h-10)};};
            if (localBeat >= 0 && localBeat <= length) {
                const float levelY=point(localBeat,curveValue(note,localBeat,entry)).y;
                if (volumeLane && hasLaneSelection && slideHead(index) == noSlide) hitVolumeTail(index, levelY);
                const double distance = std::abs(levelY - mouse.y);
                if (distance < closestCurve || (distance == closestCurve && note.id == selected_)) {
                    closestCurve = distance;
                    curveHit = index;
                }
            }
            auto from=point(0,curveValue(note,0.,entry));
            if (selected)
                dl.fill({xOf(start),lane.y,xOf(start+length)-xOf(start),lane.h},withAlpha(color,.12f));
            bool step=false;
            visitNoteCurve(note, curveType, [&](const auto &curve) {
                for (std::size_t i = 0; i < curve.size(); ++i) {
                    const auto &entry = curve[i];
                    if (entry.at.value() > length) break;
                    const auto to = point(entry.at.value(), curvePointValue(entry));
                    if(step){const gui::Vec2 corner{to.x,from.y};dl.line(from,corner,color,2);dl.line(corner,to,color,2);}
                    else dl.line(from,to,color,2);
                    dl.circle(to,3.5f,color);from=to;step=entry.stepToNext;
                    const double dx = to.x - mouse.x, dy = to.y - mouse.y;
                    const double distance = dx * dx + dy * dy;
                    if (distance < closestKnot || (knotHit && distance == closestKnot && note.id == selected_)) {
                        closestKnot = distance;
                        knotHit = KnotHit{index, i, entry.at, curvePointValue(entry)};
                    }
                }
                return true;
            });
            const auto end=point(length,curveValue(note,length,entry));
            if(step){const gui::Vec2 corner{end.x,from.y};dl.line(from,corner,color,2);dl.line(corner,end,color,2);}
            else dl.line(from,end,color,2);
        }
        for (std::size_t index = 0; index < slideHeads.size(); ++index) {
            if (slideHead(index) == noSlide || (hasLaneSelection && !controlSelected(index))) continue;
            const auto target = slideDestinations[index];
            if (target == noSlide) continue;
            const auto &note = notes[index];
            const auto length = curveLength(index);
            const double start = note.start.value() + length, end = notes[target].start.value();
            const float left = xOf(start), right = xOf(end);
            if (right < lane.x || left > lane.right()) continue;
            anyCurve = true;
            const double from=normalized(curveValue(note,length,slideEntry(index)));
            const double to=normalized(curveValue(notes[target],0.,slideEntry(target)));
            const auto displayY = [&](double value) { return lane.bottom() - 5 - float(value) * (lane.h - 10); };
            const auto color = displayNoteColor(note, t.accent);
            const auto shape = volumeLane ? AutomationShape::Linear : note.slide->shape;
            drawAutomationSegment(dl, lane, {left, displayY(from)}, {right, displayY(to)}, shape, color);
            if (overLane && mouse.x >= left && mouse.x < right) {
                const auto fraction = automationShapeFraction(shape, (mouse.x - left) / (right - left));
                const auto distance = std::abs(displayY(std::lerp(from, to, fraction)) - mouse.y);
                if (distance < closestCurve) {
                    closestCurve = distance;
                    curveHit = index;
                }
            }
        }
        if (!curveSupported) g().label(lane.shrink(8,0),L("Note volume works with built-in instruments."),t.textDim,t.smallFont);
    } else {
        std::optional<std::pair<std::size_t, double>> frontNote;
        const auto drawVelocity=[&](const Note &note, double end, bool selected) {
            const float stem=xOf(note.start.value())+1;
            const float tail=xOf(end);
            const float top=velocityY(levelOf(note));
            const bool mine=note.channelId==channelId;
            Rgba color=!mine?t.noteGhost:displayNoteColor(note,t.note);
            if(mine && note.muted)color=gui::mix(color,t.panelInset,.76f);
            const float left=std::max(lane.x,stem), right=std::min(lane.right(),tail);
            if(right>left)dl.hline(left,right,top,color,selected?1.5f:1.f);
            if(stem>=lane.x-4 && stem<lane.right()+4){
                const float baseline = panLane ? velocityY(.5) : velocityBottom;
                dl.fill({stem-1,std::min(top,baseline),2,std::abs(top-baseline)},color);
                dl.circle({stem,top},3.5f,color);
            }
        };
        const auto levelSpan = [&](std::size_t index, double end) {
            const auto &note=notes[index];
            const bool mine=note.channelId==channelId;
            const bool selected=mine && controlSelected(index);
            if(guide_.rollCue==RollCue::Velocity && !guide_.layer && mine && (!hasLaneSelection || selected)){
                const auto x=xOf(note.start.value())+1;
                const auto y=velocityY(levelOf(note));
                if(lane.contains(x,y))guideRollCue(RollCue::Velocity,Rect{x-5,y-5,10,10}.intersect(lane));
            }
            if(selected && (note.id==selected_ || index==primarySlideHead))frontNote=std::pair{index,end};
            else drawVelocity(note,end,selected);
        };

        const auto hitLevel = [&](std::size_t index, double end) {
            const auto &note = notes[index];
            const bool mine = note.channelId == channelId;
            const bool selected = mine && controlSelected(index);
            if(!mine || !overLane || (hasLaneSelection && !selected))return;
            const float stem=xOf(note.start.value())+1;
            const float tail=std::max(stem,xOf(end));
            const float top=velocityY(levelOf(note));
            const float dx=mouse.x-std::clamp(mouse.x,stem,tail), dy=mouse.y-top;
            if(std::abs(dx)>6.f)return;
            const float distance=dx*dx+dy*dy;
            const auto priority=std::tuple{dx!=0.f,!selected,distance,note.id!=selected_};
            if(!velocityHit || priority<velocityHit->priority)
                velocityHit=VelocityHit{index,priority};
        };
        for(const auto index:visibleNotes){
            if (slideHead(index) != noSlide) continue;
            const auto &note = notes[index];
            const auto end = note.start.value() + note.duration.value();
            levelSpan(index, end);
            if (panLane) hitLevel(index, end);
        }
        for (const auto &[root, end] : slideSpans) {
            if (xOf(end) < lane.x || xOf(notes[root].start.value()) > lane.right()) continue;
            levelSpan(root, end);
            if (panLane) hitLevel(root, end);
        }
        if(frontNote)drawVelocity(notes[frontNote->first],frontNote->second,true);
        if (velocityLane && overLane) {
            const auto beat = laneBeat(mouse.x);
            if (const auto onset = rollTimeIndex_.startAtOrBefore(beat, isVelocityOnset)) {
                const auto end = velocityEditEnd(*onset);
                if (beat <= end)
                    for (const auto index : rollTimeIndex_.queryStarts(*onset, *onset))
                        if (isVelocityOnset(index)) hitLevel(index, end);
            }
        }
    }
    dl.popClip();

    // ================================================================ input
    const bool canEditCurve = curveSupported && !recordingOwnsTimeline() && !exportFuture_.valid();
    const auto laneButton = g().behavior(g().id("roll-velocity"), lane, !zoomDragging && (!curveLane || (canEditCurve && (anyCurve || rollCurveDrag_))));
    const bool canEditVelocity = !recordingOwnsTimeline() && !exportFuture_.valid() && (!panLane || panSupported);
    if (pluginLane && g().hoverable(lane) && (volumeLane || (panLane && !canEditNotePan(channelIndex_))))
        g().hint(L("Shared plug-in output: overlapping notes use their average setting."));
    const auto sweepHit = curveLane ? (knotHit ? std::optional{knotHit->note} : curveHit)
                                   : velocityHit ? std::optional{velocityHit->index} : std::nullopt;
    const bool levelSweep=laneButton.pressed && (g().leftPressMods() & gui::ModShift) &&
        sweepHit && !g().down(1);
    const bool slopeSweep=laneButton.rightClicked && !g().down(0);
    const bool canSweep = curveLane ? canEditCurve : canEditVelocity;
    if((levelSweep || slopeSweep) && !g().down(2) &&
       !dragging_ && !selecting_ && !velocityDragging_ && canSweep) {
        velocityBefore_ = document_;
        velocityDragging_ = true;
        const double beat = laneBeat(mouse.x);
        double value = curveLane ? fractionAt(mouse.y) : velocityAt(mouse.y);
        if (levelSweep) {
            const auto &note = notes[*sweepHit];
            value = curveLane ? normalized(knotHit?knotHit->value:curveValue(note,beat-note.start.value(),slideEntry(*sweepHit)))
                              : levelOf(note);
        }
        rollVelocityRamp_ = RollVelocityRamp{pattern.id, channelId, beat, value, {}, levelSweep ? 0 : 1, rollControlLane_};
        if (slopeSweep && curveLane && knotHit)
            rollVelocityRamp_->knot = std::pair{knotHit->note, knotHit->point};
    }
    if(rollVelocityRamp_) {
        auto &ramp=*rollVelocityRamp_;
        if(ramp.lane != rollControlLane_ || !canSweep || g().modalOpen() || !g().isWindowFront("roll") ||
           ramp.patternId!=pattern.id || ramp.channelId!=channelId) {
            finishRollVelocityDrag();
            return;
        }
        const auto &original=velocityBefore_.patterns[patternIndex_].notes;
        const auto sameNote=[&](std::size_t index) {
            return index<notes.size() && index<original.size() && notes[index].id==original[index].id;
        };
        for(const auto index:ramp.edited)if(sameNote(index)) {
            if (volumeLane) notes[index].volumeCurve = original[index].volumeCurve;
            else if (curveLane) notes[index].pitchCurve = original[index].pitchCurve;
            else notes[index].*levelField = original[index].*levelField;
        }
        ramp.edited.clear();
        const float endX=std::clamp(mouse.x,lane.x,lane.right());
        const bool level=ramp.button==0 || g().shift();
        const auto endBeat = laneBeat(endX);
        const double endValue = level ? ramp.value : curveLane ? fractionAt(mouse.y) : velocityAt(mouse.y);
        if(std::abs(xOf(ramp.beat)-endX)>=1.f) {
            ramp.moved = true;
            const auto [first,last]=std::minmax(ramp.beat,endBeat);
            const double tolerance=2./beatWidth_;
            const auto indices = curveLane ? rollTimeIndex_.query(first,last) : rollTimeIndex_.queryStarts(first-tolerance,last+tolerance);
            const auto at = [&](double beat) {
                const auto portion = std::clamp((beat-ramp.beat)/(endBeat-ramp.beat),0.,1.);
                return std::lerp(ramp.value, endValue, portion);
            };
            for(const auto index:indices) {
                auto &note=notes[index];
                if(!sameNote(index) || note.channelId!=channelId ||
                   (hasLaneSelection && !controlSelected(index)))continue;
                if (curveLane) {
                    const double start = note.start.value();
                    const auto length = curveLength(index);
                    const auto low = Beat::fromDouble(std::clamp(first - start, 0., length));
                    const auto high = Beat::fromDouble(std::clamp(last - start, 0., length));
                    if (low == high) continue;
                    const auto &prior = original[index];
                    const auto entry=slideEntry(index);
                    visitNoteCurve(note, curveType, [&](auto &curve) {
                        std::erase_if(curve, [&](const auto &point) {return point.at.value() >= low.value() && point.at.value() <= high.value();});
                        return true;
                    });
                    constexpr double guardDistance = 1e-6;
                    const auto before = Beat::fromDouble(std::max(0., low.value() - guardDistance));
                    const auto after = Beat::fromDouble(std::min(length, high.value() + guardDistance));
                    const bool inserted =
                        (before == low || insertNoteCurvePoint(note, curveType, before, curveValue(prior,before.value(),entry))) &&
                        insertNoteCurvePoint(note, curveType, low, curveLevel(at(start + low.value()))) &&
                        insertNoteCurvePoint(note, curveType, high, curveLevel(at(start + high.value()))) &&
                        (after == high || insertNoteCurvePoint(note, curveType, after, curveValue(prior,after.value(),entry)));
                    if (!inserted) {
                        if (volumeLane) note.volumeCurve = prior.volumeCurve;
                        else note.pitchCurve = prior.pitchCurve;
                    }
                } else {
                    if (slideHead(index) != noSlide && slideHead(index) != index) continue;
                    const double steps = panLane ? 200. : 100.;
                    writeLevel(note, level ? ramp.value : std::round(steps * at(note.start.value())) / steps);
                }
                ramp.edited.push_back(index);
            }
            dl.pushClip(lane);
            dl.line({xOf(ramp.beat),velocityY(ramp.value)},{endX,velocityY(endValue)},t.accent,1.5f);
            dl.popClip();
        }
        const bool held=g().down(ramp.button);
        if(!held) {
            if (!ramp.moved && ramp.knot && sameNote(ramp.knot->first))
                eraseNoteCurvePoint(notes[ramp.knot->first], curveType, ramp.knot->second);
            finishRollVelocityDrag();
        }
        else g().setCursor(gui::Cursor::Crosshair);
        if(g().mouseDelta().x!=0 || g().mouseDelta().y!=0 || !held) g().requestRedraw();
        return;
    }
    const bool editingInnerKnot = volumeLane && knotHit && knotHit->at != Beat{};
    const auto batchTarget = editingInnerKnot || (curveHit && slideHead(*curveHit) != noSlide) ? std::nullopt : volumeTailHit;
    const bool velocityBrushPress = velocityLane && !(g().leftPressMods() & gui::ModShift);
    if (panLane && canEditVelocity && laneButton.doubleClicked && velocityHit) {
        const auto &note = notes[velocityHit->index];
        if (!controlSelected(velocityHit->index)) noteSelection_ = {note.id};
        selected_ = note.id;
        showPanel("note-inspector", noteInspectorOpen_);
    } else if(curveLane && canEditCurve && laneButton.doubleClicked && knotHit) {
        const std::string unit=std::string(L(volumeLane?"Volume":"Pitch bend"))+(volumeLane?" (%)":" (cent)");
        beginAutomationValueEdit(pattern.id, notes[knotHit->note].id,
                                 volumeLane?knotHit->value*100.:knotHit->value,
                                 volumeLane?0.:-25600., volumeLane?100.:25600., unit.c_str());
        automationValueDraft_->noteCurveAt=knotHit->at;
        automationValueDraft_->noteCurveVolume=volumeLane;
    } else if (laneButton.pressed && !velocityDragging_ &&
               (curveLane ? canEditCurve && (curveHit || knotHit || batchTarget)
                          : canEditVelocity && (velocityBrushPress || (panLane && velocityHit)))) {
        velocityBefore_ = document_;
        velocityDragging_ = true;
        if (velocityBrushPress) {
            rollVelocityStroke_ = RollVelocityStroke{channelId, laneBeat(timeMouseX), velocityAt(mouse.y)};
        } else if (batchTarget) {
            const auto &anchor = notes[*batchTarget];
            rollCurveDrag_ = RollCurveDrag{*batchTarget, anchor.id, {}};
            for (std::size_t i = 0; i < notes.size(); ++i) {
                const auto &note = notes[i];
                if (note.channelId == channelId && inNoteSelection(note) && note.start.value() <= anchor.start.value())
                    rollCurveDrag_->selectedThrough.push_back(i);
            }
            if (std::ranges::any_of(rollCurveDrag_->selectedThrough, [&](std::size_t i) {
                const auto &curve = notes[i].volumeCurve;
                return curve.size() >= noteCurvePointLimit && curve.front().at != Beat{};
            })) {
                status_ = "Invalid curve point or curve capacity reached.";
                finishRollVelocityDrag();
                return;
            }
            if (rollPreview_ && !rollPreview_->wholePattern) stop();
        } else if (curveLane) {
            const auto index = knotHit ? knotHit->note : *curveHit;
            const auto &note = notes[index];
            const auto at = knotHit ? knotHit->at : Beat::fromDouble(std::clamp(
                firstBeat_ + (double(mouse.x) - grid.x) / beatWidth_ - note.start.value(), 0., curveLength(index)));
            rollCurveDrag_ = RollCurveDrag{index, note.id, at};
            if (!volumeLane) {
                auto &drag=*rollCurveDrag_;
                drag.pressBeat=laneBeat(mouse.x);
                applyToCoincidentNotes(index,[&](Note &member) {
                    const auto i=std::size_t(&member-notes.data());
                    if (at.value()>curveLength(i) || at.value()>member.duration.value()) return;
                    if (!knotHit && !insertNoteCurvePoint(member,curveType,at,curveLevel(fractionAt(mouse.y)))) return;
                    const auto &points=member.pitchCurve;
                    const auto it=std::lower_bound(points.begin(),points.end(),at.value(),
                        [](const NotePitchPoint &point,double beat){return point.at.value()<beat;});
                    // Picking up a knot must not add a new one to an unrelated
                    // voice that happens to start at the same time.
                    if (it!=points.end() && it->at==at)
                        drag.pitchPoints.push_back({i,std::size_t(it-points.begin()),it->cents});
                });
                g().requestRedraw();
            }
            if (rollPreview_ && !rollPreview_->wholePattern) stop();
        } else if (velocityHit) {
            const auto index=velocityHit->index;
            rollCurveDrag_=RollCurveDrag{index,notes[index].id,{}};
        }
    }
    if (rollVelocityStroke_) {
        const auto *before = patternIndex_ < velocityBefore_.patterns.size() ?
            &velocityBefore_.patterns[patternIndex_] : nullptr;
        if (!before || before->id != pattern.id || rollVelocityStroke_->channelId != channelId ||
            !velocityLane || !canEditVelocity ||
            g().focusLost() || g().popupOpen() || g().modalOpen() || !g().isWindowFront("roll") ||
            (!g().down(0) && !laneButton.released)) {
            finishRollVelocityDrag();
        } else {
            auto &stroke = *rollVelocityStroke_;
            const double beat = laneBeat(timeMouseX);
            const double value = velocityAt(mouse.y);
            if (laneButton.pressed || beat != stroke.beat || value != stroke.value) {
                const auto [first, last] = std::minmax(stroke.beat, beat);
                bool edited = false;
                const auto applyVelocity = [&](std::size_t i, double end) {
                    auto &note = notes[i];
                    if (i >= before->notes.size() || note.id != before->notes[i].id || note.channelId != channelId ||
                        (hasLaneSelection && !controlSelected(i))) return;
                    const double start = note.start.value();
                    const double sample = std::clamp(beat, start, end);
                    const double level = beat == stroke.beat ? value :
                        std::lerp(stroke.value, value, (sample - stroke.beat) / (beat - stroke.beat));
                    const double quantized = std::round(level * 100.) / 100.;
                    if (note.velocity != quantized) {
                        note.velocity = quantized;
                        edited = true;
                    }
                };
                const auto preceding = rollTimeIndex_.startAtOrBefore(first, isVelocityOnset);
                std::unordered_map<double, double> editEnds;
                for (const auto i : rollTimeIndex_.queryStarts(preceding.value_or(first), last)) {
                    if (!isVelocityOnset(i)) continue;
                    const auto start = notes[i].start.value();
                    auto [range, inserted] = editEnds.try_emplace(start);
                    if (inserted) range->second = velocityEditEnd(start);
                    if (range->second >= first) applyVelocity(i, range->second);
                }
                if (edited) g().requestRedraw();
            }
            stroke.beat = beat;
            stroke.value = value;
            g().setCursor(gui::Cursor::Crosshair);
            if (!g().down(0)) finishRollVelocityDrag();
        }
    } else if(velocityDragging_) {
        if (rollCurveDrag_ && !rollCurveDrag_->selectedThrough.empty()) {
            auto &drag = *rollCurveDrag_;
            const auto *before = patternIndex_ < velocityBefore_.patterns.size() ?
                &velocityBefore_.patterns[patternIndex_] : nullptr;
            if (before && before->id == pattern.id && drag.index < notes.size() && drag.index < before->notes.size() &&
                notes[drag.index].id == drag.noteId && before->notes[drag.index].id == drag.noteId &&
                notes[drag.index].channelId == channelId &&
                volumeLane && canEditCurve &&
                (g().down(0) || laneButton.released)) {
                const auto &original = before->notes[drag.index];
                const double initial=curveValue(original,0.,slideEntry(drag.index));
                const float levelY = velocityY(initial) - 1.f;
                const float pressY = g().pressPosition().y;
                const float anchor = std::abs(pressY - levelY) <= 6.f ? pressY : levelY;
                const double points = std::trunc(double(anchor - mouse.y) * 100. / velocityHeight);
                const double value = std::clamp(initial + points / 100., 0., 1.);
                if (drag.appliedBatch || value != initial) {
                    drag.appliedBatch = true;
                    for (const auto index : drag.selectedThrough) {
                        if (index >= notes.size() || index >= before->notes.size() ||
                            notes[index].id != before->notes[index].id) continue;
                        insertNoteCurvePoint(notes[index], NoteCurveType::Volume, {}, value);
                    }
                    g().requestRedraw();
                }
            } else finishRollVelocityDrag();
            if (!g().down(0)) finishRollVelocityDrag();
        } else if(curveLane && !volumeLane && canEditCurve && rollCurveDrag_) {
            const auto &drag=*rollCurveDrag_;
            const auto *before=patternIndex_<velocityBefore_.patterns.size()?&velocityBefore_.patterns[patternIndex_]:nullptr;
            if (before && before->id==pattern.id && drag.index<notes.size() &&
                notes[drag.index].id==drag.noteId && notes[drag.index].channelId==channelId &&
                !g().modalOpen() && g().isWindowFront("roll") && !g().focusLost() &&
                (g().down(0) || laneButton.released)) {
                // Work from the grab position every frame so a horizontal
                // drag preserves cents, even when pressed off-centre.
                const double delta=laneBeat(mouse.x)-drag.pressBeat;
                const double bend=(g().pressPosition().y-mouse.y)*2.*pitchRange/velocityHeight;
                for (const auto &point : drag.pitchPoints) {
                    const auto i=point.note;
                    if (i>=notes.size() || i>=before->notes.size() || notes[i].id!=before->notes[i].id ||
                        point.point>=notes[i].pitchCurve.size()) continue;
                    auto &member=notes[i];
                    const auto at=pitchKnotTime(member,point.point,drag.at,delta,curveLength(i));
                    const double cents=bend==0 ? point.cents : std::clamp(point.cents+bend,-pitchRange,pitchRange);
                    const auto &current=member.pitchCurve[point.point];
                    if ((current.at!=at || current.cents!=cents) &&
                        setNoteCurvePoint(member,NoteCurveType::Pitch,point.point,at,cents)) g().requestRedraw();
                }
                if (!g().down(0)) finishRollVelocityDrag();
            } else finishRollVelocityDrag();
        } else if(volumeLane && canEditCurve && rollCurveDrag_ && (g().down(0) || laneButton.pressed)) {
            const auto &drag = *rollCurveDrag_;
            if (drag.index < notes.size() && notes[drag.index].id == drag.noteId &&
                (laneButton.pressed ? !knotHit : g().mouseDelta().y != 0)) {
                const double value = curveLevel(fractionAt(mouse.y));
                applyToCoincidentNotes(drag.index, [&](Note &note) {
                    if (drag.at.value() <= note.duration.value()) insertNoteCurvePoint(note, curveType, drag.at, value);
                });
                g().requestRedraw();
            }
        }else if(panLane && rollCurveDrag_ && (g().down(0) || laneButton.pressed || laneButton.released)){
            const auto &drag=*rollCurveDrag_;
            const auto *before=patternIndex_<velocityBefore_.patterns.size()?&velocityBefore_.patterns[patternIndex_]:nullptr;
            if(before && before->id==pattern.id && drag.index<notes.size() && drag.index<before->notes.size() &&
               notes[drag.index].id==drag.noteId && before->notes[drag.index].id==drag.noteId){
                const auto original=levelOf(before->notes[drag.index]);
                const float pressY=g().pressPosition().y;
                const float top=velocityY(original);
                const float anchor=std::abs(pressY-top)<=6.f?pressY:top;
                const double delta = (anchor - mouse.y) * 2. / velocityHeight;
                const double value = std::clamp(std::round((2. * original - 1. + delta) * 100.) / 100., -1., 1.);
                applyToCoincidentNotes(drag.index, [&](Note &note) {note.pan = value;});
            }
            if(!g().down(0))finishRollVelocityDrag();
        }else finishRollVelocityDrag();
    }
    if(laneButton.hovered){
        if((velocityLane && canEditVelocity) || (!curveLane && velocityHit) || batchTarget || velocityDragging_)
            g().setCursor(gui::Cursor::Crosshair);
        if (curveLane && !volumeLane && canEditCurve && knotHit) g().setCursor(gui::Cursor::Move);
        g().hint(L(curveLane && !volumeLane ? "Drag a point to change its time and pitch. Right-click removes it. Right-drag makes a ramp. Shift keeps it level."
                            : curveLane ? "Right-click removes a point. Right-drag makes a ramp. Shift keeps it level."
                            : "Shift-drag matches the first note. Right-drag makes a ramp. Shift keeps it level."));
    }

    // Use the full hit strip for every key so a vertical glide keeps its
    // dynamics across different key widths. Only a new attack reads X.
    if(keyButton.pressed || keyButton.held) {
        const double x=std::clamp(double(mouse.x-keys.x)/std::max(1.f,keys.w-1.f),0.,1.);
        const double velocity=(1.+126.*x)/127.;
        if(drumKeys) {
            const int key=keyAt(mouse.y);
            if(!drumName(key).empty())auditionNote(standardHz(key),nullptr,velocity);
            else if(keyboardId_)keyboardOff();
        } else if(tuningKeys) {
            const double hz=frequencyAt(mouse.y,keyAxis);
            const auto &row=keyRows->at(hz);
            if(hz>=row.lower && hz<=row.upper)auditionNote(row.frequency,nullptr,velocity);
            else if(keyboardId_)keyboardOff();
        } else {
            const int key=keyAt(mouse.y);
            if(keyButton.pressed || (activeKey_>=0 && key!=activeKey_))auditionKey(key,velocity);
        }
    }
    if(keyboardId_ && keyboardId_!=linkPreviewId_ && typingPianoKey_ == Key::None &&
       !keyButton.held && !g().down(0) && !rollRightAudition_)keyboardOff();

    const bool rightPress=inside && g().pressed(1) && !dragging_ && !selecting_ && !erasing_ && !slicing;
    if(rightPress && g().down(2)) {
        rollViewDrag_.reset();
        g().openPopup("roll-mouse-tools");
    }
    if(g().beginPopup("roll-mouse-tools",grid,170,0,gui::Side::Cursor)) {
        constexpr std::pair<RollTool,const char *> tools[]={{RollTool::Draw,"Draw (P)"},{RollTool::Paint,"Paint (B)"},
            {RollTool::Select,"Select (E)"},{RollTool::Slice,"Slice (C)"},{RollTool::Delete,"Delete (D)"},{RollTool::Mute,"Mute (T)"}};
        for(const auto &[mode,label]:tools)if(g().menuItem(L(label),{},mode==rollTool_))rollTool_=mode;
        g().endPopup();
    }
    const bool rightAction=rightPress && !g().down(2);
    const bool zoomSelection=rightAction && g().ctrl() && !g().alt() && !g().shift();
    if(!pendingSlide && rightAction && g().rightAlt())rollQuantizing_=true;
    if(!pendingSlide && rightAction && g().alt() && !g().rightAlt() && !g().ctrl() && !g().shift() && hit>=0 && g().down(1)) {
        const auto &note=notes[std::size_t(hit)];
        if(!note.muted) {
            auditionNote(note.pitch.hz(document_.referenceHz), &note);
            rollRightAudition_=true;
        }
    }
    const bool plainRight=rightAction && !g().alt() && !g().ctrl() && !g().shift();
    const bool editSlide = rollSlideMode_ && tool && !pattern.audioClip && !dragging_ && !selecting_ && !erasing_ && !slicing;
    const bool plainSlideLeft = !(g().leftPressMods() & (gui::ModShift | gui::ModCtrl | gui::ModAlt));
    bool pitchLinkHandleHovered=false;
    const bool linkHandled=editRollPitchLinks(rollBounds,pattern,channelId,grid,noteLayer,pitchLinkedIds,layoutNotes,[&](const Note &note,bool tail) {
        const double start=note.start.value();
        const auto center=pitchLinkCenters.find(&note);
        const float y=center!=pitchLinkCenters.end()?center->second:
            noteBand(note.pitch.hz(document_.referenceHz),start,snapMarkerAt(start)).previewY;
        return gui::Vec2{xOf(start+(tail?note.duration.value():0.)),y};
    },[&](gui::Vec2 at) {
        const double start=std::clamp(snapBeat(firstBeat_+(at.x-grid.x)/beatWidth_),0.,999999.9375);
        const double duration=std::clamp(lastNoteLength_,.0625,1000000.-start);
        const double hz=std::clamp(frequencyAt(at.y,axisAt(start)),lowestPitch,highestPitch);
        Note note{.start=Beat::fromDouble(start),.duration=Beat::fromDouble(duration),
                  .pitch={PitchBinding::AbsoluteHz,hz,{}},.velocity=lastNoteVelocity_,.channelId=channelId,.noteColor=rollNoteColor_};
        const float draftWidth=std::max(3.f,xOf(start+note.duration.value())-xOf(start)-1.f);
        return std::pair{std::move(note),draftWidth};
    },snapMarkers,hit>=0?&notes[std::size_t(hit)]:nullptr,
      press.pressed && (linking || !(g().leftPressMods() & (gui::ModCtrl|gui::ModShift))),plainRight,
      (tool || linking) && !pattern.audioClip && !rollPlacement_ && !dragging_ && !selecting_ && !erasing_ && !slicing &&
      (rollTool_==RollTool::Draw || rollTool_==RollTool::Paint),followLink,pitchLinkHandleHovered,
      linkBox,clickLink);
    if(frontCursor){
        dl.pushClip(grid);
        drawPlayheadLine(dl,grid,cursorX,withAlpha(t.panelDark,.52f),4.f);
        drawPlayheadLine(dl,grid,cursorX,withAlpha(t.playhead,.90f),2.f);
        dl.popClip();
    }
    if(linkHandled)return;
    if(selectingLinks) {
        if(!rollLinks_.selected.empty()) {
            noteSelection_.clear();
            selected_.clear();
        }
        if(!g().down(0))rollLinks_.initial.clear();
    }
    const bool openSlideMenu = plainRight && !hitSlideHandle.empty() && (atSlideHandle || atResizeHandle);
    bool slideClick = false;
    const auto cancelSlide = [&] {
        pendingSlide = nullptr;
        rollSlideSource_.clear();
        g().requestRedraw();
    };
    const auto disconnectSlide = [&](Note &note) {
        auto before = document_;
        note.slide->target.clear();
        cancelSlide();
        changed(std::move(before), true);
    };
    const auto finishSlideInEmptySpace = [&] {
        if (pendingSlide->slide->target.empty()) cancelSlide();
        else disconnectSlide(*pendingSlide);
    };
    const auto startSlide = [&](Note &note) {
        if (!note.slide) {
            auto before = document_;
            note.slide.emplace();
            changed(std::move(before), true);
        }
        rollSlideSource_ = note.id;
        g().requestRedraw();
    };
    if (editSlide && pendingSlide && (g().layerHovered() || g().isWindowFront("roll")) &&
        !g().keyboardCaptured() && !g().modalOpen() && !g().popupOpen() && g().key(Key::Escape))
        cancelSlide();
    if (editSlide && pendingSlide && atResizeHandle && press.pressed)
        cancelSlide();
    if (editSlide && pendingSlide && rightAction) {
        if (hit < 0 && !slideTarget) finishSlideInEmptySpace();
        else cancelSlide();
        slideClick = true;
    } else if (editSlide && pendingSlide && press.pressed && plainSlideLeft && slideTarget) {
        if (pendingSlide->slide->target != slideTarget->id) {
            auto before = document_;
            pendingSlide->slide->target = slideTarget->id;
            if(teachSlide)guide_.observed=true;
            changed(std::move(before), true);
        }
        cancelSlide();
        slideClick = true;
    } else if (editSlide && slideGripSource && !atResizeHandle && press.pressed && plainSlideLeft) {
        startSlide(*slideGripSource);
        slideClick = true;
    } else if (editSlide && (openSlideMenu || (atSlideHandle && press.pressed && plainSlideLeft))) {
        auto &note = notes[std::size_t(hit)];
        if (!plainRight || !note.slide || note.slide->target.empty()) startSlide(note);
        else cancelSlide();
        if (plainRight) {
            rollSlideMenuNote_ = note.id;
            g().openPopup("automation-point-menu");
        }
        slideClick = true;
    } else if (editSlide && slideCurveHit && hit<0 && plainSlideLeft && press.pressed &&
               (rollTool_==RollTool::Draw || rollTool_==RollTool::Paint)) {
        selected_.clear();
        noteSelection_.clear();
        rollLinks_.begin(pattern.id,channelId,true,false,false);
        rollLinks_.click(slideCurveHit->id,slideCurveHit->slide->target);
        g().requestRedraw();
        slideClick=true;
    } else if (editSlide && plainRight && slideCurveHit) {
        cancelSlide();
        rollSlideMenuNote_ = slideCurveHit->id;
        g().openPopup("automation-point-menu");
        slideClick = true;
    } else if (editSlide && plainRight && showSlides && hit >= 0 && hitPoint.x <= hitNoteBody.x + 7.f) {
        const auto &target = notes[std::size_t(hit)];
        const auto src = std::ranges::find_if(notes, [&](const Note &n) {
            return n.slide && n.slide->target == target.id && canLinkNoteSlide(n, target);
        });
        if (src != notes.end()) {
            cancelSlide();
            rollSlideMenuNote_ = src->id;
            g().openPopup("automation-point-menu");
            slideClick = true;
        }
    } else if (hit < 0 && pendingSlide && press.pressed) {
        finishSlideInEmptySpace();
        slideClick = true;
    } else if (editSlide && pendingSlide && press.pressed && plainSlideLeft && hit >= 0 &&
               &notes[std::size_t(hit)] != pendingSlide) {
        slideClick = true;
    }
    if (g().isPopupOpen("automation-point-menu")) {
        auto *note = findSlideNote(rollSlideMenuNote_);
        if (!note || !note->slide) g().closeAllPopups();
        else {
            const bool canStartLink = note->slide->target.empty();
            const auto selectedSlide = [&](const Note &source) {
                return source.channelId == channelId && source.slide &&
                       rollLinks_.contains(source.id,source.slide->target);
            };
            // A context click outside the selection edits just that curve.
            const bool editSelection = !canStartLink && selectedSlide(*note);
            if (!editSelection) rollLinks_={};
            auto shape = note->slide->shape;
            // The slide menu omits Inherit, so a mixed selection has no check mark.
            if (editSelection && std::ranges::any_of(notes,[&](const Note &n) {
                    return selectedSlide(n) && n.slide->shape != shape;
                })) shape = AutomationShape::Inherit;
            if (const auto action = automationPointMenu(grid, shape, true, editSlide, !canStartLink, canStartLink)) {
                using Kind = AutomationPointAction::Kind;
                const bool unlink = action->kind == Kind::Delete;
                if (unlink || (action->kind == Kind::SetShape && action->shape != shape)) {
                    auto before = document_;
                    const auto apply = [&](NoteSlide &slide) {
                        if (unlink) slide.target.clear();
                        else slide.shape = action->shape;
                    };
                    if (editSelection) {
                        for (auto &n : notes) if (selectedSlide(n)) apply(*n.slide);
                    } else apply(*note->slide);
                    if (unlink) {rollLinks_={};cancelSlide();}
                    changed(std::move(before), true);
                }
                if (canStartLink) startSlide(*note);
                slideClick = true;
            }
        }
    } else if (rollSlideMode_ && rightPress) rollLinks_={};
    if (slideClick) return;
    const bool openReference=plainRight && g().doubleClicked(1);
    if(inside && hit<0 && (crossHit.note || (openReference && ghostHit>=0))) {
        const auto &reference=crossHit.note?*crossHit.note:notes[std::size_t(ghostHit)];
        const auto source=std::ranges::find(document_.channels,reference.channelId,&Channel::id);
        if(source!=document_.channels.end()) {
            if(crossHit.note)
                g().tooltip(std::string(L("Track")) + " " + std::to_string(crossHit.clip->row + 1) + "  /  " +
                    crossHit.pattern->name + "  /  " + source->name + "\n" + L("Double-right-click to open the source note."));
            if(plainRight) {
                if(!openReference || recordingOwnsTimeline() || exportFuture_.valid())return;
                selectChannel(std::size_t(source-document_.channels.begin()),false);
                if(crossHit.note) {
                    patternIndex_=std::size_t(crossHit.pattern-document_.patterns.data());
                    if(!crossHit.pattern->arrangementOnly)rackPatternId_=crossHit.pattern->id;
                    clipSelection_=crossHit.clip->id;
                    playlistClipSelection_={clipSelection_};
                }
                selected_=reference.id;
                noteSelection_={selected_};
                rollPanSpeed_=rollArrowSpeed_={};
                rollRevealPitch_.clear();
                const double beat=crossHit.note?crossHit.sourceBeat:firstBeat_+double(mouse.x-grid.x)/beatWidth_;
                rollReferencePan_=RollReferencePan{selected_,beat,mouse.x,g().time()};
                if(running && playbackScroll_!=PlaybackScroll::Off)
                    rollReferenceFocus_=RollReferenceFocus{selected_,clipSelection_,playbackScroll_};
                g().requestRedraw();
                return;
            }
        }
    }
    if(plainRight && hit<0 && ghostHit<0 && !crossHit.note && (!noteSelection_.empty() || !selected_.empty())) {
        noteSelection_.clear();
        selected_.clear();
        g().requestRedraw();
    }
    const bool setScrollAnchor = plainRight && hit < 0 && ghostHit < 0 && !crossHit.note &&
        !recordingOwnsTimeline() && playbackScroll_ == PlaybackScroll::Continuous;
    if (setScrollAnchor) rollScrollAnchor_ = std::clamp((mouse.x - grid.x) / width, 0.f, 1.f);
    if(rollQuantizing_ && !g().down(1)){
        rollQuantizing_=false;
        auto selection=effectiveNoteSelection();
        if(selection.empty() && hit>=0)selection.insert(notes[std::size_t(hit)].id);
        try{quantizeNotes(pattern,selection,channelId,QuantizeSettings{.division=snapDivision_,.numerator=snapNumerator_});}
        catch(const std::exception &e){status_=e.what();}
    }
    if(inside && hit >= 0) {
        const auto &n = notes[std::size_t(hit)];
        g().setCursor(rollTool_ == RollTool::Delete ? gui::Cursor::NotAllowed :
                      !tool || rollTool_ == RollTool::Slice || rollTool_ == RollTool::Select ? gui::Cursor::Crosshair :
                      atResizeHandle ? gui::Cursor::ResizeH : gui::Cursor::Move);
        const double hz = n.pitch.hz(document_.referenceHz);
        const auto text = describePitch(hz, document_.referenceHz, flatNames_);
        char detail[96];
        std::snprintf(detail, sizeof(detail), "%s  |  %.6f Hz  |  %.0f%%", text.name.c_str(), hz, n.velocity * 100);
        if(!showFjsLabels)g().hint(detail);
        if (pitchLinkHandleHovered) {
            g().setCursor(gui::Cursor::Hand);
            g().hint(L("Click or drag either end of a note to link it."));
        } else if (editSlide && atSlideHandle) {
            g().setCursor(gui::Cursor::Hand);
            g().hint(L("Click to connect. Right-click for slide options."));
            if (!g().anyActive() && !g().popupOpen())
                g().tooltip(L("Click to connect. Right-click for slide options."));
        } else if (editSlide && atResizeHandle && (rollTool_ == RollTool::Draw || rollTool_ == RollTool::Paint)) {
            g().hint(L("Drag left or right to resize the note."));
        } else if (hitOffPitchGrid && !g().anyActive() && !g().down(1) && !g().down(2) && !g().popupOpen()) {
            const double nearestHz = snapToPitchGrid(hz, hitSnapMarker);
            const auto degree = describePitch(nearestHz, document_.referenceHz, flatNames_);
            const bool outsideScale = isOutsideNamedScale(hz, hitSnapMarker);
            char offset[160];
            std::snprintf(offset, sizeof(offset), L("Nearest degree: %s\nOffset from degree: %+.2f cents"),
                          degree.name.c_str(), hzToCents(hz, nearestHz));
            g().tooltip(std::string(L(outsideScale ? "Outside the current scale" : "Off the current tuning")) + "\n" + offset);
        }
    } else if(inside)g().setCursor(rollTool_ == RollTool::Slice || rollTool_ == RollTool::Select || !tool ?
                                 gui::Cursor::Crosshair : gui::Cursor::Arrow);
    if (inside && editSlide && !atResizeHandle && !rollSlideSource_.empty()) {
        if (hit < 0 || notes[std::size_t(hit)].id != rollSlideSource_)
            g().setCursor(gui::Cursor::Crosshair);
        g().hint(L(pendingSlide && !pendingSlide->slide->target.empty()
            ? "Click a note to reconnect, or click empty space to disconnect. Esc keeps the current link."
            : "Left-click to connect. Right-click or Esc to cancel."));
    } else if (editSlide && slideGripSource && !atResizeHandle) {
        g().setCursor(gui::Cursor::Hand);
        g().hint(L("Click to change the slide target."));
        if (!g().anyActive()) g().tooltip(L("Click to change the slide target."));
    } else if(slideCurveHit && hit<0 && !selecting_) {
        g().setCursor(gui::Cursor::Hand);
        g().hint(L("Ctrl+drag to select links. Ctrl+click to toggle a link. Delete unlinks without deleting notes."));
    }

    // Deleting: right button in any tool, left button with the delete tool.
    const bool eraseButton = (press.held && rollTool_ == RollTool::Delete && tool && !rightShiftAtPress) ||
                             (plainRight && !setScrollAnchor);
    if(!erasing_ && eraseButton && (press.pressed || g().pressed(1))) {
        eraseBefore_ = document_;
        erasing_ = true;
        rollErasePoint_ = erasePoint;
    }
    if(erasing_) {
        if(hit>=0 && (inside || (eraseDrag && !edgeBlocked)) &&
           (g().down(0) || g().down(1) || g().pressed(1)))
            sweptNotes.insert(notes[std::size_t(hit)].id);
        if(!sweptNotes.empty()) {
            std::erase_if(notes,[&](const Note &note) {
                if(!sweptNotes.contains(note.id))return false;
                if(guide_.open && guide_.wanted=="roll-erase" && !guide_.observed && guide_.editNote.empty()){
                    guide_.editNote=note.id;
                    guide_.drawingPattern=pattern.id;
                }
                if(note.id==selected_)selected_.clear();
                noteSelection_.erase(note.id);
                return true;
            });
            hit = -1;
        }
        if(g().focusLost() || g().modalOpen() || g().popupOpen() ||
           (!g().down(0) && !g().down(1)))finishRollErase();
        else rollErasePoint_=erasePoint;
    }
    const bool sliceClick=tool && hit>=0 && press.pressed && rightShiftAtPress;
    const bool trimClick=hit>=0 && rightAction && (g().mods() & gui::ModRightShift) && !g().alt() && !g().ctrl();
    if((sliceClick || trimClick) && !selecting_ && !erasing_ && (trimClick || notes.size()<100000)) {
        auto &note=notes[std::size_t(hit)];
        const auto beat=sliceBeat(sliceClick ? g().leftPressPosition().x : mouse.x);
        if(canSplit(note,beat)){
            try{
                auto [left,right]=splitRollNote(note,beat,document_.referenceHz);
                if(hasFjs(pattern))right.fjsOrigin=FjsIndex(pattern).detached(note);
                if(trimClick) {
                    right.id=left.id;
                    note=left.duration.value()>=right.duration.value()?std::move(left):std::move(right);
                } else {
                    const bool wasSelected=noteSelection_.contains(note.id) || note.id==selected_;
                    const auto rightId=right.id;
                    notes.reserve(notes.size()+1);
                    notes[std::size_t(hit)]=std::move(left);
                    notes.push_back(std::move(right));
                    if(wasSelected)noteSelection_.insert(rightId);
                }
                g().requestRedraw();
            }catch(const std::exception &e){status_=e.what();}
        }
    } else if(press.pressed && tool && !selecting_ && !erasing_ && hit>=0 && rollTool_==RollTool::Mute) {
        notes[std::size_t(hit)].muted=!notes[std::size_t(hit)].muted;
    }
    if(slicing && press.released) {
        if(!drawSlice && !rollSlice_->clickedNote.empty()) {
            const auto note=std::ranges::find(notes,rollSlice_->clickedNote,&Note::id);
            const auto beat=sliceBeat(rollSlice_->origin.x);
            if(note!=notes.end() && canSplit(*note,beat))sliceCuts.emplace_back(note-notes.begin(),beat);
        }
        rollSlice_.reset();
        try {
            if(notes.size()+sliceCuts.size()>100000)
                throw std::runtime_error("Slicing would exceed the pattern limit of 100,000 notes.");
            if(!sliceCuts.empty()) {
                // Resolve every expression slice before publishing any of them.
                std::vector<std::pair<Note,Note>> parts;
                parts.reserve(sliceCuts.size());
                std::optional<FjsIndex> names;
                if(hasFjs(pattern))names.emplace(pattern);
                auto selection=noteSelection_;
                for(const auto &[index,beat]:sliceCuts) {
                    const auto &note=notes[index];
                    auto &split=parts.emplace_back(splitRollNote(note,beat,document_.referenceHz));
                    if(names)split.second.fjsOrigin=names->detached(note);
                    if(selection.contains(note.id) || note.id==selected_)selection.insert(split.second.id);
                }
                notes.reserve(notes.size()+parts.size());
                for(std::size_t i=0;i<parts.size();++i) {
                    notes[sliceCuts[i].first]=std::move(parts[i].first);
                    notes.push_back(std::move(parts[i].second));
                }
                noteSelection_.swap(selection);
            }
        } catch(const std::exception &e) {status_=L(e.what());}
        g().requestRedraw();
    }
    // Drawing, moving and resizing.
    const bool shiftAtPress=(g().leftPressMods() & gui::ModShift)!=0;
    const auto detachedCopy=[](const Note &source) {
        auto copy=source;
        copy.id=newId();
        copy.midiOrder=copy.midiOffOrder=0;
        copy.midiOrderAt=copy.midiOffOrderAt={};
        copy.midiCaptureId.clear();
        copy.midiKeyRelease.reset();
        copy.slide.reset();
        copy.diagramParent.clear();
        copy.diagramInterval.reset();
        copy.diagramRatio.clear();
        copy.pitchLinks.clear();
        copy.fjsOrigin={};
        copy.adaptive={};
        copy.pitchLinkAnchor=false;
        return copy;
    };
    const auto setDrawnPitch=[&](Note &note,double hz) {
        note.pitch.value=note.pitch.binding==PitchBinding::RelativeToReference
            ? std::log2(hz/document_.referenceHz) : hz;
        note.pitch.exactRatio.reset();
    };
    const auto makeDrawnNote=[&](double start,double hz,const Note *source) {
        if(!source) {
            Note note{newId(),Beat::fromDouble(start),Beat::fromDouble(lastNoteLength_),
                Pitch{PitchBinding::AbsoluteHz,hz,{}},lastNoteVelocity_,channelId};
            note.noteColor=rollNoteColor_;
            return note;
        }
        auto note=detachedCopy(*source);
        note.start=Beat::fromDouble(start);
        setDrawnPitch(note,hz);
        return note;
    };
    // A new Draw note stays outside the score until button-up. Existing notes
    // keep their own move/clone/resize gestures. Alt+Paint stamps repeats.
    if(press.pressed && tool && !selecting_ && !erasing_ && !dragging_ && hit<0 &&
       (rollTool_==RollTool::Draw || (rollTool_==RollTool::Paint && !(g().leftPressMods() & gui::ModAlt))) && notes.size()<100000) {
        const auto origin=g().leftPressPosition();
        const double start=snapBeat(firstBeat_+(origin.x-grid.x)/beatWidth_);
        auto note=makeDrawnNote(start,snapHz(frequencyAt(origin.y,axisAt(start)),start),noteSelection_.size()<=1 ? selectedNote() : nullptr);
        rollPlacement_=RollNotePlacement{std::move(note),pattern.id,origin,shiftAtPress,origin.x};
    }
    const bool placing=rollPlacement_.has_value();
    if(placing) {
        auto &draft=*rollPlacement_;
        if(draft.pattern!=pattern.id || draft.note.channelId!=channelId || g().modalOpen() ||
           g().key(Key::Escape,gui::ModNone,false) || (!g().down(0) && !g().released(0))) {
            rollPlacement_.reset();
            keyboardOff();
        } else {
            if(!draft.sizing && g().shift()) {
                draft.sizing=true;
                draft.sizingX=mouse.x;
            }
            const double at=snapBeat(firstBeat_+(timeMouseX-grid.x)/beatWidth_);
            if(draft.sizing) {
                if(std::abs(mouse.x-draft.sizingX)>=2.f)
                    draft.note.duration=Beat::fromDouble(std::max(.0625,at-draft.note.start.value()));
            } else {
                draft.note.start=Beat::fromDouble(at);
                setDrawnPitch(draft.note,snapHz(frequencyAt(pitchMouseY,axisAt(at)),at));
            }
            dl.pushClip(grid);
            drawNote(draft.note,notes.size());
            dl.popClip();
            g().setCursor(draft.sizing ? gui::Cursor::ResizeH : gui::Cursor::Move);
            if(g().released(0)) {
                auto before=document_;
                notes.push_back(std::move(draft.note));
                rollPlacement_.reset();
                keyboardOff();
                const auto &note=notes.back();
                if(compareAt && !g().alt() && !guide_.target.empty() && guide_.target.contains(g().leftPressPosition())) {
                    if(note.start.value()<compareAt->at.value()-1e-8)guide_.editNote=note.id;
                    else if(guide_.armed && std::abs(mouse.y-guide_.target.cy())<8)guide_.observed=true;
                }
                lastNoteLength_=note.duration.value();
                lastNoteVelocity_=note.velocity;
                selected_.clear();
                noteSelection_.clear();
                syncRollArrangement(before);
                changed(std::move(before),true);
            } else if(!draft.note.muted)auditionNote(draft.note.pitch.hz(document_.referenceHz), &draft.note);
        }
        g().requestRedraw();
    }
    const bool inspectClick=!placing && press.doubleClicked && hit>=0 && rollTool_==RollTool::Draw && tool && !shiftAtPress;
    if(inspectClick) {
        lastNoteVelocity_=notes[std::size_t(hit)].velocity;
        selected_=notes[std::size_t(hit)].id;
        if(!noteSelection_.contains(selected_))noteSelection_={selected_};
        showPanel("note-inspector",noteInspectorOpen_);
    }
    if(!inspectClick && !placing && press.pressed && tool && !erasing_ && !selecting_ && !sliceClick &&
       (rollTool_ == RollTool::Draw || rollTool_ == RollTool::Paint) && (hit>=0 || notes.size()<100000)) {
        const bool clone=hit>=0 && shiftAtPress;

        const auto oldSelection=effectiveNoteSelection();
        std::vector<std::size_t> copies;
        if(clone) {
            if(oldSelection.contains(notes[std::size_t(hit)].id)) {
                for(std::size_t i=0;i<notes.size();++i)
                    if(notes[i].channelId==channelId && oldSelection.contains(notes[i].id))copies.push_back(i);
            } else copies.push_back(std::size_t(hit));
        }
        if(copies.size()>100000-notes.size()) {
            status_=L("Note repeat exceeds note limit");
            return;
        }
        dragBefore_ = document_;
        if(clone) {
            const auto grabbed=std::size_t(hit);
            noteSelection_.clear();
            notes.reserve(notes.size()+copies.size());
            const auto firstCopy = notes.size();
            std::unordered_map<std::string, std::string> ids;
            ids.reserve(copies.size());
            std::vector<Note> namedCopies;
            if(std::ranges::any_of(notes,[](const Note &n){return bool(n.fjsOrigin);})) {
                for(const auto original:copies)namedCopies.push_back(notes[original]);
                reconcileFjsOrigins(namedCopies,pattern);
            }
            for(const auto original:copies) {
                auto copy=detachedCopy(notes[original]);
                if(!namedCopies.empty())copy.fjsOrigin=namedCopies[notes.size()-firstCopy].fjsOrigin;
                copy.slide = notes[original].slide;
                copy.diagramParent=notes[original].diagramParent;
                copy.diagramInterval=notes[original].diagramInterval;
                copy.diagramRatio=notes[original].diagramRatio;
                copy.pitchLinks=notes[original].pitchLinks;
                copy.adaptive=notes[original].adaptive;
                copy.pitchLinkAnchor=notes[original].pitchLinkAnchor;
                ids.emplace(notes[original].id, copy.id);
                rollCloneSources_.emplace(copy.id,original);
                noteSelection_.insert(copy.id);
                if(original==grabbed)hit=int(notes.size());
                notes.push_back(std::move(copy));
            }
            for (auto i = firstCopy; i < notes.size(); ++i) {
                remapCopiedNote(notes[i],[&](std::string_view source) {
                    const auto found=ids.find(std::string(source));
                    return found==ids.end()?std::string{}:found->second;
                });
            }
            if(hasPitchLinks(pattern))selectPitchLinkAnchors(pattern);
        }
        if(hit < 0) {
            const auto start=snapBeat(firstBeat_+(mouse.x-grid.x)/beatWidth_);
            auto n=makeDrawnNote(start,snapHz(frequencyAt(mouse.y,axisAt(start)),start),noteSelection_.size()<=1 ? selectedNote() : nullptr);
            notes.push_back(n);
            hit = int(notes.size() - 1);
            painting_ = rollTool_ == RollTool::Paint;
            paintNext_ = n.start.value() + n.duration.value();
        }
        auto &n = notes[std::size_t(hit)];
        if(!noteSelection_.contains(n.id))noteSelection_.clear();
        noteSelection_.insert(n.id);
        selected_ = n.id;
        dragStart_ = n.start;
        dragDuration_ = n.duration;
        dragHz_ = n.pitch.hz(document_.referenceHz);
        dragPitchRatio_ = dragPitchAnchorRatio_ = 1;
        rollPitchLocked_ = false;
        dragX_ = mouse.x;
        dragY_ = pitchMouseY;
        dragPitchViewOffset_=0;
        resizing_ = !clone && !painting_ && (rollSlideMode_ && !pattern.audioClip ? atResizeHandle :
            g().leftPressPosition().x >= xOf(n.start.value() + n.duration.value()) - 8);
        if (resizing_) dragX_ = g().leftPressPosition().x;
        dragging_ = true;
        rollNoteMoved_ = false;
        g().requestRedraw();
        if(!n.muted)auditionNote(dragHz_, &n);
    }
    const bool lockPitch = dragging_ && !resizing_ && !painting_ && g().shift();
    if (dragging_ && rollPitchLocked_ && !lockPitch) {
        dragY_ = pitchMouseY;
        dragPitchViewOffset_=0;
        dragPitchAnchorRatio_ = dragPitchRatio_;
    }
    rollPitchLocked_ = lockPitch;
    const float pitchDelta=dragPitchViewOffset_-(pitchMouseY-dragY_)/height*(highMidi_-lowMidi_);
    const bool verticalMove=std::abs(pitchMouseY-dragY_)>=2.f || dragPitchViewOffset_!=0.f;
    if(dragging_ && (std::abs(timeMouseX-dragX_)>=2 || (!lockPitch && verticalMove)))rollNoteMoved_=true;
    if(dragging_ && painting_ && g().down(0)) {
        // Paint a run: each time the pointer passes the next slot, add a note there.
        const double at = snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_);
        while(paintNext_ <= at + 1e-9 && notes.size() < 100000) {
            auto n=makeDrawnNote(paintNext_,snapHz(frequencyAt(mouse.y,axisAt(paintNext_)),paintNext_),selectedNote());
            paintNext_ += n.duration.value();
            notes.push_back(n);
            noteSelection_.insert(n.id);
        }
    } else if(dragging_ && g().down(0) && rollNoteMoved_) {
        if(selectedNote()) {
            const double delta = (timeMouseX - dragX_) / beatWidth_;
            double moved = snapBeat(dragStart_.value() + delta) - dragStart_.value();
            double minStart = dragStart_.value();
            const auto &originalPattern=dragBefore_.patterns[patternIndex_];
            std::unordered_map<std::string, const Note *> sources;
            sources.reserve(noteSelection_.size());
            for(const auto &original : dragBefore_.patterns[patternIndex_].notes)
                if(original.channelId == channelId && noteSelection_.contains(original.id)) {
                    minStart = std::min(minStart, original.start.value());
                    sources.emplace(original.id, &original);
                }
            for(const auto &[id,index]:rollCloneSources_) {
                const auto &original=dragBefore_.patterns[patternIndex_].notes[index];
                minStart=std::min(minStart,original.start.value());
                sources.emplace(id,&original);
            }
            const bool linked=!resizing_ && rollCloneSources_.empty() &&
                std::ranges::any_of(sources,[&](const auto &entry){return pitchLinkedIds.contains(entry.first);});
            if(linked && std::abs(timeMouseX-dragX_)<2.f)moved=0.;
            if(!linked)moved = std::max(-minStart, moved);
            if(!lockPitch) {
                const double hz = dragHz_ * dragPitchAnchorRatio_;
                const double destination=dragStart_.value()+moved;
                const auto *axis=axisAt(destination);
                const double target=axis?pitchAt(positionOf(hz,axis)+pitchDelta/12.,axis):hz*std::exp2(pitchDelta/12.);
                dragPitchRatio_ = verticalMove ? (linked?target:snapHz(target,destination))/dragHz_ : dragPitchAnchorRatio_;
            }
            double minRatio=0.,maxRatio=std::numeric_limits<double>::infinity();
            for(const auto &[id,source]:sources){
                const double hz=source->pitch.hz(document_.referenceHz);
                // Existing pitches outside the range may move inward from their original position.
                minRatio=std::max(minRatio,std::min(1.,lowestPitch/hz));
                maxRatio=std::min(maxRatio,std::max(1.,highestPitch/hz));
            }
            const double ratio=std::clamp(dragPitchRatio_,minRatio,maxRatio);
            if(linked) {
                Beat offset;
                try {
                    if(moved!=0.)offset=combineBeat(Beat::fromDouble(std::clamp(dragStart_.value()+moved,0.,1000000.)),
                                                     dragStart_,-1);
                    std::vector<std::string_view> selection;
                    selection.reserve(sources.size());
                    for(const auto &entry:sources)selection.push_back(entry.first);
                    movePitchLinkedSelection(pattern,originalPattern,selection,offset,ratio,document_.referenceHz);
                } catch(const std::exception &error) {
                    status_=error.what();
                }
            } else {
                for(auto &note : notes) {
                    if(note.channelId != channelId || !noteSelection_.contains(note.id))continue;
                    const auto found = sources.find(note.id);
                    const Note *source = found == sources.end() ? nullptr : found->second;
                    if(!source && note.id != selected_)continue;
                    const double start = source ? source->start.value() : dragStart_.value();
                    const double duration = source ? source->duration.value() : dragDuration_.value();
                    const double hz = source ? source->pitch.hz(document_.referenceHz) : dragHz_;
                    if(resizing_)note.duration = Beat::fromDouble(std::max(.0625, snapBeat(duration + delta)));
                    else {
                        note.start = Beat::fromDouble(std::max(0., start + moved));
                        if(ratio!=1.) {
                            const double target=verticalMove && !lockPitch
                                ? snapHz(hz*ratio,note.start.value())
                                : hz*ratio;
                            note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? target : std::log2(target / document_.referenceHz);
                            note.pitch.exactRatio.reset();
                        } else if(source)note.pitch = source->pitch;
                        else note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz ? hz : std::log2(hz / document_.referenceHz);
                    }
                }
            }
            if(!resizing_ && !selectedNote()->muted)
                auditionNote(selectedNote()->pitch.hz(document_.referenceHz), selectedNote());
        }
    }
    if(dragging_ && !g().down(0))finishRollNoteDrag();

    // ----- wheel: scroll pitch, or zoom time with a modifier
    if (canSweep && g().ctrl() && g().alt() && !g().rightAlt() && !g().anyActive() && g().wheel().y != 0) {
        const auto target = inside && hit >= 0 ? std::optional{std::size_t(hit)}
            : laneButton.hovered ? sweepHit : std::nullopt;
        if (target && (!hasLaneSelection || inNoteSelection(notes[*target]))) {
            auto &note = notes[*target];
            const double delta = double(g().wheel().y) * .01;
            if (panLane) {
                const double value = std::clamp(note.pan + delta, -1., 1.);
                applyToCoincidentNotes(*target, [&](Note &member) {member.pan = value;});
            } else if (curveLane) {
                const auto time = laneButton.hovered && knotHit && knotHit->note == *target ? knotHit->at
                    : Beat::fromDouble(std::clamp(laneBeat(mouse.x) - note.start.value(), 0., note.duration.value()));
                const double value=curveLevel(std::clamp(normalized(curveValue(note,time.value(),slideEntry(*target)))+delta,0.,1.));
                applyToCoincidentNotes(*target, [&](Note &member) {
                    if (time.value() <= member.duration.value()) insertNoteCurvePoint(member, curveType, time, value);
                });
            } else {
                const double value = std::clamp(note.velocity + delta, .01, 1.);
                applyToCoincidentNotes(*target, [&](Note &member) {member.velocity = value;});
                if(note.id==selected_)lastNoteVelocity_=value;
            }
            g().consumeWheel();
            g().requestRedraw();
        }
    }
    if(slicing && overEditor)g().consumeWheel();
    if(overEditor)scrollRollView(grid,minPitchSpan);

    // The focused roll owns its shortcuts even if the pointer is above its toolbar.
    if(!g().isWindowFront("roll") || g().keyboardCaptured() || g().modalOpen() || g().popupOpen() ||
       slicing || placing || dragging_ || selecting_ || velocityDragging_ || erasing_ || rangeDragging_ || rollRangeButton_>=0 ||
       markerCaptured || rollViewDrag_)return;
    auto selectedBounds=[&](const std::unordered_set<std::string> &selection) {
        double start=1000000.,end=0.,low=143.,high=12.;
        for(const auto &note:notes)if(note.channelId==channelId && selection.contains(note.id)){
            start=std::min(start,note.start.value());
            end=std::max(end,note.start.value()+note.duration.value());
            const double pitch=69+12*std::log2(note.pitch.hz(document_.referenceHz)/document_.referenceHz);
            low=std::min(low,pitch);
            high=std::max(high,pitch);
        }
        return std::array{start,end,low,high};
    };
    if(zoomSelection || (!typingPiano_ && g().key(Key::Z,gui::ModNone,false))) {
        auto selection=effectiveNoteSelection();
        if(zoomSelection && selection.empty() && hit>=0)selection.insert(notes[std::size_t(hit)].id);
        const auto [start,end,low,high]=selectedBounds(selection);
        if(start<end){
            beatWidth_=std::clamp(width/float(end-start+.5),rollMinBeatWidth,rollMaxBeatWidth);
            firstBeat_=float(std::max(0.,start-.25));
            const auto span = std::clamp(float(high - low + 4), rollMinPitchSpan, rollMaxPitchSpan);
            lowMidi_ = rollPitchStart(float((low + high - span) * .5), span, channel,base_);
            highMidi_ = lowMidi_ + span;
            g().requestRedraw();
        }
    }
    if(!typingPiano_){
        constexpr std::pair<Key,RollTool> shortcuts[]={{Key::P,RollTool::Draw},{Key::B,RollTool::Paint},
            {Key::C,RollTool::Slice},{Key::D,RollTool::Delete},{Key::E,RollTool::Select},{Key::T,RollTool::Mute}};
        for(const auto &[key,tool] : shortcuts)
            if(g().key(key,gui::ModNone,false))rollTool_=tool;
        if(g().key(Key::Y,gui::ModNone,false)){
            const auto selection=effectiveNoteSelection();
            const auto [start,end,low,high]=selectedBounds(selection);
            if(start<end)try{playRollRange({pattern.id,start,std::min(1000000.,end)},false,&selection);}
            catch(const std::exception &e){status_=e.what();}
        }
    }
    if(g().key(Key::Enter,gui::ModCtrl,false)){
        const auto [start,end,low,high]=selectedBounds(effectiveNoteSelection());
        if(start<end){
            if (rollPreview_ && !rollPreview_->wholePattern) stop();
            rollTimeRange_=RollTimeRange{pattern.id,start,std::min(1000000.,end)};
        }
    }
    const bool muteSelected=g().key(Key::M,gui::ModAlt,false);
    if(muteSelected || g().key(Key::M,gui::ModAlt | gui::ModShift,false)){
        const auto selection=effectiveNoteSelection();
        for(auto &note:notes)if(note.channelId==channelId && selection.contains(note.id))
            note.muted=muteSelected;
    }
    if(g().key(Key::D, gui::ModCtrl, false))duplicateSelectedNotes();
    const int timeDirection = int(g().key(Key::Right, gui::ModShift)) - int(g().key(Key::Left, gui::ModShift));
    int direction = 0;
    double cents = 100;
    bool tuningStep=false;
    if(!overEditor && g().key(Key::Up))direction = 1;
    else if(!overEditor && g().key(Key::Down))direction = -1;
    else if(g().key(Key::Up, gui::ModShift)) {direction = 1;tuningStep=true;}
    else if(g().key(Key::Down, gui::ModShift)) {direction = -1;tuningStep=true;}
    else if(g().key(Key::Up, gui::ModCtrl)) {direction = 1;cents = 1200;}
    else if(g().key(Key::Down, gui::ModCtrl)) {direction = -1;cents = 1200;}
    if(direction || timeDirection) {
        try {
            auto next = document_;
            auto &target=next.patterns[patternIndex_];
            auto selection=effectiveNoteSelection();
            if ((tuningStep || timeDirection) &&
                std::ranges::none_of(target.notes, [&](const Note &note) {
                    return note.channelId == channelId && selection.contains(note.id);
                })) {
                selection.clear();
                for (const auto &note : target.notes)
                    if (note.channelId == channelId) selection.insert(note.id);
            }
            std::size_t count=0;
            if (timeDirection && !selection.empty()) {
                double first = 1000000., last = 0.;
                for (const auto &note : target.notes) if (note.channelId == channelId && selection.contains(note.id)) {
                    first = std::min(first, note.start.value());
                    last = std::max(last, note.start.value() + note.duration.value());
                }
                const double gridBeat = timeDirection < 0 ? std::max(0., first - 1e-7) : first;
                const double step = document_.pitchSnap && document_.timeSnap
                    ? timeGridStep(meterAt(meterMarks, gridBeat)) : 1. / 480;
                const double delta = std::clamp(timeDirection * step, -first, std::max(0., 1000000. - last));
                if (delta) for (auto &note : target.notes) {
                    if (note.channelId != channelId || !selection.contains(note.id)) continue;
                    note.start = Beat::fromDouble(std::max(0., note.start.value() + delta));
                    ++count;
                }
            }
            if(!drumKeys && direction && cents==100 && document_.pitchSnap && !g().alt() &&
               (tuningStep || !snapMarkers.empty() || !usesDefaultPitchSnapTuning(document_,pitchGrid))){
                auto adjacent=[&](double hz, double beat) {
                    const auto *grid = snapGridAt(beat);
                    const auto &activeScale=grid?grid->scale:document_.tuning;
                    const int activeEdo=grid?grid->edo:document_.edo;
                    if(activeScale.mode=="edo"){
                        const auto root=document_.referenceHz*std::exp2(activeScale.rootCents/1200.);
                        const auto stepSize=minimumTuningStepCents(activeScale,activeEdo)/1200.;
                        const auto step=std::log2(hz/root)/stepSize;
                        const auto nextStep=direction>0?std::floor(step+1e-9)+1.:std::ceil(step-1e-9)-1.;
                        return root*std::exp2(nextStep*stepSize);
                    }
                    const auto steps=scaleCents(activeScale);
                    const auto ratio=std::exp2(steps.empty()?1.:steps.back()/1200.);
                    const auto pitches=tuningGrid(document_,hz/ratio*.999999,hz*ratio*1.000001,grid);
                    if(direction>0){
                        const auto after=std::upper_bound(pitches.begin(),pitches.end(),hz*1.000000001);
                        return after==pitches.end()?hz:*after;
                    }
                    const auto before=std::lower_bound(pitches.begin(),pitches.end(),hz*.999999999);
                    return before==pitches.begin()?hz:*std::prev(before);
                };
                for(auto &note:target.notes)if(note.channelId==channelId && selection.contains(note.id)){
                    const auto hz=note.pitch.hz(document_.referenceHz);
                    const auto destination=std::clamp(adjacent(hz,note.start.value()),
                        std::min(hz,lowestPitch),std::max(hz,highestPitch));
                    if(hz==destination)continue;
                    note.pitch.value=note.pitch.binding==PitchBinding::AbsoluteHz?destination:std::log2(destination/document_.referenceHz);
                    note.pitch.exactRatio.reset();
                    ++count;
                }
            } else if (direction) {
                count+=transposeNotes(target,selection,channelId,direction*cents,document_.referenceHz);
                for(const auto &note:target.notes)
                    if(note.channelId==channelId && selection.contains(note.id))
                        rollBounds.check(note.pitch.hz(document_.referenceHz));
            }
            validate(next);
            if(count) {
                document_.patterns[patternIndex_]=std::move(target);
                if(direction && selection.contains(selected_))rollRevealPitch_=selected_;
            }
        } catch(const std::exception &e) {status_=L(e.what());}
    }
    rollNavigationShortcuts(width);
    pianoToolsShortcuts();
    rollSelectionShortcuts(snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_),cursorBeat);
}

void AppShell::seekRollPlayback(double localBeat,double songBeat) {
    if(recordingOwnsTimeline())return;
    rollReferenceFocus_.reset();
    rollReferencePan_.reset();
    const auto &pattern=document_.patterns[patternIndex_];
    if(!pattern.arrangementOnly)patternPlaybackCursor_=PatternPlaybackCursor{pattern.id,localBeat};
    if(patternTransport_ && !pattern.arrangementOnly) {
        if(rollPreview_)stop();
    } else {
        setPlaybackCursor(songBeat);
    }
}

void AppShell::rollNavigationShortcuts(float gridWidth) {
    const auto &pattern=document_.patterns[patternIndex_];
    const bool patternCursorHere=patternTransport_ && !pattern.arrangementOnly;
    const bool zoomIn=g().key(Key::PageUp);
    if(zoomIn || g().key(Key::PageDown)){
        const auto center=firstBeat_+gridWidth*.5f/beatWidth_;
        beatWidth_=std::clamp(beatWidth_*(zoomIn?1.25f:.8f),rollMinBeatWidth,rollMaxBeatWidth);
        firstBeat_=std::max(0.f,center-gridWidth*.5f/beatWidth_);
    }
    if(g().key(Key::Home, gui::ModNone, false)) {
        try {seekRollPlayback(0., 0.);firstBeat_ = 0;} catch(const std::exception &e) {status_ = e.what();}
    }
    if(g().key(Key::End, gui::ModNone, false)) {
        double end = 8;
        for(const auto &clip : document_.clips)end = std::max(end, clip.start.value() + clip.length.value());
        stop();
        if (patternCursorHere) end = patternPlaybackLength(document_, pattern);
        seekRollPlayback(end, end);
        firstBeat_ = float(std::max(0., end - gridWidth / beatWidth_ * .8));
    }
}

void AppShell::selectRollByColor() {
    const auto &channelId=document_.channels[channelIndex_].id;
    const auto &part=document_.patterns[patternIndex_];
    const bool links=manualLinkMode() && !part.audioClip && effectiveNoteSelection().empty();
    rollLinks_={};
    noteSelection_.clear();
    selected_.clear();
    if(links) {
        rollLinks_.begin(part.id,channelId,false,false,false);
        const auto color=linkSwatch(rollNoteColor_);
        for(const auto &note:part.notes)if(note.channelId==channelId)
            for(const auto &link:note.pitchLinks)if(link.arrowColor==color)
                rollLinks_.selected[note.id].insert(link.source);
    } else for(const auto &note:part.notes){
        if(note.channelId!=channelId || note.noteColor!=rollNoteColor_)continue;
        if(selected_.empty())selected_=note.id;
        noteSelection_.insert(note.id);
    }
    g().requestRedraw();
}

void AppShell::rollSelectionShortcuts(double pointerBeat,double cursorBeat) {
    auto &notes=document_.patterns[patternIndex_].notes;
    const auto &channelId=document_.channels[channelIndex_].id;
    if(g().key(Key::C, gui::ModShift, false))selectRollByColor();
    if(g().key(Key::A, gui::ModCtrl, false)) {
        rollLinks_={};
        noteSelection_.clear();
        for(const auto &note : notes)
            if(note.channelId == channelId)noteSelection_.insert(note.id);
        selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
    }
    if(g().key(Key::I, gui::ModShift, false) || g().key(Key::I, gui::ModCtrl, false)) {
        rollLinks_={};
        const auto old = effectiveNoteSelection();
        noteSelection_.clear();
        for(const auto &note : notes)
            if(note.channelId == channelId && !old.contains(note.id))noteSelection_.insert(note.id);
        selected_ = noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
    }
    if(g().key(Key::Escape, gui::ModNone, false)) {noteSelection_.clear();selected_.clear();rollLinks_={};}
    const bool copy = g().key(Key::C, gui::ModCtrl, false), cut = !copy && g().key(Key::X, gui::ModCtrl, false);
    if(copy || cut) {
        const auto selection = effectiveNoteSelection();
        std::vector<Note> copied;
        for(const auto &note : notes)
            if(note.channelId == channelId && selection.contains(note.id))copied.push_back(note);
        reconcileFjsOrigins(copied,document_.patterns[patternIndex_]);
        if(!cut || !copied.empty())noteClipboard_ = std::move(copied);
        if(cut && !noteClipboard_.empty()) {
            std::unordered_set<std::string> ids;
            for(const auto &note : noteClipboard_)ids.insert(note.id);
            std::erase_if(notes, [&](const auto &note) {return note.channelId == channelId && ids.contains(note.id);});
            noteSelection_.clear();
            selected_.clear();
        }
    }
    const bool paste = g().key(Key::V, gui::ModCtrl), pasteAtCursor = !paste && g().key(Key::V, gui::ModCtrl | gui::ModShift);
    if((paste || pasteAtCursor) && !noteClipboard_.empty()) {
        try {
            auto next = document_;
            const auto at = pasteAtCursor ? std::max(0.,cursorBeat) : pointerBeat;
            const auto ids = pasteNotes(next.patterns[patternIndex_], noteClipboard_, channelId, Beat::fromDouble(at));
            validate(next);
            if(!ids.empty()) {
                document_.patterns[patternIndex_] = std::move(next.patterns[patternIndex_]);
                noteSelection_.clear();
                noteSelection_.insert(ids.begin(), ids.end());
                selected_ = ids.front();
            }
        } catch(const std::exception &e) {status_ = e.what();}
    }
    // The browser is part of the workspace layer, so hovering it does not
    // change which floating window is frontmost.
    const bool overBrowser=browserVisible_ && !g().layerHovered() &&
        Rect{0,workspace_.y,browserWidth_,workspace_.h}.contains(g().mouse());
    const bool canDelete = !overBrowser && !recordingOwnsTimeline() && !exportFuture_.valid();
    const bool deleteKey = canDelete && g().key(Key::Delete, gui::ModNone, false);
    if (deleteKey || (canDelete && g().key(Key::Backspace))) {
        auto &pattern=document_.patterns[patternIndex_];
        if(!rollLinks_.selected.empty() && rollLinks_.pattern==pattern.id && rollLinks_.channel==channelId &&
           (rollLinks_.slides?rollSlideMode_:manualLinkMode())) {
            auto before=document_;
            for(auto &note:notes)if(note.channelId==channelId) {
                if(rollLinks_.slides) {
                    if(note.slide && rollLinks_.contains(note.id,note.slide->target))note.slide->target.clear();
                } else {
                    std::erase_if(note.pitchLinks,[&](const PitchLink &link){return rollLinks_.contains(link.source,note.id);});
                }
            }
            // Rebuild anchors once, after all selected edges have been removed.
            if(!rollLinks_.slides)selectPitchLinkAnchors(pattern);
            rollLinks_={};
            changed(std::move(before),true);
            return;
        }
        const auto selection = effectiveNoteSelection();
        const auto selectedHere = [&](const Note &note) {
            return note.channelId == channelId && selection.contains(note.id);
        };
        const bool clearInstrument = deleteKey && std::ranges::none_of(notes, selectedHere);
        // A missed or already unlinked edge must never erase an instrument.
        if(clearInstrument && (rollPitchLinkMode_ || rollSlideMode_))return;
        std::erase_if(notes, [&](const Note &note) {
            return clearInstrument ? note.channelId == channelId : selectedHere(note);
        });
        noteSelection_.clear();
        selected_.clear();
    }
}

// ---------------------------------------------------------------- note inspector
void AppShell::noteInspectorPanel() {
    auto f = dialog("note-inspector", L("Note properties"), noteInspectorOpen_, 440);
    if(f)inspector(*f);
    if(f && guide_.open && guide_.wanted=="note-close" && g().isWindowFront("note-inspector"))
        guideCloseButton(dialogRects_.at("note-inspector"));
    endDialog("note-inspector", f);
}
bool AppShell::canEditNotePan(std::size_t index) {
    if (index >= document_.channels.size()) return false;
    const auto &channel = document_.channels[index];
    if (isBuiltinInstrument(channel)) return true;
    if (!isPluginKind(channel.kind)) return false;
    if (auditionGraph_ && auditioning_) {
        const auto &channels = auditionGraph_->score->channels;
        const auto found = std::ranges::find(channels, channel.id, &Channel::id);
        if (found != channels.end()) {
            const auto slot = std::size_t(found - channels.begin());
            if (auditionEngine_.pluginInputSourceMatches(slot, channel))
                if (const auto *source = auditionEngine_.instrument(slot)) return source->supportsNotePan();
        }
    }
    if (engine_.pluginInputSourceMatches(index, channel))
        if (const auto *source = engine_.instrument(index)) return source->supportsNotePan();
    // Authoring before the plugin is loaded remains possible.
    return true;
}
void AppShell::inspector(Form &f) {
    const auto &t = g().theme();
    auto *n = selectedNote();
    if(!n) {
        f.dim(L("Select a note. Left click draws, right click deletes, drag moves, drag the right edge resizes. Alt bypasses both snaps."));
        return;
    }
    std::vector<Note *> targets{n};
    if(noteSelection_.size()>1 && noteSelection_.contains(n->id)) {
        for(auto &note:document_.patterns[patternIndex_].notes)
            if(&note!=n && note.channelId==n->channelId && noteSelection_.contains(note.id))
                targets.push_back(&note);
    }
    const bool batch=targets.size()>1;
    const auto shiftValue=[&](double Note::*member,double next,double lo,double hi) {
        const double delta=next-n->*member;
        for(auto *note:targets)note->*member=std::clamp(note->*member+delta,lo,hi);
    };
    const Note defaults;
    double hz = n->pitch.hz(document_.referenceHz), start = n->start.value(), length = n->duration.value();
    const Rect pitchCard = f.row(54);
    g().dl().roundFill(pitchCard, 5, t.panelAlt);
    g().dl().roundStroke(pitchCard, 5, t.border);
    auto pitch = describePitch(hz, document_.referenceHz, flatNames_);
    const auto &pattern=document_.patterns[patternIndex_];
    const auto markers=rollKeyboardMarkers(pattern,n->channelId);
    const auto *keyboardMarker=rollPitchSnapMarkerAt(markers,n->start.value());
    const auto *baseGrid=rollKeyboardBase(pattern);
    if(tunedNoteNotation(tuningKeyboardFor(baseGrid,keyboardMarker))) {
        auto &rows=keyboardRowsFor(baseGrid,keyboardMarker);
        pitch.name=displayPitch(g().font(),rows,hz);
    } else if (!frequencyView()) {
        if(rollKeyboard_.bothNames)pitch.name=parallelReferenceName(pitch,hz,document_.referenceHz,flatNames_);
        auto appearanceMarkers=rollMarkers(document_,pattern.id,n->channelId,clipSelection_,playbackBeat());
        if(auto segment=baseAppearanceSegment(document_,pattern))
            appearanceMarkers.insert(appearanceMarkers.begin(),std::move(*segment));
        const auto active=std::find_if(appearanceMarkers.rbegin(),appearanceMarkers.rend(),[&](const Marker &marker) {
            return marker.type=="scale" && marker.scaleGrid && marker.at.value()<=n->start.value()+1e-8;
        });
        if (active!=appearanceMarkers.rend() && hasScaleAppearance(active->appearance)) {
            const auto visual=appearanceVisual(*active,document_.referenceHz,flatNames_);
            if (const auto label=appearanceLabel(*active,visual,hz,document_.referenceHz,g().font());label && !label->name.empty())
                pitch.name=label->name;
            else if (auto named = replacePitchOctaveLabel(active->appearance, pitch.name))
                pitch.name=std::move(*named);
        }
    }
    const Rect pitchText = pitchCard.shrink(12, 4);
    g().label(pitchText.takeTop(25), pitch.name, t.textBright, 19);
    g().label(pitchText.cutTop(25), pitch.frequency, t.textDim, t.smallFont);
    if(batch)
        g().label(pitchText.takeTop(25), std::string(L("Selected notes")) + " " + std::to_string(targets.size()),
                  t.accent, t.smallFont, gui::Align::Right);
    f.spacing(4);

    auto columns = [&] {
        const Rect row = f.row(43);
        const float width = (row.w - 12) / 2;
        return std::pair{row.takeLeft(width), row.takeRight(width)};
    };
    auto field = [&](const char *key, Rect cell, double &value, double lo, double hi,
                     double step, double defaultValue, const char *format) {
        g().label(cell.takeTop(17), L(key), t.textDim, t.smallFont);
        return g().number(key, cell.cutTop(18).takeTop(22), value, lo, hi, step, format, true, {}, {defaultValue});
    };
    const auto pitchRange=rollPitchRange(generalDrums(document_.channels[channelIndex_],base_));
    bool relative = n->pitch.binding == PitchBinding::RelativeToReference;
    const auto [frequency, follow] = columns();
    if (field("Frequency / Hz", frequency, hz, 1e-6, 1e9, .01,
              relative ? document_.referenceHz : defaults.pitch.value, "%.6f")) {
        const auto reference=document_.referenceHz;
        const double ratio=hz/n->pitch.hz(reference);
        try {
            for(const auto *note:targets)pitchRange.check(note->pitch.hz(reference)*ratio);
            for(auto *note:targets) {
                const double next=note->pitch.hz(reference)*ratio;
                note->pitch.value=note->pitch.binding==PitchBinding::RelativeToReference ? std::log2(next/reference) : next;
                note->pitch.exactRatio.reset();
            }
            noteTransposeError_.clear();
            rollRevealPitch_=n->id;
        } catch(const std::invalid_argument &error) {
            noteTransposeError_=L(error.what());
        }
    }
    if (g().checkbox(L("Follow project tuning"), follow.cutTop(18).takeTop(22), relative, true,
                     L("Store pitch relative to the project A4. Pattern notes also follow A4 automation during playback."), {false})) {
        for(auto *note:targets) {
            const auto frequencyHz=note->pitch.hz(document_.referenceHz);
            note->pitch.binding=relative ? PitchBinding::RelativeToReference : PitchBinding::AbsoluteHz;
            note->pitch.value=relative ? std::log2(frequencyHz/document_.referenceHz) : frequencyHz;
        }
    }

    if(!batch)for(const auto &link:n->pitchLinks) {
        if(!canRestoreLinkedPitch(link))continue;
        auto restored=link;
        restored.interval.cents=0.;
        const auto row=f.row(26);
        g().label(row.cutLeft(158),nominalLabel(restored,currentLabelArrows(),
                  pattern.fjs.enabled && pattern.fjs.expandExpressions),t.accent,t.smallFont);
        const bool restore=g().button(L("Restore linked pitch"),row.takeLeft(150).takeTop(23));
        if(restore) {
            try {
                restoreRollPitch(pitchRange,document_.patterns[patternIndex_],*n,link);
                noteTransposeError_.clear();
            } catch(const std::exception &error) {
                noteTransposeError_=L(error.what());
            }
            g().requestRedraw();
            return;
        }
    }
    f.spacing(3);
    const auto transposeHeading=f.row(23);
    const std::array<std::string_view,3> units{L("Cents"),L("Pitch ratio"),"Monzo"};
    const auto unitWidth=std::max(std::floor((transposeHeading.w-12)*.5f),
                                 3.f*(std::ceil(g().font().measure(units[1],t.fontSize))+10.f));
    g().label(transposeHeading.cutRight(unitWidth+6),L("Transpose selected"),t.accent);
    const int unit=g().segmented("note-transpose-unit",transposeHeading.takeRight(unitWidth),units,noteTransposeKind_);
    const auto transposeRow=f.row(23);
    if(unit!=noteTransposeKind_) {
        noteTransposeKind_=unit;
        noteTransposeError_.clear();
    }
    auto &amount=noteTransposeAmounts_[noteTransposeKind_];
    const bool monzo=noteTransposeKind_==2;
    if(g().textField("note-transpose-amount",transposeRow.cutRight(122),amount,
                     monzo?"-1, 1, 0":noteTransposeKind_==0?"100":"3/2"))
        noteTransposeError_.clear();
    const auto monzoValue=monzo?parseMonzoRatio(amount):std::optional<TuningRatio>{};
    const bool raise=g().button(L("↑ Up"),transposeRow.cutRight(60).takeRight(56),gui::ButtonStyle::Normal,!monzo || monzoValue.has_value());
    const bool lower=g().button(L("↓ Down"),transposeRow.takeRight(56),gui::ButtonStyle::Normal,!monzo || monzoValue.has_value());
    if(monzo)monzoPreview(g(),f.row(19),monzoValue,L("Enter integer exponents, e.g. -1, 1, 0."));
    if(!noteTransposeError_.empty())f.warning(noteTransposeError_);

    f.spacing(3);
    f.heading(L("Timing"));
    const auto [startField, lengthField] = columns();
    if (field("Start / beats", startField, start, 0, 99999, .25, defaults.start.value(), "%.6g")) {
        double delta=start-n->start.value();
        for(auto *note:targets)delta=std::max(delta,-note->start.value());
        for(auto *note:targets)note->start=Beat::fromDouble(note->start.value()+delta);
    }
    const bool practice=guide_.open && guide_.wanted=="note-length" && g().isWindowFront("note-inspector");
    if(practice){
        guide_.avoid=g().windowContent();
        guideMark("note-length",lengthField.cutTop(18).takeTop(22));
    }
    if (field("Length / beats", lengthField, length, 1e-6, 99999, .25, defaults.duration.value(), "%.6g")) {
        const double delta=length-n->duration.value();
        if(practice && delta!=0)guide_.armed=true;
        for(auto *note:targets)note->duration=Beat::fromDouble(std::max(1e-6,note->duration.value()+delta));
    }

    f.spacing(3);
    f.heading(L("Expression"));
    const auto instrument = std::ranges::find(document_.channels, n->channelId, &Channel::id);
    const bool pluginTrack=instrument!=document_.channels.end() && isPluginKind(instrument->kind);
    const Rect levels=f.row(42);
    const Rect velocity=pluginTrack?levels.takeLeft((levels.w-10)*.5f):levels;
    if(pluginTrack){
        const Rect volume=levels.takeRight(velocity.w);
        g().label(volume.takeTop(17),L("Note start volume"),t.textDim,t.smallFont);
        double level=100.*noteExpressionCurveAt(n->volumeCurve,0.,1.);
        const bool editable=std::ranges::all_of(targets,[](const Note *note){
            return note->volumeCurve.size()<noteCurvePointLimit || note->volumeCurve.front().at==Beat{};
        });
        if(g().slider("note-volume",volume.cutTop(18).takeTop(22),level,0,100,"%.8g%%",editable,false,{100.},1.))
            for(auto *note:targets)insertNoteCurvePoint(*note,NoteCurveType::Volume,Beat{},level/100.);
        if(g().hoverable(volume))g().hint(L("Shared plug-in output: overlapping notes use their average setting."));
    }
    g().label(velocity.takeTop(17), L("Velocity"), t.textDim, t.smallFont);
    double percent=n->velocity*100.;
    if(g().slider("velocity",velocity.cutTop(18).takeTop(22),percent,0,100,"%.8g%%",true,false,{defaults.velocity*100.},1.)) {
        shiftValue(&Note::velocity,percent/100.,0.,1.);
        lastNoteVelocity_=n->velocity;
    }
    const bool nativePan = canEditNotePan(std::size_t(instrument - document_.channels.begin()));
    const bool panSupported = nativePan || pluginTrack;
    const auto [routing, balance] = columns();
    g().label(routing.takeTop(17), L("Pan"), t.textDim, t.smallFont);
    constexpr double panPresets[]{0., -1., -.5, .5, 1.};
    const std::string_view panNames[]{L("Stereo"), L("Left only"), L("Half left"), L("Half right"), L("Right only")};
    const auto preset = std::ranges::find(panPresets, n->pan);
    const auto label = preset == std::end(panPresets) ? std::string_view(L("Custom")) : panNames[preset - std::begin(panPresets)];
    const auto panHint = nativePan ? std::string_view{} :
        L(pluginTrack?"Shared plug-in output: overlapping notes use their average setting.":"This instrument has no per-note pan input.");
    bool editPan = false;
    if (g().beginCombo("note-pan-routing", routing.cutTop(18).takeTop(22), label, routing.w, panSupported, panHint)) {
        for (std::size_t i = 0; i < std::size(panPresets); ++i)
            if (g().menuItem(panNames[i], {}, n->pan == panPresets[i]))
                for (auto *note : targets) note->pan = panPresets[i];
        g().menuSeparator();
        editPan = g().menuItem(L("Custom..."));
        g().endCombo();
    }
    g().label(balance.takeTop(17), L("Balance"), t.textDim, t.smallFont);
    double panPercent = n->pan * 100.;
    if (g().number("note-pan", balance.cutTop(18).takeTop(22), panPercent, -100., 100., 1., "%+.8g%%",
                   panSupported, {}, {0., nullptr, editPan}))
        for (auto *note : targets) note->pan = panPercent / 100.;
    const auto [glide, glideTime] = columns();
    double glideCents=n->glideCents, glideBeats=n->glideBeats;
    {
        gui::Gui::Scope scope(g(),n->id);
        g().label(glide.takeTop(17).cutRight(101),L("Glide"),t.textDim,t.smallFont);
        if(pitchOffsetBox(offsetWidget("glide"),L("Cents"),glide.cutTop(18).takeTop(22),
                          glide.takeTop(18).takeRight(99),glideCents,-9600,9600,1,"%.6g",true,"¢",defaults.glideCents))
            shiftValue(&Note::glideCents,glideCents,-9600.,9600.);
    }
    if(field("Glide beats", glideTime, glideBeats, .001, 100000, .125, defaults.glideBeats, "%.6g"))
        shiftValue(&Note::glideBeats,glideBeats,.001,100000.);
    if(hz >= 24000)f.warning(L("Above Nyquist at 48 kHz: stored, but not played."));
    if(!batch) {
        f.spacing(4);
        if(f.button(L("Note expression curves")))showPanel("expression",expressionEditorOpen_);
        f.sameLine();
        if(f.button(L("Delete note"), gui::ButtonStyle::Danger)) {
            auto &notes = document_.patterns[patternIndex_].notes;
            std::erase_if(notes, [&](const auto &x) {return x.id == selected_;});
            noteSelection_.erase(selected_);
            selected_.clear();
            return;
        }
    }
    if(raise || lower) {
        try {
            PitchLinkInterval interval;
            const auto begin=amount.find_first_not_of(" \t");
            const auto value=begin==std::string::npos?std::string_view{""}:
                std::string_view(amount).substr(begin,amount.find_last_not_of(" \t")-begin+1);
            if(noteTransposeKind_==0) {
                const auto [end,error]=std::from_chars(value.data(),value.data()+value.size(),interval.cents);
                if(error!=std::errc{} || end!=value.data()+value.size() || !std::isfinite(interval.cents) || interval.cents<0.)
                    throw std::invalid_argument("Enter a finite, nonnegative cent value.");
                if(lower)interval.cents=-interval.cents;
            } else if(monzo) {
                auto ratio=monzoValue.value();
                if(lower)std::swap(ratio.numerator,ratio.denominator);
                interval.factors.push_back(ratio);
            } else {
                const auto ratio=parsePitchLinkRatio(value,lower);
                if(!ratio)throw std::invalid_argument("Enter a positive frequency ratio.");
                interval.factors.push_back(*ratio);
            }
            std::vector<std::string_view> ids;
            ids.reserve(targets.size());
            for(const auto *note:targets) {
                pitchRange.check(pitchLinkedFrequency(note->pitch.hz(document_.referenceHz),interval));
                ids.push_back(note->id);
            }
            if(transposePitchSelection(document_.patterns[patternIndex_],ids,interval,document_.referenceHz))
                rollRevealPitch_=selected_;
            noteTransposeError_.clear();
        } catch(const std::exception &error) {
            noteTransposeError_=L(error.what());
        }
        g().requestRedraw();
    }
}
} // namespace cw
