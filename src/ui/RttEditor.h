// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalMapping.h"
#include "core/RttConstraints.h"

namespace cw {
struct RttEditor {
    std::optional<IntervalMapping> original,copy;
    IntervalMapping draft;
    std::optional<IntervalMapping> gesture;
    std::vector<IntervalMapping> undo,redo;
    std::string basis,interval="81/80",value="700c",selected="3/2",dragging;
    std::string error,notice,readOnly;
    bool listen=false,showMatrix=false,precise=false,focus=false,jumpToImpact=false;
    std::size_t historyLimit=200;
    float scroll=0.,height=360.f;
    std::optional<NominalImpact> impact;
    explicit RttEditor(std::optional<IntervalMapping> source);
    void store(IntervalMapping);
    void recall(bool forward);
    void startDrag(std::string row);
    void drag(double cents);
    void endDrag(bool cancel);
    void select(const std::string &row);
    void resetUi();
    double current(const std::string &row) const;
};
}
