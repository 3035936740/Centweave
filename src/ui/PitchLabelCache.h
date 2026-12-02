// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <bit>
#include <vector>
namespace cw {
// GUI-owned bounded four-way cache. Projection, font, DPI and view mode do not
// affect the two canonical strings. References survive until their slot is reused.
class PitchLabelCache {
 struct Entry {std::uint64_t hz=0,reference=0,age=0;bool flats=false;PitchLabel label;};
 std::vector<Entry> entries_;std::size_t mask_;std::uint64_t clock_=0,misses_=0;
 static std::uint64_t mix(std::uint64_t v){v^=v>>30;v*=0xbf58476d1ce4e5b9ULL;v^=v>>27;v*=0x94d049bb133111ebULL;return v^(v>>31);}
public:
 explicit PitchLabelCache(std::size_t sets=4096):mask_(0){if(!sets || sets>4096)throw std::invalid_argument("Invalid pitch label cache size");mask_=std::bit_ceil(sets)-1;entries_.resize((mask_+1)*4);}
 const PitchLabel &get(double hz,double reference,bool flats){
  const auto a=std::bit_cast<std::uint64_t>(hz),b=std::bit_cast<std::uint64_t>(reference);
  auto *bucket=entries_.data()+((mix(a)^std::rotl(mix(b),19)^std::uint64_t(flats))&mask_)*4;auto *slot=bucket;
  for(unsigned i=0;i<4;++i){auto &e=bucket[i];if(e.age && e.hz==a && e.reference==b && e.flats==flats){e.age=++clock_;return e.label;}if(e.age<slot->age)slot=&e;}
  // Format before mutating a slot, preserving the previous valid entry on error.
  auto label=describePitch(hz,reference,flats);slot->label=std::move(label);slot->hz=a;slot->reference=b;slot->flats=flats;slot->age=++clock_;++misses_;return slot->label;
 }
 std::uint64_t misses()const{return misses_;}
};
}
