#pragma once
#include <voice_fb_module/common.h>
#include <functional>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Speaks what it hears with another voice. All sound is mono at 16 kHz.
// Use it from one thread. The sound can arrive on another one.
class SpeechModel
{
public:
    static constexpr unsigned SampleRate = 16000;
    using Sink = std::function<void(const std::vector<float>&)>;

    virtual ~SpeechModel() = default;
    // Samples to give process() at a time
    virtual size_t chunk() const = 0;
    // Seconds after which the output is ready on a normal computer
    virtual double delay() const = 0;
    // Learns the voice from a recording and starts over.
    virtual void learn(const std::vector<float>& recording) = 0;
    // Forgets what was said, keeps the voice. No sound of before arrives after this returns.
    virtual void reset() = 0;
    // Stay silent for anything that is not speech, such as a keyboard. Models that cannot tell ignore it.
    virtual void ignoreNoise(bool /*ignore*/) {}
    // Hands what is ready to the sink. Over time as much comes out as goes in.
    virtual void process(const float* samples, const Sink& sink) = 0;
};

END_NAMESPACE_VOICE_FB_MODULE
