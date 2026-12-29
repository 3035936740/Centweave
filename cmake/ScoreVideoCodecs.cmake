# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
set(score_minimp4_source "${DEPS}/minimp4/minimp4.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${score_minimp4_source}")
file(READ "${score_minimp4_source}" score_minimp4)

# Edit lists are expressed in movie ticks. At 1000 Hz a 30/60 fps cut
# silently drops up to 32 samples from the presented AAC track. Use one
# tick per output sample. The 90 kHz video media clock still bounds length.
string(REPLACE "#define MOOV_TIMESCALE 1000" "#define MOOV_TIMESCALE 48000" score_minimp4 "${score_minimp4}")

# Keep decoded AAC aligned to video by recording the encoder delay and trim
# in the track edit list. The media duration still includes all AAC packets.
set(score_mp4_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/score-video")
string(REPLACE "    MP4E_track_t info;" "    MP4E_track_t info;\n    unsigned edit_skip, edit_duration;" score_minimp4 "${score_minimp4}")
string(REPLACE "index_bytes += TRACK_HEADER_BYTES;" "index_bytes += TRACK_HEADER_BYTES + (tr->edit_skip ? 36 : 0);" score_minimp4 "${score_minimp4}")
string(REPLACE [=[            WRITE_4(tr->info.time_scale ? (unsigned)(duration * 1LL * MOOV_TIMESCALE / tr->info.time_scale) : 0);]=] [=[
            const unsigned presented = tr->edit_skip ? tr->edit_duration : duration;
            const unsigned track_duration = tr->info.time_scale ? (unsigned)(presented * 1LL * MOOV_TIMESCALE / tr->info.time_scale) : 0;
            WRITE_4(track_duration);
]=] score_minimp4 "${score_minimp4}")
string(REPLACE [=[            ATOM(BOX_mdia);]=] [=[
            if (tr->edit_skip)
            {
                ATOM(BOX_edts);
                ATOM_FULL(BOX_elst, 0);
                WRITE_4(1);
                WRITE_4(track_duration);
                WRITE_4(tr->edit_skip);
                WRITE_2(1); WRITE_2(0);
                END_ATOM;
                END_ATOM;
            }
            ATOM(BOX_mdia);
]=] score_minimp4 "${score_minimp4}")
file(CONFIGURE OUTPUT "${score_mp4_dir}/minimp4.h" CONTENT "${score_minimp4}" @ONLY)

set(score_aac "${DEPS}/vo-aacenc")
file(GLOB score_aac_sources "${score_aac}/aacenc/src/*.c")

# The bundled AAC encoder accepts signed 16-bit samples. Allow one fixed
# power-of-two input scale per export, removed after quantization. Keep
# the encoder state private to the handle, including simultaneous exports.
set(score_aac_dir "${score_mp4_dir}/aac")
set(score_aac_api "${score_aac}/aacenc/src/aacenc.c")
set(score_aac_header "${score_aac}/aacenc/inc/aacenc_core.h")
set(score_aac_core "${score_aac}/aacenc/src/aacenc_core.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${score_aac_header}" "${score_aac_core}")
file(READ "${score_aac_header}" score_header)
string(REPLACE "}AAC_ENCODER;" "  int cwInputShift;\n}AAC_ENCODER;" score_header "${score_header}")
# Build the allocator and encoder together against the same private header,
# even on incremental builds which already have an unmodified aacenc.c.o.
configure_file("${score_aac_api}" "${score_aac_dir}/aacenc.c" COPYONLY)
file(CONFIGURE OUTPUT "${score_aac_dir}/aacenc_core.h" CONTENT "${score_header}" @ONLY)
file(READ "${score_aac_core}" score_core)
string(REPLACE "hAacEnc->config = config;" "hAacEnc->cwInputShift = 0;\n    hAacEnc->config = config;" score_core "${score_core}")
string(REPLACE "  WriteBitstream(aacEnc->hBitStream," [=[
  /* Centweave: four AAC gain steps compensate one binary input shift.
     Keep the same scale on both channels and every overlapping window. */
  if (aacEnc->cwInputShift) {
    int ch;
    for (ch = 0; ch < elInfo->nChannelsInEl; ++ch) {
      QC_OUT_CHANNEL *qc = &aacEnc->qcOut.qcChannel[elInfo->ChannelIndex[ch]];
      /* Respect both limits of the 8-bit global gain in bitenc.c. The quantizer
         regenerates globalGain and all scale factors for every frame. */
      const int floorGain = qc->scf[qc->sectionData.firstScf] - 100
                          + 4 * (LOG_NORM_PCM - (qc->mdctScale + 1));
      const int scaled = qc->globalGain - 4 * aacEnc->cwInputShift;
      qc->globalGain = (Word16)(scaled < floorGain ? floorGain :
                                scaled > floorGain + 255 ? floorGain + 255 : scaled);
    }
  }
  WriteBitstream(aacEnc->hBitStream,]=] score_core "${score_core}")
if(NOT score_header MATCHES "cwInputShift" OR NOT score_core MATCHES "aacEnc->cwInputShift"
   OR NOT score_core MATCHES "hAacEnc->cwInputShift")
 message(FATAL_ERROR "Unsupported AAC encoder input scaling interface")
endif()
string(APPEND score_core [=[

void cw_aac_input_shift(void *handle, int shift) {
  ((AAC_ENCODER *)handle)->cwInputShift = shift;
}
]=])
file(CONFIGURE OUTPUT "${score_aac_dir}/aacenc_core.c" CONTENT "${score_core}" @ONLY)
list(REMOVE_ITEM score_aac_sources "${score_aac_api}" "${score_aac_core}")
list(APPEND score_aac_sources "${score_aac_dir}/aacenc.c" "${score_aac_dir}/aacenc_core.c")
add_library(centweave_video_codecs STATIC
 src/project/ScoreMinih264.c src/project/ScoreMinimp4.c
 ${score_aac_sources}
 "${score_aac}/aacenc/basic_op/basicop2.c"
 "${score_aac}/aacenc/basic_op/oper_32b.c"
 "${score_aac}/common/cmnMemory.c")
target_include_directories(centweave_video_codecs SYSTEM PUBLIC
 "${DEPS}/minih264" "${score_mp4_dir}" "${score_aac}/common/include")
target_include_directories(centweave_video_codecs PRIVATE
 "${score_aac}/aacenc/inc" "${score_aac}/aacenc/basic_op")
target_compile_definitions(centweave_video_codecs PRIVATE __unused=)
set_target_properties(centweave_video_codecs PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
