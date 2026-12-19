# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors

file(GLOB_RECURSE OM_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(om_tests ${OM_TEST_SOURCES})
target_link_libraries(om_tests PRIVATE om_core om_ui)
target_include_directories(om_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)
# Fixture directory for parser/reader tests (the absolute path is baked into
# the test binary at configure time; the repo only ever contains this
# repo-relative expression).
target_compile_definitions(om_tests PRIVATE
  OM_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(om_tests PRIVATE -Wall -Wextra)
endif()
add_test(NAME om_tests COMMAND om_tests)