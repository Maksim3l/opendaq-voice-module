#pragma once
#include <voice_fb_module/audio_signal.h>
#include <voice_fb_module/common.h>
#include <opendaq/data_packet_ptr.h>
#include <opendaq/event_packet_ptr.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/signal_config_ptr.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Speaks what it hears with the voice of a recording. The model runs on its own thread, the output follows the input
// by a fixed delay. Until a voice is chosen the sound passes unchanged.
class AiVoiceFbImpl final : public FunctionBlock
{
public:
    AiVoiceFbImpl(const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId);
    ~AiVoiceFbImpl() override;

    static FunctionBlockTypePtr CreateType();

protected:
    void onPacketReceived(const InputPortPtr& port) override;
    void removed() override;

private:
    void processEvent(const EventPacketPtr& packet);
    void processData(const DataPacketPtr& packet);
    void stop();
    // Shows what is wrong with the input, else how the voice stands. Call without holding mutex.
    void showStatus();
    // The model's thread. Must not take this block's lock: stop() waits for it while that lock can be held.
    void run();

    InputPortPtr inputPort;
    SignalConfigPtr outputSignal;
    SignalConfigPtr outputDomainSignal;
    AudioSamples samples;
    DataDescriptorPtr valueDescriptor;
    DataDescriptorPtr domainDescriptor;
    DataDescriptorPtr outputDescriptor;
    std::atomic<bool> bypass{false};
    std::atomic<int64_t> lateCount{0};
    std::atomic<bool> ignoreNoise{true};
    std::atomic<double> delay{0.92}; // seconds
    float wet = 0.0f;
    bool wasLate = false;

    std::mutex mutex; // guards everything below
    std::condition_variable wake;
    bool stopping = false;
    bool voiceChanged = false;
    bool learning = false;
    bool isHuman = true;
    bool restart = false;
    bool speaking = false;
    std::string voiceFile;
    std::string inputProblem;
    ComponentStatus inputStatus = ComponentStatus::Ok;
    ComponentStatus voiceStatus = ComponentStatus::Warning;
    std::string voiceMessage = "Choose a recording of the voice to speak with";
    unsigned sampleRate = 0;
    std::vector<float> heard;   // input waiting for the model
    std::deque<float> spoken;   // output of the model
    int64_t received = 0;       // input samples since speaking started
    int64_t spokenStart = 0;    // position of the first sample in spoken
    std::thread thread;
};

END_NAMESPACE_VOICE_FB_MODULE
