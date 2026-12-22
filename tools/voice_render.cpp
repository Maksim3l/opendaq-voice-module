// Sends a mono 16 bit WAV file through a chain of effect blocks and writes the result.
#include <chrono>
#include <thread>
#include <opendaq/opendaq.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static bool readWav(const std::string& path, std::vector<float>& samples, uint32_t& rate)
{
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    uint16_t format = 0, channels = 0, bits = 0;
    for (size_t at = 12; at + 8 <= bytes.size();)
    {
        uint32_t size;
        std::memcpy(&size, &bytes[at + 4], 4);
        const size_t body = at + 8;
        if (std::memcmp(&bytes[at], "fmt ", 4) == 0 && body + 16 <= bytes.size())
        {
            std::memcpy(&format, &bytes[body], 2);
            std::memcpy(&channels, &bytes[body + 2], 2);
            std::memcpy(&rate, &bytes[body + 4], 4);
            std::memcpy(&bits, &bytes[body + 14], 2);
        }
        else if (std::memcmp(&bytes[at], "data", 4) == 0)
        {
            const size_t end = std::min(bytes.size(), body + size);
            for (size_t i = body; i + 1 < end; i += 2)
            {
                int16_t value;
                std::memcpy(&value, &bytes[i], 2);
                samples.push_back(value / 32768.0f);
            }
        }
        at = body + size + (size & 1);
    }
    return format == 1 && channels == 1 && bits == 16 && !samples.empty();
}

static void writeWav(const std::string& path, const std::vector<float>& samples, uint32_t rate)
{
    std::ofstream file(path, std::ios::binary);
    const auto put = [&file](auto value) { file.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto size = static_cast<uint32_t>(samples.size() * 2);
    file.write("RIFF", 4);
    put(static_cast<uint32_t>(36 + size));
    file.write("WAVEfmt ", 8);
    put(uint32_t{16});
    put(uint16_t{1});
    put(uint16_t{1});
    put(rate);
    put(static_cast<uint32_t>(rate * 2));
    put(uint16_t{2});
    put(uint16_t{16});
    file.write("data", 4);
    put(size);
    for (const float sample : samples)
        put(static_cast<int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767.0f)));
}

int main(int argc, char** argv)
{
    // At the speed of a microphone, for blocks that calculate on a thread of their own
    const bool live = argc > 1 && std::string(argv[1]) == "--live";
    if (live)
    {
        --argc;
        ++argv;
    }
    if (argc < 3)
    {
        std::printf("Usage: voice_render [--live] <in.wav> <out.wav> [<block id> [<property>=<value>]...]...\n");
        return 1;
    }
    std::vector<float> samples;
    uint32_t rate = 0;
    if (!readWav(argv[1], samples, rate))
    {
        std::printf("%s is not a mono 16 bit WAV file\n", argv[1]);
        return 1;
    }

    try
    {
        const auto instance = daq::Instance(".");
        const auto context = instance.getContext();
        const auto time = daq::SignalWithDescriptor(context,
                                                    daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Int64)
                                                        .setTickResolution(daq::Ratio(1, rate)).setRule(daq::LinearDataRule(1, 0))
                                                        .setUnit(daq::Unit("s", -1, "seconds", "time")).build(), nullptr, "time");
        const auto source = daq::SignalWithDescriptor(context, daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Float32).build(), nullptr, "source");
        source.setDomainSignal(time);

        daq::SignalPtr last = source;
        daq::FunctionBlockPtr block;
        for (int i = 3; i < argc; ++i)
        {
            const std::string arg = argv[i];
            const auto equals = arg.find('=');
            if (equals == std::string::npos)
            {
                block = instance.addFunctionBlock(arg);
                block.getInputPorts()[0].connect(last);
                last = block.getSignals()[0];
            }
            else if (block.assigned())
            {
                const auto name = arg.substr(0, equals);
                const auto value = arg.substr(equals + 1);
                if (block.getProperty(name).getValueType() == daq::ctString)
                    block.setPropertyValue(name, value);
                else
                    block.setPropertyValue(name, std::stod(value));
            }
        }

        const auto reader = daq::PacketReader(last);
        std::vector<float> result;
        const size_t blockSize = 128;
        if (live)
            std::this_thread::sleep_for(std::chrono::seconds(6)); // learning a voice
        const auto start = std::chrono::steady_clock::now();
        for (size_t at = 0; at + blockSize <= samples.size(); at += blockSize)
        {
            if (live)
                std::this_thread::sleep_until(start + std::chrono::microseconds(at * 1000000 / rate));
            const auto timePacket = daq::DataPacket(time.getDescriptor(), blockSize, static_cast<daq::Int>(at));
            const auto packet = daq::DataPacketWithDomain(timePacket, source.getDescriptor(), blockSize);
            std::memcpy(packet.getRawData(), &samples[at], blockSize * sizeof(float));
            source.sendPacket(packet);
            for (const auto& received : reader.readAll())
                if (received.getType() == daq::PacketType::Data)
                {
                    const auto data = received.asPtr<daq::IDataPacket>();
                    const auto* values = static_cast<const float*>(data.getData());
                    result.insert(result.end(), values, values + data.getSampleCount());
                }
        }
        writeWav(argv[2], result, rate);
        if (block.assigned() && block.hasProperty("LateCount"))
            std::printf("late %d times\n", static_cast<int>(block.getPropertyValue("LateCount")));
        float peak = 0.0f;
        double energy = 0.0;
        for (const float sample : result)
        {
            peak = std::max(peak, std::fabs(sample));
            energy += sample * sample;
        }
        std::printf("%s: %.1f s, peak %.2f, rms %.3f\n", argv[2], static_cast<double>(result.size()) / rate, peak, std::sqrt(energy / std::max<size_t>(1, result.size())));
    }
    catch (const std::exception& e)
    {
        std::printf("FAILED: %s\n", e.what());
        return 2;
    }
    return 0;
}
