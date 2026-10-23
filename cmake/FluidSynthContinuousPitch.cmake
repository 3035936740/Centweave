# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later
# Local modification to FluidSynth 2.6.1. Preserve the upstream LGPL notices.
# Generate a patched build copy; never rewrite the downloaded upstream source.
set(cw_fluid_input "${DEPS}/fluidsynth/src/rvoice/fluid_rvoice.c")
file(SHA256 "${cw_fluid_input}" cw_fluid_hash)
if(NOT cw_fluid_hash STREQUAL "fbc266fa8b48c7458dbcf87634c863b61c2dca525d74453656dff680b90c42cd")
 message(FATAL_ERROR "FluidSynth continuous-pitch patch requires the pinned 2.6.1 source")
endif()
file(READ "${cw_fluid_input}" cw_fluid_text)
string(REPLACE "voice->dsp.phase_incr = fluid_ct2hz_real(" "voice->dsp.phase_incr = fluid_ct2hz_continuous(" cw_fluid_text "${cw_fluid_text}")
set(cw_fluid_helper [=[
/* Centweave modification, Copyright (c) 2026 BingAlpha, LGPL-2.1-or-later.
 * Preserve fractional cents in sample phase increments. Upstream's lookup
 * conversion truncates cents; envelopes, filters and SF2 parsing are unchanged. */
static fluid_real_t fluid_ct2hz_continuous(fluid_real_t cents)
{
    return (fluid_real_t)(440.0 * exp2(((double)cents - 6900.0) / 1200.0));
}

]=])
string(REPLACE "static void fluid_rvoice_noteoff_LOCAL" "${cw_fluid_helper}static void fluid_rvoice_noteoff_LOCAL" cw_fluid_text "${cw_fluid_text}")
set(cw_fluid_output "${CMAKE_BINARY_DIR}/generated/fluidsynth/fluid_rvoice.c")
set(cw_fluid_existing "")
if(EXISTS "${cw_fluid_output}")
 file(READ "${cw_fluid_output}" cw_fluid_existing)
endif()
if(NOT cw_fluid_existing STREQUAL cw_fluid_text)
 file(WRITE "${cw_fluid_output}" "${cw_fluid_text}")
endif()
get_target_property(cw_fluid_source_dir libfluidsynth-OBJ SOURCE_DIR)
get_target_property(cw_fluid_sources libfluidsynth-OBJ SOURCES)
set(cw_fluid_replaced OFF)
set(cw_fluid_patched_sources "")
foreach(cw_fluid_source IN LISTS cw_fluid_sources)
 if(cw_fluid_source MATCHES "(^|/)rvoice/fluid_rvoice.c$")
  list(APPEND cw_fluid_patched_sources "${cw_fluid_output}")
  set(cw_fluid_replaced ON)
 elseif(IS_ABSOLUTE "${cw_fluid_source}" OR cw_fluid_source MATCHES "^\\$<")
  list(APPEND cw_fluid_patched_sources "${cw_fluid_source}")
 else()
  list(APPEND cw_fluid_patched_sources "${cw_fluid_source_dir}/${cw_fluid_source}")
 endif()
endforeach()
if(NOT cw_fluid_replaced)
 message(FATAL_ERROR "FluidSynth rvoice source was not found; patch not applied")
endif()
set_property(TARGET libfluidsynth-OBJ PROPERTY SOURCES "${cw_fluid_patched_sources}")
