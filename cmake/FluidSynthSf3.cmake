# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later
# Keep upstream SF3 parsing, sample caching, loop points and voice handling.
# Replace only the disabled Vorbis reader in the pinned FluidSynth build.
set(cw_sffile "${DEPS}/fluidsynth/src/sfloader/fluid_sffile.c")
file(SHA256 "${cw_sffile}" cw_sffile_hash)
if(NOT cw_sffile_hash STREQUAL "261e0562bb2f417e773f5cca91c747d1809e9ed3f5d876c9aaf87aabe1ef8329")
 message(FATAL_ERROR "SF3 support requires the pinned FluidSynth 2.6.1 loader")
endif()
file(READ "${cw_sffile}" cw_sffile_src)
string(REPLACE "#if !LIBSNDFILE_SUPPORT" "#if 0 /* Centweave: built-in Vorbis reader below */" cw_sffile_src "${cw_sffile_src}")
set(cw_stub [=[static int fluid_sffile_read_vorbis(SFData *sf, unsigned int start_byte, unsigned int end_byte, short **data)
{
    return -1;
}]=])
set(cw_reader [=[
/* Centweave modification, Copyright (c) 2026 BingAlpha, LGPL-2.1-or-later.
 * This runs during sound bank preparation, never in the audio callback. */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"
#include <limits.h>

static int fluid_sffile_read_vorbis(SFData *sf, unsigned int start_byte, unsigned int end_byte, short **data)
{
    unsigned int bytes, frames;
    unsigned char *encoded;
    stb_vorbis *decoder = NULL;
    short *pcm = NULL;
    int ok, result = -1;

    /* FluidSynth has already converted shdr's exclusive end to inclusive. */
    if(end_byte < start_byte || end_byte >= sf->samplesize || end_byte - start_byte >= INT_MAX)
        return -1;
    bytes = end_byte - start_byte + 1;
    encoded = FLUID_ARRAY(unsigned char, bytes);
    if(!encoded) return -1;
    fluid_rec_mutex_lock(sf->mtx);
    ok = sf->fcbs->fseek(sf->sffd, (fluid_long_long_t)sf->samplepos + start_byte, SEEK_SET) != FLUID_FAILED &&
         sf->fcbs->fread(encoded, bytes, sf->sffd) != FLUID_FAILED;
    fluid_rec_mutex_unlock(sf->mtx);
    if(!ok) goto done;
    decoder = stb_vorbis_open_memory(encoded, (int)bytes, NULL, NULL);
    if(!decoder || stb_vorbis_get_info(decoder).channels != 1) goto done;
    frames = stb_vorbis_stream_length_in_samples(decoder);
    if(!frames || frames > INT_MAX / sizeof(short)) goto done;
    pcm = FLUID_ARRAY(short, frames);
    if(!pcm || stb_vorbis_get_samples_short_interleaved(decoder, 1, pcm, (int)frames) != (int)frames)
        goto done;
    *data = pcm;
    pcm = NULL;
    result = (int)frames;
done:
    if(decoder) stb_vorbis_close(decoder);
    FLUID_FREE(pcm);
    FLUID_FREE(encoded);
    return result;
}
]=])
string(FIND "${cw_sffile_src}" "${cw_stub}" cw_stub_pos)
if(cw_stub_pos LESS 0)
 message(FATAL_ERROR "FluidSynth Vorbis reader stub not found")
endif()
string(REPLACE "${cw_stub}" "${cw_reader}" cw_sffile_src "${cw_sffile_src}")
set(cw_sf3 "${CMAKE_BINARY_DIR}/generated/fluidsynth/fluid_sffile.c")
file(CONFIGURE OUTPUT "${cw_sf3}" CONTENT "${cw_sffile_src}" @ONLY)
get_target_property(cw_sources libfluidsynth-OBJ SOURCES)
list(FIND cw_sources "${cw_sffile}" cw_source_pos)
if(cw_source_pos LESS 0)
 message(FATAL_ERROR "FluidSynth loader not found in target")
endif()
list(REMOVE_ITEM cw_sources "${cw_sffile}")
set_property(TARGET libfluidsynth-OBJ PROPERTY SOURCES "${cw_sources}")
target_sources(libfluidsynth-OBJ PRIVATE "${cw_sf3}")
set_source_files_properties("${cw_sf3}" TARGET_DIRECTORY libfluidsynth-OBJ PROPERTIES
 INCLUDE_DIRECTORIES "${DEPS}/stb-vorbis;${DEPS}/fluidsynth/src/sfloader")
if(NOT MSVC)
 set_property(SOURCE "${cw_sf3}" TARGET_DIRECTORY libfluidsynth-OBJ APPEND PROPERTY COMPILE_OPTIONS -std=gnu99)
endif()
