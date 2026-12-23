// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "instruments/rastertone/Preset.h"
#include <cstdint>
#include <limits>
#include <array>

namespace cw::rastertone
{
class SynthEngine
{
public:
    void prepare(double newSampleRate);
    void reset();
    // Centweave: configure while stopped; only a rate change resets DSP history.
    void configureRendering(double internalRate,int bits,int extension,bool smoothing);
    void configureIntervalTuning(int divisions); // Non-realtime, before notes.
    void setTiming(double bpm,double bars,double bpmIncrement=0) noexcept;
    void render(float *, int, const Preset &, float gain, float attack, float release,
                float decay = 0, float sustain = 1);
    bool noteOn(std::uint64_t id, double hz, float velocity, const Preset &);
    void noteOff(std::uint64_t id);
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX); // Centweave: release without resetting oscillator/history.
    void setPitch(std::uint64_t id, double hz);
    void setNoteVolume(std::uint64_t id, float value);
    void setNotePan(std::uint64_t id, float value);
    std::size_t logicalVoices() const;
    bool isNoteHeld(std::uint64_t) const;

private:
    struct Voice
    {
        std::uint64_t noteId = 0;
        float targetCents = 0,targetHz=0;
        bool active = false;
        bool releasing = false;
        bool keyReleased = false; // Native cell tails outlive their host note identity.
        int midiNote = 60, inputNote = 60, tone = 0, effect = 0, volume = 4, expression = 12;
        float pan = 0.f;
        int envelopeType = 0, lane = -1;
        std::uint64_t owner=0;
        float velocity = 1.0f, noteVolume = 1.0f, notePan = 0.0f, env = 0.0f, releaseStart = 1.0f;
        // phase is a sample counter modulo the currently latched period,
        // matching the oscillator output phase.
        double phase = 0.0, phaserPhase = 0.0, age = 0.0;
        float latchedHz = 0.0f;
        double volumeTableAge = 0.0;
        float releaseSecondsOverride = -1.0f;
        float slideFromNote = 60.0f,slideCentsFrom=0;
        bool nativeSlide=false;
        uint32_t noise = 0x8000u;
        int noiseOutput = 0;
        float noiseSample = 0.0f;
        // State used by high-register noise paths.  The normal noise
        // switches from eight compensated one-pole filters to a biquad, while
        // short noise accumulates a fractional number of LFSR clocks.
        float noiseHighpassState = 0.0f;
        float noiseBiquadX1 = 0.0f, noiseBiquadX2 = 0.0f;
        float noiseBiquadY1 = 0.0f, noiseBiquadY2 = 0.0f;
        float shortNoiseClockRemainder = 0.0f;
        double noisePhase = 1.0, effectAge = 0.0;
    };

    struct Sequence
    {
        bool active = false;
        std::uint64_t owner=0,noteId=0;
        bool keyReleased=false;
        int transpose=0,nextEvent=0;
        double rootCents=0,rootHz=0,referenceHz=440;
        float targetCents=0,velocity=1,noteVolume=1,notePan=0;
        double samplePosition = 0.0;
    };

    std::array<Voice, 64> voices {};
    std::array<Sequence, 12> sequences {};
    // The default synthesis rate is fixed at 22050. Keep synthesis at
    // that rate and sample/hold it into the DAW's rate to preserve native grit.
    double sampleRate = 22050.0;
    double outputSampleRate = 44100.0;
    double renderAccumulator = 1.0;
    float heldLeft = 0.0f, heldRight = 0.0f;
    int quantizationBits = 16,intervalDivisions_=12;
    int lastNativeAnchor_=69;
    float lastNativeCents_=std::numeric_limits<float>::quiet_NaN();
    int noteExtensionMode_=-1; // -1 preserves Centweave's earlier gated Note Off.
    double tempoBpm_=120,tempoBars_=4,tempoIncrement_=0;
    std::uint64_t ownerCounter = 1;
    double lastInstrumentNote = std::numeric_limits<double>::quiet_NaN();
    double tempoScale = 1.0;
    int instrumentExtensionMode = 0;
    bool connectionSmoothingEnabled = false;

    Voice& allocateVoice();
    Voice& startVoice(int note, int inputNote, float velocity, int tone, int volume, int effect,
                    int expression, int pan, int envelope, std::uint64_t owner, int lane);
    void releaseNote(int inputNote, int extensionMode);
    bool startSequence(std::uint64_t id,double hz,float velocity,const Preset&);
    void updateSequences(const Preset&, int sampleOffset);
    std::pair<float, float> renderVoice(Voice&, const Preset&, float attack, float decay,
                                       float sustain, float release,
                                       int equalDivisions, float centsOffset, float referenceHz);
    float oscillator(Voice&, float normalizedPhase, const Preset&) noexcept;
    static float noteFrequency(float note, int equalDivisions, float centsOffset, float referenceHz) noexcept;
};
} // namespace cw::rastertone
