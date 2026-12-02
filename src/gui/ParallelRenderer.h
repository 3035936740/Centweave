// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <memory>
#include <span>
namespace cw::gui {
// GUI-owned persistent workers. Each owns disjoint surface rows and replays the
// same painter order. No SDL, plugin or audio interfaces are called by workers.
class ParallelRenderer {
public:
    explicit ParallelRenderer(unsigned workers=0,std::size_t threshold=2048);
    ~ParallelRenderer();
    ParallelRenderer(const ParallelRenderer &)=delete;
    unsigned render(Surface &,std::span<const DrawList *const>,float scale,Rgba background);
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
