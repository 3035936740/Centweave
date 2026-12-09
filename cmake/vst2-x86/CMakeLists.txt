cmake_minimum_required(VERSION 3.26)
project(CentweaveVst2Worker LANGUAGES C CXX)
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "The legacy VST2 worker requires a Win32 toolchain")
endif()
set(root "${CMAKE_CURRENT_LIST_DIR}/../..")
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
add_subdirectory("${root}/third_party/sources/miniz" miniz EXCLUDE_FROM_ALL)
add_library(centweave_window_guard-x86 SHARED "${root}/src/platform/windows/PluginThreadGuard.cpp")
target_compile_features(centweave_window_guard-x86 PRIVATE cxx_std_20)
target_compile_definitions(centweave_window_guard-x86 PRIVATE CW_WINDOW_GUARD_EXPORTS UNICODE _UNICODE)
target_include_directories(centweave_window_guard-x86 PRIVATE "${root}/src")
target_link_libraries(centweave_window_guard-x86 PRIVATE user32)
set_property(TARGET centweave_window_guard-x86 PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)

add_executable(CentweaveVST2-x86
    "${root}/src/plugins/Vst2WorkerMain.cpp"
    "${root}/src/plugins/PluginWorker.cpp"
    "${root}/src/plugins/PluginHost.cpp"
    "${root}/src/plugins/Vst2Host.cpp"
    "${root}/src/gui/Canvas.cpp"
    "${root}/src/gui/Font.cpp"
    "${root}/src/gui/Icons.cpp"
    "${root}/src/platform/Process.cpp")
target_compile_features(CentweaveVST2-x86 PRIVATE cxx_std_20)
target_compile_definitions(CentweaveVST2-x86 PRIVATE CW_VST2_X86_WORKER UNICODE _UNICODE)
set_property(TARGET CentweaveVST2-x86 PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
target_compile_options(CentweaveVST2-x86 PRIVATE /utf-8 /Gy)
target_link_options(CentweaveVST2-x86 PRIVATE /STACK:8388608)
target_link_libraries(CentweaveVST2-x86 PRIVATE user32 ole32 avrt shell32 gdi32 dwmapi centweave_window_guard-x86 miniz)
target_include_directories(CentweaveVST2-x86 PRIVATE
    "${root}/src" "${root}/third_party/sources/json/include" "${root}/third_party/sources/stb"
    "${root}/reuse/openmpt_vst2")
