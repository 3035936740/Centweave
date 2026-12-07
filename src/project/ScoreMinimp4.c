// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define MINIMP4_IMPLEMENTATION
#include <minimp4.h>

void cw_mp4_trim_audio(MP4E_mux_t *mux, int track, unsigned skip, unsigned duration)
{
    track_t *audio = ((track_t *)mux->tracks.data) + track;
    audio->edit_skip = skip;
    audio->edit_duration = duration;
}

void cw_mp4_discard(MP4E_mux_t *mux)
{
    // Skip building and writing the index for an export that will be removed.
    mux->enable_fragmentation = 1;
    MP4E_close(mux);
}
