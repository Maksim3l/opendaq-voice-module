#pragma once
#include <voice_fb_module/audio_signal.h>
#include <voice_fb_module/common.h>
#include <voice_fb_module/audio_io.h>
#include <voice_fb_module/playback_buffer.h>
#include <opendaq/event_packet_ptr.h>
#include <opendaq/function_block_impl.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

class SpeakerOutputFbImpl final : public FunctionBlock
{
public:
    SpeakerOutputFbImpl(std::shared_ptr<AudioContext> audioContext, const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId);
    ~SpeakerOutputFbImpl() override;

    static FunctionBlockTypePtr CreateType();

protected:
    void removed() override;
    void onPacketReceived(const InputPortPtr& port) override;
    void onDisconnected(const InputPortPtr& port) override;

private:
    void initProperties();
    void addReading(const char* name, const char* unit, double (SpeakerOutputFbImpl::*reading)() const);
    double toMs(double frames) const;
    double bufferFillMs() const;
    double underrunCount() const;
    double estimatedDelayMs() const;
    // Property reads take the config lock, which deadlocks under the processing lock.
    // The write handlers copy the values here instead.
    void readSettings();
    void updateGain();
    void processEvent(const EventPacketPtr& packet);
    void restart();

    std::shared_ptr<AudioContext> audioContext;
    std::vector<AudioDeviceEntry> devices;
    // The stream's callback uses the buffer, so the buffer is declared first and outlives it.
    std::unique_ptr<PlaybackBuffer> buffer;
    AudioStream stream;

    InputPortPtr inputPort;
    AudioSamples samples;
    DataDescriptorPtr valueDescriptor;
    DataDescriptorPtr domainDescriptor;
    unsigned sampleRate = 0;

    struct
    {
        size_t device = 0;
        bool exclusive = true;
        bool mute = true;
        double volume = 0.0;
        double marginMs = 0.0;
    } settings;
};

END_NAMESPACE_VOICE_FB_MODULE
