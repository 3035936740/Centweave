// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "gui/Canvas.h"
#include "core/KeyboardLayout.h"
#include "analysis/MicrotonalChords.h"
#include "project/Export.h"
#include <array>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace cw {
class KeyboardRows;
inline constexpr double scorePreviewAudioTail = 1.25;
inline constexpr double scorePreviewAudioFadeIn = .45;
inline constexpr double scorePreviewMaxMidiOffset = 10.;
inline constexpr float scorePreviewAudioProgressShare = .12f;
enum ScorePreviewPitchLabels { NoPitchLabels, MicrotoneLabels, AllPitchLabels };
enum ScoreChordMode { TraditionalChordMode, PitchCollectionMode, MicrotonalChordMode };
enum ScorePitchCollectionFormat { CollectionFrequency, CollectionNoteCents, CollectionScaleDegree };
inline constexpr int scorePreviewNoMarker = 2;
inline constexpr int scorePreviewHitParticles = 2;
inline constexpr int scorePreviewConfetti = 8;
inline constexpr std::array scorePreviewMarkers{
    "Diamond", "Heart", "None", "Circle", "Square", "Triangle", "Five-point star", "Plus sign",
    "Diagonal cross", "Hexagon", "Crescent", "Arrow", "Lightning bolt", "Leaf", "Droplet",
    "Eighth note", "Shield", "Hourglass", "Infinity"};
inline constexpr std::array scorePreviewHitEffects{
    "Ring", "Glow", "Hit particles", "Double wave", "Starburst", "Square pulse", "Cross flash",
    "Light beam", "Confetti", "Orbit", "Petals", "Comet", "Scan brackets", "None"};
inline constexpr int scorePreviewNoHitEffect = int(scorePreviewHitEffects.size()) - 1;
inline constexpr std::array<std::pair<const char *, gui::Rgba>, 10> scorePreviewGrades{{
    {"None", 0}, {"Warm", 0xfffbb77c}, {"Cool", 0xffa591ff}, {"Monochrome", 0xffd6dce8},
    {"Rose tint", 0xfff084ad}, {"Mint tint", 0xff72e8b0}, {"Ocean tint", 0xff51bbee},
    {"Amber tint", 0xfff8c465}, {"Violet tint", 0xffc98bfd}, {"Copper tint", 0xffdb7950}
}};
inline constexpr std::array<std::pair<const char *, gui::Rgba>, 8> scorePreviewBloomColors{{
    {"Follow note color", 0}, {"Pearl white", 0xfff7f4ff}, {"Rose tint", 0xffff73b2},
    {"Mint tint", 0xff77ffbe}, {"Ocean tint", 0xff51cfff}, {"Amber tint", 0xffffc456},
    {"Violet tint", 0xffc384ff}, {"Copper tint", 0xffff8755}
}};
struct ScorePreviewInstrument {
    bool visible = true;
    std::string color;
};
struct ScorePianoEffects {
    bool enabled=true, highlights=true, sparks=true;
    int color=0, rail=2; // Off, steady, key accents on a straight line
    double relief=100, travel=75, light=80, vignette=40;
    double density=48, lifetime=.85, height=20, size=1.1;
};
struct ScorePreviewKeyboard {
    gui::Rgba white = 0xfff5f7fb, black = 0xff090c14, whiteDown = 0xfff7b05c, blackDown = 0xffc47a2c;
    gui::Rgba edge = 0xff969ea3;
};
// Presentation seconds, including the silent intro. A zero right edge follows
// the end of the source if the intro, track selection or soundtrack changes.
struct ScorePreviewRange {
    double start=0.,end=0.;
    double length() const {return end-start;}
    bool selected() const {return start>0. || end>0.;}
    ScorePreviewRange within(double duration) const {
        const double right=end>0.?std::min(end,duration):duration;
        return start>=0. && start<right?ScorePreviewRange{start,right}:ScorePreviewRange{0.,duration};
    }
    double playbackStart(double seconds) const {
        return seconds>=start && seconds<end?seconds:start;
    }
};
struct ScorePreviewSettings {
    ScorePreviewRange range;
    TonnetzView tonnetz;
    int width = 1440, height = 1080, fps = 30;
    int style = 1, palette = 0, colors = 0, preset = 0;
    int marker = scorePreviewNoMarker, line = 0, ripple = scorePreviewNoHitEffect, animation = 0, grade = 0;
    int bloomColor = 0;
    int titlePosition = 3, titleSize = 42, titleFont = 0, titleAnimation = 0;
    int chordPosition = 0, chordSize = 40, chordFont = 0;
    int chordMode = TraditionalChordMode;
    int pitchCollectionFormat = CollectionFrequency;
    int chordNamingEdo = 0; // Automatic or a preferred vocabulary for ambiguous identities.
    double chordTolerance = defaultChordToleranceCents; // Maximum residual per matched role, in cents.
    int quality = 2;
    static constexpr double defaultNoteWidth = 200.;
    double spanSeconds = 7, noteWidth = defaultNoteWidth, keyboardHeight = 11, depth = 0;
    double noteRelief = 100;
    double pitchZoom = 1;
    double horizontalStrike = 46, verticalStrike = 88, intro = 2, offset = 0;
    double introFadeSeconds = 0, outroFadeSeconds = 8, titleAnimationSeconds = 1.5;
    std::string title, titleColor = "#F4F7FF", background = "#000000", accent = "#70DCCE";
    std::shared_ptr<const gui::Texture> backdrop;
    ScorePreviewKeyboard keys;
    ScorePianoEffects piano;
    bool customKeyboardEdo = false, showKeyNames = false;
    int keyboardEdo = 12;
    std::optional<PatternPitchGrid> rollEdo;
    std::optional<KeyboardOrigin> rollOrigin,customOrigin;
    std::optional<KeyboardOrigin> previewOrigin() const {
        return customKeyboardEdo && customOrigin?customOrigin:rollOrigin;
    }
    KeyboardLayout keyboardLayout;
    PitchNotation keyboardNotation = PitchNotation::Automatic;
    PatternPitchGrid previewGrid(const Document &score) const {
        if(customKeyboardEdo)return previewOrigin().value_or(KeyboardOrigin{}).grid(std::clamp(keyboardEdo,1,maxTuningDegrees));
        if(rollEdo)return *rollEdo;
        if(score.tuning.mode=="edo" && score.tuning.equalPeriod.empty() && !score.tuning.keyboardMapping)
            return {score.tuning,score.edo};
        return {};
    }
    std::array<std::string, 8> customColors;
    std::vector<std::string> patternOrder;
    std::unordered_map<std::string, std::vector<std::string>> instrumentOrder;
    int pitchLabels = NoPitchLabels;
    bool flatPitchNames = false;
    bool keyboard = false, rounded = false, playhead = true, showTitle = false;
    bool bloom = false, transition = false, volumeFadeIn = false, outroFade = true, shake = false, fisheye = false;
    bool noteSink = false, highlightPlayingNotes = true, dimPlayedNotes = false;
    bool particles = false, accelerateFisheye = true;
    bool showsKeyboard() const {return keyboard && !fisheye && !tonnetz.enabled;}
    int distortion=0; // Pincushion, Barrel
    double lensStrength=.35;
    int particleMode=0,particleDirection=1,particleAmount=120;
    double particleSize=1.5,particleSpeed=1.2,particleOpacity=.5;
    std::string particleColor="#FFFFFF";
    std::unordered_map<std::string, std::unordered_map<std::string, ScorePreviewInstrument>> instruments;
    std::unordered_set<std::string> mutedInstruments, soloInstruments;
    std::unordered_map<std::string, std::unordered_set<std::string>> chordTracks;
    std::string chordColor = "#F4F7FF";
    bool showChords = false;
    double outroFadeLength(double contentSeconds) const {
        return outroFade ? std::min(outroFadeSeconds, contentSeconds) : 0.;
    }
};

struct ScorePreviewSoundtrack {
    explicit ScorePreviewSoundtrack(const std::filesystem::path &source);
    ~ScorePreviewSoundtrack();
    ScorePreviewSoundtrack(const ScorePreviewSoundtrack &) = delete;
    ScorePreviewSoundtrack &operator=(const ScorePreviewSoundtrack &) = delete;
    const std::filesystem::path source, wave;
    double seconds = 0;
    Document playbackDocument(double length) const;
};

struct TonnetzSources;
struct ScorePreviewScene {
    struct NoteBar {
        double start, end, midi;
        std::uint32_t rgb;
        std::size_t group;
        bool chordTemperament;
        // std::size_t chordTuning; // Tuning caption in the chord overlay.
        const Note *source; // Owned by the scene's immutable score.
        double originBeat;
        std::size_t bendLane, tuningLane;
        std::uint64_t occurrence;
    };
    struct GroupNote {
        std::size_t index;
        double maxEnd;
    };
    struct GroupSource {
        std::size_t pattern, channel;
    };
    std::shared_ptr<const Document> score;
    std::shared_ptr<const ScorePreviewSoundtrack> soundtrack;
    std::vector<std::vector<std::size_t>> patternInstruments;
    std::vector<std::unordered_map<std::size_t, std::size_t>> instrumentNumbers;
    std::vector<std::unordered_map<std::size_t, std::size_t>> instrumentGroups;
    std::vector<std::vector<GroupNote>> groupNotes;
    std::vector<GroupSource> groupSources;
    // std::vector<std::string> chordTunings;
    // std::size_t defaultChordTuning = 0;
    struct TuningLane {
        std::size_t initial;
        std::vector<std::pair<double,std::size_t>> changes; // Pattern-local beats, same clock as master pitch.
    };
    std::vector<ChordTuning> microTunings;
    std::vector<int> tonnetzDivisions; // Exact octave grids, parallel to microTunings.
    std::vector<TuningLane> tuningLanes;
    std::vector<std::vector<const Pattern::MasterPitchEvent *>> bendLanes{{}};
    TempoMap tempo;
    std::vector<NoteBar> notes;
    std::vector<double> maxEnds;
    double duration = 0;
    int lowKey = 48, highKey = 72;
    double contentSeconds(double midiOffset = 0.) const {
        if (soundtrack) return std::max(soundtrack->seconds, duration > 0 ? duration + midiOffset : 0.);
        return duration > 0 ? duration + scorePreviewAudioTail : 0.;
    }
    double fullExportSeconds(const ScorePreviewSettings &look) const {
        return look.intro + contentSeconds(look.offset) + (soundtrack ? 0. : std::max(0., look.offset));
    }
    ScorePreviewRange exportRange(const ScorePreviewSettings &look) const {
        // A selection follows the time bar, even with a delayed MIDI overlay.
        // Whole-song exports retain the original extra tail for delayed notes.
        if(look.range.selected())return look.range.within(look.intro+contentSeconds(look.offset));
        return {0.,fullExportSeconds(look)};
    }
    // A negative value keeps the normal end of the mix and its release.
    double audioExportEndBeat(const ScorePreviewSettings &look) const;
    double exportSeconds(const ScorePreviewSettings &look) const {
        return exportRange(look).length();
    }
};

struct ScorePreviewLens;
gui::Vec2 scoreLensSource(gui::Vec2,gui::Rect,const ScorePreviewSettings &);
struct TonnetzGrid;
struct ScorePreviewLayers {
    mutable std::shared_ptr<const TonnetzGrid> tonnetzGrid;
    mutable std::shared_ptr<const TonnetzSources> tonnetzSources;
    mutable std::shared_ptr<ScorePreviewLens> lens;
    // Each preview or export builds its own lazy notation cache.
    mutable std::shared_ptr<KeyboardRows> keyboardRows;
    struct Style {
        gui::Rgba color = 0;
        float distance = 0;
        bool useNoteColor = false;
    };
    std::vector<Style> groups;
    std::vector<std::size_t> frontToBack;
    float farthestDistance = 1;
};

std::array<gui::Rgba, 8> scorePreviewPalette(const ScorePreviewSettings &);
std::span<const char *const> scorePreviewPresetNames();
gui::Rgba scorePreviewInstrumentColor(std::size_t index, const ScorePreviewSettings &, std::string_view overrideColor = {});
std::vector<std::size_t> scorePreviewPatternOrder(const ScorePreviewScene &, const ScorePreviewSettings &);
std::vector<std::size_t> scorePreviewInstrumentOrder(const ScorePreviewScene &, const ScorePreviewSettings &, std::size_t pattern);
std::string scorePreviewInstrumentName(const ScorePreviewScene &, std::size_t pattern, std::size_t channel);
void applyScorePreviewPreset(ScorePreviewSettings &);
std::shared_ptr<const gui::Texture> readScorePreviewBackdrop(const std::filesystem::path &);
Document readScorePreviewMidi(const std::filesystem::path &file,bool foldInitialBend=true);
std::shared_ptr<const ScorePreviewScene> makeScorePreview(Document, const std::unordered_set<std::string> &excluded,
    const ScorePreviewSettings &, std::shared_ptr<const ScorePreviewSoundtrack> soundtrack = {});
ScorePreviewLayers prepareScorePreviewLayers(const ScorePreviewScene &, const ScorePreviewSettings &);
struct ScoreChordCache {
    std::vector<ChordVoice> voices;
    MicroChordResult result;
    bool flats = false;
    int namingEdo = 0;
    double tolerance = -1.;
};
void drawScorePreview(gui::DrawList &, gui::Font &, gui::Rect, const ScorePreviewScene &, const ScorePreviewLayers &,
                      const ScorePreviewSettings &, double seconds, gui::Font *titleFont = nullptr,
                      gui::Vec2 viewPan = {}, double midiOffset = 0.,
                      gui::Font *chordFont = nullptr, ScoreChordCache *chordCache = nullptr,
                      const ChordAnnotations *annotations = nullptr);
struct ScorePreviewExportPlayback {
    std::atomic<double> position{0.}, duration{0.};
};
void exportScorePreview(const ScorePreviewScene &, const ScorePreviewSettings &,
                        const std::filesystem::path &base, const std::filesystem::path &output,
                        const std::atomic<bool> &cancel, std::atomic<float> &progress,
                        ScorePreviewExportPlayback &, ExportOptions, const ChordAnnotations *annotations = nullptr);
}
