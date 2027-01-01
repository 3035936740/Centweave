// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/SpectralMask.h"
#include "core/PluginFormat.h"
#include "core/EqAutomationTarget.h"
#include "analysis/ChordNotation.h"
#include "core/Sf2ToneSettings.h"
#include "core/KeyboardLayout.h"
#include "core/TuningRatio.h"
#include "core/IntervalTypes.h"
#include "core/FjsTypes.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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
enum class AutomationShape : unsigned {
    Inherit, Hold, Linear, Smooth, EaseIn, EaseOut, EaseInStrong, EaseOutStrong,
    EaseInOut, EaseOutIn, HalfSine, Stairs, SmoothStairs, Pulse, Wave
};
struct NoteSlide {
    std::string target; // An empty target is the editable starting node.
    AutomationShape shape = AutomationShape::Smooth;
    bool operator==(const NoteSlide &) const = default;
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
struct PitchLinkInterval {
    // Factors are directed. A factor below unity lowers the target pitch.
    // Keeping factors separately preserves exact products beyond uint64_t.
    std::vector<TuningRatio> factors;
    double cents=0.;
    bool downAtUnison=false;
    bool operator==(const PitchLinkInterval &) const = default;
};
struct PitchLinkEndpoints {
    bool sourceTail=false, targetTail=false;
    bool operator==(const PitchLinkEndpoints &) const = default;
};
struct PitchLink {
    std::string source; // The containing note is the target.
    PitchLinkInterval interval;
    PitchLinkEndpoints endpoints;
    std::optional<std::uint32_t> arrowColor; // RGB, empty follows the theme.
    std::optional<NominalLink> nominal;
    bool operator==(const PitchLink &) const = default;
};
// AJI is a non-destructive performance layer. Positions are local to the
// owning note. Sources describe the analysis, never manual graph edges.
struct AdaptiveRelation {
    Beat at;
    std::string source;
    PitchLinkInterval interval;
    unsigned sources=0;
    bool anchor=false, common=false, unresolved=false, compensated=false;
    PitchLinkInterval comma, accumulated;
    bool operator==(const AdaptiveRelation &) const=default;
};
struct AdaptiveTuning {
    bool enabled=true, locked=false, manualReference=false;
    std::vector<NotePitchPoint> offsets;
    std::vector<AdaptiveRelation> relations;
    std::vector<std::string> ignored;
    // Present only after an explicit ratio write. Keep the binding and any exact source intact.
    std::optional<Pitch> originalPitch;
    // Identical settings (including the actual recent ratios) are shared.
    std::shared_ptr<const std::string> recipe;
    bool operator==(const AdaptiveTuning &other) const {
        return enabled==other.enabled && locked==other.locked && manualReference==other.manualReference &&
            offsets==other.offsets && relations==other.relations && ignored==other.ignored &&
            originalPitch==other.originalPitch &&
            (recipe==other.recipe || (recipe && other.recipe && *recipe==*other.recipe));
    }
};
struct AdaptiveLayer {
    std::shared_ptr<const AdaptiveTuning> data;
    explicit operator bool() const {return bool(data);}
    const AdaptiveTuning *operator->() const {return data.get();}
    bool operator==(const AdaptiveLayer &other) const {
        return data==other.data || (data && other.data && *data==*other.data);
    }
};
struct Note {
    static constexpr unsigned colorCount = 16;
    static constexpr double velocityPlaybackGain = 4.;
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
    unsigned noteColor = 0; // 0 uses the editor theme, 1–16 select a palette swatch.
    bool muted = false;
    std::vector<NoteExpressionPoint> volumeCurve;
    double pan = 0; // -1 left, 0 original stereo balance, +1 right.
    std::optional<NoteSlide> slide;
    std::string diagramParent; // Note ID for explicitly linked chord-diagram tones.
    std::optional<int> diagramInterval; // Signed Nafchanaphata dimension on the edge to that parent.
    std::string diagramRatio; // Reduced child/parent frequency ratio for an explicitly authored interval.
    std::vector<PitchLink> pitchLinks;
    bool pitchLinkAnchor=false;
    AdaptiveLayer adaptive;
    FjsOrigin fjsOrigin; // Not the audio solver's anchor. Travels with this note's ID.
    bool operator==(const Note &) const = default;
};
struct SampleProcessing {
    bool removeDc=false, normalize=false, invertPolarity=false, swapStereo=false;
    bool operator==(const SampleProcessing &) const = default;
};
struct SamplerSettings {
    double rootHz = 440, startSeconds = 0, endSeconds = 0, fineCents = 0;
    double attack = .005, decay = .1, sustain = 1, release = .05;
    bool loop = false, reverse = false;
    int resamplingQuality=0; // 0: legacy linear, 1: libsamplerate band-limited sinc.
    bool tempoSync=false;
    double sourceBpm=120;
    unsigned tempoVoices=8; // Preallocated spectral processors, used only in tempo mode.
    static constexpr double minPlaybackRate=.0625, maxPlaybackRate=16.;
    double playbackRate=1.;
    SampleProcessing processing;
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
struct InstrumentKeyLabel {
    std::string name;
    bool hidePitchName = false;
    bool operator==(const InstrumentKeyLabel &) const = default;
};
using TunedKeyLabels = std::map<std::int64_t, InstrumentKeyLabel>;
// One millionth of a cent relative to the project's reference A.
inline constexpr std::int64_t maxTunedKeyLabelPitch = 50000LL * 1000000;
std::int64_t tunedKeyLabelPitch(double hz, double referenceHz);
bool validInstrumentKeyLabel(const InstrumentKeyLabel &label) noexcept;
struct Channel {
    static constexpr auto defaultPianoName = "FM Electric Piano";
    static constexpr auto defaultPianoAsset = "resources/soundfonts/FM-Electric-Piano.sf2";
    std::string id = "piano", name = "Upright Piano KW", kind = "sf2",
                asset = "resources/soundfonts/UprightPianoKW-small.sf2";
    static constexpr int defaultMixer = 1;
    int bank = 0, preset = 0, mixer = defaultMixer;
    double gain = 1.0, pan = 0.0;
    bool muted = false;
    SamplerSettings sampler;
    std::string pluginState;
    bool solo = false;
    std::vector<int> pluginOutputRoutes; // Empty: legacy sum. Otherwise one route per output bus; -1 disables a bus.
    std::vector<std::uint32_t> pluginOutputIds; // CLAP stable IDs paired with saved routes.
    std::optional<RecordedAudioTakes> recordedTakes;
    std::vector<Vst3OutputIdentity> vst3OutputIdentities; // Optional names, widths and roles paired with saved routes.
    static constexpr unsigned arrangementColorCount = 10;
    unsigned arrangementColor = 0; // Zero uses the theme's automatic track color.
    Sf2ToneSettings sf2Tone;
    std::string rackGroup;
    static constexpr int firstRollKey = 12, lastRollKey = 143;
    static constexpr std::size_t maxKeyLabelBytes = 256;
    std::map<int, InstrumentKeyLabel> keyLabels;
    TunedKeyLabels tunedKeyLabels;
    // Existing projects and manually chosen routes remain opt-out.
    bool autoPluginPitch = false;
    static bool validKeyLabel(std::string_view label) noexcept;
    bool operator==(const Channel &) const = default;
};
enum class MidiControlKind : std::uint8_t {Controller,ProgramChange};
inline bool isGmDrumKit(const Channel &channel) {
    return channel.kind=="sf2" && channel.bank==128;
}
inline bool isPercussion(const Channel &channel) {
    return channel.kind=="drumpad" || isGmDrumKit(channel);
}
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
inline constexpr int maxTuningDegrees = 8192;
enum class ScaleStructure { Periodic, Aperiodic, Finite };
struct TuningScale {
    std::string mode = "edo", name = "12-EDO";
    // Imported interval tokens remain authoritative, preserving exact rational spelling.
    std::vector<std::string> intervals;
    double rootCents = -900; // C4 relative to the project A4 reference.
    std::optional<KeyboardMapping> keyboardMapping;
    bool equalRows = false;
    // Editing a prime limit is reversible, including after reopening an imported scale.
    std::vector<std::string> originalRatioIntervals;
    int selectedPrimeLimit = 0;
    // Equal divisions only. Empty keeps legacy 2/1. Fixed scales use intervals.back().
    std::string equalPeriod;
    // Non-repeating sets include both endpoints. IDs include the implicit unison.
    ScaleStructure structure = ScaleStructure::Periodic;
    std::vector<int> pitchIds;
    bool partialIds = false;
    bool periodic() const { return structure==ScaleStructure::Periodic; }
    bool operator==(const TuningScale &) const = default;
};
// The repeat interval is also the equave. Physical octaves remain 1200 cents.
struct ScalePeriod {
    std::string token; // Exact Scala ratio or a decimal cent value
    double cents;
};
ScalePeriod parseScalePeriod(std::string_view input);
ScalePeriod scalePeriod(const TuningScale &);
TuningScale withScalePeriod(const TuningScale &, std::string_view input);
std::string equalDivisionName(const TuningScale &, int divisions);
std::vector<double> scaleCents(const TuningScale &, int divisions);
struct PatternPitchGrid {
    TuningScale scale;
    int edo = 12;
    bool allowMarkerSnap = false;
    bool operator==(const PatternPitchGrid &) const = default;
};
// Keep the written tonic separate from its sounding pitch. With a large
// cents offset, rounding the frequency can change the letter or even octave.
struct KeyboardOrigin {
    int note=0,octave=4;
    double offsetCents=0;
    bool operator==(const KeyboardOrigin &) const = default;
    bool valid() const {
        return note>=0 && note<12 && octave>=0 && octave<=10 && offsetCents>=-100. && offsetCents<=100.;
    }
    int tonic() const {return 12*(octave+1)+note;}
    PatternPitchGrid grid(int edo) const {
        PatternPitchGrid result;
        result.edo=edo;
        result.scale.rootCents=100.*(tonic()-69)+offsetCents;
        return result;
    }
};
// An imported part may have measured pitches without evidence for a fixed tuning.
struct MidiTuningEstimate {
    std::optional<PatternPitchGrid> grid;
    bool operator==(const MidiTuningEstimate &) const = default;
};
struct ScaleDegreeAppearance {
    std::string degreeName, noteName, background, noteColor;
    bool operator==(const ScaleDegreeAppearance &) const = default;
};
struct ScaleAppearance {
    bool frameworkBackground = false, frameworkDegrees = false, frameworkNotes = false;
    std::map<int, ScaleDegreeAppearance> degrees;
    bool backgroundEnabled = true, degreesEnabled = true, noteColorsEnabled = true;
    static constexpr int firstOctave = 0, lastOctave = 10;
    std::map<int, std::string> octaveLabels;
    std::string wart;
    std::string wartBasis;
    std::vector<int> basisWarts;
    bool operator==(const ScaleAppearance &) const = default;
};
// MSVC map moves may allocate. Keep document swap noexcept for mixer rollback
// and share immutable appearance data between edit-history snapshots.
class StoredScaleAppearance {
    std::shared_ptr<const ScaleAppearance> data_;
public:
    const ScaleAppearance &get() const {
        static const ScaleAppearance empty;
        return data_?*data_:empty;
    }
    void set(ScaleAppearance value) {
        data_=value==ScaleAppearance{}?nullptr:std::make_shared<const ScaleAppearance>(std::move(value));
    }
    bool operator==(const StoredScaleAppearance &other) const {
        return data_==other.data_ || get()==other.get();
    }
};
struct ScaleBuildSource {
    std::string method, preset;
    std::vector<std::string> inputs;
    bool usePresetRoot=false;
    bool operator==(const ScaleBuildSource &) const = default;
};
struct Marker {
    static constexpr int maxMeterNumerator = 32, maxMeterDenominator = 64;
    std::string id, type = "section", label;
    Beat at;
    int numerator = 4, denominator = 4;
    std::vector<int> grouping;
    // A pattern-local marker also identifies its instrument track.
    std::string patternId, channelId;
    std::string scaleId;
    int scaleRoot = 0;
    double scaleRootOffsetCents = 0;
    bool scaleFold = false;
    std::optional<PatternPitchGrid> scaleGrid;
    std::string scaleSpelling;
    bool scaleSnap = false;
    std::string scaleTemperament;
    ScaleAppearance appearance;
    std::optional<ScaleBuildSource> scaleBuildSource;
    bool equalRows = false;
    int scaleRootOctave = 4;
    MarkerKeyboardMode keyboardMode=MarkerKeyboardMode::Automatic;
    std::optional<KeyboardLayout> keyboardLayout;
    PitchNotation keyboardNotation=PitchNotation::Automatic;
    int keyboardReferenceEdo=0;
    // Virtual MIDI key of degree zero for a relative scale. It can be
    // outside the keyboard when an arbitrary degree/period is anchored.
    std::optional<int> midiUnisonKey;
    StoredMarkerMapping mapping;
    // Interior degrees hidden in the piano roll, indexed in the original period.
    std::vector<int> disabledDegrees;
    PatternPitchGrid rollGrid() const;
    bool arrangementGlobal() const noexcept { return patternId.empty() && channelId.empty(); }
    bool operator==(const Marker &) const = default;
};
struct AudioClipSettings {
    static constexpr int maxIcon = 4;
    std::string group;
    int icon = 0;
    bool cutSelf = false;
    std::string channelId;
    bool operator==(const AudioClipSettings &) const = default;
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
    std::optional<MidiTuningEstimate> midiTuning;
    // A clip can own independent source material without adding a reusable pattern.
    bool arrangementOnly = false;
    std::optional<std::uint32_t> clipColor; // RGB, empty inherits the arrangement track.
    std::optional<AudioClipSettings> audioClip;
    std::optional<PatternPitchGrid> keyboardFallback;
    // Absent for old projects, including their implicit C0 degree numbering.
    std::optional<KeyboardOrigin> keyboardOrigin;
    void setKeyboardFallback(int edo,std::optional<KeyboardOrigin> origin) {
        keyboardOrigin=origin;
        if(edo==12 && !origin)keyboardFallback.reset();
        else keyboardFallback=origin.value_or(KeyboardOrigin{}).grid(edo);
    }
    StoredScaleAppearance appearance;
    std::optional<ScaleBuildSource> scaleBuildSource;
    FjsSettings fjs;
    bool operator==(const Pattern &) const = default;
};
struct Clip {
    std::string id = "clip-1", patternId = "pattern-1";
    static constexpr int maxRow = 127;
    Beat start, length{8};
    int row = 0;
    bool muted = false;
    // Empty keeps legacy per-note routing. New note parts bind to a stable instrument track.
    std::string channelId;
    Beat sourceOffset, loopLength{4};
    bool repeat = false;
    bool audioSource = false;
    // A scoped clip selects one track in a shared pattern. Older clips may remap the whole source.
    bool channelScoped = false;
    // A split piece can begin partway through an otherwise unchanged repeat.
    Beat repeatPhase;
    // Adjacent, source-contiguous pieces of the same cut chain keep one playback gate.
    std::string sliceGroup;
    bool includesChannel(std::string_view source) const noexcept { return !channelScoped || channelId == source; }
    bool operator==(const Clip &) const = default;
};
struct ClipNote {
    const Note *note;
    double start, end, elapsed;
    unsigned repeatIndex=0;
};
unsigned clipCycleCount(const Clip &);
std::vector<ClipNote> clipNotes(const Clip &, const Pattern &);
std::pair<Clip,Clip> sliceClip(const Clip &,Beat at);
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
    static constexpr double maxGainDb=11.2;
    static constexpr double maxGain=3.630780547701013; // 10^(maxGainDb/20)
    double gain = 1, pan = 0;
    bool muted = false, solo = false;
    bool eqEnabled = false, compressorEnabled = false;
    bool delayEnabled = false;
    double delayMs = 375, delayFeedback = .3, delayMix = .2;
    unsigned eqBandCount = defaultEqBands;
    std::array<EqBand, maxEqBands> eq{{{100}, {1000}, {8000}, {200}, {500}, {2000}, {4000}}};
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
std::optional<std::int64_t> keyboardDegree(const KeyboardMapping &, int key);
struct Document;
std::string serializeScala(const Document &document);
std::string serializeScala(const TuningScale &, int edo);
void importKeyboardMapping(Document &, const std::string &);
TuningScale justScale();
std::vector<double> scaleCents(const TuningScale &scale);
double automationShapeFraction(AutomationShape shape, double fraction) noexcept;
bool continuousAutomationShape(AutomationShape shape) noexcept;
// A punch-in can leave only part of a nonlinear segment. Keep its original
// scale and phase instead of restarting the easing curve at a guard point.
struct AutomationSection {
    double begin=0,end=1,from=0,to=0;
    double valueAt(AutomationShape,double fraction) const noexcept;
    bool operator==(const AutomationSection &) const = default;
};
// Subtracting a large beat origin can lose more than a few ulps of a
// short segment's fraction. Compare quarter edges in beat units, including
// the original phase range of a punched segment. Leave smooth curves alone.
inline double automationBeatFraction(AutomationShape shape,double beat,double first,double last,
                                     const AutomationSection *section) noexcept {
    const double fraction=(beat-first)/(last-first);
    if(shape!=AutomationShape::Stairs && shape!=AutomationShape::Pulse)return fraction;
    const double begin=section?section->begin:0.,end=section?section->end:1.;
    const double phase=section?std::lerp(begin,end,fraction):fraction;
    const double edge=std::round(phase*4)*.25;
    if(edge>begin && edge<end && std::abs(phase-edge)*(last-first)<=
       4*std::numeric_limits<double>::epsilon()*last*(end-begin))
        return section?(edge-begin)/(end-begin):edge;
    return fraction;
}
struct AutomationPoint {
    std::string id;
    Beat at;
    double value = 0; // gainDb: [-60,12], pan: [-1,1].
    AutomationShape shape = AutomationShape::Inherit;
    std::shared_ptr<const AutomationSection> section;
    const AutomationSection *sectionTo(const AutomationPoint &next) const noexcept;
    bool operator==(const AutomationPoint &p) const {
        return id==p.id && at==p.at && value==p.value && shape==p.shape &&
            (section==p.section || (section && p.section && *section==*p.section));
    }
};
struct AutomationLane {
    std::string id, channelId, parameter = "gainDb"; // Empty targets Master gain; plugin parameters can target stable Channel or PluginSlot ID.
    bool enabled = true, step = false;
    std::vector<AutomationPoint> points;
    // Empty anchors mean the points are fixed to the arrangement. A pattern
    // can be linked before its first clip is placed.
    std::string anchorPatternId, anchorClipId;
    std::string name;
    std::optional<int> arrangementRow;
    std::optional<std::uint32_t> clipColor;
    bool outsideArrangement = false;
    bool operator==(const AutomationLane &) const = default;
};
// UI cursor preview in musical beats; not a measurement of post-plugin audio.
double automationValueAtBeat(const AutomationLane &, double beat, double fallback) noexcept;
struct TempoPoint {
    std::string id;
    Beat at;
    double bpm = 120;
    bool linearToNext = false;
    AutomationShape shape = AutomationShape::Inherit;
    bool operator==(const TempoPoint &) const = default;
};
inline AutomationShape tempoPointShape(const TempoPoint &point) noexcept {
    return point.shape == AutomationShape::Inherit
        ? (point.linearToNext ? AutomationShape::Linear : AutomationShape::Hold) : point.shape;
}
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
enum class ArrangementTrackIcon : unsigned { Automatic, Notes, Audio, Automation, Keys, SoundFont, Mic };
struct ArrangementTrack {
    std::string name;
    std::optional<std::uint32_t> color;
    ArrangementTrackIcon icon = ArrangementTrackIcon::Automatic;
    bool automaticColor = false, muted = false, hideReferenceNotes = false;
    bool operator==(const ArrangementTrack &) const = default;
};
struct ArrangementTrackEntry {
    int row;
    ArrangementTrack style;
    bool operator==(const ArrangementTrackEntry &) const = default;
};
struct ChordAnnotation {
    std::string identity, label; // The saved display also survives a dictionary revision.
    std::uint64_t rootVoice = 0;
    std::optional<NativeChord> native;
    bool operator==(const ChordAnnotation &) const = default;
};
// Sorted by sounding-note signature. A vector keeps whole-document rollback allocation-free.
using ChordAnnotations = std::vector<std::pair<std::string, ChordAnnotation>>;
inline auto chordAnnotationPosition(auto &annotations, std::string_view key) {
    return std::ranges::lower_bound(annotations,key,{},&ChordAnnotations::value_type::first);
}
enum class TonnetzValMode { Marker, Patent, Wart, Custom };
// A view origin, independent of the tuning grid and its keyboard mapping.
struct TonnetzView {
    bool enabled=false;
    int edo=-1; // -1 follows the active EDO, 0 selects the five-limit lattice.
    int note=0, octave=4, notation=0; // C..B, physical octave, cents/ratio/Monzo
    std::string offset="0";
    double tolerance=2.5;
    bool spelling=false;
    bool showAxes=true,showStats=true;
    // Older views followed mappings for automatic EDO only.
    std::optional<TonnetzValMode> valMode;
    std::string valText;
    std::string valBasis;
    std::vector<int> basisWarts;
    TonnetzValMode effectiveValMode() const {
        return valMode.value_or(edo>0?TonnetzValMode::Patent:TonnetzValMode::Marker);
    }
    bool hasValInput() const {
        return valMode==TonnetzValMode::Wart || valMode==TonnetzValMode::Custom;
    }
    std::optional<std::array<int,3>> valColumns() const;
    std::optional<double> originCents() const;
    bool operator==(const TonnetzView &) const = default;
};
struct Document {
    static constexpr std::size_t maxTempoPoints = 4096;
    static constexpr double minBpm = 1, maxBpm = 65535;
    static constexpr double defaultBpm = 120, defaultReferenceHz = 440, defaultMasterGain = 1.;
    static constexpr double minAutomatedReferenceHz = 20, maxAutomatedReferenceHz = 2000;
    static constexpr std::string_view referenceAutomationKey = "referenceHz";
    double bpm = defaultBpm, referenceHz = defaultReferenceHz, masterGain = defaultMasterGain;
    int edo = 12;
    TuningScale tuning;
    bool timeSnap = true, pitchSnap = true;
    bool explicitPitchSnapTuning = false;
    bool loopRange = false;
    Beat loopStart, loopEnd{8};
    std::vector<Channel> channels{{"piano",Channel::defaultPianoName,"sf2",Channel::defaultPianoAsset}};
    std::vector<Pattern> patterns{Pattern{}};
    std::vector<Clip> clips{Clip{}};
    std::vector<Marker> markers;
    std::vector<AutomationLane> automation;
    std::vector<std::string> automationClipOrder; // Empty ID denotes tempo.
    std::vector<TempoPoint> tempo;
    bool tempoAutomationEnabled = true;
    bool tempoOutsideArrangement = false;
    std::string tempoAutomationName;
    std::optional<std::uint32_t> tempoAutomationColor;
    std::optional<int> tempoAutomationRow;
    std::vector<ArrangementTrackEntry> arrangementTracks; // Sorted by row.
    std::vector<int> arrangementSoloRows; // Sorted, unique row indices.
    std::vector<AudioComp> audioComps;
    std::vector<MixerStrip> mixer = std::vector<MixerStrip>(9);
    std::vector<SpectralMaskEdit> spectralMasks;
    std::vector<std::string> rackGroups;
    ChordAnnotations chordAnnotations;
    TonnetzView tonnetz;
    std::vector<IntervalMapping> intervalMappings;
    std::vector<std::pair<std::string,std::string>> extensionSettings; // Extension ID and canonical JSON, sorted by ID.
    StoredScaleAppearance appearance;
    std::optional<ScaleBuildSource> scaleBuildSource;
    bool operator==(const Document &) const = default;
};
// Convert clip edits to the scheduling representation only when a cut exists.
std::optional<Document> projectClipPlayback(const Document &);
inline auto arrangementTrackPosition(auto &document, int row) {
    return std::ranges::lower_bound(document.arrangementTracks,row,{},&ArrangementTrackEntry::row);
}
inline const ArrangementTrack &arrangementTrack(const Document &document,int row) {
    static const ArrangementTrack defaults;
    const auto track=arrangementTrackPosition(document,row);
    return track!=document.arrangementTracks.end() && track->row==row ? track->style : defaults;
}
inline void storeArrangementTrack(Document &document,int row,ArrangementTrack style) {
    const auto track=arrangementTrackPosition(document,row);
    if(track!=document.arrangementTracks.end() && track->row==row)track->style=std::move(style);
    else document.arrangementTracks.insert(track,{row,std::move(style)});
}
inline void eraseArrangementTrack(Document &document,int row) {
    const auto track=arrangementTrackPosition(document,row);
    if(track!=document.arrangementTracks.end() && track->row==row)document.arrangementTracks.erase(track);
}
inline bool arrangementRowAudible(const Document &document, int row) {
    if(!document.arrangementSoloRows.empty())return std::ranges::binary_search(document.arrangementSoloRows,row);
    return !arrangementTrack(document,row).muted;
}
inline bool usesDefaultPitchSnapTuning(const Document &document, const PatternPitchGrid *grid = nullptr) {
    const auto &tuning = grid ? grid->scale : document.tuning;
    const int edo = grid ? grid->edo : document.edo;
    const bool permitsDefault = grid ? grid->allowMarkerSnap : !document.explicitPitchSnapTuning;
    return permitsDefault && edo == 12 && tuning.mode == "edo" &&
        tuning.equalPeriod.empty() && tuning.rootCents == -900. && !tuning.keyboardMapping;
}
inline bool usesMidiTuning(const Document &document, const Pattern &pattern) {
    return pattern.midiTuning && !pattern.pitchGrid && usesDefaultPitchSnapTuning(document);
}
inline const PatternPitchGrid *patternTuningGrid(const Document &document, const Pattern &pattern) {
    if (pattern.pitchGrid) return &*pattern.pitchGrid;
    if (usesMidiTuning(document,pattern) && pattern.midiTuning->grid) return &*pattern.midiTuning->grid;
    if (pattern.keyboardFallback && usesDefaultPitchSnapTuning(document)) return &*pattern.keyboardFallback;
    return nullptr;
}
inline std::span<const TempoPoint> playbackTempoPoints(const Document &document) noexcept {
    return document.tempoAutomationEnabled && !document.tempoOutsideArrangement ? std::span<const TempoPoint>(document.tempo) : std::span<const TempoPoint>{};
}
const AutomationLane *referenceAutomation(const Document &) noexcept;
class TempoMap {
    struct Segment {
        double beat, seconds, bpm, slope = 0;
        bool operator==(const Segment &) const = default;
    };
    std::vector<Segment> segments_{{0, 0, 120}};

  public:
    TempoMap() = default;
    explicit TempoMap(const Document &, bool includeMuted = false);
    double secondsAt(double beat) const noexcept;
    double beatAt(double seconds) const noexcept;
    double bpmAt(double beat) const noexcept;
    void appendChangeBeats(std::vector<double> &beats) const;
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
const char *pitchClassName(int pitchClass,bool flats) noexcept;
PitchLabel describePitch(double hz, double referenceHz = 440, bool flats = true);
double standardHz(double midi);
struct MeterPosition {
    int numerator = 4, denominator = 4, bar = 1;
    double barStart = 0;
};
MeterPosition meterAt(const Document &, double beat);
// Callers supply markers already projected into one playback or editor timeline.
MeterPosition meterAt(std::span<const Marker>, double beat);
TuningScale modeScale(const std::string &, int root);
class TuningSnapGrid {
    double rootLog2_ = 0, period_ = 0;
    std::vector<double> degrees_; // Periodic cents, or absolute Hz for a keyboard mapping.
public:
    explicit TuningSnapGrid(const Document &, const PatternPitchGrid * = nullptr);
    double nearest(double hz) const;
    // Row indices are relative to the tonic. KBM rows index sorted playable frequencies.
    int rowIndex(double hz) const;
    double rowFrequency(int index) const;
    int rowCount(int edo) const {return degrees_.empty()?edo:int(degrees_.size());}
    // Frequency bounds of the nearest row, halfway to its neighbors in cents.
    std::pair<double,double> rowBounds(double hz) const;
    double equalRowLog2(double logHz) const;
    double pitchLog2AtEqualRow(double logPosition) const;
};
double tuningSnap(double hz, const Document &, const PatternPitchGrid * = nullptr);
double minimumTuningStepCents(const TuningScale &, int edo);
std::vector<double> tuningGrid(const Document &, double lowHz, double highHz,
                               const PatternPitchGrid * = nullptr);
double edoSnap(double hz, int divisions, double rootHz);
double hzToCents(double hz, double referenceHz);
class History {
  public:
    enum class Action {
        EditProject, AddNotes, DeleteNotes, MoveNotes, ChangePitch, MoveAndChangePitch,
        ResizeNotes, ChangeVelocity, ChangeExpression, ChangeNoteColor, ChangeNoteMute, EditNotes,
        AddTracks, DeleteTracks, EditTracks, AddPatterns, DeletePatterns, EditPatterns,
        AddClips, DeleteClips, EditClips, EditMarkers, EditAutomation, EditTempo, EditMixer, EditTuning
    };

  private:
    std::deque<Document> undo_;
    std::vector<Document> redo_;
    // The project as opened is independent of both Save and the rolling undo budget.
    std::shared_ptr<const Document> resetDocument_;
    // A reset or a smaller limit can leave the cursor before the retained window.
    std::size_t firstRedoAfterGap_=0;
    // A hidden log (limit 0) still supports keyboard undo and redo.
    static constexpr std::size_t hiddenUndoDepth_=128;
    std::vector<Action> actions_;
    std::size_t actionLimit_=200, firstAction_=0, position_=0;
    bool lastUndo_=false;
    void trimSnapshots();
    void commitEntry(Document &&before, const Document &after);

  public:
    void reset(std::shared_ptr<const Document> opened={});
    bool atReset() const noexcept {return position_==0;}
    bool returnToReset(Document &);
    void commit(const Document &before, const Document &after);
    void commit(Document &&before, const Document &after);
    bool undo(Document &, std::size_t steps=1);
    bool redo(Document &, std::size_t steps=1);
    bool canUndo() const noexcept {return !undo_.empty();}
    bool canRedo() const noexcept {return !redo_.empty();}
    auto undoSnapshots() const noexcept {return std::ranges::subrange(undo_);}
    void setActionLimit(std::size_t limit);
    std::span<const Action> actions() const noexcept {return actions_;}
    bool actionApplied(std::size_t index) const noexcept {return firstAction_+index<position_;}
    std::optional<std::ptrdiff_t> stepsToAction(std::size_t index) const noexcept;
    bool preserveSourceBoundary(const Document &current,const Channel &before,const Channel &after,const std::string &state);
};
} // namespace cw
