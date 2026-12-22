#include <voice_fb_module/file_input_fb_impl.h>
#include <voice_fb_module/audio_file.h>
#include <opendaq/custom_log.h>
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/data_rule_factory.h>
#include <opendaq/function_block_type_factory.h>
#include <opendaq/packet_factory.h>
#include <opendaq/range_factory.h>
#include <coreobjects/unit_factory.h>
#include <algorithm>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#endif

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr unsigned SampleRate = 48000;
static constexpr size_t PeriodFrames = 240;

using Clock = std::chrono::steady_clock;

// Sleeping in Windows is only good to 15 ms unless a timer like this is used, too rough for sound.
class PreciseSleep
{
public:
#ifdef _WIN32
    PreciseSleep()
        : timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
    {
    }
    ~PreciseSleep()
    {
        if (timer)
            CloseHandle(timer);
    }
    void until(Clock::time_point time)
    {
        const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(time - Clock::now()).count() / 100;
        if (left <= 0)
            return;
        LARGE_INTEGER due;
        due.QuadPart = -left;
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(timer, 1000);
        else
            std::this_thread::sleep_until(time);
    }

private:
    HANDLE timer;
#else
    void until(Clock::time_point time) { std::this_thread::sleep_until(time); }
#endif
};

FileInputFbImpl::FileInputFbImpl(const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId)
    : FunctionBlock(CreateType(), ctx, parent, localId)
{
    initComponentStatus();
    audioSignal = createAndAddSignal("Audio");
    timeSignal = createAndAddSignal("AudioTime", nullptr, false);
    audioSignal.setDomainSignal(timeSignal);

    audioDescriptor = DataDescriptorBuilder().setSampleType(SampleType::Float32).setValueRange(Range(-1.0, 1.0)).build();
    timeDescriptor = DataDescriptorBuilder()
                         .setSampleType(SampleType::Int64)
                         .setTickResolution(Ratio(1, SampleRate))
                         .setRule(LinearDataRule(1, 0))
                         .setUnit(Unit("s", -1, "seconds", "time"))
                         .setOrigin("1970-01-01T00:00:00Z")
                         .build();
    timeSignal.setDescriptor(timeDescriptor);
    audioSignal.setDescriptor(audioDescriptor);
    nextTick = static_cast<Int>(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count() * SampleRate);

    initProperties();
    load();
    thread = std::thread([this] { run(); });
}

FileInputFbImpl::~FileInputFbImpl()
{
    stop();
}

FunctionBlockTypePtr FileInputFbImpl::CreateType()
{
    return FunctionBlockType("VoiceFileInput", "File Input", "Plays a recording as a mono Float32 signal, in place of a microphone");
}

void FileInputFbImpl::removed()
{
    stop();
    FunctionBlock::removed();
}

void FileInputFbImpl::stop()
{
    stopping = true;
    if (thread.joinable())
        thread.join();
}

void FileInputFbImpl::initProperties()
{
    objPtr.addProperty(StringProperty("File", ""));
    objPtr.getOnPropertyValueWrite("File") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr&) { load(); };

    objPtr.addProperty(BoolProperty("Play", True));
    objPtr.getOnPropertyValueWrite("Play") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    {
        // Playing again after the end starts over
        const auto sound = current();
        if (static_cast<bool>(args.getValue()) && sound && position >= sound->size())
            position = 0;
        playing = static_cast<bool>(args.getValue());
    };
    objPtr.addProperty(BoolProperty("Loop", True));
    objPtr.getOnPropertyValueWrite("Loop") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args) { looping = static_cast<bool>(args.getValue()); };

    objPtr.addProperty(FloatPropertyBuilder("Position", 0.0).setReadOnly(True).setUnit(Unit("s")).build());
    objPtr.getOnPropertyValueRead("Position") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    { args.setValue(static_cast<Float>(position) / SampleRate); };
    objPtr.addProperty(FloatPropertyBuilder("Length", 0.0).setReadOnly(True).setUnit(Unit("s")).build());
    objPtr.getOnPropertyValueRead("Length") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    {
        const auto sound = current();
        args.setValue(sound ? static_cast<Float>(sound->size()) / SampleRate : 0.0);
    };
}

FileInputFbImpl::Recording FileInputFbImpl::current()
{
    std::scoped_lock lock(recordingMutex);
    return recording;
}

void FileInputFbImpl::load()
{
    std::string path = objPtr.getPropertyValue("File");
    // "Copy as path" in Explorer puts quotes around it
    path.erase(std::remove(path.begin(), path.end(), '"'), path.end());

    Recording loaded;
    try
    {
        if (path.empty())
            setComponentStatusWithMessage(ComponentStatus::Warning, "Choose a recording");
        else
        {
            loaded = std::make_shared<const std::vector<float>>(readAudioFile(path, SampleRate));
            setComponentStatus(ComponentStatus::Ok);
            LOG_I("Playing \"{}\", {:.1f} s", path, static_cast<double>(loaded->size()) / SampleRate);
        }
    }
    catch (const std::exception& e)
    {
        setComponentStatusWithMessage(ComponentStatus::Error, e.what());
    }

    std::scoped_lock lock(recordingMutex);
    recording = loaded;
    position = 0;
}

void FileInputFbImpl::run()
{
    PreciseSleep sleep;
    const auto start = Clock::now();
    uint64_t sent = 0;
    while (!stopping)
    {
        sleep.until(start + std::chrono::nanoseconds((sent + PeriodFrames) * 1000000000ull / SampleRate));
        if (stopping)
            break;
        send(PeriodFrames);
        sent += PeriodFrames;
    }
}

void FileInputFbImpl::send(size_t count)
{
    try
    {
        const auto timePacket = DataPacket(timeDescriptor, count, nextTick);
        const auto audioPacket = DataPacketWithDomain(timePacket, audioDescriptor, count);
        auto* out = static_cast<float*>(audioPacket.getRawData());
        // Silence while paused, so the rest of the chain keeps running
        std::fill_n(out, count, 0.0f);
        {
            std::scoped_lock lock(recordingMutex);
            size_t at = position;
            if (recording && playing)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    if (at >= recording->size())
                    {
                        if (!looping)
                            break;
                        at = 0;
                    }
                    out[i] = (*recording)[at++];
                }
                position = at;
            }
        }
        nextTick += static_cast<Int>(count);
        audioSignal.sendPacket(audioPacket);
        timeSignal.sendPacket(timePacket);
    }
    catch (...)
    {
        // An exception must not end the program from this thread.
    }
}

END_NAMESPACE_VOICE_FB_MODULE
