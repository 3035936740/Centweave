// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/WavEncoding.h"
#include "project/AudioMastering.h"
#include <atomic>
#include <filesystem>
namespace cw {
class MainThreadTasks;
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
};
bool exportProject(const Document &, const std::filesystem::path &assets,
                   const std::filesystem::path &output, const std::atomic<bool> *cancel = nullptr,
                   ExportOptions options = {});
void exportMidi(const Document &, const std::filesystem::path &output);
} // namespace cw
