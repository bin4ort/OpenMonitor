cmake_minimum_required(VERSION 3.22)
project(OpenMonitor VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OM_BUILD_TESTS "Build host unit tests" OFF)
option(OM_BUILD_UI "Build the UI layer" OFF)
option(OM_BUILD_APP "Build the Android app library (NDK toolchain required)" OFF)

if(OM_BUILD_APP)
  set(OM_BUILD_UI ON)
endif()

# The M0 scaffold ships core/, ui/ and tests/ without sources until their
# workstreams land them, and add_library()/add_executable() with an empty
# source list is a hard CMake error. A layer directory is therefore only
# added once it actually has sources; otherwise an INTERFACE placeholder
# with the layer's canonical target name (om_core, om_ui) keeps dependents
# (app/) configuring and linking. The placeholders disappear automatically
# as real sources land — no other workstream's files are affected.
function(om_add_layer DIR TARGET_NAME)
  file(GLOB_RECURSE OM_LAYER_SOURCES CONFIGURE_DEPENDS
       ${CMAKE_CURRENT_SOURCE_DIR}/${DIR}/*.cpp
       ${CMAKE_CURRENT_SOURCE_DIR}/${DIR}/*.cc
       ${CMAKE_CURRENT_SOURCE_DIR}/${DIR}/*.c)
  if(OM_LAYER_SOURCES)
    add_subdirectory(${DIR})
  else()
    message(STATUS "OpenMonitor: ${DIR}/ has no sources yet — using INTERFACE placeholder '${TARGET_NAME}'")
    add_library(${TARGET_NAME} INTERFACE)
  endif()
endfunction()

om_add_layer(core om_core)
if(OM_BUILD_UI)
  om_add_layer(ui om_ui)
endif()
if(OM_BUILD_APP)
  add_subdirectory(app)
endif()
if(OM_BUILD_TESTS)
  enable_testing()
  file(GLOB_RECURSE OM_TEST_SOURCES CONFIGURE_DEPENDS
       ${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp)
  if(OM_TEST_SOURCES)
    add_subdirectory(tests)
  else()
    message(STATUS "OpenMonitor: tests/ has no sources yet — no tests registered (ctest will report none)")
  endif()
endif()
