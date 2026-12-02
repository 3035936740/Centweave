// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
// Load validation/utility definitions under the normal floating-point model.
// Complex sample arithmetic shares the synthesis kernel's model, so MSVC can
// inline its operators. Project pitch/time math and API validation stay precise.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <type_traits>
#include <vector>
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(precise, off, push)
#pragma fp_contract(on)
#endif
#include <complex>
#include <signalsmith-stretch/signalsmith-stretch.h>
#if defined(_MSC_VER) && defined(CW_STRETCH_FAST_FP)
#pragma float_control(pop)
#endif
