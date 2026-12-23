#pragma once
#include <voice_fb_module/common.h>
#include <voice_fb_module/audio_io.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/signal_config_ptr.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

class MicInputFbImpl final : public FunctionBlock
{
public:
    MicInputFbImpl(std::shared_ptr<AudioContext> audioContext, const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId);
    ~MicInputFbImpl() override;

    static FunctionBlockTypePtr CreateType();

protected:
    void removed() override;

private:
    void initProperties();
    void restart();
    // Runs on the audio thread. Must not take this block's lock: closing the stream
    // waits for the callback while that lock is held.
    void onSamples(const float* samples, size_t count);
    void writeTestSound(float* samples, size_t count);

    std::shared_ptr<AudioContext> audioContext;
    const bool isInGraph; // the microphone stays closed for a block made only to look at it
    std::vector<AudioDeviceEntry> devices;
    AudioStream stream;

    SignalConfigPtr audioSignal;
    SignalConfigPtr timeSignal;
    DataDescriptorPtr audioDescriptor;
    DataDescriptorPtr timeDescriptor;
    Int nextTick = 0;
    uint64_t testPosition = 0;
    uint32_t testNoise = 1;
};

END_NAMESPACE_VOICE_FB_MODULE
