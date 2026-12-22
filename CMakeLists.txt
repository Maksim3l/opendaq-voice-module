opendaq_set_cmake_folder_context(TARGET_FOLDER_NAME)
project(VoiceFbModule VERSION 0.1.0 LANGUAGES CXX)

add_subdirectory(src)

option(VOICE_FB_MODULE_TESTS "Build the voice module's tests and the delay measuring tool" ON)
if (VOICE_FB_MODULE_TESTS)
  add_executable(test_voice_fb_module tests/test_voice_fb_module.cpp src/playback_buffer.cpp src/grain_shifter.cpp src/effects.cpp src/speech_finder.cpp)
  target_include_directories(test_voice_fb_module PRIVATE include)
  target_link_libraries(test_voice_fb_module PRIVATE daq::opendaq)
  add_dependencies(test_voice_fb_module voice_fb_module)

  add_executable(voice_delay tools/voice_delay.cpp)
  target_link_libraries(voice_delay PRIVATE daq::opendaq)
  add_dependencies(voice_delay voice_fb_module)

  add_executable(voice_render tools/voice_render.cpp)
  target_link_libraries(voice_render PRIVATE daq::opendaq)
  add_dependencies(voice_render voice_fb_module)
endif()
