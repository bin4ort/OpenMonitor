# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Android shared library loaded by android.app.NativeActivity.
# Build with the NDK toolchain file (scripts/build_android.sh wires it up).
file(GLOB_RECURSE OM_APP_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_library(openmonitor SHARED ${OM_APP_SOURCES})
target_link_libraries(openmonitor PRIVATE om_ui)

if(ANDROID)
  # android_native_app_glue ships with the NDK (Apache-2.0); compile it from
  # NDK sources instead of vendoring a copy — the same approach as Dear
  # ImGui's examples/example_android_opengl3. The root project is CXX-only,
  # so enable C for the glue translation unit.
  enable_language(C)
  # NDK root: the toolchain file exports CMAKE_ANDROID_NDK; fall back to
  # deriving it from the toolchain path (<root>/build/cmake/android.toolchain.cmake).
  if(NOT CMAKE_ANDROID_NDK)
    get_filename_component(CMAKE_ANDROID_NDK "${CMAKE_TOOLCHAIN_FILE}/../../.." ABSOLUTE)
  endif()
  set(OM_GLUE_DIR "${CMAKE_ANDROID_NDK}/sources/android/native_app_glue")
  if(NOT EXISTS "${OM_GLUE_DIR}/android_native_app_glue.c")
    message(FATAL_ERROR
      "android_native_app_glue.c not found under '${CMAKE_ANDROID_NDK}'. "
      "Build with the NDK toolchain file (see scripts/build_android.sh).")
  endif()
  target_sources(openmonitor PRIVATE "${OM_GLUE_DIR}/android_native_app_glue.c")
  target_include_directories(openmonitor PRIVATE "${OM_GLUE_DIR}")
  target_link_libraries(openmonitor PRIVATE android log EGL GLESv3)
  # The activity entry point is resolved by name from the framework; force it
  # to be exported even though nothing inside the library references it.
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")
endif()