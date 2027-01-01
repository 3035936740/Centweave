// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/SubgroupFields.h"
#include "core/WartNotation.h"
#include "ui/AppShell.h"

#include "analysis/ChordDictionary.h"
#include "core/Paths.h"
#include "core/PitchLinkSnap.h"
#include "ui/TonnetzInspect.h"
#include "ui/TonnetzGrid.h"
#include "instruments/BuiltinFactory.h"
#include <SDL3/SDL_misc.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdio>

namespace cw {
using gui::Rect;
using gui::Icon;
using gui::ButtonStyle;

namespace {
constexpr char microtonalDeprecationWarning[] =
    "Do not use this analysis. The current implementation can return completely incorrect chord names.";
constexpr char microtonalDeprecationReason[] =
    "There is no common standard for defining or naming chords across microtonal tuning systems. These rules cover only a subset of cases.";
constexpr char microtonalDeprecationExample[] =
    "For example, a major triad may be identified by the just ratio 4:5:6 or by the major third of the current tuning, which may use a ratio other than 5/4.";
constexpr char microtonalDeprecationLimits[] =
    "Even exact frequencies can support several chord names. The root, spelling and harmonic function depend on context. MIDI rounding, pitch bends and the selected tolerance can also change the suggested match.";
}

static ScorePreviewKeyboard scoreKeyboardStyle(const gui::Theme &t,bool piano) {
    // The piano uses the same neutral materials in the UI and in the movie.
    // Keep themed editor keys when the user switches off piano effects.
    if(piano)return {};
    return {t.keyWhite, t.keyBlack, t.keyWhiteDown, t.keyBlackDown, t.keyEdge};
}

double AppShell::ScorePreviewAudio::position() const {
    return std::max(0., double(engine.position()) - engine.latencyFrames()) / rate;
}

double AppShell::ScorePreviewAudio::presentationPosition(double leadIn) const {
    const auto remaining = device ? device->playbackLeadIn() : 0;
    return leadIn + (remaining ? -double(remaining) / rate : position());
}

void AppShell::ScorePreviewAudio::seek(double seconds) {
    if (device) {
        device->holdPlayback(true);
        if (device->running() && !device->stop()) throw std::runtime_error("Audio stop failed; check device connection.");
    }
    engine.seek(std::uint64_t(std::llround(seconds * rate)), openingFrames);
    if (device) {
        device->setPlaybackLeadIn(0);
        device->start();
    }
}

void AppShell::openScorePreview() {
    if (!scorePreviewOpen_ && !scorePreviewLoad_) refreshScorePreview(true);
    showPanel("score-preview", scorePreviewOpen_);
}

void AppShell::refreshScorePreview(bool currentProject, std::filesystem::path midi,
                                   std::optional<std::filesystem::path> replacement) {
    if (scorePreviewLoad_ || scorePreviewSeek_.valid()) return;
    if (replacement && (!scorePreviewMidi_ || currentProject || !midi.empty())) return;
    pauseScorePreview();
    scorePreviewScrub_.reset();
    scoreRangeDrag_=ScoreRangeDrag::None;
    scorePreviewError_.clear();
    const bool resetSource = !midi.empty() || (currentProject && (!scorePreviewOpen_ || scorePreviewMidi_));
    auto &load = scorePreviewLoad_.emplace();
    load.midi = std::move(midi);
    load.replacement = std::move(replacement);
    if (!resetSource && !currentProject && (load.replacement || (scorePreviewScene_ && scorePreviewScene_->soundtrack)))
        load.position = scorePreviewPosition_;
    load.currentProject = currentProject;
    load.resetSource = resetSource;
    // Give the panel a frame to show the indicator before snapshotting the project.
    load.startAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    g().requestRedraw();
}

std::shared_ptr<const Document> AppShell::scorePreviewProjectInput(bool startingPlayback) {
    if (std::ranges::all_of(document_.channels, isBuiltinInstrument) &&
        std::ranges::all_of(document_.mixer, [](const auto &bus) { return bus.effects.empty(); })) {
        if (scorePreviewProject_ && *scorePreviewProject_ == document_) return scorePreviewProject_;
        if(scorePreviewProject_ && scorePreviewProject_->tonnetz!=document_.tonnetz){
            // Match the cached playback snapshot without touching the live project.
            auto snapshot=std::make_shared<Document>(document_);
            snapshot->tonnetz=scorePreviewProject_->tonnetz;
            if(*scorePreviewProject_==*snapshot)return scorePreviewProject_;
            snapshot->tonnetz=document_.tonnetz;
            return snapshot;
        }
        return std::make_shared<const Document>(document_);
    }

    // Opening the panel must not interrupt the transport. Build only the
    // visual scene until Play can safely snapshot the live instrument owners.
    const bool editable = auditionStateEditable();
    if (playing_ || enginePreviewing_ || auditioning_ || rollPreview_ || patternSourceMask_ ||
        (device_ && device_->running()) || (auditionDevice_ && auditionDevice_->running())) {
        if (!startingPlayback) return {};
        stop();
    }
    checkPluginCapture();
    auto snapshot = stoppedAudioSnapshot(editable);
    if(scorePreviewProject_){
        const auto view=snapshot.tonnetz;
        snapshot.tonnetz=scorePreviewProject_->tonnetz;
        if(*scorePreviewProject_==snapshot)return scorePreviewProject_;
        snapshot.tonnetz=view;
    }
    return std::make_shared<const Document>(std::move(snapshot));
}

void AppShell::pollScorePreviewLoad() {
    if (!scorePreviewLoad_) return;
    auto &load = *scorePreviewLoad_;
    try {
        if (!load.work.valid() && std::chrono::steady_clock::now() >= load.startAfter) {
            auto input = load.currentProject ? nullptr : scorePreviewMidi_;
            bool prepareAudio = true;
            if (load.midi.empty() && !input) {
                if (!load.project) load.project = scorePreviewProjectInput(false);
                prepareAudio = bool(load.project);
                input = load.project ? load.project : std::make_shared<const Document>(document_);
            }
            auto settings = scorePreviewSettings_;
            auto excluded = scorePreviewExcluded_;
            auto soundtrack = !load.resetSource && !load.currentProject && scorePreviewMidi_ && scorePreviewScene_
                ? scorePreviewScene_->soundtrack : nullptr;
            if (load.resetSource) {
                excluded.clear();
                settings.range={};
                settings.mutedInstruments.clear();
                settings.soloInstruments.clear();
            }
            load.work = std::async(std::launch::async,
                [input = std::move(input), midi = load.midi, foldInitialBend = foldMidiInitialBend_,
                 keepMidi = !load.currentProject && bool(scorePreviewMidi_),
                 replacement = load.replacement, soundtrack = std::move(soundtrack),
                 position = load.position, prepareAudio,
                 settings = std::move(settings), excluded = std::move(excluded), root = base_,
                 worker = pluginWorkerExecutable(true), deviceSettings = audioSettings_, headless = headlessAudio_]
                () mutable -> ScorePreviewLoad::Result {
                    if (!midi.empty()) input = std::make_shared<Document>(readScorePreviewMidi(midi,foldInitialBend));
                    if (replacement) soundtrack = replacement->empty() ? nullptr :
                        std::make_shared<ScorePreviewSoundtrack>(*replacement);
                    auto scene = makeScorePreview(*input, excluded, settings, soundtrack);
                    std::unique_ptr<ScorePreviewAudio> audio;
                    const double content = scene->contentSeconds(settings.offset);
                    if (prepareAudio && content > 0) {
                        audio = std::make_unique<ScorePreviewAudio>();
                        audio->soundtrack = std::move(soundtrack);
                        if (!headless) audio->device = std::make_unique<MiniaudioBackend>(audio->engine, deviceSettings);
                        audio->rate = audio->device ? audio->device->sampleRate() : 48000;
                        audio->openingFrames = audio->device ? audio->device->playbackServiceFrames() : deviceSettings.bufferFrames;
                        const auto bridge = audio->device ? audio->device->pluginBridgeFrames() : 512;
                        // Isolated plugin instances keep native UI-thread initialization out of this worker.
                        if (audio->soundtrack) {
                            const auto backing = audio->soundtrack->playbackDocument(scene->contentSeconds(scorePreviewMaxMidiOffset));
                            audio->engine.prepare(backing, root, audio->rate, false, worker, bridge);
                        } else audio->engine.prepare(*scene->score, root, audio->rate, false, worker, bridge);
                        audio->engine.setLoop(false);
                        audio->engine.setMetronome(false);
                        const auto range=settings.range.within(content+settings.intro);
                        audio->seek(std::clamp(std::clamp(position,range.start,range.end) - settings.intro, 0., content));
                    }
                    return {keepMidi || !midi.empty() ? std::move(input) : nullptr, std::move(scene), std::move(audio)};
                });
        }
        if (load.work.valid() && load.work.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto [midi, scene, audio] = load.work.get();
            if (load.resetSource) {
                scorePreviewExcluded_.clear();
                scorePreviewExpanded_.clear();
                scorePreviewLayerDrag_.reset();
                scorePreviewTreeScroll_ = 0;
                scorePreviewViewPan_ = {};
                scorePreviewSettings_.range={};
                scorePreviewSettings_.tonnetz=midi?TonnetzView{}:document_.tonnetz;
                tonnetzDraft_.reset();
                scorePreviewSettings_.patternOrder.clear();
                scorePreviewSettings_.instrumentOrder.clear();
                scorePreviewSettings_.instruments.clear();
                scorePreviewSettings_.mutedInstruments.clear();
                scorePreviewSettings_.soloInstruments.clear();
                scorePreviewSettings_.chordTracks.clear();
                scoreMidiChordAnnotations_.clear();
            }
            if (!scorePreviewSettings_.chordTracks.empty()) {
                auto &tracks = scorePreviewSettings_.chordTracks;
                decltype(scorePreviewSettings_.chordTracks) retained;
                for (std::size_t i = 0; i < scene->score->patterns.size(); ++i) {
                    const auto &pattern = scene->score->patterns[i];
                    const auto selected = tracks.find(pattern.id);
                    if (pattern.arrangementOnly || selected == tracks.end()) continue;
                    for (const auto channel : scene->patternInstruments[i]) {
                        const auto &id = scene->score->channels[channel].id;
                        if (selected->second.contains(id)) retained[pattern.id].insert(id);
                    }
                }
                tracks = std::move(retained);
            }
            if (load.currentProject) scorePreviewName_.clear();
            else if (!load.midi.empty()) scorePreviewName_ = pathToUtf8(load.midi.filename());
            scorePreviewMidi_ = std::move(midi);
            scorePreviewProject_ = std::move(load.project);
            scorePreviewScene_ = std::move(scene);
            scoreChordCache_ = {};
            scoreChordEditKey_.clear();
            scorePreviewLayers_.reset();
            scorePreviewAudio_ = std::move(audio);
            const auto range=scorePreviewSettings_.range.within(scorePreviewDuration());
            scorePreviewPosition_=std::clamp(load.position,range.start,range.end);
            const bool play = load.playWhenReady;
            if(guide_.open && scorePreviewOpen_ && !guide_.observed){
                if(guide_.lesson=="score-source-project" && guide_.armed && load.currentProject)
                    guide_.observed=true;
                if(guide_.lesson=="score-source-midi"){
                    if(!load.midi.empty() && scorePreviewMidi_)guide_.armed=true;
                    else if(load.currentProject && guide_.armed)guide_.observed=true;
                }
            }
            scorePreviewLoad_.reset();
            if (play && scorePreviewPosition_ < range.end) startPreparedScorePreview();
        }
    } catch (const std::exception &error) {
        scorePreviewError_ = L(error.what());
        scorePreviewLoad_.reset();
    }
    if (scorePreviewLoad_) g().requestRedraw(1. / 30.);
}

double AppShell::scorePreviewDuration() const {
    const auto content = scorePreviewScene_ ? scorePreviewScene_->contentSeconds(scorePreviewSettings_.offset) : 0.;
    return content > 0 ? scorePreviewSettings_.intro + content : 0.;
}

void AppShell::updateScorePreviewOutput() {
    const auto &look = scorePreviewSettings_;
    const double content = scorePreviewScene_->contentSeconds(look.offset);
    const auto range=look.range.within(content+look.intro);
    const double cut=range.end<content+look.intro?std::max(0.,range.end-look.intro):0.;
    scorePreviewAudio_->engine.setAuditionOutput(scorePreviewMuted_ || range.end<=look.intro, content,
        look.volumeFadeIn ? scorePreviewAudioFadeIn : 0., look.outroFadeLength(content),cut);
}

void AppShell::pauseScorePreview() {
    scorePreviewStartAfterSeek_ = false;
    if (scorePreviewLoad_) scorePreviewLoad_->playWhenReady = false;
    if (!std::exchange(scorePreviewPlaying_, false) || !scorePreviewAudio_) return;
    auto &audio = *scorePreviewAudio_;
    if (audio.device) audio.device->holdPlayback(true);
    const auto range=scorePreviewSettings_.range.within(scorePreviewDuration());
    scorePreviewPosition_=std::clamp(audio.presentationPosition(scorePreviewSettings_.intro),range.start,range.end);
}

void AppShell::startPreparedScorePreview() {
    if (!scorePreviewAudio_ || !scorePreviewOpen_ || recordingOwnsTimeline() || recordingOpen_ ||
        latencyProbe_ || projectAudioLoad_ || exportFuture_.valid()) return;
    if (playing_ || enginePreviewing_ || auditioning_ || assetPreview_ || midiTake_ || recorder_) stop();
    auto &audio = *scorePreviewAudio_;
    updateScorePreviewOutput();
    if (audio.device) {
        const auto leadIn = std::max(0., scorePreviewSettings_.intro - scorePreviewPosition_);
        audio.device->setPlaybackLeadIn(std::uint32_t(std::llround(leadIn * audio.rate)));
        audio.device->holdPlayback(false);
    }
    scorePreviewPlaying_ = true;
    scorePreviewError_.clear();
}

void AppShell::playScorePreview(double seconds, bool checkProject) {
    if (scorePreviewLoad_ || scorePreviewSeek_.valid() || !scorePreviewScene_ ||
        scorePreviewDuration() <= 0 || recordingOwnsTimeline() || recordingOpen_ ||
        latencyProbe_ || projectAudioLoad_ || exportFuture_.valid()) return;
    seconds=scorePreviewSettings_.range.within(scorePreviewDuration()).playbackStart(seconds);
    // A native editor can change its patch without editing document_. Check
    // on explicit Play, never on a redraw, loop wrap or scrub continuation.
    auto project = scorePreviewProject_;
    if (!scorePreviewMidi_ && (checkProject || !scorePreviewAudio_))
        project = scorePreviewProjectInput(true);
    if (!scorePreviewAudio_ || project != scorePreviewProject_) {
        refreshScorePreview(!scorePreviewMidi_);
        scorePreviewLoad_->project = std::move(project);
        scorePreviewLoad_->position = seconds;
        scorePreviewLoad_->playWhenReady = true;
        return;
    }
    const bool resumePosition = std::abs(scorePreviewPosition_ - seconds) <= .001;
    scorePreviewPosition_ = seconds;
    const double audioSeconds = std::max(0., seconds - scorePreviewSettings_.intro);
    const double drift = resumePosition && audioSeconds > 0 ? scorePreviewAudio_->openingFrames / scorePreviewAudio_->rate : .001;
    if (std::abs(scorePreviewAudio_->position() - audioSeconds) <= drift && !scorePreviewAudio_->engine.finished()) {
        startPreparedScorePreview();
        return;
    }
    scorePreviewSeek_ = std::async(std::launch::async,
        [audio = std::move(scorePreviewAudio_), audioSeconds]() mutable {
            audio->seek(audioSeconds);
            return std::move(audio);
        });
    scorePreviewStartAfterSeek_ = true;
    g().requestRedraw();
}

void AppShell::startScorePreviewExport(std::filesystem::path output) {
    if (scorePreviewLoad_ || exportFuture_.valid() || recordingOpen_ || recordingOwnsTimeline() || projectAudioLoad_) return;
    try {
        if (output.extension().empty()) output += ".mp4";
        auto ext = pathToUtf8(output.extension());
        std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (ext != ".mp4") throw std::invalid_argument("Choose an MP4 filename.");
        pauseScorePreview();
        if (scorePreviewDuration() <= 0) return;
        completedExport_.clear();
        if (scorePreviewMidi_) stopForAudioExport();
        const auto source = scorePreviewScene_;
        auto settings = scorePreviewSettings_;
        settings.keys = scoreKeyboardStyle(g().theme(),settings.piano.enabled);
        settings.flatPitchNames = flatNames_;
        settings.width &= ~1;
        settings.height &= ~1;
        ExportOptions options;
        options.workerExecutable = offlinePluginWorkerExecutable();
        options.mainThreadTasks = &pluginMainTasks_;
        options.progress = &scorePreviewAudioExportProgress_;
        exportOutput_ = output;
        exportProgress_ = 0;
        scorePreviewAudioExportProgress_ = 0;
        scorePreviewExportPlayback_.position = 0.;
        scorePreviewExportPlayback_.duration = 0.;
        exportCancel_ = false;
        exportMasteringReport_ = {};
        exportMidiReport_ = {};
        exportMessage_.clear();
        scorePreviewError_.clear();
        auto render = [this, source, excluded = scorePreviewExcluded_, settings,
                       midiNames = scoreMidiChordAnnotations_, root = base_, output, options](std::optional<Document> project) {
            try {
                const auto scene = project ? makeScorePreview(std::move(*project), excluded, settings) : source;
                if (scene->contentSeconds(settings.offset) <= 0) return std::string("Select a Pattern or open a MIDI file.");
                exportScorePreview(*scene, settings, root, output, exportCancel_, exportProgress_, scorePreviewExportPlayback_, options,
                                   project ? nullptr : &midiNames);
                return std::string("Export completed.");
            } catch (const std::exception &error) {
                return std::string(error.what());
            }
        };
        if(scorePreviewMidi_)exportFuture_=std::async(std::launch::async,std::move(render),std::nullopt);
        else startProjectAudioExport(std::move(render));
        scorePreviewExporting_ = exportRenderActive_ = true;
        if(guide_.open && guide_.lesson=="score-export")guide_.armed=true;
        exportMidiActive_ = false;
        status_ = "Exporting MP4...";
        g().requestRedraw();
    } catch (const std::exception &error) {
        scorePreviewError_ = L(error.what());
    }
}

namespace {
constexpr double minScorePitchZoom = .275, maxScorePitchZoom = 6.;
constexpr double minScoreTimeSpan = .125, maxScoreTimeSpan = 192.;

void scoreToolbar(gui::Gui &ui, Rect area) {
    const auto &theme = ui.theme();
    ui.dl().gradient(area, theme.toolbarTop, theme.toolbarBottom);
    gui::drawSkin(ui.dl(), area, theme, gui::SkinSurface::Toolbar);
    ui.dl().hline(area.x, area.right(), area.bottom() - 1, theme.toolbarLine);
}

std::string scoreTime(double seconds) {
    char text[20];
    const auto total = int(std::clamp(seconds, 0., 359999.));
    std::snprintf(text, sizeof(text), "%d:%02d", total / 60, total % 60);
    return text;
}

std::optional<double> parseScoreTime(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    double elapsed = 0.;
    for (int part = 0; part < 3; ++part) {
        const auto colon = text.find(':');
        const auto field = text.substr(0, colon);
        if (field.empty() || field.front() < '0' || field.front() > '9') return {};
        if (colon == std::string_view::npos) {
            double seconds = 0.;
            const auto end = field.data() + field.size();
            const auto [ptr, error] = std::from_chars(field.data(), end, seconds, std::chars_format::fixed);
            const double total = elapsed + seconds;
            if (error == std::errc{} && ptr == end && (part == 0 || seconds < 60.) && std::isfinite(total))
                return total;
            return {};
        }
        unsigned value = 0;
        const auto end = field.data() + field.size();
        const auto [ptr, error] = std::from_chars(field.data(), end, value);
        if (error != std::errc{} || ptr != end || (part > 0 && value >= 60)) return {};
        elapsed = (elapsed + value) * 60.;
        text.remove_prefix(colon + 1);
    }
    return {};
}
}

void AppShell::scoreChordAbout(Form &form) {
    const auto label = L("About microtonal analysis");
    if (form.gui().button(label, form.controlRow(22), ButtonStyle::Normal, true, label))
        scoreChordAboutOpen_ = !scoreChordAboutOpen_;
    if (!scoreChordAboutOpen_) return;
    form.warning(L(microtonalDeprecationWarning));
    form.wrapped(L(microtonalDeprecationReason));
    form.wrapped(L(microtonalDeprecationExample));
    form.wrapped(L(microtonalDeprecationLimits));
    form.separator();
    form.wrapped(L("MIDI tuning is inferred from sounding pitches and stable bends. Equal Temperament shows the fitted division count. A ratio or step count written in the file is checked against its notes."));
    form.wrapped(L("Sounding intervals are matched against steps in the active EDO, degrees above each possible root, and documented just ratios. The bass is identified separately."));
    form.wrapped(L("Octave doublings count once. Tolerance limits errors in chord tones and intervals between voices. The fit also considers the first six harmonics. A pitch aligned to its tuning degree keeps that degree. A close upper chord can be named over a separate bass. Alternative names require every chord tone to fit closely."));
    form.wrapped(L("If no dictionary reading meets the selected tolerance, ≈ marks a recognizable chord or interval. Its reference and the deviations of the sounding notes are shown in the details."));
    form.wrapped(L("Chord families and ratios come from the Xenharmonic Wiki. Source spellings include Kite Giedraitis's Ups and Downs and William Lynch's 24-EDO notation."));
    auto &ui = form.gui();
    const auto link = [&](const char *label, const char *url) {
        if (ui.selectable(label, form.row(20), false, true, Icon::Link) && !SDL_OpenURL(url))
            ui.setClipboard(url);
    };
    link(L("Chord families and ratios"),"https://en.xen.wiki/w/List_of_31edo_chords");
    link("Ups and Downs","https://en.xen.wiki/w/Ups_and_downs");
    constexpr std::array<std::pair<const char *,const char *>,7> edoSources{{
        {"7-EDO","https://en.xen.wiki/w/7edo"},{"19-EDO","https://en.xen.wiki/w/19edo_chord_names"},
        {"20-EDO","https://en.xen.wiki/w/20edo#Chord_names_in_color_notation"},{"22-EDO","https://en.xen.wiki/w/22edo_chord_names"},
        {"24-EDO","https://en.xen.wiki/w/24edo#Chord_types"},{"31-EDO","https://en.xen.wiki/w/31edo_chord_names"},
        {"41-EDO","https://en.xen.wiki/w/41edo_chord_names"}}};
    for (std::size_t i = 0; i < edoSources.size(); i += 3) {
        const auto row = form.row(20);
        const float step = row.w / 3.f;
        for (std::size_t column = 0; column < 3 && i + column < edoSources.size(); ++column) {
            const auto &[name, url] = edoSources[i + column];
            const Rect cell{row.x + float(column) * step, row.y, step - 4, row.h};
            if (ui.button(name, cell, ButtonStyle::Flat, true, url) && !SDL_OpenURL(url))
                ui.setClipboard(url);
        }
    }
    form.separator();
    form.wrapped(L("Meantone, Pythagorean and circulating temperaments use the intervals at the sounding root. Scala supplies the scale degrees and period. KBM supplies the key mapping and reference frequency."));
    link(L("Historical tunings · Kyle Gann"),"https://www.kylegann.com/histune.html");
    link(L("Scala scale format"),"https://www.huygens-fokker.org/scala/scl_format.html");
    link(L("Scala keyboard mappings"),"https://www.huygens-fokker.org/scala/help.htm");
    form.spacing(4);
    form.dim(L("Centweave uses n for a neutral third, h7 for a harmonic seventh, and I with a subscript for a scale degree. In Cnh7 both the neutral third and harmonic seventh must match."));
}

void AppShell::scoreChordDetails(Form &form, bool activeFrame) {
    const auto label = L("Chord analysis details");
    if (form.gui().button(label, form.controlRow(22), ButtonStyle::Normal, true, label))
        scoreChordDetailsOpen_ = !scoreChordDetailsOpen_;
    if (!scoreChordDetailsOpen_) return;
    auto &look = scorePreviewSettings_;
    constexpr std::array profiles{0,24,31};
    int profile = look.chordNamingEdo==24 ? 1 : look.chordNamingEdo==31 ? 2 : 0;
    if (form.combo(L("Naming reference"),profile,{L("Current tuning"),"24-EDO · Lynch","31-EDO · Ups and Downs"}))
        look.chordNamingEdo = profiles[profile];
    const auto &result = scoreChordCache_.result;
    if (!activeFrame || result.signature.empty()) {
        form.dim(L("Move the playhead to sounding notes."));
        return;
    }
    auto &annotations = scorePreviewMidi_ ? scoreMidiChordAnnotations_ : document_.chordAnnotations;
    const auto found = chordAnnotationPosition(annotations,result.signature);
    const std::optional<ChordAnnotation> saved = found != annotations.end() && found->first == result.signature ?
        std::optional(found->second) : std::nullopt;
    const auto store = [&](std::optional<ChordAnnotation> value) {
        if (value == saved) return;
        if (value && !saved && annotations.size() >= 65536) {
            scoreChordEditError_ = L("Too many chord annotations");
            return;
        }
        std::optional<Document> before;
        if (!scorePreviewMidi_) before = document_;
        const auto at = chordAnnotationPosition(annotations,result.signature);
        if (at != annotations.end() && at->first == result.signature) {
            if (value) at->second = std::move(*value);
            else annotations.erase(at);
        } else if (value) annotations.emplace(at,result.signature,std::move(*value));
        if (before) changed(std::move(*before));
        scoreChordEditKey_.clear();
        scoreChordEditError_.clear();
    };
    const auto &voices = scoreChordCache_.voices;
    if (scoreChordEditKey_ != result.signature) {
        scoreChordEditKey_ = result.signature;
        scoreChordDraft_ = saved ? (saved->native ? formatNativeChord(*saved->native,true) : saved->label) : result.native;
        scoreChordEditError_.clear();
        const auto bass = std::ranges::min_element(voices,{},&ChordVoice::cents);
        scoreChordManualRoot_ = int(bass-voices.begin());
        const auto *automatic = !result.candidates.empty() ? &result.candidates.front() :
                                result.structure ? &*result.structure : nullptr;
        if (automatic) {
            const auto root = std::ranges::find(voices,automatic->rootVoice,&ChordVoice::occurrence);
            if (root != voices.end()) scoreChordManualRoot_ = int(root-voices.begin());
        }
    }
    const auto showResiduals = [&](const MicroChordCandidate &c) {
        std::string residuals = L("Voice residuals");
        for (auto error : c.residuals) {
            residuals += "  ";
            residuals += error ? chordCents(*error,true) : L("Independent bass");
        }
        form.dim(residuals);
    };
    if (!result.candidates.empty()) {
        const auto &first = result.candidates.front();
        form.heading(result.candidates.size() > 1 ? L("Multiple readings") :
                     first.maxError < .05 ? L("Exact match") : L("Close match"));
        const auto *chosen = saved ? result.reading(*saved,voices) : nullptr;
        const auto current=chosen ? chosen->symbol : saved && saved->native ? formatNativeChord(*saved->native,true) :
            saved ? saved->label : L("Automatic");
        if (form.beginCombo(L("Chord reading"),current,300)) {
            if (form.option(L("Automatic"),!saved)) store(std::nullopt);
            for (const auto &c : result.candidates) {
                const auto label = c.symbol + " · " + std::string(c.name);
                if (form.option(label,chosen==&c))
                    store(ChordAnnotation{std::string(c.id),c.symbol,c.rootVoice});
            }
            form.endCombo();
        }
        for (const auto &c : result.candidates) {
            std::string evidence = c.symbol + "  ";
            for (std::size_t i=0; i<c.evidence.size(); ++i) {
                if (i) evidence += " / ";
                evidence += c.evidence[i];
            }
            form.wrapped(evidence);
            showResiduals(c);
            const auto dict = microtonalChordDictionary();
            const auto entry = std::ranges::find(dict,c.id,&ChordIdentity::id);
            const auto root = std::ranges::find(voices,c.rootVoice,&ChordVoice::occurrence);
            if (entry != dict.end() && root != voices.end()) {
                const int edo = look.chordNamingEdo ? look.chordNamingEdo : root->tuning->edo;
                const auto bass="/"+chordPitchLabel(voices.front(),look.flatPitchNames);
                const bool inverted = c.symbol.ends_with(bass) ||
                    c.symbol.ends_with("/"+chordRootLabel(voices.front(),look.flatPitchNames));
                std::string spellings;
                for (const auto &alias : entry->aliases) {
                    if (alias.edo && edo && alias.edo != edo) continue;
                    if (!spellings.empty()) spellings += " / ";
                    if (alias.edo) spellings += std::to_string(alias.edo) + " " + std::string(alias.profile) + "  ";
                    spellings += chordPitchLabel(*root,look.flatPitchNames,alias.suffix);
                    if (inverted) spellings+=bass;
                }
                if (!spellings.empty()) form.dim(spellings);
            }
        }
    } else if (result.structure) {
        const auto &reading = *result.structure;
        form.heading(L("Approximate structure"));
        form.wrapped(result.symbol + "  " + reading.evidence.front());
        form.dim(std::string(L("Maximum pitch deviation")) + "  " + chordCents(reading.maxError));
        showResiduals(reading);
    } else if (result.intervalReading.empty()) {
        form.dim(L("No dictionary match"));
    }
    if (!result.intervalReading.empty()) form.wrapped(std::string(L("Interval reading"))+"  "+result.intervalReading);
    form.wrapped(std::string(L("Intervals above bass")) + "  " + result.intervalsAboveBass);
    if (const double shift = voices.front().globalCents; std::abs(shift) >= .005) {
        const double reference = scorePreviewScene_->score->referenceHz;
        form.wrapped(std::string(L("A4 reference automation")) + "  " +
            describePitch(reference*std::exp2(shift/1200.),reference).frequency +
            " (" + chordCents(shift,true) + ")");
    }
    if (result.missingMapping) form.dim(L("A sounding pitch has no mapped key. Its measured interval is shown."));
    form.wrapped(result.native);
    form.heading(L("Manual chord name"));
    std::vector<std::string> roots;
    roots.reserve(voices.size());
    for (const auto &v : voices)
        roots.push_back(chordRootLabel(v,look.flatPitchNames) + " · " + describePitch(
            scorePreviewScene_->score->referenceHz*std::exp2(v.cents/1200.),scorePreviewScene_->score->referenceHz,
            look.flatPitchNames).frequency);
    form.combo(L("Chord root"),scoreChordManualRoot_,roots);
    const auto &root = voices[std::size_t(scoreChordManualRoot_)];
    form.textField(L("Find chord name"),scoreChordSearch_);
    if (form.beginCombo(L("Chord dictionary"),L("Choose a name"),300)) {
        bool any = false;
        const int edo = look.chordNamingEdo ? look.chordNamingEdo : root.tuning->edo;
        const auto matches = [&](std::string_view name) {
            return std::ranges::search(name,scoreChordSearch_,[](unsigned char a,unsigned char b) {
                return std::tolower(a)==std::tolower(b);
            }).begin() != name.end();
        };
        for (const auto &entry : microtonalChordDictionary()) {
            const std::string quality = entry.suffix ? entry.suffix : " · " + std::string(entry.name);
            const std::string label = chordPitchLabel(root,look.flatPitchNames,quality);
            const bool alias = std::ranges::any_of(entry.aliases,[&](const auto &a) {
                return (!a.edo || !edo || edo==a.edo) && (a.suffix == scoreChordSearch_ ||
                    chordPitchLabel(root,look.flatPitchNames,a.suffix)==scoreChordSearch_);
            });
            if (!scoreChordSearch_.empty() && !matches(entry.name) && !matches(entry.id) && label != scoreChordSearch_ && !alias) continue;
            any = true;
            if (form.option(std::string(entry.name) + "  " + label,saved && saved->identity==entry.id && saved->rootVoice==root.occurrence))
                store(ChordAnnotation{std::string(entry.id),label,root.occurrence});
        }
        if (!any) form.gui().label(form.gui().menuRow(22),L("No matching names"));
        form.endCombo();
    }
    form.textField(L("Custom label"),scoreChordDraft_);
    if (form.button(L("Apply label"))) {
        auto text = scoreChordDraft_;
        const auto first = text.find_first_not_of(" \t");
        if (first != text.npos) text = text.substr(first,text.find_last_not_of(" \t")-first+1);
        const auto native = parseNativeChord(text);
        const auto bracket = text.find('[');
        const bool looksNative = bracket != text.npos && text.find_first_not_of("ABCDEFGb#+-.0123456789c() \t−♭♯") >= bracket;
        if (first==text.npos || text.size()>4096 || std::ranges::any_of(text,[](unsigned char c){return c<32;}))
            scoreChordEditError_ = L("Enter a chord label (up to 4096 bytes).");
        else if (looksNative && !native)
            scoreChordEditError_ = L("Check the bracket, degree subscript and signed cents (for example I₁(−35.08c)).");
        else {
            if (native) {
                auto canonical=formatNativeChord(*native,true);
                if (canonical.size()<=4096) text=std::move(canonical);
            }
            store(ChordAnnotation{{},std::move(text),0,native});
        }
    }
    if (saved && form.button(L("Restore automatic name"))) store(std::nullopt);
    if (!scoreChordEditError_.empty()) form.warning(scoreChordEditError_);
}

// Pasting a complete origin in the offset field is optional. Keep the
// current octave when the supplied anchor has no octave of its own.
static void pastedTonnetzOrigin(TonnetzView &v) {
    std::string_view text=v.offset;
    const auto trim=[&]{
        const auto first=text.find_first_not_of(" \t");
        text=first==text.npos?std::string_view{}:text.substr(first);
    };
    trim();
    if(text.empty())return;
    const int letter=std::toupper(static_cast<unsigned char>(text.front()))-'A';
    if(letter<0 || letter>=7)return;
    constexpr int notes[]={9,11,0,2,4,5,7};
    int note=notes[letter],octave=v.octave;
    text.remove_prefix(1);
    if(text.starts_with('#') || text.starts_with("♯")){++note;text.remove_prefix(text.front()=='#'?1:3);}
    else if(text.starts_with('b') || text.starts_with("♭")){--note;text.remove_prefix(text.front()=='b'?1:3);}
    if(!text.empty() && std::isdigit(static_cast<unsigned char>(text.front()))){
        const auto [p,ec]=std::from_chars(text.data(),text.data()+text.size(),octave);
        if(ec!=std::errc{} || octave>10)return;
        text.remove_prefix(p-text.data());
    }
    trim();
    if(text.starts_with('+')){
        text.remove_prefix(1);
        trim();
        if(text.empty())return;
    }
    const int key=octave*12+note;
    if(key<0 || key>=132)return;
    auto trial=v;
    trial.note=key%12;
    trial.octave=key/12;
    trial.offset=text.empty()?"0":std::string(text);
    trial.notation=text.starts_with('[') || text.find(',')!=text.npos ? 2 : text.find('/')!=text.npos?1:0;
    if(trial.originCents())v=std::move(trial);
}

void AppShell::tonnetzControls(Form &form) {
    auto &ui=form.gui();
    gui::Gui::Scope scope(ui,"tonnetz");
    auto &view=scorePreviewSettings_.tonnetz;
    // Neither auditioning this view nor applying a visual-only edit should
    // stop the transport, rebuild the plugin graph or retune a note.
    const auto save=[&]{
        if(scorePreviewMidi_ || view==document_.tonnetz)return;
        auto before=document_;
        document_.tonnetz=view;
        history_.commit(std::move(before),document_);
        historyFollowLatest_=true;
        editCommitted_=true;
        extensionEvent("project.changed");
        refreshSaveState();
        try{recoveryWriter_.submit(document_,storageDirectory(StorageLocation::Recovery)/"recovery.cwv");}
        catch(const std::exception &e){status_=e.what();}
    };
    const auto toggleRow=form.row(22);
    const auto about=toggleRow.takeRight(std::max(58.f,ui.font().measure(L("About"),ui.fontSize())+14.f));
    const auto toggle=toggleRow.cutRight(about.w+6);
    const auto step=guide_.wanted;
    const bool guiding=guide_.open && !guide_.observed;
    const bool tryNet=guiding && step=="score-tonnetz";
    const bool keyboard=guiding && (step=="score-tabs" || step=="score-key-names" ||
                                    step=="score-piano" || step=="score-effects");
    const bool toggled=ui.checkbox(L("Tonnetz"),toggle,view.enabled,form.enabled());
    // The guide compares two views. Don't commit a temporary switch to the
    // project or discard pending edits to the lattice when revealing the keys.
    if(toggled && !tryNet && !keyboard){
        tonnetzDraft_.reset();
        if(!view.enabled && document_.tonnetz.enabled)save();
    }
    if(!guide_.layer && (tryNet || (keyboard && view.enabled))) {
        if(toggle.y<ui.clip().y || toggle.bottom()>ui.clip().bottom()){
            auto &scroll=scorePreviewStyleScroll_[0];
            scroll=std::max(0.f,scroll+toggle.cy()-ui.clip().cy());
            ui.requestRedraw();
        }else {
            guideMark(step,toggle);
            guide_.prompt=!tryNet?"Turn off Tonnetz to return to the piano keyboard.":
                view.enabled?"The lit nodes show sounding pitches. Open About for the axes and layers, then clear Tonnetz.":
                             "Tick Tonnetz to see the same music as a pitch lattice. Leave the mapping controls unchanged.";
            if(tryNet && toggled) {
                if(guide_.armed)guide_.observed=true;
                else guide_.armed=true;
            }
        }
    }
    if(ui.button(L("About"),about,ButtonStyle::Flat,true,L("About Tonnetz")))ui.openPopup("about-net");
    if(ui.beginPopup("about-net",about,std::min(600.f,ui.width()-8))){
        const auto paragraph=[&](const char *text){
            const auto area=ui.menuRow(ui.wrappedHeight(ui.popupContent().w-20,text)+7).shrink(6,2);
            ui.textWrapped(area,text,ui.theme().text);
        };
        ui.menuLabel(L("About Tonnetz"));
        if(view.enabled && scorePreviewLayers_ && scorePreviewLayers_->tonnetzGrid){
            const auto &grid=*scorePreviewLayers_->tonnetzGrid;
            if(grid.edo){
                char summary[192];
                std::snprintf(summary,sizeof(summary),"%d EDO     A = %+d     B = %+d     A − B = %+d",
                              grid.edo,grid.a,grid.b,grid.a-grid.b);
                ui.label(ui.menuRow(25).shrink(6,0),summary,ui.theme().accent);
                std::snprintf(summary,sizeof(summary),"%s   %d / %d / %d      %s   %d      %s   %d",L("Axis cycles"),
                              grid.cycle(grid.a),grid.cycle(grid.b),grid.cycle(grid.a-grid.b),L("Layers"),grid.layers,
                              L("Classes per layer"),grid.edo/grid.layers);
                paragraph(summary);
            }else ui.label(ui.menuRow(25).shrink(6,0),grid.edo==0 && view.spelling?L("Marker spelling"):L("5-limit JI"),ui.theme().accent);
        }
        paragraph(L("The ring marks 1/1. Repeated dots show the same pitch class. Octave doublings share a dot and count separately."));
        ui.menuSeparator();
        paragraph(L("Val changes only the lattice. Blank uses prime order. A and B use the first two non-octave columns, reduced by octaves. In 2.3.25 they are 3/2 and 25/16."));
        paragraph(L("Follow tuning markers uses their shared EDO Val, or the patent val when none is set. In 17 EDO the patent val maps 5/4 to step 5. Wart 17c or Val 17 27 40 maps it to step 6."));
        paragraph(L("In N-EDO, step S returns after N / gcd(N, S) moves. The two axes together form gcd(N, A, B) layers. Layer L starts L steps above 1/1."));
        ui.menuSeparator();
        paragraph(L("5-limit JI uses the exponents of 3 and 5 in the reduced ratio to 1/1. Octaves are equivalent. Other prime factors are outside this plane."));
        paragraph(L("Without a verified ratio, JI matches by pitch within four hexagonal steps of the origin. Ties remain ambiguous. Zoom never changes this search."));
        ui.menuSeparator();
        if(view.spelling || (tonnetzDraft_ && tonnetzDraft_->spelling))
            paragraph(L("Marker spelling follows confirmed ratios and links at note onset. = means unison at different positions. ? shows alternative paths. Unaligned voices need a common origin."));
        ui.menuLabel(L("Theory references · Xenharmonic Wiki"));
        const auto links=[&](std::initializer_list<std::pair<const char*,const char*>> pages){
            auto line=ui.menuRow(25).shrink(4,1);
            const float width=line.w/float(pages.size());
            for(const auto &[label,page]:pages){
                const std::string url=std::string("https://en.xen.wiki/w/")+page;
                if(ui.button(label,line.takeLeft(width-2),ButtonStyle::Flat,true,url) && !SDL_OpenURL(url.c_str()))
                    ui.setClipboard(url);
                line.x+=width;
            }
        };
        links({{"Lattice","Lattice"},{"Patent val","Patent_val"},{"Monzo","Monzo"},{"5-limit","5-limit"}});
        links({{"17 EDO","17edo"},{"24 EDO","24edo"},{"34 EDO","34edo"},{"36 EDO","36edo"},{"72 EDO","72edo"}});
        links({{"Val","Val"},{"Wart","Wart_notation"},{"Meantone","Meantone"},{"Marvel","Marvel"},{"Odd limit","Odd_limit"}});
        ui.endPopup();
    }
    if(!view.enabled)return;
    if(!tonnetzDraft_){tonnetzDraft_=view;tonnetzOffsetText_={};}
    auto &v=*tonnetzDraft_;
    form.checkbox(L("Show tuning and axes"),v.showAxes,true);
    form.checkbox(L("Show voice statistics"),v.showStats,true);
    int position=v.spelling?1:0;
    if(form.combo(L("Position source"),position,{L("Sounding pitch"),L("Marker spelling")}))
        v.spelling=position!=0;
    bool valValid=true;
    if(!v.spelling) {
        const auto *grid=scorePreviewLayers_?scorePreviewLayers_->tonnetzGrid.get():nullptr;
        const int current=grid?grid->edo:0;
        int mapping=v.edo<0?0:v.edo==0?1:2;
        if(form.combo(L("Lattice mapping"),mapping,{L("Follow EDO"),L("5-limit JI"),"EDO"}))
            v.edo=mapping==0?-1:mapping==1?0:current>0?current:12;
        if(v.edo>0)form.integer("EDO",v.edo,1,maxTuningDegrees);
        if(v.edo!=0) {
            const int n=v.edo>0?v.edo:view.edo<0?current:0;
            int choice=int(v.effectiveValMode());
            if(form.combo(L("Val mapping"),choice,{L("Follow markers"),L("Patent Val"),L("Wart notation"),L("Custom Val")})){
                const auto previous=v.valColumns();
                std::vector<int> previousRow;
                if(!trimBasis(v.valBasis).empty() && n>0 && previous && previous->front()==n &&
                   v.valMode==TonnetzValMode::Wart)
                    previousRow=RationalBasis::parse(v.valBasis)->val(n,trimBasis(v.valText),v.basisWarts);
                v.valMode=TonnetzValMode(choice);
                v.valText.clear();v.basisWarts.clear();
                if(v.valMode==TonnetzValMode::Marker)v.valBasis.clear();
                if(n>0 && v.hasValInput()){
                    v.valText=std::to_string(n);
                    if(v.valMode==TonnetzValMode::Custom){
                        auto axes=TonnetzGrid::patent(n);
                        if(previous && previous->front()==n)axes={(*previous)[1]-n,(*previous)[2]-2*n};
                        else if(current==n)axes={grid->a,grid->b};
                        v.valText+=" "+std::to_string(n+axes.i)+" "+std::to_string(2*n+axes.j);
                        if(!v.valBasis.empty())try {
                            const auto b=RationalBasis::parse(v.valBasis);
                            v.valText=mappingNumbers(previousRow.empty()?b->val(n):previousRow);
                        } catch(const std::invalid_argument &) {}
                    }
                }
            }
            if(v.valMode==TonnetzValMode::Patent) {
                subgroupField(form,L("Subgroup"),v.valBasis,tonnetzBound_,n);
                if(!trimBasis(v.valBasis).empty())try {
                    const auto b=RationalBasis::parse(v.valBasis);
                    const auto values=b->val(n>0?n:12);
                    std::string labels;
                    const auto axes=subgroupAxes(*b,values,&labels);
                    if(n>0) {
                        form.dim("Val   "+mappingNumbers(values));
                        form.dim("A / B    "+labels+"   ·   "+L("Layers")+" "+std::to_string(std::gcd(n,std::gcd(axes[1],axes[2]))));
                        valErrors(form,*b,n,values);
                    }
                } catch(const std::invalid_argument &error) {form.warning(L(error.what()));valValid=false;}
            }
            if(v.hasValInput()){
                const bool wart=v.valMode==TonnetzValMode::Wart;
                subgroupField(form,L("Subgroup"),v.valBasis,tonnetzBound_,n,&v.basisWarts,wart?nullptr:&v.valText);
                form.textField(wart?"Wart":"Val",v.valText,wart?"17c":"17 27 40");
                if(!trimBasis(v.valBasis).empty())try {
                    if(wart)wartFields(form,v.valBasis,v.basisWarts);
                    const auto b=RationalBasis::parse(v.valBasis);
                    const auto parsed=parseWart(trimBasis(v.valText));
                    const auto values=wart?b->val(parsed?parsed->divisions:0,trimBasis(v.valText),v.basisWarts):
                        parseMappingNumbers(v.valText);
                    std::string labels;
                    const auto octave=subgroupAxes(*b,values,&labels)[0];
                    form.dim("A / B    "+labels);
                    valErrors(form,*b,octave,values);
                } catch(const std::invalid_argument &error) {form.warning(L(error.what()));valValid=false;}
                const auto row=v.valColumns();
                valValid=valValid && row && (!n || n==row->front());
                if(!row && !trimBasis(v.valBasis).empty())form.warning(L("Check the subgroup, Val width and octave."));
                else if(!row)form.warning(wart?L("Enter octave Wart notation, e.g. 17c."):L("Enter the images of 2, 3 and 5, e.g. 17 27 40."));
                else if(!valValid)form.warning(L("The first Val column must match the EDO."));
                else {
                    const auto [oct,three,five]=*row;
                    const int a=three-oct,b=five-2*oct;
                    char summary[160];
                    std::snprintf(summary,sizeof(summary),"A %+d    B %+d    A − B %+d    ·    %s %d",
                                  a,b,a-b,L("Layers"),std::gcd(oct,std::gcd(a,b)));
                    form.dim(summary);
                }
            }
        }
    }
    form.combo(L("Starting note"),v.note,pitchClassChoices());
    form.integer(L("Octave"),v.octave,0,10,4);
    int mode=v.notation;
    if(form.combo(L("Offset unit"),mode,{L("Cents"),L("Frequency ratio"),"Monzo"}))
        tonnetzOffsetText_.switchTo(v.notation,v.offset,mode);
    if(form.textField(L("Offset"),v.offset,v.notation==0?"+21.22":v.notation==1?"5/4":"-2, 0, 1")){
        tonnetzOffsetText_={};
        pastedTonnetzOrigin(v);
    }
    const auto origin=v.originCents();
    const auto &source=scorePreviewScene_ && scorePreviewScene_->score?*scorePreviewScene_->score:document_;
    double ref=source.referenceHz;
    if(scorePreviewScene_)if(auto lane=referenceAutomation(source)){
        const auto t=std::max(0.,scorePreviewPosition_-scorePreviewSettings_.intro-scorePreviewSettings_.offset);
        ref=automationValueAtBeat(*lane,scorePreviewScene_->tempo.beatAt(t),ref);
    }
    const auto hz=origin?ref*std::exp2(*origin/1200.):0.;
    const auto baseHz=origin?source.referenceHz*std::exp2(*origin/1200.):0.;
    const bool valid=hz>=1e-6 && hz<=1e9 && baseHz>=1e-6 && baseHz<=1e9;
    if(valid){
        char readout[128];
        std::snprintf(readout,sizeof(readout),"%s%d  %+.6f ¢   ·   %.6f Hz",pitchClassName(v.note,flatNames_),v.octave,
                      *origin-(v.octave*12+v.note-57)*100.,hz);
        form.dim(readout);
    }else if(v.offset.empty() && v.notation)form.wrapped(L("No exact conversion. Enter a new interval or switch back."));
    else form.warning(L("Enter a valid origin interval."));
    if(!v.spelling)form.number(L("Match tolerance"),v.tolerance,0,100,.1,"%.2f","¢",2.5);
    const auto row=form.row(24);
    const float third=(row.w-10)/3;
    if(ui.button(L("Reset"),row.takeLeft(third))){
        v=TonnetzView{};
        tonnetzOffsetText_={};
        v.enabled=true;
    }
    if(ui.button(L("Cancel"),row.cutLeft(third+5).takeLeft(third))){v=view;tonnetzOffsetText_={};}
    if(ui.button(L("Apply"),row.takeRight(third),ButtonStyle::Accent,valid && valValid)){
        if((v.spelling || !v.edo) && v.hasValInput()){
            const auto hidden=v.valColumns();
            if(!hidden || (v.edo>0 && hidden->front()!=v.edo)){
                v.valMode.reset();
                v.valText.clear();v.valBasis.clear();v.basisWarts.clear();
            }
        }
        if(!v.valBasis.empty())try {
            v.valBasis=trimBasis(v.valBasis).empty()?"":RationalBasis::parse(v.valBasis)->text;
            if(v.valMode==TonnetzValMode::Patent && !v.valBasis.empty()) {
                const auto b=RationalBasis::parse(v.valBasis);
                subgroupAxes(*b,b->val(v.edo>0?v.edo:12));
            }
        } catch(const std::invalid_argument &error) {form.warning(L(error.what()));return;}
        view=v;
        save();
    }
    form.spacing(6);
}

void AppShell::scorePreviewPanel() {
    pollScorePreviewLoad();
    if (scorePreviewSeek_.valid()) {
        if (scorePreviewSeek_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const bool resume = std::exchange(scorePreviewStartAfterSeek_, false);
            try {
                scorePreviewAudio_ = scorePreviewSeek_.get();
                if (resume) startPreparedScorePreview();
            } catch (const std::exception &error) { scorePreviewError_ = L(error.what()); }
        } else g().requestRedraw(1. / 30.);
    }
    if (!scorePreviewOpen_) {
        scorePreviewLayerDrag_.reset();
        scorePreviewViewDragging_ = false;
        pauseScorePreview();
        scorePreviewAudio_.reset();
        scorePreviewProject_.reset();
        if (scorePreviewScene_ && scorePreviewScene_->soundtrack) scorePreviewScene_.reset();
        scorePreviewScrub_.reset();
        scoreRangeDrag_=ScoreRangeDrag::None;
        scorePreviewArrowResume_.reset();
        return;
    }
    auto &ui = g();
    const auto &theme = ui.theme();
    // Leave the monitor button accessible when the transport wraps to two rows.
    auto &window = dialogRect("score-preview", std::min(1270.f, ui.width() - 24),
                              std::clamp(workspace_.h - 16.f,410.f,750.f));
    if (!ui.beginWindow("score-preview", L("Music Visualization"), window, &scorePreviewOpen_,
                        gui::WindowCanMaximize, Icon::Monitor, {690, 410})) {
        ui.endWindow();
        if (!scorePreviewOpen_) pauseScorePreview();
        return;
    }
    auto &look = scorePreviewSettings_;
    look.keys = scoreKeyboardStyle(theme,look.piano.enabled);
    look.flatPitchNames = flatNames_;
    if(look.keyboard){
        if(look.keyboardLayout!=rollKeyboard_)look.keyboardLayout=rollKeyboard_;
        look.keyboardNotation=rollNotation_;
        look.rollEdo.reset();
        look.rollOrigin.reset();
        if(!scorePreviewMidi_ && patternIndex_<document_.patterns.size()){
            const auto *base=rollKeyboardBase(document_.patterns[patternIndex_]);
            if(base && base->scale.mode=="edo" && base->scale.equalPeriod.empty() && !base->scale.keyboardMapping){
                look.rollEdo=*base;
                const auto &pattern=document_.patterns[patternIndex_];
                if(pattern.keyboardFallback && base==&*pattern.keyboardFallback)look.rollOrigin=pattern.keyboardOrigin;
            }else if(!rollKeyboard_.tuning && rollNotation_!=RollNotation::Automatic)
                look.rollEdo=PatternPitchGrid{};
        }
    }
    const auto scalePitch = [&](double factor) {
        look.pitchZoom = std::clamp(look.pitchZoom * factor, minScorePitchZoom, maxScorePitchZoom);
    };
    const auto scaleTime = [&](double factor) {
        look.spanSeconds = std::clamp(look.spanSeconds / factor, minScoreTimeSpan, maxScoreTimeSpan);
    };
    const bool busy = scorePreviewLoad_ || scorePreviewSeek_.valid() || exportFuture_.valid() || recordingOwnsTimeline() || recordingOpen_ || latencyProbe_ || projectAudioLoad_;
    const double duration = scorePreviewDuration();
    const bool hasScore = duration > 0;
    const auto range=look.range.within(duration);
    const double minRange=std::min(duration,1./std::max(1,look.fps));
    const auto *soundtrack = scorePreviewScene_ ? scorePreviewScene_->soundtrack.get() : nullptr;
    const auto play = [&](double seconds, bool checkProject = false) {
        try { playScorePreview(seconds, checkProject); }
        catch (const std::exception &error) { scorePreviewError_ = L(error.what()); }
    };
    if (scorePreviewPlaying_ && scorePreviewAudio_) {
        auto &audio = *scorePreviewAudio_;
        audio.engine.mainThreadTick();
        scorePreviewPosition_ = std::clamp(audio.presentationPosition(look.intro), range.start, range.end);
        if (audio.engine.takePluginProcessingError()) {
            scorePreviewError_ = L(audio.engine.processingErrorReason().c_str());
            pauseScorePreview();
        } else if (audio.engine.finished() || scorePreviewPosition_ >= range.end) {
            pauseScorePreview();
            scorePreviewPosition_ = range.end;
            if (scorePreviewLoop_ && !busy) play(range.start);
        } else {
            updateScorePreviewOutput();
            ui.requestRedraw(1. / 60.);
        }
    }
    const bool arrowSeekEnabled = hasScore && !busy && !scorePreviewScrub_ && ui.isWindowFront("score-preview") &&
        !ui.keyboardCaptured() && !ui.popupOpen() && !ui.modalOpen() && !ui.focusLost();
    if (arrowSeekEnabled) {
        const int step = ui.key(gui::Key::Left) ? -1 : ui.key(gui::Key::Right) ? 1 : 0;
        if (step) {
            if (!scorePreviewArrowResume_) {
                scorePreviewArrowResume_ = scorePreviewPlaying_;
                pauseScorePreview();
            }
            const TempoMap tempo(*scorePreviewScene_->score);
            const double audioSeconds = scorePreviewPosition_ - look.intro;
            const double firstBeatSeconds = tempo.secondsAt(1.);
            const double beat = audioSeconds < 0 ? audioSeconds / firstBeatSeconds : tempo.beatAt(audioSeconds);
            const double next = beat + step;
            const double target = std::clamp(look.intro + (next < 0 ? next * firstBeatSeconds : tempo.secondsAt(next)),
                                             range.start, range.end);
            scorePreviewPosition_ = target;
        }
    }
    if (scorePreviewArrowResume_ &&
        (!arrowSeekEnabled || (!ui.keyHeld(gui::Key::Left) && !ui.keyHeld(gui::Key::Right)))) {
        const bool resume = *std::exchange(scorePreviewArrowResume_, std::nullopt);
        if (resume && arrowSeekEnabled && scorePreviewPosition_ < range.end)
            play(scorePreviewPosition_);
    }
    const double exportDuration = scorePreviewExportPlayback_.duration.load(std::memory_order_relaxed);
    const double exportPosition = scorePreviewExportPlayback_.position.load(std::memory_order_relaxed);
    const double displayDuration = scorePreviewExporting_ && scorePreviewScene_ ?
        (exportDuration > 0. ? exportDuration : scorePreviewScene_->exportSeconds(look)) : duration;
    const auto displayPosition = [&] {
        return scorePreviewExporting_ ? exportPosition : scorePreviewScrub_.value_or(scorePreviewPosition_);
    };
    const auto togglePlayback = [&] {
        if (scorePreviewPlaying_) pauseScorePreview();
        else if (hasScore && !busy) play(scorePreviewPosition_, true);
    };
    const Rect area = ui.windowContent();
    const Rect toolbar = area.takeTop(46);
    const Rect body = area.cutTop(46).cutBottom(76).shrink(8);
    const bool wide = body.w >= 970;
    const auto treeVisible = [&] {
        return scorePreviewShowTree_ && (wide || !scorePreviewShowInspector_ || scorePreviewPreferTree_);
    };
    const auto inspectorVisible = [&] {
        return scorePreviewShowInspector_ && (wide || !scorePreviewShowTree_ || !scorePreviewPreferTree_);
    };
    scoreToolbar(ui, toolbar);
    gui::Row actions(toolbar.shrink(10, 8), 6);
    const bool iconToolbar = area.w < 630;
    const auto guiding=[&](std::string_view name){
        return guide_.open && guide_.wanted==name && !guide_.observed;
    };
    const bool returnToProject=guiding("score-source-midi") && guide_.armed;
    const auto sourceButton = [&](const char *key, const char *label, Icon icon, float width, bool on, bool enabled,
                                  const char *hint = nullptr) {
        const auto box = actions.next(iconToolbar ? 32.f : width);
        if(returnToProject){
            if(std::string_view(key)=="score-source-project"){
                guide_.prompt="The MIDI is only in the preview. Click Current project to go back to your song.";
                guideMark("score-source-midi",box);
            }
        }else guideMark(key,box);
        if (hint && ui.hoverable(box)) ui.tooltip(L(hint));
        if (iconToolbar) return ui.iconButton(key, icon, box, on, hint ? "" : L(label), enabled);
        return ui.button(L(label), box, on && enabled ? ButtonStyle::Accent : ButtonStyle::Normal, enabled);
    };
    if (sourceButton("score-source-project", "Current project", Icon::Playlist, 105, !scorePreviewMidi_, !busy)) {
        if(guiding("score-source-project"))guide_.armed=true;
        refreshScorePreview(true);
    }
    if (sourceButton("score-source-midi", "Open MIDI...", Icon::Midi, 100, bool(scorePreviewMidi_), !busy)) {
        requestFile(FileDialogKind::OpenScoreMidi, [this](const auto &path) { refreshScorePreview(false, path); });
    }
    if (sourceButton("score-source-audio", "Replace audio...", Icon::AudioFile, 110, soundtrack != nullptr,
                     scorePreviewMidi_ && !busy, "Use an audio file for MIDI preview and video export.")) {
        requestFile(FileDialogKind::AudioClip, [this](const auto &path) { refreshScorePreview(false, {}, path); });
    }
    if (soundtrack && ui.iconButton("score-restore-midi-audio", Icon::Undo, actions.next(28), false,
                                    L("Restore MIDI audio"), !busy)) {
        refreshScorePreview(false, {}, std::filesystem::path{});
    }
    const auto exportButton = actions.fromRight(iconToolbar ? 32.f : 121.f);
    if(guiding("score-export") && inspectorVisible() && scorePreviewTab_==2){
        guide_.prompt="Review resolution and frame rate on the right. Click Export MP4 to choose a filename. Cancel to practice without writing a file.";
        guideMark("score-export",exportButton);
    }
    if (iconToolbar ? ui.iconButton("score-video-export", Icon::Export, exportButton, false, L("Export MP4..."), hasScore && !busy) :
        ui.button(L("Export MP4..."), exportButton, hasScore && !busy ? ButtonStyle::Accent : ButtonStyle::Normal, hasScore && !busy)) {
        requestFile(FileDialogKind::ExportScoreVideo,
            [this](const auto &path) { startScorePreviewExport(path); });
    }
    const auto about = actions.fromRight(30);
    if (ui.iconButton("score-about-button", Icon::Info, about, false, L("About Music Visualization"), !busy))
        ui.openPopup("score-about");
    if (ui.beginPopup("score-about", about, 338, 132)) {
        const auto card = ui.popupContent().shrink(12, 9);
        ui.label(card.takeTop(23), L("About Music Visualization"), theme.textBright, theme.titleFont);
        ui.label(card.cutTop(26).takeTop(20), "Centweave " CW_APP_VERSION " · MIT", theme.textDim);
        ui.label(card.cutTop(52).takeTop(21), L("Design reference"), theme.text);
        if (ui.button("VIDI STUDIO", card.cutTop(79).takeTop(24).takeLeft(118))) {
            constexpr auto site = "https://app.dozingwhale.net/vidi-studio/";
            if (!SDL_OpenURL(site)) ui.setClipboard(site);
            ui.closePopup();
        }
        ui.endPopup();
    }
    const bool guideKeys=guiding("score-key-names");
    const bool guidePiano=guiding("score-piano");
    const bool guideKeyboard=guiding("score-tabs") || guideKeys || guidePiano;
    const bool guideEffects=guiding("score-effects");
    const bool guideStyle=guiding("score-tonnetz") || guiding("score-tabs") || guideKeys ||
        (guidePiano && (scorePreviewTab_!=1 || !look.showsKeyboard())) || (guideEffects && look.tonnetz.enabled);
    const auto inspectButton=actions.fromRight(30);
    if(guiding("score-tabs"))guide_.armed=false;
    if(!inspectorVisible() && (guideStyle || guidePiano || guideEffects || guiding("score-export"))){
        guide_.prompt="Click the gear at the top of Music Visualization to show the settings on the right.";
        guideMark(guide_.wanted,inspectButton);
    }
    if (ui.iconButton("score-show-inspector", Icon::Gear, inspectButton, inspectorVisible(),
                      L("Show or hide preview settings"), !busy)) {
        scorePreviewShowInspector_ = !inspectorVisible();
        scorePreviewPreferTree_ = false;
    }
    const auto treeButton=actions.fromRight(30);
    if(guiding("score-pattern") && !treeVisible()){
        guide_.prompt="Click the list button beside the gear to show the patterns on the left.";
        guideMark("score-pattern",treeButton);
    }
    if (ui.iconButton("score-show-patterns", Icon::ChannelRack, treeButton, treeVisible(),
                      L("Show or hide Patterns"), !busy)) {
        scorePreviewShowTree_ = !treeVisible();
        scorePreviewPreferTree_ = true;
    }
    const bool showTree = treeVisible(), showOptions = inspectorVisible();
    const float treeWidth = std::min(body.w * .47f, std::clamp(body.w * .17f, 192.f, 224.f));
    const float optionsWidth = std::min(body.w * .49f, std::clamp(body.w * .24f, 254.f, 308.f));
    const Rect treeArea = body.takeLeft(treeWidth);
    const Rect optionsArea = body.takeRight(optionsWidth);
    const Rect center = body.cutLeft(showTree ? treeWidth + 8 : 0.f).cutRight(showOptions ? optionsWidth + 8 : 0.f);
    const Rect stageHeader = center.takeTop(34);
    const Rect stage = center.cutTop(33);
    const Rect strip = area.takeBottom(76);
    ui.panel(stage, theme.panelInset);
    auto matte = theme.skin[std::size_t(gui::SkinSurface::ScorePreview)];
    if (!matte.image) {
        matte = theme.skin[std::size_t(gui::SkinSurface::Panel)];
        matte.opacity *= .4f;
    }
    gui::drawSkinTexture(ui.dl(), stage, matte);
    ui.dl().stroke(stage, theme.border);
    scoreToolbar(ui, stageHeader);
    ui.dl().stroke(stageHeader, theme.border);
    gui::Row stageTools(stageHeader.shrink(8, 4), 3);
    ui.icon(stageTools.next(16).centered(14, 14), scorePreviewMidi_ ? Icon::Midi : Icon::Playlist, theme.textDim);
    const auto zoom = [&](const char *key, Icon icon, const char *hint) {
        return ui.iconButton(key, icon, stageTools.fromRight(21), false, L(hint), hasScore && !busy);
    };
    if(look.tonnetz.enabled){
        if(zoom("net-zoom-in",Icon::Plus,"Zoom in"))scalePitch(1.2);
        if(zoom("net-zoom-out",Icon::Minus,"Zoom out"))scalePitch(1./1.2);
        if(zoom("net-zoom-reset",Icon::Home,"Restore default view"))look.pitchZoom=1.;
    }else{
        if (zoom("score-pitch-zoom-in", Icon::Plus, "Increase pitch zoom")) scalePitch(1.2);
        if (zoom("score-pitch-zoom-out", Icon::Minus, "Decrease pitch zoom")) scalePitch(1. / 1.2);
        ui.icon(stageTools.fromRight(17).centered(13, 13), Icon::Transpose, theme.textDim);
        ui.separator(stageTools.fromRight(6).shrink(0, 5), true);
        if (zoom("score-zoom-in", Icon::Plus, "Zoom in")) scaleTime(1.2);
        if (zoom("score-zoom-out", Icon::Minus, "Zoom out")) scaleTime(1. / 1.2);
        ui.icon(stageTools.fromRight(17).centered(13, 13), Icon::TimeStretch, theme.textDim);
        ui.separator(stageTools.fromRight(6).shrink(0, 5), true);
        if (zoom("score-reset-view", Icon::Home, "Restore default view")) {
            const ScorePreviewSettings defaults;
            look.spanSeconds = defaults.spanSeconds;
            look.pitchZoom = defaults.pitchZoom;
            scorePreviewViewPan_ = {};
            scorePreviewViewDragging_ = false;
            ui.requestRedraw();
        }
    }
    auto caption = scorePreviewName_.empty() ? std::string(L("Current project")) : scorePreviewName_;
    if (soundtrack) caption += " · " + pathToUtf8(soundtrack->source.filename());
    const auto captionArea = stageTools.rest().shrink(4, 0);
    ui.label(captionArea, caption, theme.textBright);
    if (ui.hoverable(captionArea) && ui.font().measure(caption, theme.fontSize) > captionArea.w) ui.tooltip(caption);

    const auto overlayFont = [&](bool enabled, int selection) -> gui::Font * {
        if (!enabled || selection <= 0) return nullptr;
        auto &face = scorePreviewTitleFonts_[std::size_t(selection - 1)];
        if (!face) {
            face = std::make_unique<gui::Font>();
            face->load(base_ / (selection == 1 ? "resources/fonts/CentweaveSansSC-Regular.ttf" :
                                                     "resources/fonts/CentweaveSansJP-Regular.ttf"));
        }
        return face->loaded() ? face.get() : nullptr;
    };
    if (scorePreviewLoad_ || scorePreviewSeek_.valid()) {
        const auto card = stage.centered(std::min(300.f, stage.w - 20.f), 74);
        ui.panel(card,theme.panelAlt,theme.border);
        ui.label(card.takeTop(53), L(scorePreviewSeek_.valid() ? "Positioning score playback..." :
            scorePreviewLoad_->replacement && !scorePreviewLoad_->replacement->empty() ? "Preparing replacement audio..." :
            scorePreviewLoad_->midi.empty() ? "Preparing music visualization audio..." : "Loading MIDI and preparing audio..."),
                 theme.textBright, 0, gui::Align::Center);
        const auto bar = card.cutTop(52).cutBottom(16).shrink(20, 0);
        const auto now = std::chrono::steady_clock::now();
        const auto start = scorePreviewLoad_ ? scorePreviewLoad_->startAfter : std::chrono::steady_clock::time_point{};
        const auto elapsed = std::max(0., std::chrono::duration<double>(now - start).count() + .1);
        const float phase = float(1. - std::abs(1. - std::fmod(elapsed * 1.8, 2.)));
        ui.dl().fill(bar,theme.panelInset);
        ui.dl().fill({bar.x + bar.w * .70f * phase, bar.y, bar.w * .30f, bar.h},theme.accent);
    } else if (hasScore) {
        const auto bounds = stage.shrink(9);
        const double aspect = double(look.width) / look.height;
        const float width = std::min(bounds.w, float(bounds.h * aspect));
        const auto canvas = bounds.centered(width, float(width / aspect));
        const bool track = look.style == 1;
        const bool fixedStrike = !track && look.showsKeyboard();
        const auto wheel = ui.wheel();
        const float scroll = wheel.y ? wheel.y : wheel.x;
        const bool modifiedWheel = ui.ctrl() || ui.alt() || ui.shift();
        if (!busy && ui.hoverable(canvas) && (modifiedWheel ? scroll : wheel.y)) {
            const double factor = std::pow(1.15, std::clamp(scroll, -8.f, 8.f));
            if(look.tonnetz.enabled){
                scalePitch(factor);
            }else if (ui.ctrl()) {
                if (track) scaleTime(factor);
                else scalePitch(factor);
            } else if (ui.alt()) {
                if (track) scalePitch(factor);
                else scaleTime(factor);
            } else if (ui.shift() || fixedStrike) scorePreviewViewPan_.x += scroll * .055f;
            else scorePreviewViewPan_.y += wheel.y * .055f;
            ui.consumeWheel();
            ui.requestRedraw();
        }
        if (look.tonnetz.enabled || busy || ui.focusLost() || !ui.down(2)) scorePreviewViewDragging_ = false;
        else if (ui.pressed(2) && ui.hoverable(canvas)) scorePreviewViewDragging_ = true;
        if (scorePreviewViewDragging_) {
            const auto delta = ui.mouseDelta();
            scorePreviewViewPan_.x += delta.x / canvas.w;
            if(!fixedStrike)scorePreviewViewPan_.y += delta.y / canvas.h;
            ui.setCursor(gui::Cursor::Move);
        }
        // Keep the time axis bounded. A visible piano can scroll in
        // either pitch direction regardless of the song's note range.
        if(track || !look.showsKeyboard())scorePreviewViewPan_.x = std::clamp(scorePreviewViewPan_.x, -.9f, .9f);
        if(!track || !look.showsKeyboard())scorePreviewViewPan_.y = std::clamp(scorePreviewViewPan_.y, -.9f, .9f);
        if (!look.tonnetz.enabled && !look.showsKeyboard() && look.playhead && !scorePreviewViewDragging_) {
            const double position = track ? look.horizontalStrike : look.verticalStrike;
            const float x = canvas.x + canvas.w * float(position / 100. + scorePreviewViewPan_.x);
            const float y = canvas.y + canvas.h * float(position / 100. + scorePreviewViewPan_.y);
            const auto source=scoreLensSource(ui.mouse(),canvas,look);
            const float lineX=x+ui.mouse().x-source.x,lineY=y+ui.mouse().y-source.y;
            const auto line = track ? Rect{lineX - 5, canvas.y, 10, canvas.h} : Rect{canvas.x, lineY - 5, canvas.w, 10};
            const auto drag = ui.behavior(ui.id("score-playhead-drag"), line.intersect(canvas), !busy);
            if (drag.hovered || drag.held) ui.setCursor(track ? gui::Cursor::ResizeH : gui::Cursor::ResizeV);
            if (drag.pressed || drag.held) {
                const float fraction = track ? (source.x - canvas.x) / canvas.w : (source.y - canvas.y) / canvas.h;
                (track ? look.horizontalStrike : look.verticalStrike) = std::clamp((fraction - (track ? scorePreviewViewPan_.x : scorePreviewViewPan_.y)) * 100., 0., 100.);
            }
        }
        if (!scorePreviewLayers_) scorePreviewLayers_ = prepareScorePreviewLayers(*scorePreviewScene_, look);
        drawScorePreview(ui.dl(), ui.font(), canvas, *scorePreviewScene_, *scorePreviewLayers_, look,
                         displayPosition() + (scorePreviewExporting_?range.start:0.) - look.intro,
                         overlayFont(look.showTitle, look.titleFont), scorePreviewViewPan_,
                         look.offset,
                         overlayFont(look.showChords, look.chordFont), &scoreChordCache_,
                         scorePreviewMidi_ ? &scoreMidiChordAnnotations_ : &document_.chordAnnotations);
        if(look.tonnetz.enabled && !busy && !scorePreviewPlaying_ && ui.hoverable(canvas)){
            const auto at=displayPosition()-look.intro;
            if(at>=0)if(const auto hit=inspectTonnetz(*scorePreviewScene_,*scorePreviewLayers_,look,at-look.offset,
                                                     canvas,scoreLensSource(ui.mouse(),canvas,look))){
                ui.tooltip(hit->detail+"\n"+L("Click to use this pitch as the origin, then Apply."));
                if(ui.pressed(0)){
                    TonnetzView next=look.tonnetz;
                    const int key=std::clamp(int(std::lround(hit->cents/100.))+57,0,131);
                    next.note=key%12;
                    next.octave=key/12;
                    next.notation=0;
                    next.offset=linkInput({{},hit->cents-(key-57)*100.});
                    tonnetzDraft_=std::move(next);
                    tonnetzOffsetText_={};
                    scorePreviewTab_=0;
                    scorePreviewStyleScroll_[0]=0;
                    scorePreviewShowInspector_=true;
                    scorePreviewPreferTree_=false;
                }
            }
        }
        ui.dl().stroke(canvas.grow(1), theme.border);
        ui.dl().stroke(canvas.grow(2), gui::withAlpha(theme.borderLight, .45f));
    } else {
        ui.label(stage, L("Select a Pattern or open a MIDI file."), theme.textDim, 0, gui::Align::Center);
    }

    const auto colorPicker=[&](std::string_view title,gui::Rgba current,std::string &edit,std::string_view reset){
        const auto picker=ui.popupContent().shrink(8);
        ui.label(picker.takeTop(19),title,theme.textBright);
        gui::Row swatches(picker.cutTop(23).takeTop(22),2);
        bool changed=false;
        int slot=0;
        for(const auto candidate:scorePreviewPalette(look)){
            gui::Gui::Scope colorScope(ui,std::uint64_t(++slot));
            const auto cell=swatches.next(21);
            const auto state=ui.behavior(ui.id("choose-color"),cell);
            ui.dl().fill(cell.shrink(1),candidate);
            if(state.hovered || candidate==current)ui.dl().stroke(cell,theme.textBright,1.2f);
            if(state.clicked){
                char hex[8];
                std::snprintf(hex,sizeof(hex),"#%06X",unsigned(candidate&0xffffff));
                edit=hex;
                changed=true;
            }
        }
        gui::Row fields(picker.cutTop(54).takeTop(23),5);
        if(ui.textField("score-color-hex",fields.next(79),edit,"#RRGGBB"))changed=true;
        if(ui.button(L("Reset color"),fields.rest(),ButtonStyle::Tab)){
            edit=reset;
            changed=true;
        }
        return changed;
    };
    bool refresh = false;
    if (showTree) ui.panel(treeArea, theme.panelAlt, theme.border);
    if (showTree && !scorePreviewLoad_ && scorePreviewScene_) {
        const auto scene = scorePreviewScene_;
        const auto &patterns = scene->score->patterns;
        const auto &channels = scene->score->channels;
        const auto inner = treeArea.shrink(8);
        auto heading = inner.takeTop(22);
        ui.icon(heading.takeLeft(17), Icon::Folder, theme.accent);
        ui.label(heading.cutLeft(23), L("Patterns"), theme.textBright);
        gui::Row selections(inner.cutTop(25).takeTop(23), 4);
        if (ui.button(L("Select all"), selections.next((inner.w - 4) * .45f), ButtonStyle::Tab,
                      !busy && !scorePreviewExcluded_.empty())) {
            scorePreviewExcluded_.clear();
            refresh = true;
        }
        if (ui.button(L("Clear selection"), selections.rest(), ButtonStyle::Tab, !busy)) {
            for (const auto &pattern : patterns) if (!pattern.arrangementOnly) scorePreviewExcluded_.insert(pattern.id);
            refresh = true;
        }
        ui.separator(inner.cutTop(51).takeTop(6));
        const auto treeView = inner.cutTop(61);
        const auto patternOrder = scorePreviewPatternOrder(*scene, look);
        float treeHeight = 8;
        for (const auto i : patternOrder) {
            treeHeight += 30;
            if (scorePreviewExpanded_.contains(patterns[i].id)) treeHeight += 28.f * scene->patternInstruments[i].size();
        }
        if (ui.focusLost()) scorePreviewLayerDrag_.reset();
        if (scorePreviewLayerDrag_ && ui.down() && ui.mouse().x >= treeView.x && ui.mouse().x < treeView.right()) {
            const float delta = ui.mouse().y < treeView.y + 20 ? -7.f : ui.mouse().y > treeView.bottom() - 20 ? 7.f : 0.f;
            if (delta) {
                scorePreviewTreeScroll_ = std::clamp(scorePreviewTreeScroll_ + delta, 0.f, std::max(0.f, treeHeight - treeView.h));
                ui.requestRedraw(1. / 60.);
            }
        }
        const auto origin = ui.beginScroll("score-patterns", treeView, treeHeight, scorePreviewTreeScroll_);
        gui::Column rows({origin.x, origin.y + 2, treeView.w - (treeHeight > treeView.h ? 11.f : 0.f), treeHeight}, 2);
        std::string target;
        bool after = false;
        const auto dragLayer = [&](Rect handle, Rect area, const std::string &pattern, const std::string &instrument) {
            const auto input = ui.behavior(ui.id("reorder-layer"), handle.intersect(treeView));
            if (input.hovered || input.held) ui.setCursor(gui::Cursor::Move);
            if (input.pressed) scorePreviewLayerDrag_.emplace(pattern, instrument);
            if (!scorePreviewLayerDrag_) return;
            const auto &[sourcePattern, sourceInstrument] = *scorePreviewLayerDrag_;
            if (sourceInstrument.empty() != instrument.empty() ||
                (!instrument.empty() && sourcePattern != pattern) ||
                !area.intersect(treeView).contains(ui.mouse())) return;
            target = instrument.empty() ? pattern : instrument;
            after = ui.mouse().y >= area.cy();
            const float line = after ? area.bottom() - 1 : area.y + 1;
            ui.dl().hline(area.x, area.right(), line, theme.accent, 2);
        };
        for (const auto i : patternOrder) {
            const auto &pattern = patterns[i];
            const auto instruments = scorePreviewInstrumentOrder(*scene, look, i);
            gui::Gui::Scope scope(ui, pattern.id);
            const auto header = rows.next(28);
            bool selected = !scorePreviewExcluded_.contains(pattern.id);
            if (ui.hoverable(header)) ui.dl().fill(header,theme.hover);
            ui.dl().hline(header.x, header.right(), header.bottom(), gui::withAlpha(theme.separator, .65f));
            if (selected) ui.dl().fill(header.takeLeft(2).shrink(0, 5), theme.accent);
            gui::Row items(header.shrink(3, 2), 3);
            const bool expanded = scorePreviewExpanded_.contains(pattern.id);
            if (ui.iconButton("expand", expanded ? Icon::ChevronDown : Icon::ChevronRight, items.next(20),
                              false, L("Show instruments"), !instruments.empty())) {
                if (expanded) scorePreviewExpanded_.erase(pattern.id);
                else scorePreviewExpanded_.insert(pattern.id);
            }
            const auto includePattern=items.next(15);
            if(guiding("score-pattern") && (guide_.drawingPattern.empty() || guide_.drawingPattern==pattern.id)){
                if(!guide_.drawingPattern.empty() && !treeView.contains(includePattern.cx(),includePattern.cy())){
                    scorePreviewTreeScroll_=std::max(0.f,scorePreviewTreeScroll_+includePattern.cy()-treeView.cy());
                    ui.requestRedraw();
                }
                guideMark("score-pattern",includePattern);
                if(guide_.layer)guide_.prompt=guide_.drawingPattern.empty()?
                    "Click one check box beside a pattern. Watch that part appear or disappear from the preview.":
                    "Click the same check box again to restore this pattern.";
            }
            if (ui.checkbox("##include-pattern", includePattern, selected, !busy, L("Play this Pattern"))) {
                if (selected) scorePreviewExcluded_.erase(pattern.id);
                else scorePreviewExcluded_.insert(pattern.id);
                if(guiding("score-pattern")){
                    if(guide_.drawingPattern.empty())guide_.drawingPattern=pattern.id;
                    else if(guide_.drawingPattern==pattern.id)guide_.observed=true;
                }
                refresh = true;
            }
            ui.icon(items.next(15), expanded ? Icon::FolderOpen : Icon::Folder, selected ? theme.accent : theme.textDim);
            ui.label(items.rest(), pattern.name, selected ? theme.textBright : theme.textDim);
            const Rect groupArea{header.x, header.y, header.w, 30.f + (expanded ? 28.f * float(instruments.size()) : 0.f)};
            dragLayer(items.rest(), groupArea, pattern.id, {});
            if (!expanded) continue;
            for (const auto index : instruments) {
                const auto &channel = channels[index];
                gui::Gui::Scope channelScope(ui, channel.id);
                const auto child = rows.next(26).cutLeft(14);
                ui.dl().fill(child,theme.panel);
                gui::Row row(child.shrink(3, 2), 3);
                const auto group = look.instruments.find(pattern.id);
                const ScorePreviewInstrument *pref = nullptr;
                if (group != look.instruments.end()) {
                    const auto it = group->second.find(channel.id);
                    if (it != group->second.end()) pref = &it->second;
                }
                bool visible = !pref || pref->visible;
                if (ui.checkbox("##show-midi", row.next(15), visible, true, L("Show this instrument's MIDI in the preview and video"))) {
                    look.instruments[pattern.id][channel.id].visible = visible;
                    scorePreviewLayers_.reset();
                }
                const auto swatch = row.fromRight(22);
                const auto color = scorePreviewInstrumentColor(look.colors == 1 ? i : index, look,
                                                               pref ? std::string_view(pref->color) : std::string_view{});
                const auto swatchState = ui.behavior(ui.id("midi-color-swatch"), swatch);
                ui.panel(swatch.centered(13,13),visible?color:gui::mix(color,theme.panelDark,.65f),theme.border);
                if (swatchState.hovered) {
                    ui.dl().stroke(swatch.centered(17,17),theme.accent);
                    ui.tooltip(L("MIDI note color"));
                }
                if (swatchState.clicked) ui.openPopup("score-note-color");
                if (ui.beginPopup("score-note-color", swatch, 207, 108)) {
                    auto &edit = look.instruments[pattern.id][channel.id].color;
                    if(colorPicker(L("MIDI note color"),color,edit,{}))scorePreviewLayers_.reset();
                    ui.endPopup();
                }
                const auto solo = row.fromRight(19);
                const auto mute = row.fromRight(19);
                const auto audioToggle = [&](std::string_view label, Rect box, std::string_view hint,
                                             std::unordered_set<std::string> &ids) {
                    const bool on = ids.contains(channel.id);
                    if (ui.button(label, box, on && !soundtrack ? ButtonStyle::Accent : ButtonStyle::Tab, !busy && !soundtrack)) {
                        if (on) ids.erase(channel.id);
                        else ids.insert(channel.id);
                        refresh = true;
                    }
                    if (ui.hoverable(box)) ui.tooltip(soundtrack ? L("The replacement audio is a single mix.") : hint);
                };
                audioToggle("M", mute, L("Mute preview audio for this instrument"), look.mutedInstruments);
                audioToggle("S", solo, L("Solo preview audio for this instrument"), look.soloInstruments);
                const auto name = scorePreviewInstrumentName(*scene, i, index);
                ui.label(row.rest(), name, visible ? theme.text : theme.textDim);
                if (ui.hoverable(row.rest())) ui.tooltip(name);
                dragLayer(row.rest(), {child.x, child.y, child.w, 28}, pattern.id, channel.id);
            }
        }
        if (scorePreviewLayerDrag_ && ui.released()) {
            const auto [pattern, instrument] = std::move(*scorePreviewLayerDrag_);
            scorePreviewLayerDrag_.reset();
            const auto &source = instrument.empty() ? pattern : instrument;
            if (!target.empty() && target != source) {
                const auto reorder = [&](const auto &indices, const auto &entries, auto &saved) {
                    saved.clear();
                    for (const auto i : indices) {
                        const auto &id = entries[i].id;
                        if (id != source) saved.push_back(id);
                    }
                    const auto position = std::ranges::find(saved, target);
                    if (position != saved.end()) saved.insert(position + int(after), source);
                };
                if (instrument.empty()) reorder(patternOrder, patterns, look.patternOrder);
                else {
                    const auto group = std::ranges::find(patterns, pattern, &Pattern::id);
                    if (group != patterns.end()) {
                        const auto indices = scorePreviewInstrumentOrder(*scene, look, std::size_t(group - patterns.begin()));
                        reorder(indices, channels, look.instrumentOrder[pattern]);
                    }
                }
                scorePreviewLayers_.reset();
                ui.requestRedraw();
            }
        }
        ui.endScroll();
    }

    if (showOptions) {
        ui.panel(optionsArea, theme.panelAlt, theme.border);
        const auto tabBar = optionsArea.shrink(1).takeTop(34);
        scoreToolbar(ui, tabBar);
        const auto content = optionsArea.shrink(9);
        gui::Row tabs(content.takeTop(21), 4);
        const std::array tabNames{L("Visual style"), L("FX"), L("Export")};
        for (int tab = 0; tab != int(tabNames.size()); ++tab) {
            const auto cell = tabs.next((content.w - 8) / 3);
            if(tab==0 && guideStyle && scorePreviewTab_!=0 && !guide_.layer){
                guide_.prompt="Click Visual style on the right and find the View section.";
                guideMark(guide_.wanted,cell);
            }
            if(tab==1 && guideEffects && !guideStyle && scorePreviewTab_!=1){
                guide_.prompt="Click FX on the right. The Fisheye switch is under Camera.";
                guideMark("score-effects",cell);
            }
            if(tab==2 && guiding("score-export") && scorePreviewTab_!=2){
                guide_.prompt="Click the Export tab on the right to see the video settings.";
                guideMark("score-export",cell);
            }
            if (ui.button(tabNames[tab], cell, ButtonStyle::Flat, !busy)) scorePreviewTab_ = tab;
            if (scorePreviewTab_ == tab)
                ui.dl().fill(cell.takeBottom(2).shrink(4, 0), theme.accent);
        }
        const auto view = content.cutTop(34);
        const std::array estimates{
            620.f + (look.showsKeyboard() ? (look.customKeyboardEdo?190.f:81.f) : 0.f) + (look.showTitle ? 178.f : 0.f) + (scorePreviewAdvanced_ ? 100.f : 0.f) +
                (look.showChords ? (look.chordMode == MicrotonalChordMode ? 240.f : look.chordMode == PitchCollectionMode ? 202.f : 175.f) : 0.f),
            477.f + (look.showsKeyboard() ? (look.piano.enabled ? 389.f : 57.f) : 0.f), 500.f + (scorePreviewInfo_ ? 70.f : 0.f)};
        auto &scroll = scorePreviewStyleScroll_[std::size_t(scorePreviewTab_)];
        auto &height = scorePreviewOptionsHeight_[std::size_t(scorePreviewTab_)];
        const auto used = height > 0 ? height : estimates[scorePreviewTab_];
        const auto origin = ui.beginScroll("score-settings", view, used, scroll);
        Form form(ui, {origin.x + 3, origin.y + 3, view.w - (used > view.h ? 16.f : 6.f), 10000}, view.w * .48f);
        form.stretchNumericFields();
        const auto guideSetting=[&](gui::Rect target,const char *instruction){
            if(guide_.layer)return;
            if(target.y<view.y || target.bottom()>view.bottom()){
                scroll=std::max(0.f,scroll+target.cy()-view.cy());
                ui.requestRedraw();
                return;
            }
            guide_.prompt=instruction;
            guideMark(guide_.wanted,target);
        };
        const auto compareSwitch=[&](bool changed,const char *first,const char *restore){
            guideSetting(form.lastRect(),guide_.armed?restore:first);
            if(changed){
                if(guide_.armed)guide_.observed=true;
                else guide_.armed=true;
            }
        };
        if (scorePreviewTab_ == 0) {
            const auto presetNames = scorePreviewPresetNames();
            std::vector<std::string> presets;
            presets.reserve(presetNames.size());
            for (const auto *name : presetNames) presets.emplace_back(L(name));
            if (form.combo(L("Preview preset"), look.preset, presets)) {
                applyScorePreviewPreset(look);
                scorePreviewLayers_.reset();
            }
            auto palettes = presets;
            palettes.emplace_back(L("Custom"));
            if (form.combo(L("Track color set"), look.palette, palettes)) scorePreviewLayers_.reset();
            form.spacing(6);
            form.heading(L("View"));
            tonnetzControls(form);
            if(!look.tonnetz.enabled){
                const bool wasTrack = look.style == 1;
                if (form.combo(L("Playback layout"), look.style, {L("Full piano"), L("Track mode"), L("Rising notes")}) &&
                    wasTrack != (look.style == 1)) {
                    // A pitch pan must never turn into a time offset when
                    // switching between horizontal and vertical keyboards.
                    scorePreviewViewPan_ = wasTrack ? gui::Vec2{-scorePreviewViewPan_.y,0.f}
                                                   : gui::Vec2{0.f,-scorePreviewViewPan_.x};
                }
                const auto teachKeyboard=[&](const char *instruction,bool number=false){
                    if(!guideKeyboard || guide_.layer)return;
                    auto target=form.lastRect();
                    if(number)target=target.cutLeft(form.labelWidth());
                    if(guiding("score-tabs"))guide_.armed=number;
                    guideSetting(target,instruction);
                };
                if(look.fisheye){
                    bool off=false;
                    form.pushDisabled(true);
                    form.checkbox(L("Show keyboard"),off);
                    form.popDisabled();
                    if(form.button(L("Turn off fisheye to show keyboard"))){
                        look.fisheye=false;
                        look.keyboard=true;
                    }
                    if(look.fisheye)teachKeyboard("Turn off fisheye to show keyboard");
                }else{
                    form.checkbox(L("Show keyboard"), look.keyboard);
                    if(!look.keyboard)teachKeyboard("Click Show keyboard. A row of keys will appear beside the moving notes.");
                }
                if(look.showsKeyboard()){
                    form.sameLine();
                    const bool namesChanged=form.checkbox(L("Show key names"),look.showKeyNames,false);
                    if(guideKeys)compareSwitch(namesChanged,"Toggle Show key names. Zoom in if the labels are too small.",
                                              "Check the key labels, then click Show key names again to restore the setting.");
                    form.checkbox(L("Custom keyboard EDO"),look.customKeyboardEdo);
                    if(guiding("score-tabs") && !look.customKeyboardEdo)teachKeyboard("Tick Custom keyboard EDO. A number field appears just below it.");
                    if(look.customKeyboardEdo){
                        form.integer(L("Keyboard EDO"),look.keyboardEdo,1,maxTuningDegrees,12);
                        if(guiding("score-tabs") && look.keyboardEdo==31)guide_.observed=true;
                        else if(guiding("score-tabs"))teachKeyboard("Double-click Keyboard EDO, enter 31 and press Enter. Look at the spacing of the keys in the preview.",true);
                        auto root=look.previewOrigin().value_or(KeyboardOrigin{});
                        if(!look.previewOrigin() && look.keyboardLayout.pattern==KeyPattern::WhiteDegrees)root.octave=0;
                        if(keyboardOriginFields(form,root))look.customOrigin=root;
                        if(look.customOrigin && form.smallButton(L("Reset keyboard origin")))look.customOrigin.reset();
                    }else {
                        const int edo=look.previewGrid(scorePreviewScene_?*scorePreviewScene_->score:document_).edo;
                        form.valueRow(L("Keyboard layout"),std::to_string(edo)+" EDO");
                    }
                    if(form.button(L("Keyboard configuration...")))showPanel("roll-keyboard-config",keyboardConfigOpen_);
                    form.sameLine();
                    if(form.button(L("Piano effects..."))) {
                        scorePreviewTab_=1;
                        scorePreviewStyleScroll_[1]=0;
                        ui.requestRedraw();
                    }
                    if(guidePiano)guideSetting(form.lastRect(),"Click Piano effects beside Keyboard configuration to open the FX tab.");
                }
                form.checkbox(L("Show playhead"), look.playhead);
                form.pushDisabled(look.showsKeyboard() && look.style != 1);
                form.slider(L("Playhead position"), look.style == 1 ? look.horizontalStrike : look.verticalStrike,
                            0., 100., "%.0f%%");
                form.popDisabled();
                form.spacing(6);
                form.heading(L("Notes"));
                form.combo(L("Line style"), look.line, {
                    L("Solid"), L("Gradient"), L("Outline"), L("Brush"), L("Dashed line"), L("Dotted line"),
                    L("Double rail"), L("Capsule"), L("Tapered line"), L("Chevrons"), L("Stair step"),
                    L("Wave ribbon"), L("Center stripe"), L("End caps"), L("Pulse train"), L("Hatched line")});
                form.checkbox(L("Rounded notes"), look.rounded);
                form.slider(L("MIDI width"), look.noteWidth, 8., 400., "%.0f%%");
                form.slider(L("MIDI depth"), look.depth, 0., 100., "%.0f");
            }
            if (form.combo(L("Color mode"), look.colors, {L("Instrument palette"), L("Pattern palette"),
                           L("Project colors"), L("Single color"), L("Piano roll note colors")}))
                scorePreviewLayers_.reset();
            if (form.textField(L("All track color"), look.accent, "#70DCCE", true)) {
                look.colors = 3;
                scorePreviewLayers_.reset();
            }
            if (look.palette == int(presets.size())) {
                const auto colors = scorePreviewPalette(look);
                for (std::size_t i = 0; i < colors.size(); ++i) {
                    gui::Gui::Scope scope(ui, i);
                    char placeholder[10];
                    std::snprintf(placeholder, sizeof(placeholder), "#%06X", unsigned(colors[i] & 0xffffff));
                    if (form.textField(std::string(L("Color")) + " " + std::to_string(i + 1), look.customColors[i], placeholder))
                        scorePreviewLayers_.reset();
                }
            }
            form.checkbox(L("Advanced"), scorePreviewAdvanced_);
            if (scorePreviewAdvanced_) {
                form.slider(L("Visible time"), look.spanSeconds, minScoreTimeSpan, maxScoreTimeSpan, "%.4g s", {}, true);
                form.pushDisabled(!look.showsKeyboard());
                form.slider(L("Key size"), look.keyboardHeight, 4., 25., "%.0f%%");
                form.popDisabled();
                form.combo(L("Pitch labels"), look.pitchLabels, {L("None"), L("Label microtones"), L("Label note names")});
            }
            form.spacing(6);
            form.heading(L("Background"));
            form.textField(L("Background color"), look.background, "#000000");
            const auto imageRow = form.controlRow(22);
            ui.label({form.area().x, imageRow.y, imageRow.x - form.area().x - 8, imageRow.h}, L("Background image"));
            if (ui.button(L("Choose file..."), imageRow, ButtonStyle::Normal, true, L("Choose background image..."))) {
                requestFile(FileDialogKind::OpenScoreBackdrop, [this](const auto &path) {
                    try {
                        scorePreviewSettings_.backdrop = readScorePreviewBackdrop(path);
                        scorePreviewError_.clear();
                    } catch (const std::exception &error) { scorePreviewError_ = L(error.what()); }
                });
            }
            if (look.backdrop && ui.button(L("Remove"), form.controlRow(22), ButtonStyle::Normal, true,
                                           L("Remove background image"))) look.backdrop.reset();
            form.spacing(6);
            const std::vector<std::string> overlayPositions{L("Top left"), L("Top right"), L("Bottom left"), L("Bottom right"),
                L("Top center"), L("Bottom center"), L("Middle left"), L("Middle right")};
            const std::vector<std::string> overlayFonts{L("Default"), "Centweave Sans SC", "Centweave Sans JP"};
            form.heading(L("Title"));
            form.checkbox(L("Show title"), look.showTitle);
            if (look.showTitle) {
                form.textField(L("Title"), look.title);
                form.combo(L("Position"), look.titlePosition, overlayPositions);
                form.textField(L("Title color"), look.titleColor, "#F4F7FF");
                form.integer(L("Title size"), look.titleSize, 10, 180);
                form.combo(L("Font"), look.titleFont, overlayFonts);
                form.combo(L("Title animation"), look.titleAnimation, {L("None"), L("Fade"), L("Slide")});
                if (look.titleAnimation != 0)
                    form.number(L("Title animation duration"), look.titleAnimationSeconds, 0., 10., .1, "%.1f", " s");
            }
            form.spacing(6);
            const bool pitchCollection = look.chordMode == PitchCollectionMode;
            form.heading(L(pitchCollection ? "Pitch collection display" : "Chord display"));
            form.checkbox(L(pitchCollection ? "Show pitch collection" : "Show chords"), look.showChords);
            if (look.showChords) {
                gui::Gui::Scope chordSettings(ui, "score-chord-settings");
                const std::array modes{L("Traditional mode"),L("Pitch collection analysis"),L("Microtonal analysis (deprecated)")};
                constexpr auto noticeId="microtonal-analysis-deprecation";
                float modeMenuWidth=0.f;
                for (const auto label : modes)
                    modeMenuWidth=std::max(modeMenuWidth,ui.font().measure(label,ui.fontSize())+24.f);
                if (form.beginCombo(L("Analysis mode"),modes[std::size_t(std::clamp(look.chordMode,0,2))],modeMenuWidth)) {
                    bool showNotice=false;
                    for (std::size_t mode=0;mode<modes.size();++mode) {
                        if (!form.option(modes[mode],int(mode)==look.chordMode)) continue;
                        look.chordMode=int(mode);
                        showNotice=look.chordMode==MicrotonalChordMode;
                    }
                    form.endCombo();
                    if (showNotice) ui.openPopup(noticeId);
                }
                if (ui.beginPopup(noticeId,form.lastRect().cutLeft(form.labelWidth()),std::min(380.f,ui.width()-4.f))) {
                    ui.menuLabel(L("Why microtonal analysis is deprecated"));
                    for (const auto *copy : {microtonalDeprecationWarning,microtonalDeprecationReason,
                                             microtonalDeprecationExample,microtonalDeprecationLimits}) {
                        const auto text=L(copy);
                        const auto row=ui.menuRow(ui.wrappedHeight(ui.popupContent().w-26.f,text)+10.f).shrink(5,3);
                        ui.textWrapped(row,text,copy==microtonalDeprecationWarning ? theme.red : theme.text);
                    }
                    ui.menuItem(L("OK"));
                    ui.endPopup();
                }
                if (look.chordMode == PitchCollectionMode)
                    form.combo(L("Pitch collection format"),look.pitchCollectionFormat,
                               {L("Frequency notation (Hz)"),L("Note name ± cents"),L("Scale degree")});
                if (look.chordMode == MicrotonalChordMode && form.number(L("Match tolerance"),look.chordTolerance,
                        0.,maxChordToleranceCents,.1,"%.2f","c",defaultChordToleranceCents))
                    ui.requestRedraw();
                auto &tracks = look.chordTracks;
                const auto scene = scorePreviewScene_;
                std::size_t selectedCount = 0;
                for (const auto &entry : tracks) selectedCount += entry.second.size();
                auto caption = selectedCount == 0 ? std::string(L("Melodic tracks (auto)")) :
                    std::to_string(selectedCount) + " · " + L("Chord tracks");
                if (scene && selectedCount == 1) {
                    const auto &patterns = scene->score->patterns;
                    const auto &channels = scene->score->channels;
                    const auto &[patternId, ids] = *tracks.begin();
                    const auto pattern = std::ranges::find(patterns, patternId, &Pattern::id);
                    const auto channel = std::ranges::find(channels, *ids.begin(), &Channel::id);
                    if (pattern != patterns.end() && channel != channels.end())
                        caption = pattern->name + " / " + scorePreviewInstrumentName(*scene,
                            std::size_t(pattern - patterns.begin()), std::size_t(channel - channels.begin()));
                }
                form.pushDisabled(!scene);
                if (form.beginCombo(L("Chord tracks"), caption, 240)) {
                    if (ui.selectable(L("Melodic tracks (auto)"), ui.menuRow(22), tracks.empty())) {
                        tracks.clear();
                        ui.closePopup();
                        ui.requestRedraw();
                    }
                    if (ui.selectable(L("All tracks"),ui.menuRow(22),selectedCount && selectedCount==scene->groupSources.size())) {
                        tracks.clear();
                        for (const auto &[pattern,channel] : scene->groupSources)
                            tracks[scene->score->patterns[pattern].id].insert(scene->score->channels[channel].id);
                        ui.closePopup();
                        ui.requestRedraw();
                    }
                    for (const auto pattern : scorePreviewPatternOrder(*scene, look)) {
                        const auto instruments = scorePreviewInstrumentOrder(*scene, look, pattern);
                        if (instruments.empty()) continue;
                        const auto &part = scene->score->patterns[pattern];
                        gui::Gui::Scope patternScope(ui, part.id);
                        ui.menuLabel(part.name);
                        for (const auto channel : instruments) {
                            const auto &id = scene->score->channels[channel].id;
                            gui::Gui::Scope trackScope(ui, id);
                            const auto found = tracks.find(part.id);
                            const bool selected = found != tracks.end() && found->second.contains(id);
                            if (ui.selectable(scorePreviewInstrumentName(*scene, pattern, channel), ui.menuRow(22).cutLeft(9), selected)) {
                                if (selected) {
                                    found->second.erase(id);
                                    if (found->second.empty()) tracks.erase(found);
                                } else tracks[part.id].insert(id);
                                ui.requestRedraw();
                            }
                        }
                    }
                    form.endCombo();
                }
                form.popDisabled();
                form.combo(L("Position"), look.chordPosition, overlayPositions);
                form.textField(L(pitchCollection ? "Pitch collection color" : "Chord color"), look.chordColor, "#F4F7FF");
                form.integer(L(pitchCollection ? "Pitch collection size" : "Chord size"), look.chordSize, 10, 180);
                form.combo(L("Font"), look.chordFont, overlayFonts);
                if (look.chordMode == MicrotonalChordMode) {
                    scoreChordDetails(form,hasScore && !busy && displayPosition() >= look.intro);
                    scoreChordAbout(form);
                }
            }
        } else if (scorePreviewTab_ == 1) {
            const auto colorChoices = [&](const auto &colors) {
                std::vector<std::string> choices;
                choices.reserve(colors.size());
                for (const auto &[name, rgb] : colors) choices.emplace_back(L(name));
                return choices;
            };
            const auto comboWithNoneFirst = [&](const char *label, int &value, const auto &names, int none) {
                std::vector<std::string> choices;
                choices.reserve(names.size());
                choices.emplace_back(L(names[none]));
                for (int i = 0; i < int(names.size()); ++i)
                    if (i != none) choices.emplace_back(L(names[i]));
                int displayed = value == none ? 0 : value + (value < none ? 1 : 0);
                if (form.combo(L(label), displayed, choices))
                    value = displayed == 0 ? none : displayed - (displayed <= none ? 1 : 0);
            };
            if(look.showsKeyboard()) {
                auto &fx=look.piano;
                const ScorePianoEffects defaults;
                form.heading(L("Piano effects"));
                const bool pianoChanged=form.checkbox(L("Enable piano effects"),fx.enabled,defaults.enabled);
                if(guidePiano)compareSwitch(pianoChanged,"Toggle Enable piano effects and compare the shape and depth of the keys.",
                                           "Click Enable piano effects again to restore the original look.");
                if(fx.enabled) {
                    form.checkbox(L("Note highlights"),fx.highlights,defaults.highlights);
                    form.slider(L("Key size"),look.keyboardHeight,4.,25.,"%.0f%%",11.);
                    form.slider(L("Key relief"),fx.relief,0.,100.,"%.0f%%",defaults.relief);
                    form.slider(L("Key travel"),fx.travel,0.,100.,"%.0f%%",defaults.travel);
                    form.slider(L("Key lighting"),fx.light,0.,100.,"%.0f%%",defaults.light);
                    form.combo(L("Light color"),fx.color,colorChoices(scorePreviewBloomColors),defaults.color);
                    form.pushDisabled(!look.playhead);
                    form.combo(L("Strike light strip"),fx.rail,{L("Off"),L("Steady light"),L("Key accents")},defaults.rail);
                    form.popDisabled();
                    form.slider(L("Vignette"),fx.vignette,0.,100.,"%.0f%%",defaults.vignette);
                    form.checkbox(L("Strike particles"),fx.sparks,defaults.sparks);
                    if(ui.hoverable(form.lastRect()))ui.tooltip(L("Particles start at the playhead. Stronger strikes send them farther and make them brighter."));
                    if(fx.sparks) {
                        form.slider(L("Emission rate"),fx.density,1.,120.,"%.0f",defaults.density);
                        form.slider(L("Particle lifetime"),fx.lifetime,.1,2.,"%.2f s",defaults.lifetime);
                        form.slider(L("Particle reach"),fx.height,2.,60.,"%.0f%%",defaults.height);
                        form.slider(L("Strike particle size"),fx.size,.3,3.,"%.1f",defaults.size);
                    }
                }
                form.spacing(6);
            }
            form.heading(L("Notes"));
            if(!look.tonnetz.enabled)
                form.slider(L("Note relief"),look.noteRelief,0.,100.,"%.0f%%",100.);
            comboWithNoneFirst("Note marker", look.marker, scorePreviewMarkers, scorePreviewNoMarker);
            comboWithNoneFirst("Trigger effect", look.ripple, scorePreviewHitEffects, scorePreviewNoHitEffect);
            if(ui.hoverable(form.lastRect()))ui.tooltip(L("Hit particles burst at the playhead each time a note begins."));
            form.combo(L("Animation"), look.animation, {L("Scroll"), L("Pulse")});
            form.checkbox(L("Sink notes at playhead"), look.noteSink, false);
            form.checkbox(L("Dim played notes"), look.dimPlayedNotes);
            form.checkbox(L("Highlight playing notes"), look.highlightPlayingNotes);
            form.spacing(6);
            form.heading(L("Post-processing"));
            form.checkbox(L("Bloom"), look.bloom);
            form.pushDisabled(!look.bloom);
            form.combo(L("Bloom color"), look.bloomColor, colorChoices(scorePreviewBloomColors));
            form.popDisabled();
            form.combo(L("Color grade"), look.grade, colorChoices(scorePreviewGrades));
            form.checkbox(L("Transition"), look.transition);
            form.checkbox(L("Audio fade-in"), look.volumeFadeIn);
            form.separator();
            form.heading(L("Camera"));
            form.checkbox(L("Shake"), look.shake);
            const bool changedFisheye=form.checkbox(L("Fisheye"), look.fisheye);
            if(guideEffects && !guide_.layer)compareSwitch(changedFisheye,
                "Click Fisheye once. The keyboard hides and the note paths curve near the edges.",
                "Compare the spacing between notes. Click Fisheye again to restore the original view.");
            if(look.fisheye){
                form.combo(L("Lens distortion"),look.distortion,{L("Pincushion"),L("Barrel")},0);
                form.slider(L("Lens strength"),look.lensStrength,0.,1.,"%.2f",.35);
                if(look.keyboard)form.wrapped(L("The keyboard returns when fisheye is off."));
            }
            form.separator();
            form.checkbox(L("Particles"), look.particles);
            if(ui.hoverable(form.lastRect()))ui.tooltip(L("Ambient particles drift across the picture even during rests."));
            if(look.particles){
                form.combo(L("Particle mode"),look.particleMode,{L("Dust"),L("Sparkles"),L("Comets")},0);
                form.combo(L("Direction"),look.particleDirection,{L("Top to bottom"),L("Right to left")},1);
                form.integer(L("Particle count"),look.particleAmount,1,500,120);
                form.slider(L("Particle size"),look.particleSize,.1,8.,"%.2f",1.5);
                form.slider(L("Particle speed"),look.particleSpeed,0.,4.,"%.2f",1.2);
                form.slider(L("Particle opacity"),look.particleOpacity,0.,1.,"%.2f",.5);
                const auto colorRow=form.row(24);
                ui.label(colorRow.takeLeft(form.labelWidth()-4),L("Particle color"),theme.text);
                const auto swatch=colorRow.takeRight(24);
                const auto color=appearanceColor(look.particleColor).value_or(0xffffffu)|0xff000000u;
                ui.textField("particle-color",colorRow.cutLeft(form.labelWidth()).cutRight(28),look.particleColor,
                             "#RRGGBB",true,false,"#FFFFFF");
                const auto pick=ui.behavior(ui.id("particle-swatch"),swatch);
                ui.panel(swatch.centered(18,18),color,pick.hovered?theme.accent:theme.border);
                if(pick.clicked)ui.openPopup("score-particle-color");
                if(ui.beginPopup("score-particle-color",swatch,207,108)){
                    colorPicker(L("Particle color"),color,look.particleColor,"#FFFFFF");
                    ui.endPopup();
                }
            }
        } else {
            form.pushDisabled(busy);
            form.heading(L("Video"));
            if (!scorePreviewMidi_) pluginPitchWarning(form);
            constexpr std::array ratios{16./9., 4./3., 1., 3./4., 9./16.};
            constexpr std::array resolutions{480, 720, 1080};
            const int shortSide = std::min(look.width, look.height);
            const double current = double(look.width) / look.height;
            int ratio = int(ratios.size()), resolution = int(resolutions.size());
            for (int i = 0; i < int(ratios.size()); ++i) if (std::abs(current - ratios[i]) < .006) ratio = i;
            for (int i = 0; i < int(resolutions.size()); ++i) if (shortSide == resolutions[i]) resolution = i;
            const auto resize = [&](double aspect, int side) {
                look.width = aspect < 1 ? side : int(std::lround(side * aspect / 2)) * 2;
                look.height = aspect < 1 ? int(std::lround(side / aspect / 2)) * 2 : side;
            };
            if (form.combo(L("Aspect ratio"), ratio, {"16:9", "4:3", "1:1", "3:4", "9:16", L("Custom")}) && ratio < int(ratios.size())) {
                const double aspect = ratios[ratio];
                resize(aspect, std::min(shortSide, int(3840 / std::max(aspect, 1. / aspect)) & ~1));
            }
            if (form.combo(L("Resolution"), resolution, {"480p", "720p", "1080p", L("Custom")}) && resolution < int(resolutions.size())) {
                const double aspect = ratio < int(ratios.size()) ? ratios[ratio] : current;
                const int side = std::min(resolutions[resolution], int(3840 / std::max(aspect, 1. / aspect)) & ~1);
                resize(aspect, side);
            }
            form.integer(L("Video width"), look.width, 160, 3840);
            form.integer(L("Video height"), look.height, 160, 3840);
            int fps = look.fps == 30 ? 0 : look.fps == 60 ? 1 : 2;
            if (form.combo(L("Frame rate"), fps, {"30 FPS", "60 FPS", L("Custom")}) && fps < 2)
                look.fps = fps == 0 ? 30 : 60;
            form.integer(L("Custom FPS"), look.fps, 15, 60);
            form.combo(L("Quality"), look.quality, {L("Low"), L("Medium"), L("High")});
            form.pushDisabled(!look.fisheye);
            form.checkbox(L("Fisheye acceleration"), look.accelerateFisheye);
            form.popDisabled();
            form.separator();
            form.heading(L("Timing"));
            const double previousIntro = look.intro;
            form.pushDisabled(scorePreviewPlaying_);
            if (form.number(L("Intro"), look.intro, 0., 10., .1, "%.1f", " s") && scorePreviewPosition_ > 0) {
                if (scorePreviewPosition_ >= previousIntro) scorePreviewPosition_ += look.intro - previousIntro;
                else scorePreviewPosition_ = std::min(scorePreviewPosition_, look.intro);
            }
            form.popDisabled();
            if(look.intro!=previousIntro){
                const auto shift=[&](double &value){if(value>0)value=std::max(0.,value+look.intro-previousIntro);};
                shift(look.range.start);shift(look.range.end);
            }
            form.number(L("Intro MIDI fade-in"), look.introFadeSeconds, 0., 10., .1, "%.1f", " s");
            form.checkbox(L("Outro fade-out"), look.outroFade);
            form.pushDisabled(!look.outroFade);
            form.number(L("Outro fade duration"), look.outroFadeSeconds, 0., 30., .1, "%.1f", " s");
            form.popDisabled();
            form.number(L("MIDI offset"), look.offset, -scorePreviewMaxMidiOffset, scorePreviewMaxMidiOffset, .01, "%.2f", " s");
            if (ui.hoverable(form.lastRect())) ui.tooltip(L("Positive values delay the MIDI visuals relative to the audio."));
            if(hasScore){
                form.heading(L("Playback and export range"));
                form.pushDisabled(scorePreviewPlaying_);
                auto crop=look.range.within(duration);
                const bool left=form.number(L("Range start"),crop.start,0.,std::max(0.,crop.end-minRange),.01,"%.3f"," s",0.);
                const bool right=form.number(L("Range end"),crop.end,std::min(duration,crop.start+minRange),duration,.01,"%.3f"," s",duration);
                if(left || right){
                    scorePreviewPosition_=std::clamp(scorePreviewPosition_,crop.start,crop.end);
                    look.range={crop.start,crop.end>=duration?0.:crop.end};
                }
                if(form.button(L("Reset playback range")))look.range={};
                form.popDisabled();
            }
            form.checkbox(L("Export info"), scorePreviewInfo_);
            if (scorePreviewInfo_) {
                form.valueRow(L("Format"), "MP4 · H.264 / AAC");
                form.valueRow(L("Duration"), scoreTime(hasScore ? scorePreviewScene_->exportSeconds(look) : 0.));
            }
            form.popDisabled();
        }
        height = form.used() + 8;
        ui.endScroll();
    }

    ui.panel(strip, theme.panelAlt);
    ui.dl().hline(strip.x, strip.right(), strip.y, theme.border);
    const auto timeline = strip.shrink(14, 0).cutTop(5).takeTop(30);
    const auto seek = timeline.cutTop(13);
    const auto bar = seek.cutTop(4).centered(seek.w, 7);
    ui.dl().fill(bar,theme.scrollTrack);
    if (displayDuration > 0.) {
        const int ticks = displayDuration < 8 ? 2 : timeline.w >= 960 ? 8 : 4;
        for (int tick = 0; tick <= ticks; ++tick) {
            const float x = timeline.x + timeline.w * float(tick) / float(ticks);
            const float left = std::clamp(x - 24.f, timeline.x, timeline.right() - 48.f);
            ui.label({left, timeline.y, 48, 13}, scoreTime(displayDuration * tick / ticks), theme.textDim,
                     theme.smallFont, tick == 0 ? gui::Align::Left : tick == ticks ? gui::Align::Right : gui::Align::Center);
            ui.dl().vline(std::min(x, timeline.right() - 1), seek.y + 1, bar.y, theme.textDim);
        }
    }
    const auto toX=[&](double seconds){return seek.x+seek.w*float(seconds/duration);};
    const auto activeRange=look.range.within(duration);
    const bool canScrub=hasScore && !busy && seek.w>0;
    const auto scrub=ui.behavior(ui.id("score-seek"),{seek.x-6,seek.y,seek.w+12,seek.h},canScrub);
    const auto hit=[&]{
        const float left=toX(activeRange.start),right=toX(activeRange.end);
        const float a=std::abs(ui.mouse().x-left),b=std::abs(ui.mouse().x-right);
        if(std::min(a,b)<=7)return a<=b?ScoreRangeDrag::Start:ScoreRangeDrag::End;
        if(look.range.selected() && ui.mouse().x>left && ui.mouse().x<right &&
           (ui.shift() || ui.mouse().y<seek.y+5))return ScoreRangeDrag::Move;
        return ScoreRangeDrag::None;
    };
    if(scrub.hovered || scrub.held){
        const auto mode=scrub.held?scoreRangeDrag_:hit();
        ui.setCursor(mode==ScoreRangeDrag::None?gui::Cursor::Hand:
                     mode==ScoreRangeDrag::Move?gui::Cursor::Move:gui::Cursor::ResizeH);
        if(!scrub.held)ui.tooltip(L("Drag either end to set the playback and export range. Shift-drag inside to move it. Right-click to reset."));
    }
    if(scrub.rightClicked)look.range={};
    const double mouseTime=duration*std::clamp(double((ui.mouse().x-seek.x)/std::max(1.f,seek.w)),0.,1.);
    if(scrub.pressed){
        scorePreviewResumeAfterScrub_=scorePreviewPlaying_;
        pauseScorePreview();
        scorePreviewScrub_=scorePreviewPosition_;
        scoreRangeDrag_=hit();
        scoreRangeGrab_=mouseTime;
        scoreRangeAnchor_=activeRange;
    }
    if(scorePreviewScrub_ && (scrub.pressed || scrub.held || scrub.released)){
        auto crop=scoreRangeAnchor_.within(duration);
        const double delta=mouseTime-scoreRangeGrab_;
        switch(scoreRangeDrag_){
        case ScoreRangeDrag::Start:
            crop.start=std::clamp(crop.start+delta,0.,std::max(0.,crop.end-minRange));
            scorePreviewScrub_=crop.start;
            break;
        case ScoreRangeDrag::End:
            crop.end=std::clamp(crop.end+delta,std::min(duration,crop.start+minRange),duration);
            scorePreviewScrub_=crop.end;
            break;
        case ScoreRangeDrag::Move:{
            const double shift=std::clamp(delta,-crop.start,duration-crop.end);
            crop.start+=shift;crop.end+=shift;
            scorePreviewScrub_=std::clamp(scorePreviewPosition_+shift,crop.start,crop.end);
            break;
        }
        case ScoreRangeDrag::None:
            scorePreviewScrub_=std::clamp(mouseTime,crop.start,crop.end);
            break;
        }
        if(scoreRangeDrag_!=ScoreRangeDrag::None)
            look.range={crop.start,crop.end>=duration?0.:crop.end};
    }
    if(scorePreviewScrub_ && (scrub.released || ui.focusLost() || !canScrub)){
        const auto crop=look.range.within(duration);
        scorePreviewPosition_=scoreRangeDrag_==ScoreRangeDrag::End?crop.playbackStart(scorePreviewPosition_):*scorePreviewScrub_;
        scorePreviewScrub_.reset();
        scoreRangeDrag_=ScoreRangeDrag::None;
        if(scrub.released && scorePreviewResumeAfterScrub_ && scorePreviewPosition_<crop.end)play(scorePreviewPosition_);
    }
    if(displayDuration>0.){
        const auto crop=look.range.within(duration);
        const float x=bar.x+bar.w*float(std::clamp(displayPosition()/displayDuration,0.,1.));
        const bool showRange=!scorePreviewExporting_ && hasScore;
        const float left=showRange?toX(crop.start):bar.x,right=showRange?toX(crop.end):bar.right();
        if(showRange){
            ui.dl().fill({left,seek.y,right-left,seek.h},gui::withAlpha(theme.accent,.12f));
            ui.dl().hline(left,right,seek.y,gui::withAlpha(theme.accent,.66f));
        }
        if(x>left)ui.dl().fill({left,bar.y,x-left,bar.h},theme.accentDim);
        const float grip=scrub.hovered || scrub.held?5.f:4.f;
        ui.panel({std::round(x)-grip,bar.y-2.f,2*grip,bar.h+4.f},theme.accent,theme.border);
        if(showRange){
            for(const bool start:{true,false}){
                const float at=start?left:right;
                ui.dl().vline(at,seek.y,seek.bottom(),theme.accent,2);
                ui.dl().triangle({at,seek.y},{at+(start?8.f:-8.f),seek.y},{at,seek.y+8},theme.accent);
            }
            if(scoreRangeDrag_!=ScoreRangeDrag::None || (scrub.hovered && look.range.selected())){
                char text[100];
                std::snprintf(text,sizeof(text),"%.3f s   –   %.3f s    (%.3f s)",crop.start,crop.end,crop.length());
                const auto area=timeline.centered(std::min(270.f,timeline.w),21);
                const gui::Rect bubble{area.x,timeline.y-22,area.w,area.h};
                ui.panel(bubble,theme.panelAlt,theme.accent);
                ui.label(bubble,text,theme.text,theme.smallFont,gui::Align::Center);
            }
        }
    }

    const auto transportBar = strip.cutTop(37);
    scoreToolbar(ui, transportBar);
    gui::Row transport(transportBar.shrink(10, 5), 5);
    const auto previewPlay=transport.next(26);
    const auto previewStop=transport.next(25);
    if(guiding("score-transport")){
        if(scorePreviewPlaying_)guide_.armed=true;
        guide_.prompt=guide_.armed?"Click the small square under the picture. It stops the preview and returns to the beginning.":
            "Click the small triangle under the picture to play this preview.";
        guideMark("score-transport",guide_.armed?previewStop:previewPlay);
    }
    if (ui.iconButton("score-play", scorePreviewPlaying_ ? Icon::Pause : Icon::Play, previewPlay,
                      scorePreviewPlaying_, L(scorePreviewPlaying_ ? "Pause" : "Play"), hasScore && !busy)) togglePlayback();
    if (ui.iconButton("score-stop", Icon::Stop, previewStop, false, L("Stop"), hasScore && !busy)) {
        pauseScorePreview();
        scorePreviewPosition_ = look.range.within(duration).start;
        if(guiding("score-transport") && guide_.armed)guide_.observed=true;
    }
    if (ui.iconButton("score-loop", Icon::Loop, transport.next(24), scorePreviewLoop_, L("Loop playback"), !busy))
        scorePreviewLoop_ = !scorePreviewLoop_;
    if (ui.iconButton("score-mute", scorePreviewMuted_ ? Icon::Mute : Icon::Speaker,
                      transport.next(24), scorePreviewMuted_, L("Mute preview playback"), !busy))
        scorePreviewMuted_ = !scorePreviewMuted_;
    const auto clock = transport.next(112);
    constexpr auto timeInput = "##score-time-entry";
    const auto timeId = ui.id(timeInput);
    if (ui.focused() == timeId) {
        const bool clickedAway = (ui.pressed() || ui.pressed(1)) && !clock.contains(ui.mouse());
        if (ui.textField(timeInput, clock, scorePreviewTimeInput_, "0:00", hasScore && !busy, true) &&
            !clickedAway && !ui.focusLost() && !busy) {
            if (const auto seconds = parseScoreTime(scorePreviewTimeInput_)) {
                const bool resume = scorePreviewPlaying_;
                pauseScorePreview();
                scorePreviewError_.clear();
                scorePreviewPosition_ = std::clamp(*seconds,range.start,range.end);
                if (resume && scorePreviewPosition_ < range.end) play(scorePreviewPosition_);
            } else scorePreviewError_ = L("Enter seconds or a time such as 1:30.");
        }
    } else {
        const auto editClock = ui.behavior(ui.id("score-clock"), clock, hasScore && !busy);
        ui.panel(clock, theme.field, editClock.hovered ? theme.fieldFocus : theme.fieldBorder);
        ui.label(clock, scoreTime(displayPosition()) + " / " + scoreTime(displayDuration),
                 theme.fieldText, theme.fontSize, gui::Align::Center);
        if (editClock.hovered) {
            ui.setCursor(gui::Cursor::Text);
            ui.tooltip(L("Click to enter a playback time"));
        }
        if (editClock.clicked) {
            scorePreviewTimeInput_ = scoreTime(scorePreviewPosition_);
            ui.focusSelectAll(timeId);
        }
    }
    if (hasScore) {
        char tempo[26];
        std::snprintf(tempo, sizeof(tempo), "%.1f BPM", scorePreviewScene_->score->bpm);
        ui.label(transport.fromRight(82), tempo, theme.text, theme.smallFont, gui::Align::Right);
        const auto dimensions = std::to_string(look.width) + " × " + std::to_string(look.height);
        ui.label(transport.fromRight(104), dimensions, theme.text, theme.smallFont, gui::Align::Right);
        if(look.range.selected() && !scorePreviewExporting_ && transport.rest().w>176){
            const auto selection=look.range.within(duration);
            char label[80];
            std::snprintf(label,sizeof(label),"[ %.3f  –  %.3f ]   %.3f s",selection.start,selection.end,selection.length());
            ui.label(transport.rest().shrink(5,0),label,theme.accent,theme.smallFont);
        }
    }
    if (refresh) {
        refreshScorePreview();
        ui.requestRedraw();
    }
    const auto statusLine = transport.rest().shrink(8, 0);
    if (!scorePreviewError_.empty()) {
        ui.label(statusLine, scorePreviewError_, theme.text, theme.smallFont);
        if (ui.hoverable(statusLine)) ui.tooltip(scorePreviewError_);
    } else if (!exportMessage_.empty()) {
        const auto ext = exportOutput_.extension();
        if (ext == ".mp4" || ext == ".MP4")
            ui.label(statusLine, L(exportMessage_.c_str()), theme.textDim, theme.smallFont);
    }
    ui.endWindow();
}
}
