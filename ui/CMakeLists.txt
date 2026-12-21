# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# UI layer: Dear ImGui + ImPlot (vendored, pinned — see third_party/VERSIONS.txt)
# plus OpenMonitor's theme, tab shell, widgets and placeholder data source.
#
# The ImGui OpenGL3 backend is compiled into om_imgui: on Android it uses
# GLES3 (IMGUI_IMPL_OPENGL_ES3); on host it uses ImGui's bundled GL loader
# header, so no system GL headers are needed to compile the host build.
set(OM_THIRD_PARTY_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)
set(OM_IMGUI_DIR ${OM_THIRD_PARTY_DIR}/imgui)
set(OM_IMPLOT_DIR ${OM_THIRD_PARTY_DIR}/implot)

add_library(om_imgui STATIC
  ${OM_IMGUI_DIR}/imgui.cpp
  ${OM_IMGUI_DIR}/imgui_draw.cpp
  ${OM_IMGUI_DIR}/imgui_tables.cpp
  ${OM_IMGUI_DIR}/imgui_widgets.cpp
  ${OM_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(om_imgui PUBLIC ${OM_IMGUI_DIR} ${OM_IMGUI_DIR}/backends)
if(ANDROID)
  target_sources(om_imgui PRIVATE ${OM_IMGUI_DIR}/backends/imgui_impl_android.cpp)
  target_compile_definitions(om_imgui PRIVATE IMGUI_IMPL_OPENGL_ES3)
endif()

add_library(om_implot STATIC
  ${OM_IMPLOT_DIR}/implot.cpp
  ${OM_IMPLOT_DIR}/implot_items.cpp)
target_include_directories(om_implot PUBLIC ${OM_IMPLOT_DIR})
target_link_libraries(om_implot PUBLIC om_imgui)

file(GLOB_RECURSE OM_UI_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_library(om_ui STATIC ${OM_UI_SOURCES})
# App version from the CMake project version (issue #27: the overlay's
# version line must not drift from the build). PUBLIC: propagates to
# om_tests and the app library.
target_compile_definitions(om_ui PUBLIC OM_APP_VERSION="${PROJECT_VERSION}")
target_include_directories(om_ui PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${OM_THIRD_PARTY_DIR})
target_link_libraries(om_ui PUBLIC om_imgui om_implot om_core)
target_compile_options(om_ui PRIVATE -Wall -Wextra)