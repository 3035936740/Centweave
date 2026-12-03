// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/SpectralMask.h"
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
struct NoteKeyRelease {
    Beat at,startAnchor;
    std::uint64_t order=0;
    unsigned velocity=0;
    bool zeroVelocityNoteOn=false;
    std::optional<Beat> logicalEndAnchor; // Original pedal-extended endpoint; edits invalidate physical scheduling.
    bool operator==(const NoteKeyRelease &) const=default;
};
struct Note {
    std::string id;
    Beat start, duration{1};
    Pitch pitch;
    double velocity = .75;
    std::string channelId = "piano";
    double glideCents = 0, glideBeats = 1;
    std::vector<NotePitchPoint> pitchCurve; // Linear cents offsets, relative to note start.
    std::vector<NoteExpressionPoint> pressureCurve,brightnessCurve;
    unsigned midiChannel=0; // Original input channel; continuous pitch remains authoritative.
    std::uint64_t midiOrder=0;Beat midiOrderAt;std::string midiCaptureId; // Shared capture identity; input edges have independent time anchors.
    double sampleOffsetSeconds=0; // Physical source offset at note onset; does not age its envelope.
    std::uint64_t midiOffOrder=0;Beat midiOffOrderAt; // Direct input release order, active only at its original note endpoint.
    std::optional<NoteKeyRelease> midiKeyRelease; // Physical input edge, independent of the pedal-extended visible duration.
    bool mpeMember=false; // The source channel belonged to an MPE zone at Note On.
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
    bool tempoSync=false;
    double sourceBpm=120;
    unsigned tempoVoices=8; // Preallocated spectral processors, used only in tempo mode.
    bool operator==(const SamplerSettings &) const = default;
};
void validateSampler(const SamplerSettings &);
// Non-destructive alternatives in one continuous recording asset.
struct AudioTakeRegion {
    std::string id;
    std::uint64_t firstFrame=0,frames=0,pass=0;
    Beat offset,length;
    bool operator==(const AudioTakeRegion &) const=default;
};
struct RecordedAudioTakes {
    std::string id,patternId,noteId;
    unsigned rate=0,selected=0;
    std::uint64_t sourceFrames=0;
    Beat at,length;
    std::vector<AudioTakeRegion> regions;
    bool operator==(const RecordedAudioTakes &) const=default;
};
void validateRecordedAudioTakes(const RecordedAudioTakes &);
struct Vst3OutputIdentity {
    std::string name;
    std::uint32_t channels=0;
    bool main=false;
    auto operator<=>(const Vst3OutputIdentity &) const=default;
};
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
    std::optional<RecordedAudioTakes> recordedTakes;
    std::vector<Vst3OutputIdentity> vst3OutputIdentities; // Optional names, widths and roles paired with saved routes.
    bool operator==(const Channel &) const = default;
};
enum class MidiControlKind : std::uint8_t {Controller,ProgramChange};
struct MidiControlCommand {
    unsigned controller=0,value=0;MidiControlKind kind=MidiControlKind::Controller;
    bool operator==(const MidiControlCommand &) const=default;
};
struct MidiControlEvent {
    std::string id;
    Beat at;
    std::string channelId;
    unsigned midiChannel=0,controller=0,value=0;
    bool consumed=false; // Already translated into note lifetime/pitch/expression.
    MidiControlKind kind=MidiControlKind::Controller; // Program uses controller as its zero-based number, value=0.
    std::uint64_t order=0;Beat orderAt;
    bool operator==(const MidiControlEvent &) const = default;
};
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
struct PatternPitchGrid {
    TuningScale scale;
    int edo = 12;
    bool operator==(const PatternPitchGrid &) const = default;
};
struct Pattern {
    std::string id = "pattern-1", name = "Pattern 1";
    std::vector<Note> notes;
    std::vector<MidiControlEvent> midiControls;
    std::string midiCaptureId;
    struct SysExEvent {
        std::string id;
        Beat at;
        std::string channelId;
        std::vector<std::uint8_t> bytes;
        std::uint64_t order=0;
        Beat orderAt;
        bool operator==(const SysExEvent &) const=default;
    };
    std::vector<SysExEvent> midiSysEx;
    // Note-free input state at the start of a take. Sequence order is
    // authoritative: a Program may reset parameters set before it.
    struct PluginInputControl {
        enum class Kind : std::uint8_t {Controller,Program,Parameter};
        Kind kind=Kind::Controller;
        unsigned channel=0;
        std::uint32_t number=0;
        double value=0;
        bool operator==(const PluginInputControl &) const=default;
    };
    struct PluginInputState {
        std::string channelId,sourceKind,sourceAsset;
        int sourceIndex=0;
        std::string origin;
        std::vector<PluginInputControl> controls;
        bool operator==(const PluginInputState &) const=default;
    };
    std::vector<PluginInputState> pluginInputStates;
    // Independent, stepped master component for one logical input channel.
    // Zone capture projects a manager change onto its affected member lanes;
    // note pitch curves contain the member component only in such projects.
    struct MasterPitchEvent {
        std::string id;
        Beat at;
        std::string channelId;
        unsigned midiChannel=0;
        double cents=0;
        bool operator==(const MasterPitchEvent &) const=default;
    };
    std::vector<MasterPitchEvent> masterPitch;
    // Independent stepped manager expression. With this data, note curves
    // retain the member component; consumers must combine only at the receiver.
    struct MasterExpressionEvent {
        std::string id;
        Beat at;
        std::string channelId;
        unsigned midiChannel=0;
        double value=0;
        bool brightness=false;
        bool operator==(const MasterExpressionEvent &) const=default;
    };
    std::vector<MasterExpressionEvent> masterExpression;
    std::optional<PatternPitchGrid> pitchGrid;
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
unsigned clipCycleCount(const Clip &);
std::vector<ClipNote> clipNotes(const Clip &, const Pattern &);
struct EqBand {
    double hz = 1000, gainDb = 0, q = .707;
    bool operator==(const EqBand &) const = default;
};
struct PluginInputRoute {
    std::uint32_t input=1;int source=1;bool stableId=false;
    bool operator==(const PluginInputRoute &) const = default;
};
struct PluginSlot {
    std::string id, asset, state;
    int index = 0;
    bool enabled = true;
    std::vector<PluginInputRoute> inputRoutes;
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
TuningScale parseScala(const std::string &text);
KeyboardMapping parseKeyboardMapping(const std::string &text);
void validateKeyboardMapping(const KeyboardMapping &);
std::optional<double> mappedKeyHz(const TuningScale &, int key);
std::vector<std::pair<int, double>> mappedKeyFrequencies(const TuningScale &);
struct Document;
std::string serializeScala(const Document &document);
std::string serializeScala(const TuningScale &, int edo);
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
struct CompTake {
    std::string id,name,asset;
    unsigned rate=48000;std::uint64_t firstFrame=0,frames=0;
    double timelineSeconds=0; // Alignment relative to the comp start, for take-lane selection.
    bool operator==(const CompTake &) const=default;
};
struct CompSection {
    std::string id,takeId;
    std::uint64_t first=0,end=0,source=0; // Output-rate frames; source relative to the allowed take range.
    double gain=1;
    bool operator==(const CompSection &) const=default;
};
struct AudioComp {
    std::string id,name,channelId,patternId,noteId;
    Beat at;unsigned rate=48000;std::uint64_t frames=0;
    double fadeMs=5;bool equalPower=false,fadeEdges=true,muteOriginals=true;
    std::vector<CompTake> takes;std::vector<CompSection> sections;
    std::vector<std::string> muteChannels;
    bool operator==(const AudioComp &) const=default;
};
std::uint64_t compTakeFrames(const CompTake &,unsigned outputRate);
void validateAudioComp(const AudioComp &);
struct Document {
    double bpm = 120, referenceHz = 440, masterGain = .7;
    int edo = 12;
    TuningScale tuning;
    bool timeSnap = true, pitchSnap = false;
    bool loopRange = false;
    Beat loopStart, loopEnd{8};
    std::vector<Channel> channels{Channel{}};
    std::vector<Pattern> patterns{Pattern{}};
    std::vector<Clip> clips{Clip{}};
    std::vector<Marker> markers;
    std::vector<AutomationLane> automation;
    std::vector<TempoPoint> tempo;
    std::vector<AudioComp> audioComps;
    std::vector<MixerStrip> mixer = std::vector<MixerStrip>(9);
    std::vector<SpectralMaskEdit> spectralMasks;
    bool operator==(const Document &) const = default;
};
class TempoMap {
    struct Segment {
        double beat, seconds, bpm, slope = 0;
        bool operator==(const Segment &) const = default;
    };
    std::vector<Segment> segments_{{0, 0, 120}};

  public:
    TempoMap() = default;
    explicit TempoMap(const Document &);
    double secondsAt(double beat) const noexcept;
    double beatAt(double seconds) const noexcept;
    double bpmAt(double beat) const noexcept;
    std::optional<double> firstDifferentBeat(const TempoMap &other) const noexcept;
    bool operator==(const TempoMap &) const = default;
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
double tuningSnap(double hz, const Document &, const PatternPitchGrid * = nullptr);
std::vector<double> tuningGrid(const Document &, double lowHz, double highHz,
                               const PatternPitchGrid * = nullptr);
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
