// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"

namespace cw {
// Accept Scala text or a standalone keyboardMapping object from project JSON.
KeyboardMapping parseMappingFile(const std::string &text);
}
