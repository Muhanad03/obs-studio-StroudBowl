cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
add_library(stroud-bowl MODULE)
target_sources(stroud-bowl PRIVATE stroud-bowl.cpp lane-output.cpp lane-output.hpp youtube-client.cpp youtube-client.hpp youtube-editor.cpp youtube-editor.hpp)
target_link_libraries(stroud-bowl PRIVATE OBS::libobs OBS::frontend-api Qt::Widgets Qt::Network Crypt32)
target_compile_definitions(stroud-bowl PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties_obs(stroud-bowl PROPERTIES FOLDER plugins/stroud-bowl PREFIX "" AUTOMOC ON)

add_custom_command(TARGET stroud-bowl POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/rundir/$<CONFIG>/bin/64bit/tls"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Qt6::QSchannelBackendPlugin>" "${CMAKE_BINARY_DIR}/rundir/$<CONFIG>/bin/64bit/tls/"
  VERBATIM)
install(FILES "$<TARGET_FILE:Qt6::QSchannelBackendPlugin>" DESTINATION "${OBS_EXECUTABLE_DESTINATION}/tls")

option(STROUDBOWL_BUILD_TESTS "Build the multi-stream loopback integration test" OFF)
if(STROUDBOWL_BUILD_TESTS)
  target_compile_definitions(stroud-bowl PRIVATE STROUDBOWL_UI_TESTS)
  find_package(FFmpeg REQUIRED COMPONENTS avformat avcodec avutil)
  add_executable(stroudbowl-loopback tests/loopback.cpp lane-output.cpp lane-output.hpp)
  target_link_libraries(stroudbowl-loopback PRIVATE OBS::libobs Qt::Widgets Crypt32 FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil)
  target_compile_definitions(stroudbowl-loopback PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  set_target_properties(stroudbowl-loopback PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/rundir/$<CONFIG>/bin/64bit")
endif()
