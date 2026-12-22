// Measures the delay from microphone to headphones.
// Hold one headphone cup next to the microphone and clap once. The microphone records the
// clap and then the same clap from the headphones, so both are on one timeline and the
// distance between them is the delay.
#include <opendaq/opendaq.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static double normalizedMatch(const std::vector<float>& samples, size_t first, size_t second, size_t length)
{
    double product = 0.0, energyFirst = 1e-12, energySecond = 1e-12;
    for (size_t i = 0; i < length; ++i)
    {
        product += static_cast<double>(samples[first + i]) * samples[second + i];
        energyFirst += static_cast<double>(samples[first + i]) * samples[first + i];
        energySecond += static_cast<double>(samples[second + i]) * samples[second + i];
    }
    return std::fabs(product) / std::sqrt(energyFirst * energySecond);
}

// Selections are given by the start of their text, numbers and switches as numbers.
static void setProperty(const daq::FunctionBlockPtr& block, const std::string& assignment)
{
    const auto equals = assignment.find('=');
    const auto name = assignment.substr(0, equals);
    const auto value = equals == std::string::npos ? std::string("1") : assignment.substr(equals + 1);
    if (name == "Device")
    {
        const daq::ListPtr<daq::IString> choices = block.getProperty(name).getSelectionValues();
        for (daq::SizeT i = 0; i < choices.getCount(); ++i)
            if (choices[i].toStdString().rfind(value, 0) == 0)
            {
                block.setPropertyValue(name, static_cast<daq::Int>(i));
                return;
            }
        throw std::runtime_error("No device starts with \"" + value + "\"");
    }
    block.setPropertyValue(name, std::stod(value));
}

static void printDevices(const char* title, const daq::FunctionBlockPtr& block)
{
    std::printf("%s devices:\n", title);
    const daq::ListPtr<daq::IString> choices = block.getProperty("Device").getSelectionValues();
    for (const auto& choice : choices)
        std::printf("  %s\n", choice.toStdString().c_str());
}

static int run(int argc, char** argv)
{
    bool unmute = false;
    double volume = 0.3;
    double seconds = 6.0;
    std::vector<std::vector<std::string>> effects;
    std::vector<std::string> micSettings, speakerSettings;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--unmute")
            unmute = true;
        else if (arg == "--volume" && i + 1 < argc)
            volume = std::stod(argv[++i]);
        else if (arg == "--seconds" && i + 1 < argc)
            seconds = std::stod(argv[++i]);
        else if (arg == "--effect" && i + 1 < argc)
            effects.push_back({argv[++i]});
        else if (arg == "--set" && i + 1 < argc && !effects.empty())
            effects.back().push_back(argv[++i]);
        else if (arg == "--mic" && i + 1 < argc)
            micSettings.push_back(argv[++i]);
        else if (arg == "--speaker" && i + 1 < argc)
            speakerSettings.push_back(argv[++i]);
        else
        {
            std::printf("Usage: voice_delay [--unmute] [--volume 0..1] [--seconds n] [--mic <property>=<value>]...\n"
                        "       [--speaker <property>=<value>]... [--effect <block id> [--set <property>=<value>]...]...\n"
                        "Without --unmute the output stays silent and only the path is checked.\n");
            return 1;
        }
    }

    const auto instance = daq::Instance(".");
    const auto mic = instance.addFunctionBlock("VoiceMicInput");
    const auto speaker = instance.addFunctionBlock("VoiceSpeakerOutput");
    printDevices("Mic Input", mic);
    printDevices("Speaker Output", speaker);
    speaker.setPropertyValue("Volume", volume);
    for (const auto& setting : micSettings)
        setProperty(mic, setting);
    for (const auto& setting : speakerSettings)
        setProperty(speaker, setting);

    daq::SignalPtr signal = mic.getSignals()[0];
    for (const auto& settings : effects)
    {
        const auto effect = instance.addFunctionBlock(settings.front());
        for (size_t i = 1; i < settings.size(); ++i)
            setProperty(effect, settings[i]);
        effect.getInputPorts()[0].connect(signal);
        signal = effect.getSignals()[0];
    }
    speaker.getInputPorts()[0].connect(signal);

    const auto report = [](const char* name, const daq::FunctionBlockPtr& block)
    {
        const auto status = block.getStatusContainer();
        std::printf("%s: %s %s\n", name, status.getStatus("ComponentStatus").getValue().toStdString().c_str(),
                    status.getStatusMessage("ComponentStatus").toStdString().c_str());
        return status.getStatus("ComponentStatus").getValue() != "Error";
    };
    if (!report("Mic Input", mic) || !report("Speaker Output", speaker))
        return 2;

    const auto rate = static_cast<double>(static_cast<daq::Int>(mic.getPropertyValue("SampleRate")));
    const auto reader = daq::StreamReader<float, int64_t>(mic.getSignals()[0], daq::ReadTimeoutType::All);
    std::vector<float> samples;
    std::vector<float> block(4800);
    speaker.setPropertyValue("Mute", !unmute);
    std::printf("Recording %.0f s. Clap once.\n", seconds);
    std::fflush(stdout);
    while (samples.size() < seconds * rate)
    {
        daq::SizeT count = block.size();
        reader.read(block.data(), &count, 1000);
        if (count == 0 && samples.empty() && reader.getAvailableCount() == 0)
        {
            count = block.size();
            reader.read(block.data(), &count, 2000);
            if (count == 0)
            {
                std::printf("The microphone delivers no samples.\n");
                return 2;
            }
        }
        samples.insert(samples.end(), block.begin(), block.begin() + count);
    }
    speaker.setPropertyValue("Mute", true);

    const auto reading = [&](const char* name) { return static_cast<double>(speaker.getPropertyValue(name)); };
    std::printf("Buffer fill %.1f ms, underruns %.0f, estimated delay %.1f ms (without converters)\n", reading("BufferFill"),
                reading("UnderrunCount"), reading("EstimatedDelay"));

    // The first half second can hold start noise.
    const auto skip = samples.begin() + static_cast<ptrdiff_t>(rate / 2);
    const auto loudest = std::max_element(skip, samples.end(), [](float a, float b) { return std::fabs(a) < std::fabs(b); });
    const float peak = std::fabs(*loudest);
    double energy = 0.0;
    for (auto it = skip; it != samples.end(); ++it)
        energy += static_cast<double>(*it) * *it;
    std::printf("Loudest sample %.3f, average level %.1f dB\n", peak, 10.0 * std::log10(energy / (samples.end() - skip) + 1e-12));
    if (peak < 0.05f)
    {
        std::printf("No clap found. Delay not measured.\n");
        return 3;
    }
    const auto onset = static_cast<size_t>(std::find_if(skip, samples.end(), [peak](float s) { return std::fabs(s) > 0.3f * peak; }) - samples.begin());

    const auto length = static_cast<size_t>(0.004 * rate);
    const auto start = onset > length / 4 ? onset - length / 4 : 0;
    const auto shortest = static_cast<size_t>(0.005 * rate);
    const auto longest = static_cast<size_t>(0.4 * rate);
    double best = 0.0;
    size_t bestLag = 0;
    for (size_t lag = shortest; lag < longest && start + lag + length < samples.size(); ++lag)
    {
        const double match = normalizedMatch(samples, start, start + lag, length);
        if (match > best)
        {
            best = match;
            bestLag = lag;
        }
    }
    std::printf("Clap at %.3f s, best repeat after %.1f ms, match %.2f\n", onset / rate, bestLag * 1000.0 / rate, best);
    if (!unmute)
        std::printf("The output was muted, so this repeat is not the headphones. Delay not measured.\n");
    else if (best < 0.6)
        std::printf("The repeat is too unlike the clap. Delay not measured.\n");
    else
        std::printf("Measured delay: %.1f ms\n", bestLag * 1000.0 / rate);
    return 0;
}

int main(int argc, char** argv)
{
    try
    {
        return run(argc, argv);
    }
    catch (const std::exception& e)
    {
        std::printf("FAILED: %s\n", e.what());
        return 2;
    }
}
