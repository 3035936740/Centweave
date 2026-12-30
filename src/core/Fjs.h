// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/TuningMonzo.h"
#include <unordered_map>

namespace cw {
// Standard FJS identities are exact vectors relative to the symbol C [4].
// C [4] here has no implied absolute frequency, project reference or tuning.
PrimeMonzo fjsComma(int prime);
PrimeMonzo fjsIdentity(const FjsName &);
FjsName fjsSpelling(const PrimeMonzo &);
std::string fjsLetter(const FjsName &);
std::string fjsText(const FjsName &,bool octave=true);
PitchLinkInterval fjsInterval(const PrimeMonzo &source,const PrimeMonzo &target);
// Directed Pythagorean interval followed by its Standard FJS commas.
// An empty result leaves the original label intact.
std::string fjsExpression(const PitchLinkInterval &,bool arrows=false);
bool hasFjs(const Pattern &);
bool fjsMetadataOnly(const Document &before,const Document &after);
void validateFjs(const Pattern &);

struct FjsPitch {
    std::size_t group=0;
    std::size_t distance=0;
    std::string origin;
    std::optional<PrimeMonzo> identity,alternate;
    std::optional<FjsName> spelling,other;
    bool nominal=false,primary=false,unsupported=false;
    bool ambiguous() const {return alternate && !primary;}
};
// A background spelling pass needs no expression curves, automation, UI
// state, or pointers into the live document.
struct FjsNode {
    std::string id;
    FjsOrigin fjsOrigin;
    std::vector<PitchLink> pitchLinks;
};
std::vector<FjsNode> fjsSnapshot(const Pattern &);
// Immutable, independent of playback, zoom and the order of the note vector.
class FjsIndex {
    std::unordered_map<std::string,FjsPitch> values_;
    template<class N>void build(std::span<const N> notes);
public:
    explicit FjsIndex(std::span<const Note>);
    explicit FjsIndex(std::span<const FjsNode>);
    explicit FjsIndex(const Pattern &p):FjsIndex(p.notes){}
    const FjsPitch *find(const std::string &id) const;
    FjsOrigin detached(const Note &,int octaves=0) const;
};
void setFjsOrigin(Pattern &,const std::string &note,const FjsName &);
// Call on the final topology, before renewing IDs for a partial copy.
void reconcileFjsOrigins(std::span<Note> notes,const Pattern &before,std::string_view preferred={});
}
