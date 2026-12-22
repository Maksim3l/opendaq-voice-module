#pragma once
#include <voice_fb_module/common.h>
#include <filesystem>
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// The folder this module was loaded from
std::filesystem::path moduleFolder();
// Loads ONNX Runtime from beside this module. Throws when it is missing.
void loadRuntime();

END_NAMESPACE_VOICE_FB_MODULE
