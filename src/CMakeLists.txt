add_library(voice_fb_module SHARED
  module_dll.cpp
  voice_fb_module_impl.cpp
  audio_io.cpp
  playback_buffer.cpp
  grain_shifter.cpp
  effects.cpp
  effect_fb_impl.cpp
  audio_file.cpp
  file_input_fb_impl.cpp
  mic_input_fb_impl.cpp
  speaker_output_fb_impl.cpp
)
target_include_directories(voice_fb_module PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
  ${CMAKE_CURRENT_BINARY_DIR}/../include
)
target_link_libraries(voice_fb_module PUBLIC daq::opendaq PRIVATE miniaudio::miniaudio)
if (WIN32)
  target_link_libraries(voice_fb_module PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
if (MSVC)
  target_compile_options(voice_fb_module PRIVATE /bigobj)
endif()

opendaq_set_module_properties(voice_fb_module ${PROJECT_VERSION_MAJOR})
opendaq_generate_version_header(voice_fb_module)
