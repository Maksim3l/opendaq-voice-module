#pragma once
#include <voice_fb_module/common.h>
#include <cstddef>
#include <utility>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Tells speech from other sounds, such as a keyboard. Speech has a tone that holds for a while, a key press does not.
// A whisper has no tone either, so it does not count as speech.
class SpeechFinder
{
public:
    // The parts of the sound with speech, from the first to behind the last sample, with room for the consonants
    // around them. Mono at 16 kHz. Parts much quieter than speechLevel are left out, 0 when it is not known yet.
    std::vector<std::pair<size_t, size_t>> find(const float* samples, size_t count, float speechLevel);

private:
    std::vector<float> half;
};

END_NAMESPACE_VOICE_FB_MODULE
