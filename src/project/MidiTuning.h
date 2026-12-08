// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "project/MidiImport.h"

namespace cw {
// Track selection is one-based, as in the import dialog. Zero includes every track.
MidiTuningEstimate inferMidiTuning(const Document &, std::span<const Pattern>, const ImportedMidi &, int track = 0);
}
