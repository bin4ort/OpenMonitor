file(GLOB_RECURSE OM_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(om_tests ${OM_TEST_SOURCES})
target_link_libraries(om_tests PRIVATE om_core)
target_include_directories(om_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)
add_test(NAME om_tests COMMAND om_tests)
