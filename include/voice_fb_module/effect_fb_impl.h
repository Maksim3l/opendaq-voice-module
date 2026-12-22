#pragma once
#include <voice_fb_module/audio_signal.h>
#include <voice_fb_module/common.h>
#include <voice_fb_module/effects.h>
#include <opendaq/data_packet_ptr.h>
#include <opendaq/event_packet_ptr.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/signal_config_ptr.h>
#include <atomic>
#include <mutex>
#include <string>

BEGIN_NAMESPACE_VOICE_FB_MODULE

/// One input, one output, both mono Float32. Runs any Effect.
class EffectFbImpl final : public FunctionBlock
{
public:
    EffectFbImpl(const EffectDefinition& definition, const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId);

    static FunctionBlockTypePtr CreateType(const EffectDefinition& definition);

protected:
    void onPacketReceived(const InputPortPtr& port) override;

private:
    void addParameter(size_t index, const EffectParameter& parameter);
    void loadSound(std::string path);
    void processEvent(const EventPacketPtr& packet);
    void processData(const DataPacketPtr& packet);

    const EffectDefinition& definition;
    std::unique_ptr<Effect> effect;

    InputPortPtr inputPort;
    SignalConfigPtr outputSignal;
    SignalConfigPtr outputDomainSignal;
    AudioSamples samples;
    DataDescriptorPtr valueDescriptor;
    DataDescriptorPtr domainDescriptor;
    DataDescriptorPtr outputDescriptor;
    unsigned sampleRate = 0;

    // The property handlers write the targets, the processing moves the values towards them.
    std::vector<std::atomic<float>> targets;
    std::atomic<float> targetMix{1.0f};
    std::atomic<bool> bypass{false};
    std::vector<float> values;
    float wet = 1.0f;

    std::mutex soundMutex; // guards the two below
    std::shared_ptr<const std::vector<float>> newSound;
    std::string soundProblem;
};

END_NAMESPACE_VOICE_FB_MODULE
