// Plain executable: prints every failed check and returns 1 if there was one.
// Arguments name the tests to run, so they can run side by side. Without arguments all run.
#include <voice_fb_module/playback_buffer.h>
#include <opendaq/opendaq.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <limits>
#include <thread>
#include <vector>

using daq::modules::voice_fb_module::PlaybackBuffer;

static int failures = 0;

#define CHECK(condition)                                                    \
    do                                                                      \
    {                                                                       \
        if (!(condition))                                                   \
        {                                                                   \
            std::printf("FAILED %s:%d  %s\n", __func__, __LINE__, #condition); \
            ++failures;                                                     \
        }                                                                   \
    } while (false)

static constexpr double Rate = 48000.0;
static constexpr double Pi = 3.14159265358979323846;

struct Simulation
{
    PlaybackBuffer buffer{Rate};
    std::vector<float> played;
    double clock = 0.0;
    double lowestFill = 1e9;
    double highestFill = 0.0;

    // The writer's clock runs at speed times the reader's.
    template <typename Source>
    void run(double seconds, size_t writeBlock, size_t readBlock, double speed, Source source, bool keep = true)
    {
        const double begin = clock;
        double nextWrite = 0.0;
        size_t written = 0;
        std::vector<float> in(writeBlock);
        std::vector<float> out(readBlock);
        for (double now = 0.0; now < seconds; now += readBlock / Rate)
        {
            while (nextWrite <= now)
            {
                for (auto& sample : in)
                    sample = source(written++);
                buffer.write(in.data(), in.size(), begin + nextWrite);
                nextWrite += writeBlock / (Rate * speed);
            }
            buffer.read(out.data(), out.size(), begin + now);
            clock = begin + now;
            if (now > 1.0)
            {
                lowestFill = std::min(lowestFill, buffer.averageFill());
                highestFill = std::max(highestFill, buffer.averageFill());
            }
            if (keep)
                played.insert(played.end(), out.begin(), out.end());
        }
    }
};

static float sine(size_t index)
{
    return 0.3f * static_cast<float>(std::sin(2.0 * Pi * 200.0 * index / Rate));
}

static void testStartsSilent()
{
    Simulation simulation;
    simulation.run(1.0, 480, 480, 1.0, sine);
    for (const float sample : simulation.played)
        if (sample != 0.0f)
        {
            CHECK(!"the gain is zero until it is set");
            return;
        }
}

static void testPlaysTone()
{
    Simulation simulation;
    simulation.buffer.setGain(1.0f);
    simulation.run(2.0, 480, 128, 1.0, sine);
    CHECK(simulation.buffer.underruns() == 0);

    double energy = 0.0;
    double largestStep = 0.0;
    const size_t start = static_cast<size_t>(Rate);
    for (size_t i = start; i < simulation.played.size(); ++i)
    {
        energy += simulation.played[i] * simulation.played[i];
        largestStep = std::max(largestStep, std::fabs(static_cast<double>(simulation.played[i]) - simulation.played[i - 1]));
    }
    const double rms = std::sqrt(energy / (simulation.played.size() - start));
    CHECK(std::fabs(rms - 0.3 / std::sqrt(2.0)) < 0.005);
    CHECK(largestStep < 1.1 * 0.3 * 2.0 * Pi * 200.0 / Rate);
}

static void testLimiter()
{
    for (const float level : {10.0f, 1e30f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
    {
        Simulation simulation;
        simulation.buffer.setGain(1.0f);
        simulation.run(0.5, 128, 128, 1.0, [level](size_t i) { return i % 7 == 0 ? level : -0.9f; });
        bool safe = true;
        for (const float sample : simulation.played)
            safe &= std::fabs(sample) <= PlaybackBuffer::Ceiling;
        CHECK(safe);
    }
}

static void testClockDrift()
{
    struct Case
    {
        double speed;
        size_t writeBlock;
        size_t readBlock;
        std::future<Simulation*> result;
    };
    std::vector<Case> cases;
    for (const double speed : {0.9997, 1.0, 1.0003})
        for (const auto& [writeBlock, readBlock] : {std::pair<size_t, size_t>{480, 480}, {480, 128}, {128, 128}, {441, 480}})
            cases.push_back({speed, writeBlock, readBlock, {}});

    // Simulated time, so running the cases in parallel does not change the results.
    for (auto& entry : cases)
        entry.result = std::async(std::launch::async,
                                  [speed = entry.speed, writeBlock = entry.writeBlock, readBlock = entry.readBlock]
                                  {
                                      auto* simulation = new Simulation;
                                      simulation->buffer.setMargin(96);
                                      simulation->run(600.0, writeBlock, readBlock, speed, sine, false);
                                      return simulation;
                                  });
    for (auto& entry : cases)
    {
        const std::unique_ptr<Simulation> simulation(entry.result.get());
        const auto target = static_cast<double>(simulation->buffer.targetFill());
        std::printf("  drift %+.0f ppm, blocks %zu/%zu: fill %.0f to %.0f, target %.0f, underruns %llu\n", (entry.speed - 1.0) * 1e6,
                    entry.writeBlock, entry.readBlock, simulation->lowestFill, simulation->highestFill, target,
                    static_cast<unsigned long long>(simulation->buffer.underruns()));
        CHECK(simulation->buffer.underruns() == 0);
        CHECK(std::fabs(simulation->buffer.averageFill() - target) < 0.25 * entry.writeBlock + 16);
    }
}

static void testUnderrunRecovers()
{
    Simulation simulation;
    simulation.buffer.setGain(1.0f);
    simulation.run(1.0, 480, 480, 1.0, sine);
    std::vector<float> out(480);
    for (int i = 0; i < 20; ++i)
        simulation.buffer.read(out.data(), out.size(), simulation.clock += 0.01);
    CHECK(simulation.buffer.underruns() == 1);
    CHECK(out.back() == 0.0f);

    simulation.played.clear();
    simulation.run(1.0, 480, 480, 1.0, sine);
    CHECK(simulation.buffer.underruns() == 1);
    CHECK(std::fabs(simulation.played[24000] - simulation.played[24060]) > 0.0f);
}

// Uses miniaudio's null backend, so no sound device is opened.
static void testChainInOpenDaq()
{
    using namespace std::chrono_literals;
    const auto instance = daq::Instance(".");
    auto mic = instance.addFunctionBlock("VoiceMicInput");
    auto speaker = instance.addFunctionBlock("VoiceSpeakerOutput");
    CHECK(static_cast<bool>(speaker.getPropertyValue("Mute")));

    // The null backend runs on a coarse timer and delivers in bursts, unlike a sound card.
    speaker.setPropertyValue("SafetyMargin", 50.0);
    speaker.getInputPorts()[0].connect(mic.getSignals()[0]);
    std::this_thread::sleep_for(1s);
    std::printf("  mic: %s\n  speaker: %s\n", mic.getStatusContainer().getStatusMessage("ComponentStatus").toStdString().c_str(),
                speaker.getStatusContainer().getStatusMessage("ComponentStatus").toStdString().c_str());
    CHECK(static_cast<double>(speaker.getPropertyValue("BufferFill")) > 0.0);
    CHECK(static_cast<double>(speaker.getPropertyValue("EstimatedDelay")) > 0.0);
    CHECK(mic.getSignals()[0].getLastValue().assigned());

    // Restarting and removing blocks while audio runs must neither hang nor crash.
    for (int i = 0; i < 5; ++i)
    {
        mic.setPropertyValue("SampleRate", 44100);
        speaker.setPropertyValue("ExclusiveMode", i % 2 == 0);
        std::this_thread::sleep_for(50ms);
        mic.setPropertyValue("SampleRate", 48000);
        speaker.getInputPorts()[0].disconnect();
        speaker.getInputPorts()[0].connect(mic.getSignals()[0]);
        std::this_thread::sleep_for(50ms);
    }
    std::this_thread::sleep_for(1s);
    std::printf("  after restarts: fill %.1f ms, underruns %.0f\n", static_cast<double>(speaker.getPropertyValue("BufferFill")),
                static_cast<double>(speaker.getPropertyValue("UnderrunCount")));
    CHECK(static_cast<double>(speaker.getPropertyValue("BufferFill")) > 0.0);
    CHECK(static_cast<double>(speaker.getPropertyValue("UnderrunCount")) == 0.0);
    instance.removeFunctionBlock(mic);

    // A Float64 signal is refused with a reason.
    const auto device = instance.addDevice("daqref://device0");
    speaker.getInputPorts()[0].connect(device.getSignalsRecursive()[0]);
    std::this_thread::sleep_for(100ms);
    CHECK(speaker.getStatusContainer().getStatus("ComponentStatus").getValue() == "Error");
    std::printf("  refused: %s\n", speaker.getStatusContainer().getStatusMessage("ComponentStatus").toStdString().c_str());
    instance.removeFunctionBlock(speaker);
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    _putenv_s("VOICE_FB_BACKEND", "null");
#else
    setenv("VOICE_FB_BACKEND", "null", 1);
#endif
    const std::pair<const char*, void (*)()> tests[] = {
        {"silent", testStartsSilent},   {"tone", testPlaysTone},
        {"limiter", testLimiter},              {"drift", testClockDrift},
        {"underrun", testUnderrunRecovers}, {"chain", testChainInOpenDaq},
    };
    for (const auto& [name, test] : tests)
    {
        const bool chosen = argc < 2 || std::any_of(argv + 1, argv + argc, [n = name](const char* arg) { return std::strcmp(arg, n) == 0; });
        if (!chosen)
            continue;
        std::printf("%s\n", name);
        try
        {
            test();
        }
        catch (const std::exception& e)
        {
            std::printf("FAILED with exception: %s\n", e.what());
            ++failures;
        }
    }
    std::printf(failures == 0 ? "all passed\n" : "%d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
