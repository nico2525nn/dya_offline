# SPDX-License-Identifier: GPL-3.0-or-later
# Native runtime: hosts the game's JavaScript on V8 and draws WebGL/Canvas2D with GLES on one surface.
cmake_minimum_required(VERSION 3.18)
project(dyart CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT V8_DIR)
  message(FATAL_ERROR "set V8_DIR: tools/build_v8.sh's dist (V8_MONOLITH=ON) or tools/fetch_v8.sh's build/third_party/v8")
endif()

add_library(dyart SHARED
  host.cc host_fns.cc host_diag.cc boottrace.cc early.cc codecache.cc pictures.cc js_util.cc                       # runtime, __host, start
  present.cc frameloop.cc latestart.cc cursor.cc cursor_log.cc framelog.cc                         # frames
  gl_binding.cc gl_state.cc gl_validate.cc gl_texture.cc gl_uniform.cc gl_query.cc gl_replay.cc programs.cc  # WebGL
  canvas2d.cc c2d_style.cc c2d_path.cc c2d_text.cc c2d_draw.cc                       # Canvas 2D
  images.cc settle.cc canvas_sleep.cc gfx.cc compositor.cc sc.cc sc_api.cc sc_front.cc audio.cc threads.cc)
target_include_directories(dyart PRIVATE ${V8_DIR}/include)
target_compile_options(dyart PRIVATE -Wall -Wno-unused-parameter -fvisibility=hidden -O2)

# Which build of V8 this is (codecache.cc). Not only its version: tools/build_v8.sh has patches and settings of its own.
set(V8_ID ${V8_DIR}/.version)
if(EXISTS ${V8_DIR}/SHA256SUMS)
  set(V8_ID ${V8_DIR}/SHA256SUMS)
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${V8_ID})
file(SHA256 ${V8_ID} V8_BUILD)
string(SUBSTRING ${V8_BUILD} 0 8 V8_BUILD)
set_source_files_properties(codecache.cc PROPERTIES COMPILE_DEFINITIONS DYA_V8_BUILD=0x${V8_BUILD}u)

if(V8_MONOLITH)
  # V8 built from source by tools/build_v8.sh: one static library with the snapshot built in.
  # The embedder must use the same configuration defines as V8 (see dist/<abi>/defines.txt).
  set_property(TARGET dyart PROPERTY CXX_STANDARD 20)   # V8 12+ headers need C++20
  add_library(v8monolith STATIC IMPORTED)
  set_target_properties(v8monolith PROPERTIES IMPORTED_LOCATION ${V8_DIR}/${ANDROID_ABI}/libv8_monolith.a)
  file(STRINGS ${V8_DIR}/${ANDROID_ABI}/defines.txt V8_DEFINES)
  target_compile_definitions(dyart PRIVATE ${V8_DEFINES} DYA_V8_BUILTIN_SNAPSHOT)
  # Smaller, and less to do for the dynamic linker at every start: only JNI's symbols exported, identical
  # functions once (as Chrome links V8), and 34000 relative relocations packed (Android 6 and later).
  # hot.order: what a frame runs lies together (tools/lab/order.py)
  target_link_options(dyart PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL -Wl,--icf=all -Wl,--pack-dyn-relocs=android
    -Wl,--symbol-ordering-file=${CMAKE_CURRENT_SOURCE_DIR}/hot.order -Wl,--no-warn-symbol-ordering)
  target_link_libraries(dyart v8monolith android nativewindow log EGL GLESv3 jnigraphics aaudio z)
else()
  add_library(v8android SHARED IMPORTED)
  set_target_properties(v8android PROPERTIES IMPORTED_LOCATION ${V8_DIR}/lib/${ANDROID_ABI}/libv8android.so)
  # The prebuilt V8 is built with pointer compression and 31-bit Smis on 64-bit targets.
  target_compile_definitions(dyart PRIVATE V8_COMPRESS_POINTERS V8_31BIT_SMIS_ON_64BIT_ARCH)
  target_link_libraries(dyart v8android android nativewindow log EGL GLESv3 jnigraphics aaudio z)
endif()
