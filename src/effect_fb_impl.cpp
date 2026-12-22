#include <voice_fb_module/effect_fb_impl.h>
#include <voice_fb_module/audio_file.h>
#include <voice_fb_module/audio_signal.h>
#include "onnx_runtime.h"
#include <opendaq/custom_log.h>
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/event_packet_ids.h>
#include <opendaq/event_packet_params.h>
#include <opendaq/function_block_type_factory.h>
#include <opendaq/packet_factory.h>
#include <opendaq/range_factory.h>
#include <coreobjects/unit_factory.h>
#include <algorithm>
#include <cmath>
#include <cstring>

BEGIN_NAMESPACE_VOICE_FB_MODULE

const float* AudioSamples::read(const DataPacketPtr& packet)
{
    const auto type = packet.getDataDescriptor().getSampleType();
    const void* data = packet.getData();
    if (type == SampleType::Float32)
        return static_cast<const float*>(data);

    converted.resize(packet.getSampleCount());
    for (size_t i = 0; i < converted.size(); ++i)
        converted[i] = type == SampleType::Int16 ? static_cast<const int16_t*>(data)[i] / 32768.0f
                                                 : static_cast<float>(static_cast<const int32_t*>(data)[i] / 2147483648.0);
    return converted.data();
}

unsigned readAudioSampleRate(const DataDescriptorPtr& value, const DataDescriptorPtr& domain)
{
    if (!value.assigned() || value == NullDataDescriptor())
        throw NoSignalYet();
    const auto type = value.getSampleType();
    const bool isKnown = type == SampleType::Float32 || type == SampleType::Int16 || type == SampleType::Int32;
    if (!isKnown || value.getDimensions().getCount() > 0 || value.getRule().getType() != DataRuleType::Explicit)
        throw std::runtime_error("Needs a signal of single Float32, Int16 or Int32 samples");
    if (!domain.assigned() || domain == NullDataDescriptor())
        throw std::runtime_error("The connected signal has no time signal");
    if (domain.getRule().getType() != DataRuleType::Linear)
        throw std::runtime_error("The time signal must have a linear rule");

    const double delta = domain.getRule().getParameters().get("delta");
    const auto resolution = domain.getTickResolution();
    const double rate = static_cast<double>(resolution.getDenominator()) / (static_cast<double>(resolution.getNumerator()) * delta);
    if (!(rate >= 8000.0 && rate <= 192000.0))
        throw std::runtime_error(fmt::format("Sample rate {} Hz is outside 8000 to 192000 Hz", rate));
    return static_cast<unsigned>(std::lround(rate));
}

EffectFbImpl::EffectFbImpl(const EffectDefinition& definition, const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId)
    : FunctionBlock(CreateType(definition), ctx, parent, localId)
    , definition(definition)
    , effect(definition.create())
    , targets(definition.parameters.size())
{
    initComponentStatus();
    inputPort = createAndAddInputPort("Input", PacketReadyNotification::SameThread);
    outputSignal = createAndAddSignal("Output");
    outputDomainSignal = createAndAddSignal("OutputTime", nullptr, false);
    outputSignal.setDomainSignal(outputDomainSignal);

    objPtr.addProperty(BoolProperty("Bypass", False));
    objPtr.getOnPropertyValueWrite("Bypass") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    { bypass = static_cast<bool>(args.getValue()); };
    for (size_t i = 0; i < definition.parameters.size(); ++i)
        addParameter(i, definition.parameters[i]);
    if (definition.sound)
    {
        objPtr.addProperty(StringPropertyBuilder("SoundFile", "").setDescription("Another recording to play. Empty plays the built-in one").build());
        objPtr.getOnPropertyValueWrite("SoundFile") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args) { loadSound(args.getValue()); };
        loadSound("");
    }
    if (definition.hasMix)
    {
        objPtr.addProperty(FloatPropertyBuilder("Mix", 1.0).setMinValue(0.0).setMaxValue(1.0).build());
        objPtr.getOnPropertyValueWrite("Mix") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
        { targetMix = static_cast<float>(static_cast<double>(args.getValue())); };
    }
}

FunctionBlockTypePtr EffectFbImpl::CreateType(const EffectDefinition& definition)
{
    return FunctionBlockType(definition.id, definition.name, definition.description);
}

void EffectFbImpl::addParameter(size_t index, const EffectParameter& parameter)
{
    targets[index] = static_cast<float>(parameter.initial);
    if (parameter.isSwitch)
    {
        objPtr.addProperty(BoolProperty(parameter.name, parameter.initial != 0.0));
        objPtr.getOnPropertyValueWrite(parameter.name) += [this, index](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
        { targets[index] = static_cast<bool>(args.getValue()) ? 1.0f : 0.0f; };
        return;
    }
    auto builder = FloatPropertyBuilder(parameter.name, parameter.initial).setMinValue(parameter.low).setMaxValue(parameter.high);
    if (*parameter.unit != '\0')
        builder.setUnit(Unit(parameter.unit));
    objPtr.addProperty(builder.build());
    objPtr.getOnPropertyValueWrite(parameter.name) += [this, index](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    { targets[index] = static_cast<float>(static_cast<double>(args.getValue())); };
}

void EffectFbImpl::loadSound(std::string path)
{
    path.erase(std::remove(path.begin(), path.end(), '"'), path.end());
    if (path.empty())
        path = (moduleFolder() / "voice_sounds" / definition.sound).u8string();
    std::string problem;
    auto sound = std::make_shared<std::vector<float>>();
    try
    {
        *sound = readAudioFile(path, Effect::SoundRate);
    }
    catch (const std::exception& e)
    {
        sound->clear();
        problem = e.what();
    }
    {
        std::scoped_lock lock(soundMutex);
        newSound = std::move(sound);
        soundProblem = problem;
    }
    if (problem.empty())
        setComponentStatus(ComponentStatus::Ok);
    else
        setComponentStatusWithMessage(ComponentStatus::Error, problem);
}

void EffectFbImpl::onPacketReceived(const InputPortPtr& /*port*/)
{
    auto lock = this->getAcquisitionLock2();

    const auto connection = inputPort.getConnection();
    if (!connection.assigned())
        return;
    for (PacketPtr packet = connection.dequeue(); packet.assigned(); packet = connection.dequeue())
    {
        if (packet.getType() == PacketType::Event)
            processEvent(packet);
        else if (packet.getType() == PacketType::Data && sampleRate > 0)
            processData(packet);
    }
}

void EffectFbImpl::processEvent(const EventPacketPtr& packet)
{
    if (packet.getEventId() != event_packet_id::DATA_DESCRIPTOR_CHANGED)
        return;
    const DataDescriptorPtr value = packet.getParameters().get(event_packet_param::DATA_DESCRIPTOR);
    const DataDescriptorPtr domain = packet.getParameters().get(event_packet_param::DOMAIN_DATA_DESCRIPTOR);
    if (value.assigned())
        valueDescriptor = value;
    if (domain.assigned())
        domainDescriptor = domain;

    try
    {
        sampleRate = readAudioSampleRate(valueDescriptor, domainDescriptor);
        effect->prepare(sampleRate);
        values.assign(targets.begin(), targets.end());
        wet = bypass ? 0.0f : targetMix.load();
        outputDescriptor = DataDescriptorBuilder().setSampleType(SampleType::Float32).setValueRange(Range(-1.0, 1.0)).build();
        outputDomainSignal.setDescriptor(domainDescriptor);
        outputSignal.setDescriptor(outputDescriptor);
        std::unique_lock lock(soundMutex);
        const std::string problem = soundProblem;
        lock.unlock();
        if (problem.empty())
            setComponentStatus(ComponentStatus::Ok);
        else
            setComponentStatusWithMessage(ComponentStatus::Error, problem);
    }
    catch (const std::exception& e)
    {
        sampleRate = 0;
        outputSignal.setDescriptor(nullptr);
        setComponentStatusWithMessage(dynamic_cast<const NoSignalYet*>(&e) ? ComponentStatus::Warning : ComponentStatus::Error, e.what());
    }
}

void EffectFbImpl::processData(const DataPacketPtr& packet)
{
    const size_t count = packet.getSampleCount();
    if (count == 0)
        return;
    const auto domainPacket = packet.getDomainPacket();
    const auto outputPacket = DataPacketWithDomain(domainPacket, outputDescriptor, count);
    const auto* input = samples.read(packet);
    auto* output = static_cast<float*>(outputPacket.getRawData());

    const float move = 1.0f - std::exp(-static_cast<float>(count) / (0.015f * sampleRate));
    for (size_t i = 0; i < values.size(); ++i)
    {
        const float target = targets[i];
        values[i] = std::fabs(target - values[i]) < 1e-4f * (1.0f + std::fabs(target)) ? target : values[i] + (target - values[i]) * move;
    }

    if (definition.sound)
    {
        std::scoped_lock lock(soundMutex);
        if (newSound)
            effect->useSound(std::exchange(newSound, nullptr));
    }
    // The effect also runs while bypassed, so switching back does not start from silence.
    effect->process(input, output, count, values);

    const float target = bypass ? 0.0f : targetMix.load();
    const float step = 1.0f / (0.01f * sampleRate);
    for (size_t i = 0; i < count; ++i)
    {
        wet = target > wet ? std::min(target, wet + step) : std::max(target, wet - step);
        output[i] = wet == 0.0f ? input[i] : wet == 1.0f ? output[i] : input[i] + (output[i] - input[i]) * wet;
    }

    outputSignal.sendPacket(outputPacket);
    outputDomainSignal.sendPacket(domainPacket);
}

END_NAMESPACE_VOICE_FB_MODULE
