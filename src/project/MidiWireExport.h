// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <vector>
namespace cw {
// Offline source compilation: preserves MIDI channels, does not load SDKs or
// apply VST3 parameter-queue ordering restrictions. Never use as an audio plan.
RenderPlan compileMidiWirePlayback(const Document &,double,const PlaybackCancellation & = {});
struct MidiExportReport;
struct MidiTuningPlan;

enum class MidiFileFormat { Compatible, Mts, Pitch79, MtsBulk };

// The default file uses channel pitch wheels, never plugin-specific
// calibration. Zero requests automatic range selection. Keep ordinary bends
// compatible with players that ignore RPN 0 and assume two semitones.
struct MidiBendRange {
    int fixedSemitones = 0;
    MidiFileFormat format = MidiFileFormat::Compatible;
    void validate() const {
        if (format!=MidiFileFormat::Compatible && format!=MidiFileFormat::Mts && format!=MidiFileFormat::Pitch79 &&
            format!=MidiFileFormat::MtsBulk)
            throw std::invalid_argument("Unknown MIDI file format");
        if (fixedSemitones<0 || fixedSemitones>127)
            throw std::invalid_argument("Invalid MIDI pitch bend range");
    }
    int forTrajectory(double key,double low,double high) const {
        const double down=key-low, up=high-key;
        if (fixedSemitones) {
            if (std::max(down,up)>fixedSemitones+1.e-9)
                throw std::runtime_error("A note exceeds the fixed MIDI bend range. Increase it or use automatic range.");
            return fixedSemitones;
        }
        // Keep a full +/-2 sweep playable on receivers that ignore RPN.
        // +200 cents is one LSB short at full scale (about 0.0244 cents).
        if (std::max(down,up)<=2+1.e-9) return 2;
        // Positive pitch wheel has 8191 steps, negative has 8192.
        const double extent=std::max(down,up*8192/8191);
        if (extent>127)
            throw std::runtime_error("MIDI note trajectory exceeds a 0-127 key with +/-127-semitone bend; original project preserved");
        return std::max(2,int(std::ceil(extent)));
    }
    static int wheel(double semitones,int range) {
        const auto value=std::lround(8192+semitones*8192/range);
        // An exact positive endpoint on a MIDI 1.0 device is one LSB
        // beyond full scale. Account for this error in MidiExportReport.
        if (value==16384 && semitones<=range+1.e-9) return 16383;
        if (value<0 || value>16383)
            throw std::runtime_error("MIDI pitch cannot be represented by negotiated bend range");
        return int(value);
    }
};
void exportMidiForReceiver(const Document &,const std::filesystem::path &,MidiBendRange,
    MidiExportReport *report=nullptr,const std::atomic<bool> *cancel=nullptr,
    bool audiblePreRoll=false,std::atomic<float> *progress=nullptr);
inline void advanceMidiExport(std::atomic<float> *progress,float fraction) {
    if(progress && fraction>progress->load(std::memory_order_relaxed))
        progress->store(fraction,std::memory_order_relaxed);
}
// Encoded MTrk contents, one isolated MIDI port per instrument/Clip/repetition.
// When collecting pre-roll, return no tracks if any Clip must be expanded.
std::vector<std::vector<unsigned char>> compileMidiWireTracks(const Document &,const RenderPlan &,
    MidiExportReport &,const std::atomic<bool> *cancel=nullptr,
    std::set<std::string> *requiredPreRoll=nullptr,std::atomic<float> *progress=nullptr);
std::vector<std::vector<unsigned char>> compileMidiWireTracks(const Document &,const RenderPlan &,
    MidiExportReport &,const std::atomic<bool> *cancel,std::set<std::string> *requiredPreRoll,
    std::atomic<float> *progress,MidiBendRange,MidiTuningPlan *tunings=nullptr);
}
