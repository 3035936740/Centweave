# Lua's C++ build uses exceptions for protected calls. This also unwinds C++
# widget scopes and host temporaries when a binding raises a Lua error.
set(cw_lua_sources lapi lauxlib lbaselib lcode lctype ldebug ldo ldump lfunc lgc
 llex lmathlib lmem lobject lopcodes lparser lstate lstring lstrlib ltable
 ltablib ltm lundump lutf8lib lvm lzio)
list(TRANSFORM cw_lua_sources PREPEND "${DEPS}/lua/src/")
list(TRANSFORM cw_lua_sources APPEND ".c")
set_source_files_properties(${cw_lua_sources} PROPERTIES LANGUAGE CXX)
add_library(centweave_lua STATIC ${cw_lua_sources})
target_include_directories(centweave_lua PUBLIC "${DEPS}/lua/src")

# Supply the codecs as build targets on every platform, including portable
# Windows installs without a system archive program or development libraries.
block()
 set(BUILD_SHARED_LIBS OFF)
 set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
 foreach(opt XZ_NLS XZ_TOOL_XZ XZ_TOOL_XZDEC XZ_TOOL_LZMADEC XZ_TOOL_LZMAINFO XZ_DOC
             XZ_DOXYGEN XZ_TOOL_SCRIPTS ZLIB_BUILD_TESTING ZLIB_BUILD_SHARED ZLIB_INSTALL)
  set(${opt} OFF)
 endforeach()
 add_subdirectory("${DEPS}/xz" EXCLUDE_FROM_ALL)
 add_subdirectory("${DEPS}/zlib" EXCLUDE_FROM_ALL)
 foreach(opt WERROR OPENSSL MD LIBB2 LZ4 LZO LZMA ZSTD ZLIB BZip2 LIBXML2 BSDXML EXPAT
             WIN32_XMLLITE PCREPOSIX PCRE2POSIX TAR CPIO CAT UNZIP TEST INSTALL CNG)
  set(ENABLE_${opt} OFF)
 endforeach()
 set(MSVC_USE_STATIC_CRT OFF)
 foreach(feature HAVE_LIBLZMA HAVE_LZMA_H HAVE_LIBZ HAVE_ZLIB_H)
  set(${feature} 1)
 endforeach()
 add_subdirectory("${DEPS}/libarchive" EXCLUDE_FROM_ALL)
 target_include_directories(archive_static PRIVATE "${DEPS}/xz/src/liblzma/api")
 target_link_libraries(archive_static liblzma zlibstatic)
endblock()
