// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "project/MidiWireExport.h"
namespace cw {
enum class MidiTuningFormat { Scala, AnaMark, SonicWeave };
struct MidiTuningBundle {
    MidiTuningFormat format = MidiTuningFormat::Scala;
    bool includeMapping = true;
};
void exportMidiBundle(const Document &,const std::filesystem::path &,MidiBendRange,MidiTuningBundle,
                      MidiExportReport * = nullptr,const std::atomic<bool> * = nullptr,
                      bool audiblePreRoll=false,std::atomic<float> *progress=nullptr);
}
