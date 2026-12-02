// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <atomic>
#include <filesystem>
namespace cw {
bool canStretchPart(const Document &,const std::string &clipId);
// Render only the bound sampler part before channel/mixer controls, then stretch
// it on a worker. No mutation of the source project, samples or plugin instances.
void renderStretchedPart(const Document &,const std::string &clipId,double targetBeats,
                         const std::filesystem::path &root,const std::filesystem::path &output,
                         const std::atomic<bool> *cancel=nullptr,std::atomic<float> *progress=nullptr);
// One document transaction: original part muted, new sampler track/part added;
// gain/pan automation copied, original insert routing retained (no double FX).
Document applyStretchedPart(const Document &,const std::string &clipId,double targetBeats,const std::filesystem::path &audio);
}
