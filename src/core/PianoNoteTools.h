// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <span>
#include <unordered_set>

namespace cw {

enum class PianoNoteTool { Legato, Articulate, Chop, Glue, Arpeggiate, Strum, Flam,
                          Claw, Limit, Flip, Random, Levels, Lfo };
enum class PianoNoteProperty { Velocity, Pan, Pitch, Volume, Pressure, Brightness };

struct PianoNoteToolSettings {
    double step=.25, gate=80., spacing=0., variation=0.;
    double pan=0., velocity=100., volume=0., brightness=0., pressure=0., pitch=0.;
    double lowest=-3600., highest=3600., transpose=0., fine=0., center=50., gain=100., offset=0., tension=0.;
    double phase=0., rate=1., endRate=1., amount=25., endAmount=25.;
    int seed=1, bars=4, octaves=1, order=0, snap=0, waveform=0, polyphony=1;
    PianoNoteProperty property=PianoNoteProperty::Velocity;
    bool keepEnd=false, keepStarts=false, alternate=false, horizontal=true, vertical=false,
         generate=false, quantizePitch=true, sweep=false, merge=false, useNoteLength=true;
};

std::unordered_set<std::string> pianoToolTargets(const Pattern &, const std::unordered_set<std::string> &,
                                                 std::string_view channel);

void applyPianoNoteTool(Pattern &, const Document &, std::string_view channel,
                       const std::unordered_set<std::string> &, PianoNoteTool,
                       const PianoNoteToolSettings &, std::span<const Marker> pitchMarkers={},
                       std::span<const Marker> meterMarkers={});

} // namespace cw
