// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/NotePitchCurve.h"
#include <cmath>

namespace cw {
inline bool canLinkNoteSlide(const Note &source, const Note &target) {
    return source.id != target.id && source.channelId == target.channelId &&
        target.start.value() - source.start.value() >= .000002;
}

inline double noteSlideStart(const Note &source, const Note &target) {
    const auto end = source.start.value() + source.duration.value();
    const auto arrival = target.start.value();
    if (arrival - end >= .000002) return end;
    return std::max(source.start.value(), arrival - std::min(.25, source.duration.value()));
}

inline double authoredNotePitchOffset(const Note &note, double elapsed,double initialBend=0.) {
    return notePitchCurveAt(note,elapsed,initialBend)+
        (note.glideBeats>0?note.glideCents*std::clamp(elapsed/note.glideBeats,0.,1.):0.);
}

// Entries are note indices. The pattern's note count denotes an unlinked note.
// An empty vector denotes a pattern without any slide links.
std::vector<std::size_t> noteSlideDestinations(const Pattern &, bool audibleOnly);
struct NoteSlideEntry {
    double volume=1.;
    double bend=0.;
};
// Each note without an authored start value continues the preceding note's
// control state at departure; standalone notes keep their usual defaults.
std::vector<NoteSlideEntry> noteSlideEntries(const Pattern &,std::span<const std::size_t> destinations);

// The editable notes remain separate. Playback uses one voice per chain, from
// its first onset through the last node's release.
void bakeNoteSlides(Pattern &, double referenceHz);
}
