#include <voice_fb_module/speaker_output_fb_impl.h>
#include <opendaq/custom_log.h>
#include <opendaq/data_packet_ptr.h>
#include <opendaq/event_packet_ids.h>
#include <opendaq/event_packet_params.h>
#include <opendaq/function_block_type_factory.h>
#include <coreobjects/unit_factory.h>
#include <chrono>
#include <cmath>

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr unsigned WantedPeriodFrames = 128;

SpeakerOutputFbImpl::SpeakerOutputFbImpl(std::shared_ptr<AudioContext> audioContext,
                                         const ContextPtr& ctx,
                                         const ComponentPtr& parent,
                                         const StringPtr& localId)
    : FunctionBlock(CreateType(), ctx, parent, localId)
    , audioContext(std::move(audioContext))
{
    initComponentStatus();
    initProperties();
    inputPort = createAndAddInputPort("Input", PacketReadyNotification::SameThread);
}

SpeakerOutputFbImpl::~SpeakerOutputFbImpl()
{
    stream.close();
}

FunctionBlockTypePtr SpeakerOutputFbImpl::CreateType()
{
    return FunctionBlockType("VoiceSpeakerOutput", "Speaker Output", "Plays a mono Float32 signal. Starts muted");
}

void SpeakerOutputFbImpl::removed()
{
    stream.close();
    FunctionBlock::removed();
}

// Event handlers live in a fixed inline buffer, so they capture plain pointers only.
void SpeakerOutputFbImpl::addReading(const char* name, const char* unit, double (SpeakerOutputFbImpl::*reading)() const)
{
    objPtr.addProperty(FloatPropertyBuilder(name, 0.0).setUnit(Unit(unit)).setReadOnly(True).build());
    objPtr.getOnPropertyValueRead(name) += [this, reading](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    { args.setValue((this->*reading)()); };
}

double SpeakerOutputFbImpl::toMs(double frames) const
{
    return sampleRate > 0 ? frames * 1000.0 / sampleRate : 0.0;
}

double SpeakerOutputFbImpl::bufferFillMs() const
{
    return buffer ? toMs(buffer->averageFill()) : 0.0;
}

double SpeakerOutputFbImpl::underrunCount() const
{
    return buffer ? static_cast<double>(buffer->underruns()) : 0.0;
}

// One captured block, the ring and the output device's own buffer. Converters and drivers are not included.
double SpeakerOutputFbImpl::estimatedDelayMs() const
{
    return buffer ? toMs(static_cast<double>(buffer->largestWrite()) + buffer->averageFill() + stream.info().bufferFrames) : 0.0;
}

void SpeakerOutputFbImpl::initProperties()
{
    devices = audioContext->enumerate(AudioDirection::Playback);
    auto names = List<IString>();
    for (const auto& device : devices)
        names.pushBack(device.name);

    const auto onWrite = [this](const char* name, void (SpeakerOutputFbImpl::*handler)())
    {
        objPtr.getOnPropertyValueWrite(name) += [this, handler](PropertyObjectPtr&, PropertyValueEventArgsPtr&) {
            readSettings();
            (this->*handler)();
        };
    };

    objPtr.addProperty(SelectionProperty("Device", names, 0));
    onWrite("Device", &SpeakerOutputFbImpl::restart);
    objPtr.addProperty(BoolProperty("Mute", True));
    onWrite("Mute", &SpeakerOutputFbImpl::updateGain);
    objPtr.addProperty(FloatPropertyBuilder("Volume", 0.5).setMinValue(0.0).setMaxValue(1.0).build());
    onWrite("Volume", &SpeakerOutputFbImpl::updateGain);
    objPtr.addProperty(BoolProperty("ExclusiveMode", True));
    onWrite("ExclusiveMode", &SpeakerOutputFbImpl::restart);
    // Extra fill that absorbs uneven timing. Lower means less delay and more underruns.
    objPtr.addProperty(FloatPropertyBuilder("SafetyMargin", 2.0).setMinValue(0.0).setMaxValue(50.0).setUnit(Unit("ms")).build());
    onWrite("SafetyMargin", &SpeakerOutputFbImpl::updateGain);

    readSettings();

    addReading("BufferFill", "ms", &SpeakerOutputFbImpl::bufferFillMs);
    addReading("UnderrunCount", "", &SpeakerOutputFbImpl::underrunCount);
    addReading("EstimatedDelay", "ms", &SpeakerOutputFbImpl::estimatedDelayMs);
}

void SpeakerOutputFbImpl::readSettings()
{
    settings.device = static_cast<size_t>(static_cast<Int>(objPtr.getPropertyValue("Device")));
    settings.exclusive = objPtr.getPropertyValue("ExclusiveMode");
    settings.mute = objPtr.getPropertyValue("Mute");
    settings.volume = objPtr.getPropertyValue("Volume");
    settings.marginMs = objPtr.getPropertyValue("SafetyMargin");
}

static double now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void SpeakerOutputFbImpl::updateGain()
{
    if (!buffer)
        return;
    buffer->setMargin(static_cast<size_t>(settings.marginMs * sampleRate / 1000.0));
    buffer->setGain(settings.mute ? 0.0f : static_cast<float>(settings.volume));
}

void SpeakerOutputFbImpl::onPacketReceived(const InputPortPtr& /*port*/)
{
    auto lock = this->getAcquisitionLock2();

    const auto connection = inputPort.getConnection();
    if (!connection.assigned())
        return;

    for (PacketPtr packet = connection.dequeue(); packet.assigned(); packet = connection.dequeue())
    {
        if (packet.getType() == PacketType::Event)
        {
            processEvent(packet);
        }
        else if (packet.getType() == PacketType::Data && buffer)
        {
            const auto data = packet.asPtr<IDataPacket>(true);
            buffer->write(static_cast<const float*>(data.getData()), data.getSampleCount(), now());
        }
    }
}

void SpeakerOutputFbImpl::onDisconnected(const InputPortPtr& /*port*/)
{
    auto lock = this->getRecursiveConfigLock2();
    stream.close();
    buffer.reset();
    valueDescriptor = nullptr;
    domainDescriptor = nullptr;
    sampleRate = 0;
    setComponentStatus(ComponentStatus::Ok);
}

void SpeakerOutputFbImpl::processEvent(const EventPacketPtr& packet)
{
    if (packet.getEventId() != event_packet_id::DATA_DESCRIPTOR_CHANGED)
        return;

    const DataDescriptorPtr value = packet.getParameters().get(event_packet_param::DATA_DESCRIPTOR);
    const DataDescriptorPtr domain = packet.getParameters().get(event_packet_param::DOMAIN_DATA_DESCRIPTOR);
    if (value.assigned())
        valueDescriptor = value;
    if (domain.assigned())
        domainDescriptor = domain;
    restart();
}

unsigned SpeakerOutputFbImpl::readSampleRate() const
{
    if (!valueDescriptor.assigned() || valueDescriptor == NullDataDescriptor())
        throw std::runtime_error("The connected signal has no data descriptor");
    if (valueDescriptor.getSampleType() != SampleType::Float32 || valueDescriptor.getDimensions().getCount() > 0 ||
        valueDescriptor.getRule().getType() != DataRuleType::Explicit)
        throw std::runtime_error("Needs a signal of single Float32 samples");
    if (!domainDescriptor.assigned() || domainDescriptor == NullDataDescriptor())
        throw std::runtime_error("The connected signal has no time signal");
    if (domainDescriptor.getRule().getType() != DataRuleType::Linear)
        throw std::runtime_error("The time signal must have a linear rule");

    const double delta = domainDescriptor.getRule().getParameters().get("delta");
    const auto resolution = domainDescriptor.getTickResolution();
    const double rate = static_cast<double>(resolution.getDenominator()) / (static_cast<double>(resolution.getNumerator()) * delta);
    if (!(rate >= 8000.0 && rate <= 192000.0))
        throw std::runtime_error(fmt::format("Sample rate {} Hz is outside 8000 to 192000 Hz", rate));
    return static_cast<unsigned>(std::lround(rate));
}

void SpeakerOutputFbImpl::restart()
{
    stream.close();
    buffer.reset();
    if (!valueDescriptor.assigned() && !domainDescriptor.assigned())
        return;

    try
    {
        sampleRate = readSampleRate();
        buffer = std::make_unique<PlaybackBuffer>(sampleRate);
        updateGain();

        const bool exclusive = settings.exclusive;
        stream.openPlayback(audioContext, devices.at(settings.device), sampleRate, WantedPeriodFrames, exclusive,
                            [target = buffer.get()](float* samples, size_t count) { target->read(samples, count, now()); });
        stream.start();

        const auto& info = stream.info();
        LOG_I("Playing on \"{}\" at {} Hz, {} mode, period {} frames, buffer {} frames", info.deviceName, sampleRate,
              info.exclusive ? "exclusive" : "shared", info.periodFrames, info.bufferFrames);
        if (exclusive && !info.exclusive)
            setComponentStatusWithMessage(ComponentStatus::Warning,
                                          fmt::format("Exclusive mode refused ({}), using shared mode with {} frame periods", info.exclusiveError, info.periodFrames));
        else
            setComponentStatus(ComponentStatus::Ok);
    }
    catch (const std::exception& e)
    {
        stream.close();
        buffer.reset();
        setComponentStatusWithMessage(ComponentStatus::Error, e.what());
    }
}

END_NAMESPACE_VOICE_FB_MODULE
