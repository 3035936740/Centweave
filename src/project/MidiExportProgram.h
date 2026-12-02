// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
namespace cw {
// Only SF2 bank/preset fields designate MIDI programs. Plugin preset is its
// factory/sub-plugin index; RasterTone and sampler state are not GM programs.
inline MidiProgramSelection initialMidiExportProgram(const Channel &channel,bool &nativePresetsOmitted){
    if(channel.kind!="sf2"){nativePresetsOmitted=true;return {};}
    if(channel.bank<0 || channel.bank>16383 || channel.preset<0 || channel.preset>127)
        throw std::runtime_error("MIDI bank/preset is outside the representable range; original project preserved");
    return {unsigned(channel.bank),unsigned(channel.preset)};
}
}
