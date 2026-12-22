#pragma once
#include <voice_fb_module/speech_model.h>
#include <filesystem>
#include <memory>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Speaks with another voice: MeanVC2 (Apache-2.0) as exported in kiarina/MeanVC2-ONNX, run with ONNX Runtime.
// The steps follow tool/onnx_stream.py of github.com/kiarina/meanvc2_onnx (Apache-2.0).
class VoiceModel final : public SpeechModel
{
public:
    static constexpr size_t Chunk = 2560;

    // The folder with the model files. Set VOICE_FB_MODEL to use another one than voice_model beside this module.
    static std::filesystem::path folder();

    // Throws with the reason when the runtime or the model files are missing.
    VoiceModel();
    ~VoiceModel() override;

    size_t chunk() const override { return Chunk; }
    // The model needs up to 460 ms of what comes next, the rest is time to calculate.
    double delay() const override { return 0.56; }

    void learn(const std::vector<float>& recording) override;
    void reset() override;
    void process(const float* samples, const Sink& sink) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

END_NAMESPACE_VOICE_FB_MODULE
