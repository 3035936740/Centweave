// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace cw {
// Standard FJS. The octave belongs to the letter, not to the nearest
// sounding MIDI key. Preserve both fields verbatim when editing a root.
struct FjsName {
    int letter=0, accidental=0, octave=4; // C D E F G A B
    std::string upper,lower;
    bool operator==(const FjsName &) const=default;
};
struct FjsOrigin {
    std::shared_ptr<const FjsName> name;
    explicit operator bool() const {return bool(name);}
    bool operator==(const FjsOrigin &other) const {
        return name==other.name || (name && other.name && *name==*other.name);
    }
};
struct FjsSettings {
    bool enabled=false;
    // Retained for older projects. New candidates follow the interval space.
    std::vector<int> primes{5,7,13};
    bool expandExpressions=false;
    bool operator==(const FjsSettings &) const=default;
};
}
