cmake_minimum_required(VERSION 3.24)
project(VoiceFbModule VERSION 0.1.0 LANGUAGES C CXX)

# On its own this fetches openDAQ. Inside another project that project brings openDAQ.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

  include(FetchContent)
  FetchContent_Declare(
    openDAQ
    GIT_REPOSITORY https://github.com/openDAQ/openDAQ.git
    GIT_TAG 53a33d5f34dccab7ff8c28d34791a85faecc1e86 # release-candidate/3.50 as of 2026-12-22
  )
  set(OPENDAQ_ENABLE_TESTS OFF CACHE BOOL "")
  set(OPENDAQ_ENABLE_TEST_UTILS OFF CACHE BOOL "")
  set(OPENDAQ_ENABLE_ACCESS_CONTROL OFF CACHE BOOL "")
  set(OPENDAQ_GENERATE_PYTHON_BINDINGS OFF CACHE BOOL "")
  set(OPENDAQ_GENERATE_DELPHI_BINDINGS OFF CACHE BOOL "")
  set(OPENDAQ_GENERATE_CSHARP_BINDINGS OFF CACHE BOOL "")
  set(BOOST_LOCALE_ENABLE_ICU OFF CACHE BOOL "")
  set(DAQMODULES_AUDIO_DEVICE_MODULE ON CACHE BOOL "") # brings miniaudio, the tests record with its WAV writer
  FetchContent_MakeAvailable(openDAQ)
endif()
set(TARGET_FOLDER_NAME voice_fb_module) # names the generated headers, whatever this folder is called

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
