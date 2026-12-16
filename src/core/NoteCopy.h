// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AdaptiveJI.h"
#include <algorithm>
#include <unordered_map>

namespace cw {
inline bool hasNoteReferences(const Note &note) {
    return note.adaptive || note.slide.has_value() || !note.diagramParent.empty() || !note.pitchLinks.empty() || note.pitchLinkAnchor;
}

// Only edges inside the copied group survive. A slide without its target remains editable.
inline void remapCopiedNote(Note &note, const auto &lookup) {
    if (note.adaptive) remapAdaptive(note,lookup);
    if (!note.pitchLinks.empty()) remapPitchLinks(note,lookup);
    if (note.slide) note.slide->target=lookup(note.slide->target);
    if (!note.diagramParent.empty()) {
        note.diagramParent=lookup(note.diagramParent);
        if (note.diagramParent.empty()) {
            note.diagramInterval.reset();
            note.diagramRatio.clear();
        }
    }
}

inline void renewNoteIds(std::vector<Note> &notes) {
    const bool linked=std::ranges::any_of(notes,hasNoteReferences);
    std::unordered_map<std::string,std::string> ids;
    if (linked) ids.reserve(notes.size());
    for (auto &note:notes) {
        auto id=newId();
        if (linked) ids.emplace(note.id,id);
        note.id=std::move(id);
    }
    if (linked) for (auto &note:notes) remapCopiedNote(note,[&](std::string_view source) {
        const auto found=ids.find(std::string(source));
        return found==ids.end()?std::string{}:found->second;
    });
}
} // namespace cw
