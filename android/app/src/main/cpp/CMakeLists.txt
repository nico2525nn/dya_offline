# SPDX-License-Identifier: GPL-3.0-or-later
# Native runtime: hosts the game's JavaScript on V8 and draws WebGL/Canvas2D with GLES on one surface.
cmake_minimum_required(VERSION 3.18)
project(dyart CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT V8_DIR)
  message(FATAL_ERROR "set V8_DIR (tools/fetch_v8.sh puts it in build/third_party/v8)")
endif()

add_library(v8android SHARED IMPORTED)
set_target_properties(v8android PROPERTIES IMPORTED_LOCATION ${V8_DIR}/lib/${ANDROID_ABI}/libv8android.so)

add_library(dyart SHARED host.cc gl_binding.cc canvas2d.cc gfx.cc audio.cc compositor.cc)
target_include_directories(dyart PRIVATE ${V8_DIR}/include)
# The prebuilt V8 is built with pointer compression and 31-bit Smis on 64-bit targets.
target_compile_definitions(dyart PRIVATE V8_COMPRESS_POINTERS V8_31BIT_SMIS_ON_64BIT_ARCH)
target_compile_options(dyart PRIVATE -Wall -Wno-unused-parameter -fvisibility=hidden -O2)
target_link_libraries(dyart v8android android log EGL GLESv3 jnigraphics aaudio)
