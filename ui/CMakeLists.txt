# UI layer: ImGui/ImPlot wiring (vendored in third_party/) is owned by the UI workstream.
file(GLOB_RECURSE OM_UI_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_library(om_ui STATIC ${OM_UI_SOURCES})
target_include_directories(om_ui PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)
target_link_libraries(om_ui PUBLIC om_core)
