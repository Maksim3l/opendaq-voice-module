#pragma once
#include <voice_fb_module/speech_model.h>
#include <filesystem>
#include <memory>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Rebuilds the words in the voice of a real person: X-VC (MIT) as exported in JohnBlvck/FluffyVoices, run with ONNX Runtime.
// The steps follow xvc-core of github.com/shizuchanx/FluffyVoices (MIT).
class HumanVoice final : public SpeechModel
{
public:
    // The folder with the model files. Set VOICE_FB_HUMAN_MODEL to use another one than human_model beside this module.
    static std::filesystem::path folder();

    // Throws with the reason when the runtime or the model files are missing. The first one takes some seconds,
    // after that the model stays in memory so changing the voice is quick.
    HumanVoice();
    ~HumanVoice() override;

    size_t chunk() const override { return 1920; }
    double delay() const override { return 0.92; }
    void learn(const std::vector<float>& recording) override;
    void reset() override;
    void ignoreNoise(bool ignore) override;
    void process(const float* samples, const Sink& sink) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

END_NAMESPACE_VOICE_FB_MODULE
