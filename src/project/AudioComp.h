// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <atomic>
#include <filesystem>
namespace cw {
struct CompSeam {std::uint64_t halfOverlap=0,edgeFade=0;bool operator==(const CompSeam &) const=default;};
std::vector<CompSeam> planCompSeams(const AudioComp &);
// Worker only; dry stereo float WAV, constant output length, original sources untouched.
void renderAudioComp(const AudioComp &,const std::filesystem::path &base,const std::filesystem::path &output,
                     const std::atomic<bool> *cancel=nullptr,std::atomic<float> *progress=nullptr);
// The recipe must still match; one undoable output/source-mute transaction.
Document applyAudioComp(const Document &,const AudioComp &,const std::filesystem::path &output);
}
