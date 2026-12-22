add_library(voice_fb_module SHARED
  module_dll.cpp
  voice_fb_module_impl.cpp
  audio_io.cpp
  playback_buffer.cpp
  grain_shifter.cpp
  effects.cpp
  effect_fb_impl.cpp
  ai_voice_fb_impl.cpp
  audio_file.cpp
  voice_model.cpp
  human_voice.cpp
  speech_finder.cpp
  onnx_runtime.cpp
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

add_custom_target(voice_sounds ALL COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/../sounds $<TARGET_FILE_DIR:voice_fb_module>/voice_sounds)

# Runs the model of the AI Voice block. Loaded when that block is first used, so nothing links to it.
if (WIN32)
  include(FetchContent)
  FetchContent_Declare(onnxruntime
    URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-win-x64-1.32.0.zip
    URL_HASH SHA256=aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127
  )
  FetchContent_MakeAvailable(onnxruntime)
  target_include_directories(voice_fb_module PRIVATE ${onnxruntime_SOURCE_DIR}/include)
  add_custom_command(TARGET voice_fb_module POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${onnxruntime_SOURCE_DIR}/lib/onnxruntime.dll $<TARGET_FILE_DIR:voice_fb_module>)
endif()
add_custom_target(voice_model
  COMMAND ${CMAKE_COMMAND} -DFOLDER=$<TARGET_FILE_DIR:voice_fb_module>/voice_model -P ${CMAKE_CURRENT_SOURCE_DIR}/../download_voice_model.cmake
  USES_TERMINAL)

add_custom_target(human_model
  COMMAND ${CMAKE_COMMAND} -DFOLDER=$<TARGET_FILE_DIR:voice_fb_module>/human_model -P ${CMAKE_CURRENT_SOURCE_DIR}/../download_human_model.cmake
  USES_TERMINAL)

opendaq_set_module_properties(voice_fb_module ${PROJECT_VERSION_MAJOR})
opendaq_generate_version_header(voice_fb_module)
