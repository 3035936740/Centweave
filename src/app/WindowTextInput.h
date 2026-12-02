// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Gui.h"
#include <SDL3/SDL_events.h>

namespace cw {
inline void receiveWindowText(gui::Input &input, SDL_WindowID window, const SDL_TextInputEvent &event) {
    // Keep text already committed in this batch. Text arriving after the
    // focus boundary does not belong to the old field or the next session.
    if (!input.textOwner || input.focusLost || event.windowID != window || !event.text)
        return;
    input.text.append(event.text);
    input.composition.clear();
}
} // namespace cw
