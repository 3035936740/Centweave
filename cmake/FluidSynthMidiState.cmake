# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: LGPL-2.1-or-later
# An internal-layout adapter must be rebuilt against the audited fixed source.
file(SHA256 "${DEPS}/fluidsynth/src/synth/fluid_chan.h" cw_fluid_channel_hash)
file(SHA256 "${DEPS}/fluidsynth/src/synth/fluid_synth.h" cw_fluid_synth_hash)
file(SHA256 "${DEPS}/fluidsynth/src/synth/fluid_voice.h" cw_fluid_voice_hash)
file(SHA256 "${DEPS}/fluidsynth/src/rvoice/fluid_rvoice_event.h" cw_fluid_event_hash)
# Hashes filled from the immutable dependency during this change.
if(NOT cw_fluid_channel_hash STREQUAL "3ec51e41e3bfffad0a991c3b25bbfb33ea663ef43cd43c76ecdb74547aec40e1" OR NOT cw_fluid_synth_hash STREQUAL "8f094b1e9d88a1ad54ae472f6f7100ac296dfbe38cfb82c9294134d44abc242d" OR NOT cw_fluid_voice_hash STREQUAL "1cf48077d5c6c0c5ecfb0c0719d184ec908bf358ae143d54e377e164d359dcec" OR NOT cw_fluid_event_hash STREQUAL "1126d14276d9967834cff403713fc92643e38449bf428d9745c94ecff818bcb1")
 message(FATAL_ERROR "FluidSynth MIDI state adapter requires the pinned 2.6.1 internal headers")
endif()
target_sources(libfluidsynth-OBJ PRIVATE "${CMAKE_SOURCE_DIR}/src/instruments/sf2/FluidMidiState.c")
foreach(cw_header IN ITEMS
 "rvoice/fluid_rvoice.h|a2559de4090e70ba9b2f05afad442dcbcad0d7ec3d7cccd9598bad9c76e80027"
 "rvoice/fluid_iir_filter.h|d4c6677f797d0f1d12ed765813a764dde64e1a8b3ba81568bd7085ba5f43afca"
 "sfloader/fluid_sfont.h|2c38089b207c526e3e336a5aa4e285f43586cc4480f7a6d1d6aecf7493b3444f"
 "synth/fluid_mod.h|98cc6060ceb2011eb9bc1eb3695736f6272a864b5b9ba0cf5c77049995525571"
 "rvoice/fluid_adsr_env.h|bd6cdfbacf2d239266273ab57019b4a202f984a187c02f888bab942039734586"
 "rvoice/fluid_lfo.h|04a2a29337271b8c8c13b237a0d4740770460335e62f941e195b749bfbae5dae")
 string(REPLACE "|" ";" cw_parts "${cw_header}")
 list(GET cw_parts 0 cw_path)
 list(GET cw_parts 1 cw_expected)
 file(SHA256 "${DEPS}/fluidsynth/src/${cw_path}" cw_actual)
 if(NOT cw_actual STREQUAL cw_expected)
  message(FATAL_ERROR "FluidSynth voice transfer requires pinned header ${cw_path}")
 endif()
endforeach()
target_sources(libfluidsynth-OBJ PRIVATE "${CMAKE_SOURCE_DIR}/src/instruments/sf2/FluidVoiceTransfer.c")

# Include the audited mixer in our LGPL translation unit to reuse its private
# mixing routine without exporting it or duplicating its DSP implementation.
file(SHA256 "${DEPS}/fluidsynth/src/rvoice/fluid_rvoice_mixer.c" cw_mixer_source_hash)
file(SHA256 "${DEPS}/fluidsynth/src/rvoice/fluid_rvoice_mixer.h" cw_mixer_header_hash)
if(NOT cw_mixer_source_hash STREQUAL "1d086359a4752d79f45ce633fe852e3a41f7ad280e1a4e4016d6baf4f3adc438" OR
   NOT cw_mixer_header_hash STREQUAL "d03961d39cfaa7a89c6f9617d8cd24b50ff9cedc0e6c61f9e763589d00f9df05")
 message(FATAL_ERROR "FluidSynth stem preview requires the pinned mixer implementation")
endif()
get_target_property(cw_fluid_sources libfluidsynth-OBJ SOURCES)
set(cw_mixer_replacements 0)
set(cw_fluid_wrapped_sources)
foreach(cw_source IN LISTS cw_fluid_sources)
 if(cw_source MATCHES "(^|/)rvoice/fluid_rvoice_mixer[.]c$")
  math(EXPR cw_mixer_replacements "${cw_mixer_replacements}+1")
 else()
  list(APPEND cw_fluid_wrapped_sources "${cw_source}")
 endif()
endforeach()
if(NOT cw_mixer_replacements EQUAL 1)
 message(FATAL_ERROR "Expected exactly one upstream FluidSynth mixer source")
endif()
set_property(TARGET libfluidsynth-OBJ PROPERTY SOURCES "${cw_fluid_wrapped_sources}")
target_sources(libfluidsynth-OBJ PRIVATE "${CMAKE_SOURCE_DIR}/src/instruments/sf2/FluidVoiceStem.c")
