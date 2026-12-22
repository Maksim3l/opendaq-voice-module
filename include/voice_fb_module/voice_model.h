#pragma once
#include <voice_fb_module/common.h>
#include <filesystem>
#include <memory>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Speaks with another voice: MeanVC2 (Apache-2.0) as exported in kiarina/MeanVC2-ONNX, run with ONNX Runtime.
// The steps follow tool/onnx_stream.py of github.com/kiarina/meanvc2_onnx (Apache-2.0).
// All sound is mono at 16 kHz. Not safe to use from two threads at once.
class VoiceModel
{
public:
    static constexpr unsigned SampleRate = 16000;
    static constexpr size_t Chunk = 2560;

    // The folder with the model files. Set VOICE_FB_MODEL to use another one than voice_model beside this module.
    static std::filesystem::path folder();

    // Throws with the reason when the runtime or the model files are missing.
    VoiceModel();
    ~VoiceModel();

    // Learns the voice from a recording and starts over. Takes a second or two.
    void learn(const std::vector<float>& recording);
    // Forgets what was said, keeps the voice.
    void reset();
    // Takes Chunk samples and appends what is ready. Over time as much comes out as goes in.
    void process(const float* samples, std::vector<float>& output);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

END_NAMESPACE_VOICE_FB_MODULE
