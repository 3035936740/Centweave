// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/WavEncoding.h"
#include "project/AudioMastering.h"
#include <atomic>
#include <filesystem>
#include <optional>
namespace cw {
class MainThreadTasks;
struct MidiExportPreRoll {
    std::string clipId,patternName,trackName;
    double sourceBeat=0,arrangementBeat=0;
    unsigned midiChannel=0,cycle=0;
    bool opaqueSysEx=false;
};
struct MidiExportReport {
    bool completed=false;
    std::size_t ports=0,notes=0,peakVoices=0;
    double maximumPitchErrorCents=0;
    bool sourceChannelsPreserved=false;
    bool nativePresetsOmitted=false;
    std::optional<MidiExportPreRoll> preRoll;
    std::size_t expandedPreRollClips=0;
    double preRollLeadBeats=0;
};
struct ExportOptions {
    int sampleRate = 48000;
    double tailSeconds = 3;
    WavEncoding wavEncoding = WavEncoding::Float32;
    bool automaticTail = false; // tailSeconds becomes the minimum, with a 120s cap.
    double silenceThresholdDb = -100;
    double silenceWindowSeconds = .5;
    MainThreadTasks *mainThreadTasks=nullptr; // Owner must pump until export completes.
    std::filesystem::path workerExecutable; // Non-empty isolates plugins during audio export.
    AudioMasteringOptions mastering;
    AudioMasteringReport *masteringReport=nullptr; // Worker writes; owner reads only after joining its export future.
    MidiExportReport *midiReport=nullptr;
    bool audibleMidiPreRoll=false;
    double fromBeat=0, toBeat=-1; // A fixed audio range trims at its end.
    bool masterEffects=true, insertEffects=true;
    unsigned audioChannels=2;
    WavEncoding flacEncoding=WavEncoding::Pcm24;
    int flacCompression=5, lossyBitrateKbps=0;
    std::atomic<float> *progress=nullptr;
};
bool exportProject(const Document &, const std::filesystem::path &assets,
                   const std::filesystem::path &output, const std::atomic<bool> *cancel = nullptr,
                   ExportOptions options = {});
void exportMidi(const Document &, const std::filesystem::path &output, MidiExportReport *report=nullptr,
                const std::atomic<bool> *cancel=nullptr, bool audiblePreRoll=false, std::atomic<float> *progress=nullptr);
} // namespace cw
