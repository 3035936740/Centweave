#pragma once

#include "PresetLibrary.h"
#include <cstdint>
#include <array>

namespace lovely
{
class SynthEngine
{
public:
    void prepare(double newSampleRate);
    void reset();
    void render(float *, int, const Preset &, float gain, float attack, float release,
                float decay = 0, float sustain = 1);
    bool noteOn(std::uint64_t id, double hz, float velocity, const Preset &);
    void noteOff(std::uint64_t id);
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX); // Centweave: release without resetting oscillator/history.
    void setPitch(std::uint64_t id, double hz);
    std::size_t logicalVoices() const;
    bool isNoteHeld(std::uint64_t) const;

private:
    struct Voice
    {
        std::uint64_t noteId = 0;
        float targetCents = 0;
        bool active = false;
        bool releasing = false;
        int midiNote = 60, inputNote = 60, tone = 0, effect = 0, volume = 4, expression = 12;
        int pan = 0, envelopeType = 0, owner = 0, lane = -1;
        float velocity = 1.0f, env = 0.0f, releaseStart = 1.0f;
        // phase is a sample counter modulo the currently latched period,
        // matching Pyxel/Doxel 1.3.2's Oscillator::Output.
        double phase = 0.0, phaserPhase = 0.0, age = 0.0;
        float latchedHz = 0.0f;
        double volumeTableAge = 0.0;
        float releaseSecondsOverride = -1.0f;
        float slideFromNote = 60.0f;
        uint32_t noise = 0x8000u;
        int noiseOutput = 0;
        float noiseSample = 0.0f;
        // State used by Doxel's high-register noise paths.  The normal noise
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
        int owner = 0, inputNote = 60, nextEvent = 0;
        double samplePosition = 0.0;
    };

    std::array<Voice, 64> voices {};
    std::array<Sequence, 12> sequences {};
    // libdoxelcore's AUDIO_SAMPLE_RATE is fixed at 22050. Keep synthesis at
    // that rate and sample/hold it into the DAW's rate to preserve LC2 grit.
    double sampleRate = 22050.0;
    double outputSampleRate = 44100.0;
    double renderAccumulator = 1.0;
    float heldLeft = 0.0f, heldRight = 0.0f;
    int quantizationBits = 16;
    int ownerCounter = 1;
    int lastInstrumentNote = -1;
    double tempoScale = 1.0;
    int instrumentExtensionMode = 0;
    bool connectionSmoothingEnabled = false;

    Voice& allocateVoice();
    void startVoice(int note, int inputNote, float velocity, int tone, int volume, int effect,
                    int expression, int pan, int envelope, int owner, int lane);
    void releaseNote(int inputNote, int extensionMode);
    void startSequence(int inputNote, const Preset&);
    void updateSequences(const Preset&, int sampleOffset);
    std::pair<float, float> renderVoice(Voice&, const Preset&, float attack, float decay,
                                       float sustain, float release,
                                       int equalDivisions, float centsOffset, float referenceHz);
    float oscillator(Voice&, float normalizedPhase, const Preset&) noexcept;
    static float noteFrequency(float note, int equalDivisions, float centsOffset, float referenceHz) noexcept;
};
} // namespace lovely
