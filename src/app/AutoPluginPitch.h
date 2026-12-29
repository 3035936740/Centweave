// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "analysis/PluginPitchTest.h"
#include <filesystem>
#include <memory>

namespace cw::pitchTest {
enum class AutoRoute { Unknown, Native, Adjusted, Host };
struct AutoProgress : Progress {
    // Published once before completed changes from 0 to 1. This alias
    // keeps the mapping alive while the UI reads its lock-free counter.
    std::shared_ptr<const std::atomic_uint> percent;
};
struct AutoResult {
    AutoRoute route=AutoRoute::Unknown;
    bool cached=false;
    std::string state;
    bool serumPadding=false;
    // Manual replacements have no automatic probe. Inspect the module on the load worker.
    void identifyPatchFormat(const std::filesystem::path &plugin);
    bool samePatch(const std::string &tested,const std::string &live) const;
};
// Only call from a background job. The returned snapshot always uses the
// caller's native state, even on a cache hit.
AutoResult automaticPitch(const std::filesystem::path &executable,const std::filesystem::path &cache,
                          const std::filesystem::path &plugin,int index,const std::string &state,
                          double rate,AutoProgress &progress);
int automaticPitchChild(const std::filesystem::path &plugin,const std::string &key,
                        std::size_t bytes,int index);
} // namespace cw::pitchTest
