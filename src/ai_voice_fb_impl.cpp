#include <voice_fb_module/ai_voice_fb_impl.h>
#include <voice_fb_module/audio_file.h>
#include <voice_fb_module/audio_signal.h>
#include <voice_fb_module/voice_model.h>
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
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#include <miniaudio/miniaudio.h>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// The model needs up to 460 ms of what comes next, the rest is time to calculate.
static constexpr double DelaySeconds = 0.56;
static constexpr double ShortestVoice = 2.0;
static constexpr double LongestVoice = 20.0;

class Resampler
{
public:
    void prepare(unsigned from, unsigned to)
    {
        clear();
        auto config = ma_resampler_config_init(ma_format_f32, 1, from, to, ma_resample_algorithm_linear);
        config.linear.lpfOrder = MA_MAX_FILTER_ORDER;
        ready = ma_resampler_init(&config, nullptr, &resampler) == MA_SUCCESS;
        if (!ready)
            throw std::runtime_error("Cannot convert the sample rate");
        ratio = static_cast<double>(to) / from;
    }
    ~Resampler() { clear(); }

    void process(const float* input, size_t count, std::vector<float>& output)
    {
        const size_t have = output.size();
        output.resize(have + static_cast<size_t>(count * ratio) + 16);
        ma_uint64 in = count, out = output.size() - have;
        ma_resampler_process_pcm_frames(&resampler, input, &in, output.data() + have, &out);
        output.resize(have + static_cast<size_t>(out));
    }

private:
    void clear()
    {
        if (ready)
            ma_resampler_uninit(&resampler, nullptr);
        ready = false;
    }
    ma_resampler resampler{};
    double ratio = 1.0;
    bool ready = false;
};

AiVoiceFbImpl::AiVoiceFbImpl(const ContextPtr& ctx, const ComponentPtr& parent, const StringPtr& localId)
    : FunctionBlock(CreateType(), ctx, parent, localId)
{
    initComponentStatus();
    inputPort = createAndAddInputPort("Input", PacketReadyNotification::SameThread);
    outputSignal = createAndAddSignal("Output");
    outputDomainSignal = createAndAddSignal("OutputTime", nullptr, false);
    outputSignal.setDomainSignal(outputDomainSignal);

    objPtr.addProperty(BoolProperty("Bypass", False));
    objPtr.getOnPropertyValueWrite("Bypass") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args) { bypass = static_cast<bool>(args.getValue()); };
    objPtr.addProperty(StringPropertyBuilder("VoiceFile", "").setDescription("A recording of 3 to 20 seconds of the voice to speak with").build());
    objPtr.getOnPropertyValueWrite("VoiceFile") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args)
    {
        std::string path = args.getValue();
        path.erase(std::remove(path.begin(), path.end(), '"'), path.end());
        std::scoped_lock lock(mutex);
        voiceFile = path;
        voiceChanged = true;
        wake.notify_one();
    };
    objPtr.addProperty(FloatPropertyBuilder("Delay", DelaySeconds * 1000.0).setReadOnly(True).setUnit(Unit("ms")).build());
    objPtr.addProperty(IntPropertyBuilder("LateCount", 0).setReadOnly(True).build());
    objPtr.getOnPropertyValueRead("LateCount") += [this](PropertyObjectPtr&, PropertyValueEventArgsPtr& args) { args.setValue(static_cast<Int>(lateCount)); };

    showStatus();
    thread = std::thread([this] { run(); });
}

AiVoiceFbImpl::~AiVoiceFbImpl()
{
    stop();
}

FunctionBlockTypePtr AiVoiceFbImpl::CreateType()
{
    return FunctionBlockType("VoiceAiVoice", "AI Voice", "Speaks with the voice of a short recording. Only use a voice whose owner agrees");
}

void AiVoiceFbImpl::removed()
{
    stop();
    FunctionBlock::removed();
}

void AiVoiceFbImpl::stop()
{
    {
        std::scoped_lock lock(mutex);
        stopping = true;
    }
    wake.notify_one();
    if (thread.joinable())
        thread.join();
}

void AiVoiceFbImpl::showStatus()
{
    std::unique_lock lock(mutex);
    const auto status = inputProblem.empty() ? voiceStatus : inputStatus;
    const auto message = inputProblem.empty() ? voiceMessage : inputProblem;
    lock.unlock();
    setComponentStatusWithMessage(status, message);
}

void AiVoiceFbImpl::onPacketReceived(const InputPortPtr& /*port*/)
{
    auto lock = this->getAcquisitionLock2();

    const auto connection = inputPort.getConnection();
    if (!connection.assigned())
        return;
    for (PacketPtr packet = connection.dequeue(); packet.assigned(); packet = connection.dequeue())
    {
        if (packet.getType() == PacketType::Event)
            processEvent(packet);
        else if (packet.getType() == PacketType::Data && outputDescriptor.assigned())
            processData(packet);
    }
}

void AiVoiceFbImpl::processEvent(const EventPacketPtr& packet)
{
    if (packet.getEventId() != event_packet_id::DATA_DESCRIPTOR_CHANGED)
        return;
    const DataDescriptorPtr value = packet.getParameters().get(event_packet_param::DATA_DESCRIPTOR);
    const DataDescriptorPtr domain = packet.getParameters().get(event_packet_param::DOMAIN_DATA_DESCRIPTOR);
    if (value.assigned())
        valueDescriptor = value;
    if (domain.assigned())
        domainDescriptor = domain;

    unsigned rate = 0;
    std::string problem;
    auto problemStatus = ComponentStatus::Error;
    try
    {
        rate = readAudioSampleRate(valueDescriptor, domainDescriptor);
        outputDescriptor = DataDescriptorBuilder().setSampleType(SampleType::Float32).setValueRange(Range(-1.0, 1.0)).build();
        outputDomainSignal.setDescriptor(domainDescriptor);
        outputSignal.setDescriptor(outputDescriptor);
    }
    catch (const std::exception& e)
    {
        outputDescriptor = nullptr;
        outputSignal.setDescriptor(nullptr);
        rate = 0;
        problem = e.what();
        if (dynamic_cast<const NoSignalYet*>(&e))
            problemStatus = ComponentStatus::Warning;
    }

    {
        std::scoped_lock lock(mutex);
        sampleRate = rate;
        inputProblem = problem;
        inputStatus = problemStatus;
        restart = true;
        speaking = false;
        wake.notify_one();
    }
    showStatus();
}

void AiVoiceFbImpl::processData(const DataPacketPtr& packet)
{
    const size_t count = packet.getSampleCount();
    if (count == 0)
        return;
    const auto domainPacket = packet.getDomainPacket();
    const auto outputPacket = DataPacketWithDomain(domainPacket, outputDescriptor, count);
    const auto* input = samples.read(packet);
    auto* output = static_cast<float*>(outputPacket.getRawData());

    bool useVoice = false;
    unsigned rate = 0;
    {
        std::scoped_lock lock(mutex);
        rate = sampleRate;
        useVoice = speaking;
        std::fill_n(output, count, 0.0f);
        if (speaking)
        {
            heard.insert(heard.end(), input, input + count);
            wake.notify_one();

            const int64_t first = received - static_cast<int64_t>(DelaySeconds * sampleRate);
            received += static_cast<int64_t>(count);
            while (!spoken.empty() && spokenStart < first)
            {
                spoken.pop_front();
                ++spokenStart;
            }
            bool late = false;
            for (size_t i = 0; i < count; ++i)
            {
                const int64_t at = first + static_cast<int64_t>(i);
                if (at < 0)
                    continue;
                if (!spoken.empty() && spokenStart == at)
                {
                    output[i] = spoken.front();
                    spoken.pop_front();
                    ++spokenStart;
                }
                else
                    late = true;
            }
            if (late && !wasLate)
                ++lateCount;
            wasLate = late;
        }
    }

    const float target = useVoice && !bypass ? 1.0f : 0.0f;
    const float step = 1.0f / (0.01f * rate);
    for (size_t i = 0; i < count; ++i)
    {
        wet = target > wet ? std::min(target, wet + step) : std::max(target, wet - step);
        output[i] = input[i] * (1.0f - wet) + output[i] * wet;
    }

    outputSignal.sendPacket(outputPacket);
    outputDomainSignal.sendPacket(domainPacket);
}

// The part of the recording to learn from, at a sensible level
static std::vector<float> prepareVoice(const std::string& path)
{
    auto voice = readAudioFile(path, VoiceModel::SampleRate);
    float peak = 0.0f;
    for (const float sample : voice)
        peak = std::max(peak, std::fabs(sample));
    if (peak < 0.003f)
        throw std::runtime_error("The voice recording is silent");
    const auto isLoud = [&](float sample) { return std::fabs(sample) > 0.05f * peak; };
    voice.erase(voice.begin(), std::find_if(voice.begin(), voice.end(), isLoud));
    voice.erase(std::find_if(voice.rbegin(), voice.rend(), isLoud).base(), voice.end());
    voice.resize(std::min(voice.size(), static_cast<size_t>(LongestVoice * VoiceModel::SampleRate)));
    if (voice.size() < static_cast<size_t>(ShortestVoice * VoiceModel::SampleRate))
        throw std::runtime_error("The voice recording is too short, 10 seconds or more works best");
    if (peak < 0.3f)
        for (float& sample : voice)
            sample *= 0.5f / peak;
    return voice;
}

void AiVoiceFbImpl::run()
{
    std::unique_ptr<VoiceModel> model;
    bool hasVoice = false;
    Resampler down, up;
    std::vector<float> input, waiting, result, converted;
    unsigned rate = 0;

    std::unique_lock lock(mutex);
    const auto show = [&](ComponentStatus status, const std::string& message)
    {
        if (!lock.owns_lock())
            lock.lock();
        voiceStatus = status;
        voiceMessage = message;
        lock.unlock();
        showStatus();
    };
    const auto needed = [&] { return static_cast<size_t>(std::max(1.0, std::ceil((static_cast<double>(VoiceModel::Chunk) - waiting.size()) * rate / VoiceModel::SampleRate))); };
    while (!stopping)
    {
        wake.wait(lock, [&] { return stopping || voiceChanged || (restart && hasVoice) || (speaking && heard.size() >= needed()); });
        if (stopping)
            break;
        try
        {
            if (voiceChanged)
            {
                voiceChanged = false;
                speaking = false;
                hasVoice = false;
                const std::string path = voiceFile;
                if (path.empty())
                    show(ComponentStatus::Warning, "Choose a recording of the voice to speak with");
                else
                {
                    show(ComponentStatus::Warning, "Learning the voice");
                    const auto voice = prepareVoice(path);
                    if (!model)
                        model = std::make_unique<VoiceModel>();
                    model->learn(voice);
                    LOG_I("Learned the voice in \"{}\" from {:.1f} s", path, static_cast<double>(voice.size()) / VoiceModel::SampleRate);
                    show(ComponentStatus::Ok, "");
                    hasVoice = true;
                }
                lock.lock();
                restart = true;
                continue;
            }
            if (restart)
            {
                restart = false;
                rate = sampleRate;
                if (rate == 0)
                    continue;
                model->reset();
                down.prepare(rate, VoiceModel::SampleRate);
                up.prepare(VoiceModel::SampleRate, rate);
                waiting.clear();
                heard.clear();
                spoken.clear();
                spokenStart = 0;
                received = 0;
                speaking = true;
                continue;
            }

            // Too far behind to catch up, for example after the computer slept
            if (heard.size() > 2 * rate)
            {
                restart = true;
                ++lateCount;
                continue;
            }
            input.swap(heard);
            heard.clear();
            lock.unlock();

            down.process(input.data(), input.size(), waiting);
            result.clear();
            size_t used = 0;
            for (; waiting.size() - used >= VoiceModel::Chunk; used += VoiceModel::Chunk)
                model->process(waiting.data() + used, result);
            waiting.erase(waiting.begin(), waiting.begin() + used);
            converted.clear();
            up.process(result.data(), result.size(), converted);

            lock.lock();
            if (speaking && !restart && !voiceChanged)
                spoken.insert(spoken.end(), converted.begin(), converted.end());
        }
        catch (const std::exception& e)
        {
            if (!lock.owns_lock())
                lock.lock();
            speaking = false;
            hasVoice = false;
            show(ComponentStatus::Error, e.what());
            lock.lock();
        }
    }
}

END_NAMESPACE_VOICE_FB_MODULE
