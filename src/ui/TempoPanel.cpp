// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
namespace cw {
void AppShell::tempoPanel() {
    if (!tempoOpen_) return;
    if (!g().down(0)) finishAutomationDrag();
    auto &rect = dialogRect("tempo", 660, 370);
    if (g().beginWindow("tempo", L("Tempo map"), rect, &tempoOpen_, gui::WindowNone, gui::Icon::Tempo, {465, 250})) {
        const auto area = g().windowContent().shrink(12, 10);
        tempoAutomationCanvas(area, true);
    }
    g().endWindow();
}
} // namespace cw
