#pragma once
#include <voice_fb_module/common.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/signal_config_ptr.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// Plays a recording at the speed a microphone would deliver it, so a chain can be judged with the same sound every time.
class FileInputFbImpl final : public FunctionBlock
{
public:
    FileInputFbImpl(const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId);
    ~FileInputFbImpl() override;

    static FunctionBlockTypePtr CreateType();

protected:
    void removed() override;

private:
    using Recording = std::shared_ptr<const std::vector<float>>;

    void initProperties();
    void load();
    void stop();
    // The sending thread. Must not take this block's lock: stop() waits for it while that lock can be held.
    void run();
    void send(size_t count);
    Recording current();

    SignalConfigPtr audioSignal;
    SignalConfigPtr timeSignal;
    DataDescriptorPtr audioDescriptor;
    DataDescriptorPtr timeDescriptor;
    Int nextTick = 0;

    std::mutex recordingMutex;
    Recording recording;
    std::atomic<size_t> position = 0;
    std::atomic<bool> playing = true;
    std::atomic<bool> looping = true;
    std::atomic<bool> stopping = false;
    std::thread thread;
};

END_NAMESPACE_VOICE_FB_MODULE
