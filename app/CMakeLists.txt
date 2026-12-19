# Android shared library loaded by android.app.NativeActivity.
# Build with the NDK toolchain file (see scripts/build_android.sh).
file(GLOB_RECURSE OM_APP_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_library(openmonitor SHARED ${OM_APP_SOURCES})
target_link_libraries(openmonitor PRIVATE om_ui om_core)
if(ANDROID)
  target_link_libraries(openmonitor PRIVATE android log EGL GLESv3)
endif()
