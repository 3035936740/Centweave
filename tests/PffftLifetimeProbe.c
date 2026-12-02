/* Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
void *cw_pffft_probe_malloc(size_t);
void cw_pffft_probe_free(void *);
/* Substitute the allocator implementation in this test executable, not the
 * FFT itself. All callers, including the real synthesis adapter, use it. */
#define malloc cw_pffft_probe_malloc
#define free cw_pffft_probe_free
#include CW_PFFFT_COMMON_SOURCE
#undef malloc
#undef free
