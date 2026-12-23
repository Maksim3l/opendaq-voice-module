#include <voice_fb_module/mic_input_fb_impl.h>
#include <opendaq/custom_log.h>
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/data_rule_factory.h>
#include <opendaq/function_block_type_factory.h>
#include <opendaq/packet_factory.h>
#include <opendaq/range_factory.h>
#include <coreobjects/unit_factory.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr unsigned WantedPeriodFrames = 128;

MicInputFbImpl::MicInputFbImpl(std::shared_ptr<AudioContext> audioContext,
                               const ContextPtr& ctx,
                               const ComponentPtr& parent,
                               const StringPtr& localId)
    : FunctionBlock(CreateType(), ctx, parent, localId)
    , audioContext(std::move(audioContext))
    , isInGraph(parent.assigned())
{
    initComponentStatus();
    audioSignal = createAndAddSignal("Audio");
    timeSignal = createAndAddSignal("AudioTime", nullptr, false);
    audioSignal.setDomainSignal(timeSignal);
    initProperties();
    restart();
}

MicInputFbImpl::~MicInputFbImpl()
{
    stream.close();
}

FunctionBlockTypePtr MicInputFbImpl::CreateType()
{
    return FunctionBlockType("VoiceMicInput", "Mic Input", "Captures a microphone as a mono Float32 signal");
}

void MicInputFbImpl::removed()
{
    stream.close();
    FunctionBlock::removed();
}

void MicInputFbImpl::initProperties()
{
    devices = audioContext->enumerate(AudioDirection::Capture);
    auto names = List<IString>();
    for (const auto& device : devices)
        names.pushBack(device.name);

    objPtr.addProperty(SelectionProperty("Device", names, 0));
    objPtr.addProperty(SparseSelectionPropertyBuilder("SampleRate", Dict<IInteger, IString>({{48000, "48000 Hz"}, {44100, "44100 Hz"}}), 48000).build());
    objPtr.addProperty(BoolProperty("ExclusiveMode", True));
    for (const char* name : {"Device", "SampleRate", "ExclusiveMode"})
        objPtr.getOnPropertyValueWrite(name) += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr&) { restart(); };

    objPtr.addProperty(IntPropertyBuilder("PeriodFrames", 0).setReadOnly(True).build());
    objPtr.getOnPropertyValueRead("PeriodFrames") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    { args.setValue(static_cast<Int>(stream.info().periodFrames)); };
}

void MicInputFbImpl::restart()
{
    stream.close();

    const auto deviceIndex = static_cast<size_t>(static_cast<Int>(objPtr.getPropertyValue("Device")));
    const auto sampleRate = static_cast<unsigned>(static_cast<Int>(objPtr.getPropertyValue("SampleRate")));
    const bool exclusive = objPtr.getPropertyValue("ExclusiveMode");

    audioDescriptor = DataDescriptorBuilder().setSampleType(SampleType::Float32).setValueRange(Range(-1.0, 1.0)).build();
    timeDescriptor = DataDescriptorBuilder()
                         .setSampleType(SampleType::Int64)
                         .setTickResolution(Ratio(1, sampleRate))
                         .setRule(LinearDataRule(1, 0))
                         .setUnit(Unit("s", -1, "seconds", "time"))
                         .setOrigin("1970-01-01T00:00:00Z")
                         .build();
    timeSignal.setDescriptor(timeDescriptor);
    audioSignal.setDescriptor(audioDescriptor);
    if (!isInGraph)
        return;

    const auto sinceEpoch = std::chrono::system_clock::now().time_since_epoch();
    nextTick = static_cast<Int>(std::chrono::duration<double>(sinceEpoch).count() * sampleRate);

    try
    {
        stream.openCapture(audioContext, devices.at(deviceIndex), sampleRate, WantedPeriodFrames, exclusive,
                           [this](const float* samples, size_t count) { onSamples(samples, count); });
        stream.start();

        const auto& info = stream.info();
        LOG_I("Capturing \"{}\" at {} Hz, {} mode, period {} frames", info.deviceName, sampleRate, info.exclusive ? "exclusive" : "shared", info.periodFrames);
        if (exclusive && !info.exclusive)
            setComponentStatusWithMessage(ComponentStatus::Warning,
                                          fmt::format("Exclusive mode refused ({}), using shared mode with {} frame periods", info.exclusiveError, info.periodFrames));
        else
            setComponentStatus(ComponentStatus::Ok);
    }
    catch (const std::exception& e)
    {
        setComponentStatusWithMessage(ComponentStatus::Error, e.what());
    }
}

// A buzzing voice with pauses over a little noise, to see a chain work without a microphone.
void MicInputFbImpl::writeTestSound(float* samples, size_t count)
{
    for (size_t i = 0; i < count; ++i, ++testPosition)
    {
        const double t = static_cast<double>(testPosition) / 48000.0;
        const double word = std::clamp(std::sin(2.0 * 3.14159265358979 * 1.1 * t) * 4.0, 0.0, 1.0);
        double voice = 0.0;
        for (int h = 1; h <= 12; ++h)
            voice += std::sin(2.0 * 3.14159265358979 * 140.0 * h * t) * std::exp(-std::pow((140.0 * h - 600.0) / 450.0, 2.0));
        testNoise = testNoise * 1664525u + 1013904223u;
        samples[i] = static_cast<float>(word * voice * 0.09 + 0.004 * static_cast<int32_t>(testNoise) / 2147483648.0);
    }
}

void MicInputFbImpl::onSamples(const float* samples, size_t count)
{
    try
    {
        const auto timePacket = DataPacket(timeDescriptor, count, nextTick);
        const auto audioPacket = DataPacketWithDomain(timePacket, audioDescriptor, count);
        static const bool testSound = std::getenv("VOICE_FB_TEST_SOUND") != nullptr;
        if (testSound)
            writeTestSound(static_cast<float*>(audioPacket.getRawData()), count);
        else
            std::memcpy(audioPacket.getRawData(), samples, count * sizeof(float));
        nextTick += static_cast<Int>(count);

        audioSignal.sendPacket(audioPacket);
        timeSignal.sendPacket(timePacket);
    }
    catch (...)
    {
        // An exception must not leave the audio callback.
    }
}

END_NAMESPACE_VOICE_FB_MODULE
