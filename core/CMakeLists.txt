file(GLOB_RECURSE OM_CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_library(om_core STATIC ${OM_CORE_SOURCES})
target_include_directories(om_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(om_core PRIVATE -Wall -Wextra)
