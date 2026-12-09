# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.21)
project(EdoCompatibility LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "EdoCompatibility requires the Windows SDK.")
endif()

get_filename_component(EDO_PROJECT_ROOT "../.." ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(EDO_BIN_DIR "${EDO_PROJECT_ROOT}/bin" CACHE PATH "Directory for the standalone executable")

add_executable(EdoCompatibility WIN32 main.cpp)
target_compile_features(EdoCompatibility PRIVATE cxx_std_20)
target_compile_definitions(EdoCompatibility PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(EdoCompatibility PRIVATE comctl32)
set_target_properties(EdoCompatibility PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${EDO_BIN_DIR}>"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
if(MSVC)
    target_compile_options(EdoCompatibility PRIVATE /utf-8 /W4)
elseif(MINGW)
    target_link_options(EdoCompatibility PRIVATE -municode)
endif()
