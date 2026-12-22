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

int main(int argc, char** argv)
{
    bool unmute = false;
    double volume = 0.3;
    double seconds = 6.0;
    std::vector<std::string> effects;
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
            effects.push_back(argv[++i]);
        else
        {
            std::printf("Usage: voice_delay [--unmute] [--volume 0..1] [--seconds n] [--effect <block id>]...\n"
                        "Without --unmute the output stays silent and only the path is checked.\n");
            return 1;
        }
    }

    const auto instance = daq::Instance(".");
    const auto mic = instance.addFunctionBlock("VoiceMicInput");
    const auto speaker = instance.addFunctionBlock("VoiceSpeakerOutput");
    speaker.setPropertyValue("Volume", volume);

    daq::SignalPtr signal = mic.getSignals()[0];
    for (const auto& id : effects)
    {
        const auto effect = instance.addFunctionBlock(id);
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
    std::printf("Loudest sample %.3f\n", peak);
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
