# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
set(score_minimp4_source "${DEPS}/minimp4/minimp4.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${score_minimp4_source}")
file(READ "${score_minimp4_source}" score_minimp4)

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
