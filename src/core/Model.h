// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
namespace cw {
struct Beat {
    std::int64_t numerator = 0, denominator = 1;
    Beat(std::int64_t n = 0, std::int64_t d = 1);
    double value() const {
        return double(numerator) / double(denominator);
    }
    static Beat fromDouble(double x);
    bool operator==(const Beat &) const = default;
};
enum class PitchBinding { AbsoluteHz, RelativeToReference };
struct Ratio {
    std::string numerator, denominator;
    bool operator==(const Ratio &) const = default;
};
struct Pitch {
    PitchBinding binding = PitchBinding::AbsoluteHz;
    double value = 440.0; // Hz for absolute, log2 interval for relative.
    std::optional<Ratio> exactRatio;
    double hz(double referenceHz) const;
    static Pitch relative(double cents);
    bool operator==(const Pitch &) const = default;
};
struct NotePitchPoint {Beat at;double cents=0;bool stepToNext=false;bool operator==(const NotePitchPoint &) const = default;};
struct NoteExpressionPoint {Beat at;double value=0;bool stepToNext=false;bool operator==(const NoteExpressionPoint &) const = default;};
struct Note {
    std::string id;
    Beat start, duration{1};
    Pitch pitch;
    double velocity = .75;
    std::string channelId = "piano";
    double glideCents = 0, glideBeats = 1;
    std::vector<NotePitchPoint> pitchCurve; // Linear cents offsets, relative to note start.
    std::vector<NoteExpressionPoint> pressureCurve,brightnessCurve;
    bool operator==(const Note &) const = default;
};
struct Marker {
    std::string id, type = "section", label;
    Beat at;
    int numerator = 4, denominator = 4;
    std::vector<int> grouping;
    bool operator==(const Marker &) const = default;
};
struct SamplerSettings {
    double rootHz = 440, startSeconds = 0, endSeconds = 0, fineCents = 0;
    double attack = .005, decay = .1, sustain = 1, release = .05;
    bool loop = false, reverse = false;
    int resamplingQuality=0; // 0: legacy linear, 1: libsamplerate band-limited sinc.
    bool operator==(const SamplerSettings &) const = default;
};
void validateSampler(const SamplerSettings &);
struct Channel {
    std::string id = "piano", name = "Upright Piano KW", kind = "sf2",
                asset = "resources/soundfonts/UprightPianoKW-small.sf2";
    int bank = 0, preset = 0, mixer = 1;
    double gain = 1.0, pan = 0.0;
    bool muted = false;
    SamplerSettings sampler;
    std::string pluginState;
    bool solo = false;
    std::vector<int> pluginOutputRoutes; // Empty: legacy sum. Otherwise one route per output bus; -1 disables a bus.
    std::vector<std::uint32_t> pluginOutputIds; // CLAP stable IDs paired with saved routes.
    bool operator==(const Channel &) const = default;
};
struct Pattern {
    std::string id = "pattern-1", name = "Pattern 1";
    std::vector<Note> notes;
    bool operator==(const Pattern &) const = default;
};
struct Clip {
    std::string id = "clip-1", patternId = "pattern-1";
    Beat start, length{8};
    int row = 0;
    bool muted = false;
    // Empty keeps legacy per-note routing. New note parts bind to a stable instrument track.
    std::string channelId;
    Beat sourceOffset, loopLength{4};
    bool repeat = false;
    bool operator==(const Clip &) const = default;
};
struct ClipNote {
    const Note *note;
    double start, end, elapsed;
    unsigned repeatIndex=0;
};
std::vector<ClipNote> clipNotes(const Clip &, const Pattern &);
struct EqBand {
    double hz = 1000, gainDb = 0, q = .707;
    bool operator==(const EqBand &) const = default;
};
struct PluginSlot {
    std::string id, asset, state;
    int index = 0;
    bool enabled = true;
    bool operator==(const PluginSlot &) const = default;
};
struct MixerStrip {
    double gain = 1, pan = 0;
    bool muted = false, solo = false;
    bool eqEnabled = false, compressorEnabled = false;
    bool delayEnabled = false;
    double delayMs = 375, delayFeedback = .3, delayMix = .2;
    std::array<EqBand, 3> eq{{{100, 0, .707}, {1000, 0, .707}, {8000, 0, .707}}};
    double thresholdDb = -18, ratio = 4, attackMs = 10, releaseMs = 150;
    int sidechain = -1;
    bool reverbEnabled=false,limiterEnabled=false;
    double reverbMix=.2,reverbRoomMs=80,reverbRt60=3,reverbPreDelayMs=0;
    double reverbLowCutHz=80,reverbHighCutHz=12000,reverbDamping=2.5,reverbDetune=2,reverbEarly=1.5;
    double limiterCeilingDb=-1,limiterLookaheadMs=5,limiterReleaseMs=100,limiterDriveDb=0;
    std::vector<PluginSlot> effects;
    bool operator==(const MixerStrip &) const = default;
};
void copyBuiltinEffects(const MixerStrip &source,MixerStrip &destination);
struct KeyboardMapping {
    int size = 0, firstKey = 0, lastKey = 127, middleKey = 60, referenceKey = 69;
    double referenceHz = 440;
    int formalOctave = 12;
    std::vector<std::optional<int>> degrees;
    bool operator==(const KeyboardMapping &) const = default;
};
struct TuningScale {
    std::string mode = "edo", name = "12-EDO";
    // Imported interval tokens remain authoritative, preserving exact rational spelling.
    std::vector<std::string> intervals;
    double rootCents = -900; // C4 relative to the project A4 reference.
    std::optional<KeyboardMapping> keyboardMapping;
    bool operator==(const TuningScale &) const = default;
};
TuningScale parseScala(const std::string &text);
KeyboardMapping parseKeyboardMapping(const std::string &text);
void validateKeyboardMapping(const KeyboardMapping &);
std::optional<double> mappedKeyHz(const TuningScale &, int key);
std::vector<std::pair<int, double>> mappedKeyFrequencies(const TuningScale &);
struct Document;
std::string serializeScala(const Document &document);
void importKeyboardMapping(Document &, const std::string &);
TuningScale justScale();
std::vector<double> scaleCents(const TuningScale &scale);
struct AutomationPoint {
    std::string id;
    Beat at;
    double value = 0; // gainDb: [-60,12], pan: [-1,1].
    bool operator==(const AutomationPoint &) const = default;
};
struct AutomationLane {
    std::string id, channelId, parameter = "gainDb"; // Empty targets Master gain; plugin parameters can target stable Channel or PluginSlot ID.
    bool enabled = true, step = false;
    std::vector<AutomationPoint> points;
    bool operator==(const AutomationLane &) const = default;
};
// UI cursor preview in musical beats; not a measurement of post-plugin audio.
double automationValueAtBeat(const AutomationLane &, double beat, double fallback) noexcept;
struct TempoPoint {
    std::string id;
    Beat at;
    double bpm = 120;
    bool linearToNext = false;
    bool operator==(const TempoPoint &) const = default;
};
struct Document {
    double bpm = 120, referenceHz = 440, masterGain = .7;
    int edo = 12;
    TuningScale tuning;
    bool timeSnap = true, pitchSnap = true;
    bool loopRange = false;
    Beat loopStart, loopEnd{8};
    std::vector<Channel> channels{Channel{}};
    std::vector<Pattern> patterns{Pattern{}};
    std::vector<Clip> clips{Clip{}};
    std::vector<Marker> markers;
    std::vector<AutomationLane> automation;
    std::vector<TempoPoint> tempo;
    std::vector<MixerStrip> mixer = std::vector<MixerStrip>(9);
    bool operator==(const Document &) const = default;
};
class TempoMap {
    struct Segment {
        double beat, seconds, bpm, slope = 0;
    };
    std::vector<Segment> segments_{{0, 0, 120}};

  public:
    TempoMap() = default;
    explicit TempoMap(const Document &);
    double secondsAt(double beat) const noexcept;
    double beatAt(double seconds) const noexcept;
    double bpmAt(double beat) const noexcept;
};
std::string newId();
Document demoDocument();
void validate(const Document &);
struct PitchLabel {
    std::string frequency, name;
    double cents = 0;
};
PitchLabel describePitch(double hz, double referenceHz = 440, bool flats = true);
double standardHz(double midi);
struct MeterPosition {
    int numerator = 4, denominator = 4, bar = 1;
    double barStart = 0;
};
MeterPosition meterAt(const Document &, double beat);
TuningScale modeScale(const std::string &, int root);
double tuningSnap(double hz, const Document &document);
std::vector<double> tuningGrid(const Document &, double lowHz, double highHz);
double edoSnap(double hz, int divisions, double rootHz);
double hzToCents(double hz, double referenceHz);
class History {
    std::vector<Document> undo_, redo_;
    bool lastUndo_=false;

  public:
    void commit(const Document &before, const Document &after);
    void commit(Document &&before, const Document &after);
    bool undo(Document &);
    bool redo(Document &);
    bool preserveSourceBoundary(const Document &current,const Channel &before,const Channel &after,const std::string &state);
};
} // namespace cw
