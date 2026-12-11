// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <memory>
#include <fluidsynth/types.h>
namespace cw {
struct Sf2AssetContent;
// Non-realtime only. Equal complete bytes share an opaque immutable identity,
// independent of pathname, modification time or SF2 sample metadata. The pool
// holds weak references; unused content is reclaimed on the owning thread.
using Sf2AssetIdentity=std::shared_ptr<const Sf2AssetContent>;
Sf2AssetIdentity identifySf2Asset(const std::filesystem::path &);
bool matchesSf2Asset(const std::filesystem::path &,const Sf2AssetIdentity &);
int loadSf2Asset(fluid_synth_t *,fluid_settings_t *,const Sf2AssetIdentity &);
void deleteSf2Synth(fluid_synth_t *) noexcept;
}
