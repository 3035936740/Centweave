// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/rastertone/SynthEngine.h"
#include "core/RasterSettings.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <numbers>
#include <stdexcept>
namespace cw::rastertone {
template<class T> T limit(T low, T high, T x) { return std::clamp(x, low, high); }
static float map(float x, float lo, float hi, float a, float b) { return a + (x-lo)*(b-a)/(hi-lo); }
}

namespace cw::rastertone
{
namespace
{
constexpr float twoPi = (2.f * std::numbers::pi_v<float>);
constexpr float cellSeconds = 0.25f;
constexpr float nativeNoteUnits = 1.0f;
constexpr float connectionFadeSeconds = 0.003f;

float wrap01(float value) noexcept
{
    return value - std::floor(value);
}

float triangleWave(float phase) noexcept
{
    return std::abs(wrap01(phase + 0.75f) * 4.0f - 2.0f) - 1.0f;
}

float quantizePcm(float sample, int bits) noexcept
{
    // The native path is signed 16-bit PCM with modular wrap and no
    // soft limiter. 8/32-bit reuse that integer behaviour. 64-bit is
    // effectively unquantised at the VST float-buffer boundary, but retains
    // the same modular overload wrap.
    if (bits == 8)
    {
        const auto integer = (std::int64_t) std::trunc((double) sample * 128.0);
        const auto word = (std::uint8_t) integer;
        const auto signedWord = word < 0x80u ? (std::int32_t) word
                                             : (std::int32_t) word - 0x100;
        return (float) signedWord / 128.0f;
    }
    if (bits == 16)
    {
        const auto integer = (std::int64_t) std::trunc((double) sample * 32768.0);
        const auto word = (std::uint16_t) integer;
        const auto signedWord = word < 0x8000u ? (std::int32_t) word
                                               : (std::int32_t) word - 0x10000;
        return (float) signedWord / 32768.0f;
    }
    if (bits == 32)
    {
        constexpr double scale = 2147483648.0;
        const auto integer = (std::int64_t) std::trunc((double) sample * scale);
        const auto word = (std::uint32_t) integer;
        const auto signedWord = word < 0x80000000u ? (std::int64_t) word
                                                   : (std::int64_t) word - 0x100000000ll;
        return (float) ((double) signedWord / scale);
    }
    double wrapped = std::fmod((double) sample, 2.0);
    if (wrapped >= 1.0) wrapped -= 2.0;
    if (wrapped < -1.0) wrapped += 2.0;
    return (float) wrapped;
}
}

void SynthEngine::prepare(double newSampleRate)
{
    outputSampleRate = std::max(8000.0, newSampleRate);
    sampleRate = 22050.0;
    reset();
}

void SynthEngine::configureRendering(double rate,int bits,int extension,bool smoothing) {
    if(!std::isfinite(rate) || rate<8000 || rate>cw::RasterSettings::maxRate || (bits!=8 && bits!=16 && bits!=32 && bits!=64) || extension< -1 || extension>2)throw std::invalid_argument("Invalid RasterTone rendering parameters");
    if(std::abs(rate-sampleRate)>=.5){sampleRate=rate;reset();}
    quantizationBits=bits;noteExtensionMode_=extension;instrumentExtensionMode=std::max(0,extension);connectionSmoothingEnabled=smoothing;
}
void SynthEngine::configureIntervalTuning(int divisions){
    if(divisions<0 || divisions>93)throw std::invalid_argument("Invalid RasterTone interval tuning");
    if(intervalDivisions_!=divisions){intervalDivisions_=divisions;reset();}
}
void SynthEngine::setTiming(double bpm,double bars,double increment) noexcept {
    tempoBpm_=std::isfinite(bpm)?std::clamp(bpm,1.,1000.):120.;
    tempoBars_=std::isfinite(bars)?std::clamp(bars,1./256,cw::RasterSettings::maxBars):4.;
    tempoIncrement_=std::isfinite(increment)?increment:0;
    tempoScale=tempoBpm_/120*tempoBars_/4;
}

void SynthEngine::reset()
{
    for (auto& v : voices) v = {};
    for (auto& s : sequences) s = {};
    ownerCounter=1;lastNativeAnchor_=69;lastNativeCents_=std::numeric_limits<float>::quiet_NaN();
    lastInstrumentNote = std::numeric_limits<double>::quiet_NaN();
    renderAccumulator = 1.0;
    heldLeft = heldRight = 0.0f;
}

SynthEngine::Voice& SynthEngine::allocateVoice()
{
    if (auto it = std::find_if(voices.begin(), voices.end(), [](const auto& v) { return ! v.active; }); it != voices.end())
        return *it;
    return *std::max_element(voices.begin(), voices.end(), [](const auto& a, const auto& b) { return a.age < b.age; });
}

SynthEngine::Voice& SynthEngine::startVoice(int note, int inputNote, float velocity, int tone, int volume, int effect,
                             int expression, int pan, int envelope, std::uint64_t owner, int lane)
{
    float slideFrom = (float) note,slideCents=0;bool previousLane=false;
    if (owner == 0)
    {
        if (effect == 1 && std::isfinite(lastInstrumentNote)) slideFrom = (float) lastInstrumentNote;
        lastInstrumentNote = note;
    }
    if (owner != 0 && lane >= 0)
        for (auto& old : voices)
            if (old.active && !old.releasing && old.owner == owner && old.lane == lane)
            {
                slideFrom = (float) old.midiNote;slideCents=old.targetCents;previousLane=true;
                old.releasing = true;old.releaseStart=old.env;old.keyReleased=true;
            }
    auto& v = allocateVoice();
    v = {};
    v.active = true;
    v.midiNote = note;v.targetHz=noteFrequency(float(note),intervalDivisions_,0,440);
    v.inputNote = inputNote;
    v.velocity = velocity;
    v.tone = limit(0, 18, tone);
    v.volume = limit(0, 7, volume);
    v.effect = limit(0, 15, effect);
    v.expression = limit(0, 15, expression);
    v.pan = float(pan);
    v.envelopeType = envelope;
    v.owner = owner;
    v.lane = lane;
    v.slideFromNote = slideFrom;v.slideCentsFrom=slideCents;v.nativeSlide=previousLane;
    // Both oscillators retain the 0x8000 LFSR seed for both noise tones. Their
    // character differs through the feedback tap, not through different seeds.
    v.noise = 0x8000u;
    return v;
}

void SynthEngine::releaseNote(int inputNote, int extensionMode)
{
    for (auto& v : voices)
        if (v.active && v.owner == 0 && v.inputNote == inputNote && ! v.releasing)
        {
            // A normal native note is a complete sequencer cell, not a gated MIDI
            // oscillator.  Releasing a short piano-roll note must therefore
            // not cut off DRUM LIKE's F envelope or FLUTE/ROBOT's I envelope;
            // the voice finishes when its native cell finishes below.
            if (extensionMode == 0)
                continue;

            // A plain extension line enters the user ADSR release at note-off.
            // With the default R=0 this is an immediate boundary.
            // a non-zero R deliberately adds the requested VST envelope tail.
            v.releasing = true;
            v.releaseStart = v.env;
            // the synthesizer's fade-out extension occupies one complete native note cell.
            // At the 4-BARS/120-BPM reference this is one second; effectAge and
            // tempoScale use the same clock.
            if (extensionMode == 2)
                v.releaseSecondsOverride = nativeNoteUnits / (float) std::max(0.0001, tempoScale);
        }
}

bool SynthEngine::startSequence(std::uint64_t id,double hz,float velocity,const Preset& preset)
{
    if(preset.events.empty())return false;
    const int anchor=int(std::clamp(std::round(69+(intervalDivisions_?intervalDivisions_:12)*(std::log2(hz)-std::log2(440.))),-2048.,2048.));
    const float reference=noteFrequency(float(anchor),intervalDivisions_,0,440);if(!std::isfinite(reference) || reference<=0)return false;
    const double rootCents=1200*(std::log2(double(reference))-std::log2(440.));
    if(ownerCounter==UINT64_MAX)reset();
    auto *slot=&*std::max_element(sequences.begin(),sequences.end(),[](const auto &a,const auto &b){return a.samplePosition<b.samplePosition;});
    if(auto free=std::find_if(sequences.begin(),sequences.end(),[](const auto &s){return !s.active;});free!=sequences.end())slot=&*free;
    if(slot->active)for(auto &v:voices)if(v.owner==slot->owner)v.active=false;
    *slot={};slot->active=true;slot->owner=++ownerCounter;slot->noteId=id;slot->velocity=velocity;
    slot->rootCents=rootCents;slot->rootHz=hz;slot->referenceHz=reference;slot->transpose=anchor-preset.rootNote;slot->targetCents=float(1200*(std::log2(hz)-std::log2(440.))-rootCents);
    return true;
}

void SynthEngine::updateSequences(const Preset& preset, int)
{
    const double samplesPerTick = preset.secondsPerTick * sampleRate;
    for (auto& seq : sequences)
    {
        if (! seq.active) continue;
        const int currentTick = (int) std::floor(seq.samplePosition / samplesPerTick);
        while (seq.nextEvent < (int) preset.events.size() && preset.events[(size_t) seq.nextEvent].tick <= currentTick)
        {
            const auto& e = preset.events[(size_t) seq.nextEvent++];
            const int note=e.note+seq.transpose;
            const double hz=noteFrequency(float(note),intervalDivisions_,0,440)*float(seq.rootHz/seq.referenceHz);
            if(!std::isfinite(hz) || hz<=0 || hz>=sampleRate*.49 || hz>=outputSampleRate*.5){for(auto &v:voices)if(v.active && v.owner==seq.owner && v.lane==e.lane){v.releasing=true;v.releaseStart=v.env;}continue;}
            auto &v=startVoice(note,note,seq.velocity,e.tone,e.volume,e.effect,e.expression,e.pan,e.envelope,seq.owner,e.lane);
            v.noteId=seq.noteId;v.noteVolume=seq.noteVolume;v.notePan=seq.notePan;v.targetCents=seq.targetCents;v.targetHz=float(hz);v.keyReleased=seq.keyReleased;
        }
        // the synthesizer's event grid follows its internal BARS/BPM clock rather than
        // wall-clock seconds. The plug-in's BARS control is deliberately
        // independent of the host time signature.
        seq.samplePosition += tempoScale;
        if (currentTick >= preset.lengthTicks)
        {
            for (auto& v : voices)
                if (v.active && v.owner == seq.owner) { v.releasing = true; v.releaseStart = v.env; v.keyReleased=true; }
            seq.active = false;
        }
    }
}

float SynthEngine::oscillator(Voice& v, float phase, const Preset& preset) noexcept
{
    phase -= std::floor(phase);
    switch (v.tone)
    {
        case 0: return triangleWave(phase);                                            // triangle
        case 1: return phase < 0.5f ? 0.2f : -0.2f;                                  // square
        case 2: return phase < 0.25f ? 0.2f : -0.2f;                                 // pulse 25%
        case 3: return v.noiseSample;                                                // native LFSR noise
        case 4: return (2.0f * phase - 1.0f) * 0.275f;                               // saw
        case 5: return std::sin(twoPi * phase);                                      // sine
        case 6: return v.noiseSample;                                                // short-frequency noise
        case 7: return phase < 0.125f ? 0.2f : -0.2f;                                // pulse 12.5%
        case 8:
        {
            static constexpr int table[32] = {
                8,9,10,11,12,13,14,15,15,14,13,12,11,10,9,8,
                7,6,5,4,3,2,1,0,0,1,2,3,4,5,6,7
            };
            return ((float) table[limit(0, 31, (int) (phase * 32.0f))] / 7.5f - 1.0f) * 0.7f;
        }
        case 9:
        {
            const float x = wrap01(phase + 4.375f);
            const float u = x < 0.875f ? wrap01(x * (8.0f / 7.0f))
                                       : wrap01((1.0f - x) * 8.0f);
            return (2.0f * u - 1.0f) * 0.4f;
        }
        case 10:
        {
            float part = std::abs(wrap01(phase * 2.0f + 0.75f) * 4.0f - 2.0f);
            if (phase >= 0.375f && phase < 0.875f) part *= 0.70710678f;
            return (part - 1.0f) * 0.7f;
        }
        case 11:
        {
            // Native PhaserTriangle (dual oscillator): the second period
            // is multiplied by 1.0085. Its phase keeps running; it does not
            // stop at a half-cycle offset (which permanently silenced V17).
            return 0.5f * (triangleWave(phase) + triangleWave((float) v.phaserPhase));
        }
        case 12: return std::sin(twoPi * std::sqrt(phase));
        case 13: return std::sin(twoPi * std::sqrt(phase)) * std::exp(-3.0f * phase);
        case 14: return std::sin(twoPi * std::sqrt(phase)) * std::sqrt(phase);
        default:
        {
            const int table = limit(0, 3, v.tone - 15);
            const float pos = phase * 64.0f;
            const int i = ((int) pos) & 63;
            const auto& settings = preset.customTones[(size_t) table];
            if (settings.waveformType != 0) return settings.waveform[(size_t) i];
            const int lowResolutionIndex = (i / 2) * 2;
            return limit(-1.0f, 1.0f,
                                std::round(settings.waveform[(size_t) lowResolutionIndex] * 8.0f) / 8.0f);
        }
    }
}

float SynthEngine::noteFrequency(float note, int equalDivisions, float centsOffset, float referenceHz) noexcept
{
    const float centsRatio = std::pow(2.0f, centsOffset / 1200.0f);
    if (equalDivisions > 0)
        return referenceHz * std::pow(2.0f, (note - 69.0f) / (float) equalDivisions) * centsRatio;

    // Five-limit just intonation, C-centred and normalised so MIDI A4 remains 440 Hz.
    static constexpr float ratios[] = { 1.0f, 16.0f / 15.0f, 9.0f / 8.0f, 6.0f / 5.0f,
        5.0f / 4.0f, 4.0f / 3.0f, 45.0f / 32.0f, 3.0f / 2.0f, 8.0f / 5.0f,
        5.0f / 3.0f, 9.0f / 5.0f, 15.0f / 8.0f };
    const int wholeNote = (int) std::floor(note);
    const float fraction = note - (float) wholeNote;
    const int relativeToC4 = wholeNote - 60;
    int pitchClass = relativeToC4 % 12;
    if (pitchClass < 0) pitchClass += 12;
    const int octave = (relativeToC4 - pitchClass) / 12;
    const float c4 = referenceHz * 3.0f / 5.0f;
    return c4 * std::pow(2.0f, (float) octave) * ratios[pitchClass]
        * std::pow(2.0f, fraction / 12.0f) * centsRatio;
}

std::pair<float, float> SynthEngine::renderVoice(Voice& v, const Preset& preset, float attack, float decay,
                                                  float sustain, float release,
                                                  int equalDivisions, float centsOffset, float referenceHz)
{
    float semitone = (float) v.midiNote;
    float effectiveCents=centsOffset;
    const float fxTime = (float) v.effectAge;
    const rastertone::CustomToneSettings* custom = nullptr;
    if (v.tone >= 15 && v.tone <= 18)
        custom = &preset.customTones[(size_t) (v.tone - 15)];
    const int activeEffect = custom != nullptr ? custom->effect : v.effect;
    const float fxProgress = fxTime / cellSeconds;
    bool effectGate = true;
    // Effect O is one oscillator
    // stepping down an octave every 15 ms at the 120-BPM reference tempo.
    constexpr float orchestraStepSeconds = 0.015f;
    const int orchestraStep = int(std::min(5.f, std::floor(fxTime / orchestraStepSeconds)));
    switch (activeEffect)
    {
        case 1:
        {
            const float slide = std::min(1.0f, fxProgress);
            semitone = v.slideFromNote + ((float) v.midiNote - v.slideFromNote) * slide;
            if(v.nativeSlide)effectiveCents=v.slideCentsFrom+(centsOffset-v.slideCentsFrom)*slide;
            break;
        }
        case 2: break;                                                                         // vibrato below
        case 5: case 6:
        {
            const float progress = fxTime / (cellSeconds * 0.25f);
            semitone += (activeEffect == 5 ? -24.0f : 24.0f) * std::min(1.0f, progress);
            effectGate = progress < 1.0f;
            break;
        }
        case 7:
        {
            const float local = std::fmod(fxTime, cellSeconds * 0.5f);
            const float progress = local / (cellSeconds * 0.25f);
            semitone -= 24.0f * std::min(1.0f, progress);
            effectGate = progress < 1.0f;
            break;
        }
        case 8:
            effectGate = std::fmod(fxTime, cellSeconds * 0.3f) < cellSeconds * 0.2f;
            break;
        case 10: semitone += 24.0f - 12.0f * (float) orchestraStep; break;                 // native effect O
        case 13: semitone -= 12.0f * std::min(1.0f, fxProgress); break;
        case 14: semitone += 12.0f * std::min(1.0f, fxProgress); break;
        default: break;
    }

    // The engine ends the hit after five octave steps even while the MIDI key remains held.
    if ((activeEffect == 7 || activeEffect == 9) && fxProgress >= 1.0f)
    {
        v.active = false;
        return {};
    }
    if ((activeEffect == 10 && orchestraStep >= 5)
        || ((activeEffect == 5 || activeEffect == 6) && ! effectGate))
    {
        v.active = false;
        return {};
    }

    const auto tableStep = [](double raw, bool oneShot) {
        if (oneShot) return int(std::min(31., raw));
        return raw < std::numeric_limits<int>::max() ? int(raw) & 31 : int(std::fmod(raw, 32.));
    };
    if (custom != nullptr)
    {
        // The engine advances both EDIT TONE tables at speed * 8 cells/sec.
        const double rawStep = std::floor(v.effectAge * std::max(1, custom->pitchSpeed) * 8.);
        const int customStep = tableStep(rawStep, custom->pitchOneShot);
        semitone += custom->pitch[(size_t) customStep] * (float) custom->pitchDepth;
    }

    float requestedHz = noteFrequency(semitone, equalDivisions, effectiveCents, referenceHz);
    // Preserve the supplied carrier directly; log2/pow roundtrips can move a
    // stepped waveform boundary by one native tick despite unchanged Hz.
    if(semitone==float(v.midiNote) && effectiveCents==centsOffset)requestedHz=v.targetHz;
    if (activeEffect == 2)
    {
        // Vibrato: pitch + Lfo(time) *
        // (NoteToPitch(note + .5) - pitch). Its LFO first bends downward.
        const float halfStepHz = noteFrequency(semitone + 0.5f, equalDivisions, effectiveCents, referenceHz);
        requestedHz += -triangleWave(fxTime * 8.0f) * (halfStepHz - requestedHz);
    }
    requestedHz = limit(0.0f, (float) sampleRate * 0.49f, requestedHz);

    // Oscillator::Output latches pending tone/period/volume only while its
    // sample phase is in [0,1). This period-quantized modulation is an audible
    // part of the synthesizer's coarse vibrato character.
    const bool atCycleStart = v.phase >= 0.0 && v.phase < 1.0;
    if (atCycleStart || v.latchedHz <= 0.0f)
    {
        v.latchedHz = requestedHz;
        v.volumeTableAge = v.effectAge;
    }
    const double period = sampleRate / std::max(0.0001f, v.latchedHz);
    const float normalizedPhase = (float)(v.phase / period);
    if (v.tone == 3 || v.tone == 6)
    {
        // The noise generator runs one octave above the
        // nominal note: phase modulo one eighth-period in [0, 1). This differs
        // from upstream Pyxel's quarter-period clock. The discrete test is
        // especially audible in very low and high registers and eventually
        // saturates at one LFSR update per sample.
        const double noiseInterval = period * 0.125;
        const double noiseClockPhase = std::fmod(v.phase, noiseInterval);
        if (noiseClockPhase >= 0.0 && noiseClockPhase < 1.0)
        {
            auto clockNoise = [&v](int tap)
            {
                const auto shifted = v.noise >> 1;
                const auto feedback = ((v.noise >> tap) ^ shifted) & 1u;
                v.noise = shifted | (feedback << 15);
                v.noiseOutput = (int) (shifted & 1u);
                return v.noiseOutput;
            };

            const float nativePeriod = (float) period;
            if (v.tone == 3)
            {
                const float bit = (float) clockNoise(2);

                // Above F7 the binary LFSR is
                // progressively high-passed in eight semitone-sized bands.
                // Beyond B7 it uses this fixed biquad instead.  These values
                // and thresholds are the native 1.3.2 constants.
                if (nativePeriod >= 5.58f && nativePeriod < 8.0f)
                {
                    static constexpr float thresholds[] = {
                        7.8924f, 7.44943f, 7.03133f, 6.63669f,
                        6.2642f, 5.91262f, 5.58077f, 5.26754f
                    };
                    static constexpr float compensation[] = {
                        1.0f, 1.0f, 1.0f, 1.25f, 1.75f, 3.0f, 48.0f, 512.0f
                    };
                    int band = 7;
                    for (int i = 0; i < 7; ++i)
                        if (nativePeriod >= thresholds[i]) { band = i; break; }
                    const float alpha = std::min((float) band / 6.0f * 0.99f, 0.999999f);
                    v.noiseHighpassState = v.noiseHighpassState * (1.0f - alpha) + bit * alpha;
                    v.noiseSample = (bit - v.noiseHighpassState) * compensation[band] * 0.5f;
                }
                else if (nativePeriod < 5.58f)
                {
                    const float filtered = 0.1478461f * bit
                                         - 0.2956922f * v.noiseBiquadX1
                                         + 0.1478461f * v.noiseBiquadX2
                                         - 0.6577277f * v.noiseBiquadY1
                                         - 0.2491121f * v.noiseBiquadY2;
                    v.noiseBiquadX2 = v.noiseBiquadX1;
                    v.noiseBiquadX1 = bit;
                    v.noiseBiquadY2 = v.noiseBiquadY1;
                    v.noiseBiquadY1 = filtered;
                    v.noiseSample = filtered * 0.625f;
                }
                else
                {
                    v.noiseSample = bit * 0.5f;
                }
            }
            else if (nativePeriod > 7.893f)
            {
                v.noiseSample = (float) clockNoise(7) * 0.4f;
            }
            else if (nativePeriod <= 5.58f)
            {
                // Native ShortFreqNoise intentionally disappears once its
                // requested clock is above this limit.
                v.noiseSample = 0.0f;
            }
            else
            {
                static constexpr float thresholds[] = {
                    8.36171f, 7.8924f, 7.44943f, 7.03133f, 6.63669f,
                    6.2642f, 5.91262f, 5.58077f, 5.26754f
                };
                static constexpr float clocksPerSecond[] = {
                    879.9275f, 1759.855f, 3523.174f, 4709.928f,
                    7046.349f, 9419.855f, 14092.7f, 17720.52f,
                    22372.16f, 27965.2f, 37286.93f, 55930.39f,
                    111860.8f, 223721.6f, 447443.1f, 894886.25f
                };
                int band = 7;
                for (int i = 0; i < 7; ++i)
                    if (nativePeriod >= thresholds[i + 1]) { band = i; break; }
                const int lowerThreshold = std::min(band + 2, 8);
                const float fraction = std::abs(nativePeriod - thresholds[band + 1])
                                     / std::abs(thresholds[band + 1] - thresholds[lowerThreshold]);
                const int fastClock = std::min(band + 9, 15);
                const int slowClock = band + 8;
                const float clocksThisSample = ((1.0f - fraction) * clocksPerSecond[fastClock]
                                               + fraction * clocksPerSecond[slowClock]) / 22050.0f
                                             + v.shortNoiseClockRemainder;
                const int clocks = (int) clocksThisSample;
                v.shortNoiseClockRemainder = std::fmod(clocksThisSample, 1.0f);
                int sum = 0;
                for (int i = 0; i < clocks; ++i) sum += clockNoise(7);
                v.noiseSample = clocks > 0 ? (float) sum / (float) clocks * 0.4f : 0.0f;
            }
        }
    }
    v.phase = std::fmod(v.phase + 1.0, period);
    v.phaserPhase += (double) v.latchedHz / (sampleRate * 1.0085);
    v.phaserPhase -= std::floor(v.phaserPhase);
    v.age += 1.0 / sampleRate;
    v.effectAge += tempoScale / sampleRate;

    // NONE means one ordinary native note cell. It deliberately ignores MIDI
    // note-off until the built-in effect (F/I/V/etc.) has had the whole cell
    // in which to run, then stops even when the host note is still held.
    // Extension modes alone are allowed to cross this boundary. SFX sequence
    // voices have their own event lifetime and must not be affected here.
    if (v.owner == 0 && instrumentExtensionMode == 0
        && v.effectAge >= nativeNoteUnits)
    {
        v.active = false;
        return {};
    }

    if (! v.releasing)
    {
        // General-purpose ADSR is independent of the synthesizer's per-preset F/I effect
        // envelope. Defaults D=0/S=1 preserve the previous attack-only sound.
        const float attackTime = std::max(0.0f, attack);
        const float decayTime = std::max(0.0f, decay);
        const float sustainGain = limit(0.0f, 1.0f, sustain);
        if (attackTime > 0.0001f && v.age < attackTime)
            v.env = limit(0.0f, 1.0f, (float) (v.age / attackTime));
        else if (decayTime > 0.0001f && v.age < attackTime + decayTime)
        {
            const float progress = limit(0.0f, 1.0f,
                (float) ((v.age - attackTime) / decayTime));
            v.env = 1.0f + (sustainGain - 1.0f) * progress;
        }
        else
            v.env = sustainGain;
    }
    else
    {
        const float rel = v.releaseSecondsOverride > 0.0f ? v.releaseSecondsOverride : release;
        const float effectiveRelease = rel > 0.0001f ? rel
            : (connectionSmoothingEnabled ? connectionFadeSeconds : 0.0f);
        if (effectiveRelease <= 0.0001f) { v.active = false; return {}; }
        v.env -= std::max(0.000001f, v.releaseStart / (effectiveRelease * (float) sampleRate));
        if (v.env <= 0.0001f) { v.active = false; return {}; }
    }

    // Independent effect envelope: holding a note must not replenish its decay.
    float effectGain = 1.0f;
    switch (activeEffect)
    {
        // Native effect F/I spans one second at the 4-BARS/120-BPM reference
        // clock. effectAge already carries the host BPM and native BARS scaling.
        case 3: effectGain = std::max(0.0f, 1.0f - fxTime); break;
        case 4: effectGain = limit(0.0f, 1.0f, fxTime); break;
        case 7: case 8: effectGain = effectGate ? 1.0f : 0.0f; break;
        case 9: effectGain = 1.0f - std::fmod(std::max(0.0f, fxProgress) * 2.0f, 1.0f); break;
        case 10: effectGain = 1.25f; break;
        default: break;
    }
    // The PhaserTriangle reads the already-advanced sample
    // counter internally; keeping that ordering is required for its native
    // beating envelope. The inherited Pyxel tones output before advancing.
    const float outputPhase = v.tone == 11
        ? wrap01(normalizedPhase + (float) (1.0 / period))
        : normalizedPhase;
    float sample = oscillator(v, outputPhase, preset);
    if (connectionSmoothingEnabled)
    {
        // MIDI notes rarely meet at a zero crossing. A very short independent
        // ramp prevents the old voice from being cut at an arbitrary sample
        // and prevents the replacement voice from appearing at full level.
        // It is deliberately separate from the editable ADSR so A/R may stay
        // at zero without reintroducing boundary clicks.
        sample *= limit(0.0f, 1.0f, (float) (v.age / connectionFadeSeconds));

        // NONE still ends at one native cell, but taper its last 3 ms instead
        // of allowing the cell boundary itself to become a discontinuity.
        if (v.owner == 0 && instrumentExtensionMode == 0)
        {
            const float remainingSeconds = (float) ((nativeNoteUnits - v.effectAge)
                                                   / std::max(0.0001, tempoScale));
            sample *= limit(0.0f, 1.0f, remainingSeconds / connectionFadeSeconds);
        }
    }
    const int effectiveVolume = custom != nullptr ? custom->amplitude : v.volume;
    // Native level sweep: 1..7 is linear; expression advances 2 dB/step
    // around C (12). Zero in either control is silence, not a default value.
    float vol = (float) effectiveVolume / 7.0f;
    if (custom && preset.kind == PresetKind::instrument) vol *= preset.customVolumeGain;
    const float expr = v.expression <= 0 ? 0.0f
        : std::pow(10.0f, ((float)v.expression - 12.0f) * 2.0f / 20.0f);
    sample *= v.env * effectGain * v.velocity * v.noteVolume * vol * expr * 0.25f;
    if (custom != nullptr)
    {
        const double rawVolumeStep = std::floor(v.volumeTableAge * std::max(1, custom->volumeSpeed) * 8.);
        const int volumeStep = tableStep(rawVolumeStep, custom->volumeOneShot);
        const float depth = (float) custom->volumeDepth;
        const float tableVolume = limit(0.0f, 1.0f, custom->volume[(size_t) volumeStep]);
        float modulationGain = 1.0f;
        if (custom->volumeCurveType == 0)
            modulationGain = std::pow(2.0f, -0.5f * depth * (1.0f - tableVolume));
        else
            modulationGain = std::max(0.0f, 1.0f - depth * (1.0f - tableVolume) / 16.0f);
        sample *= modulationGain;
    }

    float pan = 0.0f;
    if (v.pan == 1) pan = -1.0f; else if (v.pan == 15) pan = 1.0f; else if (v.pan > 1) pan = map((float) v.pan, 1.0f, 15.0f, -1.0f, 1.0f);
    pan = std::lerp(pan, std::copysign(1.f, v.notePan), std::abs(v.notePan));
    const float left = std::sqrt(0.5f * (1.0f - pan));
    const float right = std::sqrt(0.5f * (1.0f + pan));
    return { sample * left, sample * right };
}

bool SynthEngine::noteOn(std::uint64_t id, double hz, float velocity, const Preset &p) {
    if (!id || !std::isfinite(hz) || hz <= 0 || hz >= sampleRate * .49 || hz >= outputSampleRate * .5) return false;
    if(p.kind!=PresetKind::instrument)return startSequence(id,hz,velocity,p);
    const int anchor=int(std::clamp(std::round(69+(intervalDivisions_?intervalDivisions_:12)*(std::log2(hz)-std::log2(440.))),-2048.,2048.));
    const float reference=noteFrequency(float(anchor),intervalDivisions_,0,440);if(!std::isfinite(reference) || reference<=0)return false;
    const float cents=float(1200*(std::log2(hz)-std::log2(double(reference))));
    auto &v=allocateVoice();v={};v.active=true;v.noteId=id;v.midiNote=v.inputNote=anchor;v.targetCents=cents;v.targetHz=float(hz);v.velocity=velocity;v.tone=p.tone;v.volume=p.volume;v.effect=p.effect;v.expression=p.expression;v.pan=p.pan;v.envelopeType=p.envelope;
    v.nativeSlide=true;v.slideFromNote=std::isfinite(lastNativeCents_)?float(lastNativeAnchor_):float(anchor);v.slideCentsFrom=std::isfinite(lastNativeCents_)?lastNativeCents_:cents;lastNativeAnchor_=anchor;lastNativeCents_=cents;v.noise=0x8000u;return true;
}

void SynthEngine::noteOff(std::uint64_t id) {
    for(auto &seq:sequences)if(seq.active && seq.noteId==id)seq.keyReleased=true;
    for(auto &v:voices)if(v.active && v.owner && v.noteId==id)v.keyReleased=true;
    for (auto &v : voices) if (v.active && !v.owner && !v.releasing && !v.keyReleased && v.noteId == id) {
        v.keyReleased = true;
        if(noteExtensionMode_==0)continue;
        v.releasing = true; v.releaseStart = v.env;
        if(noteExtensionMode_==2)v.releaseSecondsOverride=nativeNoteUnits/float(std::max(.0001,tempoScale));
    }
}
void SynthEngine::releaseAllNotes(std::uint64_t throughId) {
    for(auto &seq:sequences)if(seq.active && seq.noteId<=throughId)seq.keyReleased=true;
    for(auto &v:voices)if(v.active && v.owner && v.noteId<=throughId)v.keyReleased=true;
    for (auto &v : voices) if (v.active && !v.owner && v.noteId<=throughId && !v.releasing && !v.keyReleased) {
        v.keyReleased = true;
        if(noteExtensionMode_==0)continue;
        v.releasing = true; v.releaseStart = v.env;
        if(noteExtensionMode_==2)v.releaseSecondsOverride=nativeNoteUnits/float(std::max(.0001,tempoScale));
    }
}
void SynthEngine::setPitch(std::uint64_t id, double hz) {
    if (!std::isfinite(hz) || hz <= 0 || hz >= sampleRate * .49 || hz >= outputSampleRate * .5) return;
    for(auto &seq:sequences)if(seq.active && !seq.keyReleased && seq.noteId==id){
        // Preserve event intervals and avoid accumulating rounding drift on repeated edits.
        const float next=float(1200*(std::log2(hz)-std::log2(440.))-seq.rootCents);
        seq.targetCents=next;seq.rootHz=hz;for(auto &v:voices)if(v.active && !v.releasing && v.owner==seq.owner){v.targetCents=next;v.targetHz=noteFrequency(float(v.midiNote),intervalDivisions_,0,440)*float(hz/seq.referenceHz);}
    }
    for (auto &v : voices) if (v.active && !v.owner && !v.releasing && !v.keyReleased && v.noteId == id){const double reference=noteFrequency(float(v.midiNote),intervalDivisions_,0,440);v.targetCents=float(1200*(std::log2(hz)-std::log2(reference)));v.targetHz=float(hz);}
}
void SynthEngine::setNoteVolume(std::uint64_t id, float value) {
    for (auto &sequence : sequences)
        if (sequence.active && sequence.noteId == id) sequence.noteVolume = value;
    for (auto &voice : voices)
        if (voice.active && voice.noteId == id) voice.noteVolume = value;
}
void SynthEngine::setNotePan(std::uint64_t id, float value) {
    for (auto &sequence : sequences)
        if (sequence.active && sequence.noteId == id) sequence.notePan = value;
    for (auto &voice : voices)
        if (voice.active && voice.noteId == id) voice.notePan = value;
}
std::size_t SynthEngine::logicalVoices() const {
    return std::count_if(voices.begin(), voices.end(), [](auto &v) { return v.active && !v.owner && !v.releasing && !v.keyReleased; })+std::count_if(sequences.begin(),sequences.end(),[](const auto &s){return s.active && !s.keyReleased;});
}
void SynthEngine::render(float *out, int frames, const Preset &preset, float gain, float attack,
                         float release, float decay, float sustain) {
    // Levels above the native range can overload PCM. Saturate those voices
    // without changing the intentional wrap of the original levels.
    using Settings = cw::RasterSettings;
    using Tone = cw::RasterCustomTone;
    const auto strongerCustomTone = [](const CustomToneSettings &tone) {return tone.amplitude > Tone::nativeMaxAmplitude;};
    const bool extendedVolume = gain > Settings::previousMaxGain ||
        (preset.kind == PresetKind::instrument && (preset.volume > Settings::nativeMaxVolume ||
         preset.expression > Settings::nativeMaxExpression || preset.customVolumeGain > 1.f)) ||
        std::ranges::any_of(preset.customTones, strongerCustomTone);
    const auto quantize=[&](float sample) {
        if(extendedVolume)sample=std::clamp(sample,-1.f,std::nextafter(1.f,0.f));
        return quantizePcm(sample,quantizationBits);
    };
    for (int sample = 0; sample < frames; ++sample) {
        tempoScale=std::clamp(tempoBpm_+tempoIncrement_*sample,1.,1000.)/120*tempoBars_/4;
        while (renderAccumulator >= 1.) {
            if(preset.kind!=PresetKind::instrument)updateSequences(preset,sample);
            float l = 0, r = 0;
            for (auto &v : voices) if (v.active) {
                auto pair = renderVoice(v, preset, attack, decay, sustain, release, intervalDivisions_, v.targetCents, 440);
                l += pair.first; r += pair.second;
            }
            heldLeft = quantize(l * gain);
            heldRight = quantize(r * gain);
            renderAccumulator -= 1.;
        }
        out[sample * 2] = heldLeft; out[sample * 2 + 1] = heldRight;
        renderAccumulator += sampleRate / outputSampleRate;
    }
}
} // namespace cw::rastertone

namespace cw::rastertone {bool SynthEngine::isNoteHeld(std::uint64_t id) const {return id && (std::any_of(voices.begin(),voices.end(),[&](const auto &v){return v.active && !v.owner && !v.releasing && !v.keyReleased && v.noteId==id;}) || std::any_of(sequences.begin(),sequences.end(),[&](const auto &s){return s.active && !s.keyReleased && s.noteId==id;}));}}
