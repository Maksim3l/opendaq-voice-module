#pragma once
#include <voice_fb_module/common.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

struct EffectParameter
{
    const char* name;
    const char* unit;
    double initial;
    double low;
    double high;
    bool isSwitch = false;
};

/// The sound processing of one effect block, free of openDAQ types.
class Effect
{
public:
    virtual ~Effect() = default;
    virtual void prepare(double sampleRate) = 0;
    /// values holds one smoothed value per parameter, in the order of EffectDefinition::parameters.
    virtual void process(const float* input, float* output, size_t count, const std::vector<float>& values) = 0;
    /// The recording an effect with a sound file plays, mono at SoundRate. Not called while it processes.
    virtual void useSound(std::shared_ptr<const std::vector<float>> /*sound*/) {}
    static constexpr unsigned SoundRate = 24000;
};

struct EffectDefinition
{
    const char* id;
    const char* name;
    const char* description;
    std::vector<EffectParameter> parameters;
    bool hasMix;
    std::unique_ptr<Effect> (*create)();
    /// The file in the voice_sounds folder beside this module that the block starts with. Null for effects without one.
    const char* sound = nullptr;
};

const std::vector<EffectDefinition>& effectDefinitions();

/// Moves pitch and formants separately by cutting the voice into grains of two pitch
/// periods and laying them out again (PSOLA). The delay is about two to three periods.
class GrainShifter
{
public:
    void prepare(double sampleRate);
    /// pitch and formant are ratios, 1 leaves the voice as it is.
    void process(const float* input, float* output, size_t count, double pitch, double formant);
    double detectedPeriod() const { return voiced ? period : 0.0; }

private:
    static constexpr size_t Size = 1 << 14;
    static constexpr size_t Mask = Size - 1;
    static constexpr int Decimation = 4;

    float at(double position) const;
    void detect();
    double similarity(double first, double second, double length) const;
    void advanceMark(double reach);
    double layGrain(double pitch, double formant);

    double sampleRate = 48000.0;
    std::vector<float> history;
    std::vector<float> sum;
    std::vector<float> coarse;
    std::vector<double> matches;
    int64_t received = 0;
    int64_t coarseCount = 0;
    float coarseSum = 0.0f;
    double period = 240.0;
    double mark = 0.0;
    double nextGrain = 0.0;
    bool voiced = false;
    bool markIsVoiced = false;
};

END_NAMESPACE_VOICE_FB_MODULE
