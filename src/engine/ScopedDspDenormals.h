// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#if defined(_M_X64) || defined(__SSE2__)
#include <xmmintrin.h>
#endif
namespace cw {
// Match miniaudio's normal callback denormal policy in standalone/offline DSP.
// No global setting, rounding change, allocation or lock; restore the caller.
class ScopedDspDenormals {
#if defined(_M_X64) || defined(__SSE2__)
    unsigned previous_=_mm_getcsr();
    bool changed_=(previous_&0x8040u)!=0x8040u;
public:
    ScopedDspDenormals() noexcept {if(changed_)_mm_setcsr(previous_|0x8040u);}
    ~ScopedDspDenormals(){if(changed_)_mm_setcsr(previous_);}
#else
public:
    ScopedDspDenormals() noexcept=default;
#endif
    ScopedDspDenormals(const ScopedDspDenormals &)=delete;
    ScopedDspDenormals &operator=(const ScopedDspDenormals &)=delete;
};
}
