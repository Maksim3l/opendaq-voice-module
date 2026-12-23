// Plain executable: prints every failed check and returns 1 if there was one.
// Arguments name the tests to run, so they can run side by side. Without arguments all run.
#include <filesystem>
#include <fstream>
#include <voice_fb_module/effects.h>
#include <voice_fb_module/speech_finder.h>
#include <voice_fb_module/playback_buffer.h>
#include <opendaq/opendaq.h>
#include <opendaq/module_manager_utils_ptr.h>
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

using namespace daq::modules::voice_fb_module;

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

// Through openDAQ: bypass returns the input, and the time of every packet is kept.
static void testEffectBlocks()
{
    const auto instance = daq::Instance(".");
    const auto context = instance.getContext();
    const auto time = daq::SignalWithDescriptor(context, daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Int64)
                                                             .setTickResolution(daq::Ratio(1, 48000)).setRule(daq::LinearDataRule(1, 0))
                                                             .setUnit(daq::Unit("s", -1, "seconds", "time")).build(), nullptr, "time");
    const auto source = daq::SignalWithDescriptor(context, daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Float32).build(), nullptr, "source");
    source.setDomainSignal(time);

    for (const auto& definition : effectDefinitions())
    {
        const auto block = instance.addFunctionBlock(definition.id);
        block.setPropertyValue("Bypass", true);
        for (const auto& parameter : definition.parameters)
            if (!parameter.isSwitch)
                block.setPropertyValue(parameter.name, parameter.high);
        block.getInputPorts()[0].connect(source);
        const auto reader = daq::PacketReader(block.getSignals()[0]);

        size_t checked = 0;
        size_t changed = 0;
        for (int packetIndex = 0; packetIndex < 200; ++packetIndex)
        {
            if (packetIndex == 100)
                block.setPropertyValue("Bypass", false);
            const daq::Int offset = packetIndex * 128;
            const auto timePacket = daq::DataPacket(time.getDescriptor(), 128, offset);
            const auto packet = daq::DataPacketWithDomain(timePacket, source.getDescriptor(), 128);
            auto* values = static_cast<float*>(packet.getRawData());
            for (int i = 0; i < 128; ++i)
                values[i] = sine(static_cast<size_t>(offset) + i);
            source.sendPacket(packet);

            for (const auto& received : reader.readAll())
            {
                if (received.getType() != daq::PacketType::Data)
                    continue;
                const auto data = received.asPtr<daq::IDataPacket>();
                CHECK(data.getSampleCount() == 128);
                CHECK(static_cast<daq::Int>(data.getDomainPacket().asPtr<daq::IDataPacket>().getOffset()) == offset);
                const bool same = std::memcmp(data.getRawData(), values, 128 * sizeof(float)) == 0;
                if (packetIndex < 100)
                    CHECK(same);
                else if (!same)
                    ++changed;
                ++checked;
            }
        }
        CHECK(checked == 200);
        std::printf("  %s: %zu of 100 packets changed after bypass was switched off\n", definition.id, changed);
        CHECK(changed > 0);
        instance.removeFunctionBlock(block);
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

// Runs an effect in blocks of 128 samples, like the function block does.
static std::vector<float> runEffect(const char* id, const std::vector<float>& input, std::vector<float> values)
{
    for (const auto& definition : effectDefinitions())
        if (std::strcmp(definition.id, id) == 0)
        {
            for (size_t i = values.size(); i < definition.parameters.size(); ++i)
                values.push_back(static_cast<float>(definition.parameters[i].initial));
            const auto effect = definition.create();
            effect->prepare(Rate);
            std::vector<float> output(input.size());
            for (size_t at = 0; at < input.size(); at += 128)
                effect->process(&input[at], &output[at], std::min<size_t>(128, input.size() - at), values);
            return output;
        }
    CHECK(!"unknown effect");
    return {};
}

static std::vector<float> make(double seconds, double (*source)(double))
{
    std::vector<float> samples(static_cast<size_t>(seconds * Rate));
    for (size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(source(i / Rate));
    return samples;
}

static double pureTone(double t) { return 0.3 * std::sin(2.0 * Pi * 200.0 * t); }

// Ten harmonics of 200 Hz, loudest near formant.
static double voiceTone(double t)
{
    double value = 0.0;
    for (int h = 1; h <= 20; ++h)
        value += std::exp(-std::pow((h * 200.0 - 1000.0) / 500.0, 2.0)) * std::sin(2.0 * Pi * 200.0 * h * t) + 0.3 * std::exp(-h / 2.0) * std::sin(2.0 * Pi * 200.0 * h * t);
    return 0.1 * value;
}

static double level(const std::vector<float>& samples, double frequency)
{
    const size_t start = samples.size() / 2;
    double re = 0.0, im = 0.0;
    for (size_t i = start; i < samples.size(); ++i)
    {
        const double window = 0.5 - 0.5 * std::cos(2.0 * Pi * (i - start) / (samples.size() - start));
        re += window * samples[i] * std::cos(2.0 * Pi * frequency * i / Rate);
        im += window * samples[i] * std::sin(2.0 * Pi * frequency * i / Rate);
    }
    return std::sqrt(re * re + im * im) * 4.0 / (samples.size() - start);
}

static double loudness(const std::vector<float>& samples)
{
    double energy = 0.0;
    for (size_t i = samples.size() / 2; i < samples.size(); ++i)
        energy += samples[i] * samples[i];
    return std::sqrt(energy / (samples.size() - samples.size() / 2));
}

// Pitch found by the best repeat, between 70 and 600 Hz.
static double pitchOf(const std::vector<float>& samples, size_t length = 9600)
{
    const size_t start = samples.size() / 2;
    std::vector<double> match(700, 0.0);
    double best = 0.0;
    for (size_t lag = 80; lag < 686; ++lag)
    {
        double product = 0.0, energy = 1e-12, shifted = 1e-12;
        for (size_t i = start; i < start + length; ++i)
        {
            product += samples[i] * samples[i - lag];
            energy += samples[i] * samples[i];
            shifted += samples[i - lag] * samples[i - lag];
        }
        match[lag] = product / std::sqrt(energy * shifted);
        best = std::max(best, match[lag]);
    }
    for (size_t lag = 81; lag < 685; ++lag)
        if (match[lag] > 0.9 * best && match[lag] >= match[lag - 1] && match[lag] >= match[lag + 1])
            return Rate / lag;
    return 0.0;
}

// Average frequency weighted by energy, over the harmonics of pitch.
static double brightness(const std::vector<float>& samples, double pitch)
{
    double weighted = 0.0, total = 1e-12;
    for (double f = pitch; f < 5000.0; f += pitch)
    {
        const double energy = std::pow(level(samples, f), 2.0);
        weighted += f * energy;
        total += energy;
    }
    return weighted / total;
}

static void testSilenceStaysSilent()
{
    const std::vector<float> silence(48000, 0.0f);
    for (const auto& definition : effectDefinitions())
    {
        bool silent = true;
        for (const float sample : runEffect(definition.id, silence, {}))
            silent &= std::fabs(sample) < 1e-6f;
        if (!silent)
            std::printf("  %s\n", definition.id);
        CHECK(silent);
    }
}

static void testPitch()
{
    const auto up = runEffect("VoicePitchShift", make(1.5, pureTone), {12.0f, 0.0f});
    std::printf("  200 Hz tone up 12: %.1f Hz, level at 400 Hz %.3f, at 200 Hz %.3f\n", pitchOf(up), level(up, 400.0), level(up, 200.0));
    CHECK(std::fabs(pitchOf(up) - 400.0) < 6.0);
    CHECK(level(up, 400.0) > 10.0 * level(up, 200.0));

    const auto voice = make(1.5, voiceTone);
    for (const float semitones : {-12.0f, -8.0f, -4.0f, 0.0f, 5.0f, 12.0f})
    {
        const auto shifted = runEffect("VoicePitchShift", voice, {semitones, 1.0f});
        const double wanted = 200.0 * std::pow(2.0, semitones / 12.0);
        const double found = pitchOf(shifted);
        const double bright = brightness(shifted, wanted) / brightness(voice, 200.0);
        std::printf("  voice %+.0f: %.1f Hz, wanted %.1f, formants x%.2f, loudness x%.2f\n", semitones, found, wanted, bright, loudness(shifted) / loudness(voice));
        CHECK(std::fabs(found / wanted - 1.0) < 0.02);
        CHECK(std::fabs(bright - 1.0) < 0.2);
        CHECK(std::fabs(std::log2(loudness(shifted) / loudness(voice))) < 0.75);
    }
}

static void testAutotune()
{
    const auto slide = make(6.0, [](double t)
    {
        const double phase = 2.0 * Pi * 150.0 * t - 150.0 * 0.1225 * (std::cos(2.0 * Pi * t) - 1.0);
        double sum = 0.0;
        for (int k = 1; k <= 12; ++k)
            sum += std::sin(k * phase) / k;
        return 0.2 * sum;
    });
    const auto offNote = [](const std::vector<float>& samples)
    {
        std::vector<double> off;
        for (size_t at = 96000; at + 4800 <= samples.size(); at += 1200)
        {
            const double note = 69.0 + 12.0 * std::log2(pitchOf({samples.begin() + at, samples.begin() + at + 4800}, 2400) / 440.0);
            double nearest = 100.0;
            for (int candidate = 36; candidate < 72; ++candidate)
                for (const int step : {0, 2, 4, 7, 9})
                    if (candidate % 12 == step)
                        nearest = std::min(nearest, std::fabs(note - candidate));
            off.push_back(nearest);
        }
        std::sort(off.begin(), off.end());
        return off[off.size() * 3 / 4];
    };
    const double before = offNote(slide), after = offNote(runEffect("VoiceAutotune", slide, {1.0f, 0.0f, 0.0f}));
    std::printf("  three quarters of the time within %.2f semitones of a note before, %.2f after\n", before, after);
    CHECK(after < 0.3 && after < 0.5 * before);
}

static void testRobot()
{
    // A voice that glides over an octave comes out on one note
    const auto glide = make(4.0, [](double t)
    {
        const double phase = 2.0 * Pi * 120.0 * 4.0 / std::log(2.0) * (std::pow(2.0, t / 4.0) - 1.0);
        double sum = 0.0;
        for (int k = 1; k <= 12; ++k)
            sum += std::sin(k * phase) / k;
        return 0.2 * sum;
    });
    const auto out = runEffect("VoiceRobot", glide, {110.0f, 0.0f});
    double low = 1000.0, high = 0.0;
    for (size_t at = 48000; at + 4800 <= out.size(); at += 4800)
    {
        const double pitch = pitchOf({out.begin() + at, out.begin() + at + 4800}, 2400);
        low = std::min(low, pitch);
        high = std::max(high, pitch);
    }
    std::printf("  120 to 240 Hz comes out between %.0f and %.0f Hz\n", low, high);
    CHECK(low > 105.0 && high < 115.0);
}

static void testHall()
{
    // Half a second of voice, then nothing: the echo goes on, fades, and lasts longer in a larger room
    auto sound = make(4.0, [](double t) { return t < 0.5 ? voiceTone(t) : 0.0; });
    double lasts[2] = {};
    for (const int large : {0, 1})
    {
        const auto out = runEffect("VoiceHall", sound, {large ? 1.0f : 0.1f, 0.4f, 1.0f});
        const auto part = [&](double from) { return loudness({out.begin() + static_cast<size_t>(from * 48000), out.begin() + static_cast<size_t>((from + 0.2) * 48000)}); };
        lasts[large] = part(1.0);
        std::printf("  %s: voice %.3f, echo after 0.5 s %.4f, after 3 s %.4f\n", large ? "stadium" : "small room", part(0.2), part(1.0), part(3.5));
        CHECK(part(3.5) < 0.5 * part(1.0) + 1e-6);
        CHECK(*std::max_element(out.begin(), out.end()) < 1.5f);
    }
    CHECK(lasts[1] > 0.005 && lasts[1] > 3.0 * lasts[0]);
}

static void testBackground()
{
    // Through the block, because that is what loads the recording
    const auto play = [](double seconds, double people, bool speaking)
    {
        const auto instance = daq::Instance(".");
        const auto time = daq::SignalWithDescriptor(instance.getContext(), daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Int64)
                                                    .setTickResolution(daq::Ratio(1, 48000)).setRule(daq::LinearDataRule(1, 0))
                                                    .setUnit(daq::Unit("s", -1, "seconds", "time")).build(), nullptr, "time");
        const auto source = daq::SignalWithDescriptor(instance.getContext(), daq::DataDescriptorBuilder().setSampleType(daq::SampleType::Float32).build(), nullptr, "source");
        source.setDomainSignal(time);
        const auto block = instance.addFunctionBlock("VoiceBackground");
        CHECK(block.getStatusContainer().getStatus("ComponentStatus").getValue() != "Error");
        block.setPropertyValue("People", people);
        block.getInputPorts()[0].connect(source);
        const auto reader = daq::PacketReader(block.getSignals()[0]);
        std::vector<float> all;
        for (size_t at = 0; at < static_cast<size_t>(seconds * 48000); at += 480)
        {
            const auto packet = daq::DataPacketWithDomain(daq::DataPacket(time.getDescriptor(), 480, static_cast<daq::Int>(at)), source.getDescriptor(), 480);
            auto* samples = static_cast<float*>(packet.getRawData());
            for (size_t i = 0; i < 480; ++i)
                samples[i] = speaking ? 0.3f * static_cast<float>(voiceTone((at + i) / Rate)) : 0.0f;
            source.sendPacket(packet);
            for (const auto& received : reader.readAll())
                if (received.getType() == daq::PacketType::Data)
                {
                    const auto data = received.asPtr<daq::IDataPacket>();
                    const auto* values = static_cast<const float*>(data.getData());
                    for (size_t i = 0; i < data.getSampleCount(); ++i)
                        all.push_back(values[i] - (speaking ? samples[i] : 0.0f));
                }
        }
        return all;
    };
    const auto few = play(6.0, 5.0, false), many = play(6.0, 60.0, false), behind = play(6.0, 60.0, true), looped = play(6.0, 0.0, false);
    std::printf("  5 people %.3f, 60 people %.3f, behind a voice %.3f, as it is %.3f\n", loudness(few), loudness(many), loudness(behind), loudness(looped));
    CHECK(loudness(few) > 0.015 && loudness(few) < 0.1);
    CHECK(loudness(many) > 0.015 && loudness(many) < 0.1);
    CHECK(loudness(looped) > 0.015 && loudness(looped) < 0.1);
    CHECK(loudness(behind) < 0.6 * loudness(many));
}

static void testKeyboard()
{
    // Key presses: a click, then a body that rings for a moment, about eight a second
    std::vector<float> keys(10 * 16000), voice(10 * 16000);
    uint32_t state = 7;
    const auto random = [&] { state = state * 1664525u + 1013904223u; return static_cast<float>(state >> 8) / 16777216.0f; };
    for (size_t at = 800; at + 3200 < keys.size(); at += 1000 + static_cast<size_t>(2000 * random()))
    {
        const float body = 150.0f + 500.0f * random(), size = 0.05f + 0.15f * random();
        for (size_t i = 0; i < 1600; ++i)
        {
            const float t = i / 16000.0f;
            keys[at + i] += size * ((random() * 2.0f - 1.0f) * std::exp(-t / 0.004f) + 0.7f * std::sin(6.2831853f * body * t) * std::exp(-t / 0.015f));
        }
    }
    // Words of 0.4 s with 1.1 s between them
    const auto speaking = [](size_t i) { return i % 24000 >= 8000 && i % 24000 < 14400; };
    for (size_t i = 0; i < voice.size(); ++i)
        voice[i] = speaking(i) ? 0.15f * static_cast<float>(voiceTone(i / 16000.0)) : 0.0f;

    SpeechFinder finder;
    const auto share = [&](const std::vector<float>& sound, bool during)
    {
        std::vector<char> found(sound.size());
        for (const auto& [start, end] : finder.find(sound.data(), sound.size(), 0.1f))
            std::fill(found.begin() + start, found.begin() + end, 1);
        size_t all = 0, hits = 0;
        for (size_t i = 0; i < sound.size(); ++i)
            if (speaking(i) == during)
            {
                ++all;
                hits += found[i];
            }
        return static_cast<double>(hits) / all;
    };
    auto both = voice;
    for (size_t i = 0; i < both.size(); ++i)
        both[i] += keys[i];
    std::printf("  taken for speech: %.0f%% of typing, %.0f%% of words, %.0f%% of words while typing\n", 100 * share(keys, false), 100 * share(voice, true), 100 * share(both, true));
    CHECK(share(keys, false) < 0.02 && share(keys, true) < 0.02);
    CHECK(share(voice, true) > 0.99);
    CHECK(share(both, true) > 0.95);
}

static void testLift()
{
    const auto held = make(1.5, voiceTone);
    for (const float lift : {-4.0f, 0.0f, 4.0f})
    {
        const auto out = runEffect("VoicePitchShift", held, {0.0f, 1.0f, 1.0f, 1.0f, lift});
        const double start = pitchOf({out.begin() + 2400, out.begin() + 7200}, 2400), end = pitchOf(out);
        std::printf("  lift %+.0f: %.0f Hz at the start, %.0f Hz held\n", lift, start, end);
        CHECK(std::fabs(12.0 * std::log2(end / 200.0) - lift) < 0.3);
        CHECK(std::fabs(12.0 * std::log2(start / 200.0)) < 0.8);
    }
}

// One output feeds the speaker and a WAV file at the same time
static void testRecording()
{
    using namespace daq;
    using namespace std::chrono_literals;
    const auto path = (std::filesystem::temp_directory_path() / "voice fb recording test.wav").u8string();
    const auto instance = Instance();
    const auto mic = instance.addFunctionBlock("VoiceMicInput");
    const auto radio = instance.addFunctionBlock("VoiceOldRadio");
    const auto speaker = instance.addFunctionBlock("VoiceSpeakerOutput");
    const auto writer = instance.addFunctionBlock("AudioDeviceModuleWavWriter");
    radio.getInputPorts()[0].connect(mic.getSignals()[0]);
    speaker.getInputPorts()[0].connect(radio.getSignals()[0]);
    writer.getInputPorts()[0].connect(radio.getSignals()[0]);
    writer.setPropertyValue("FileName", path);
    std::this_thread::sleep_for(300ms);
    const auto recorder = writer.asPtr<IRecorder>();
    recorder.startRecording();
    CHECK(recorder.getIsRecording());
    std::this_thread::sleep_for(2s);
    recorder.stopRecording();
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path));
    std::printf("  2 s recorded: %.2f s in the file, speaker %s\n", size / 4.0 / 48000.0, speaker.getStatusContainer().getStatus("ComponentStatus").getValue().toStdString().c_str());
    CHECK(std::fabs(size / 4.0 / 48000.0 - 2.0) < 0.3);
    CHECK(speaker.getStatusContainer().getStatus("ComponentStatus").getValue() == "Ok");
    std::filesystem::remove(std::filesystem::u8path(path));
}

// A voice that slides up and down by 2 semitones around 150 Hz
static void testMelody()
{
    const auto voice = [](double t)
    {
        const double phase = 2.0 * Pi * 150.0 * t - 150.0 * 0.1225 / 1.0 * (std::cos(2.0 * Pi * t) - 1.0);
        double sum = 0.0;
        for (int k = 1; k <= 12; ++k)
            sum += std::sin(k * phase) / k;
        return 0.2 * sum;
    };
    const auto range = [](const std::vector<float>& samples)
    {
        std::vector<double> found;
        for (size_t at = 96000; at + 4800 <= samples.size(); at += 1200)
            found.push_back(pitchOf({samples.begin() + at, samples.begin() + at + 4800}, 2400));
        std::sort(found.begin(), found.end());
        return 12.0 * std::log2(found[found.size() * 9 / 10] / found[found.size() / 10]);
    };
    const auto input = make(6.0, voice);
    const double plain = range(input);
    for (const float melody : {0.0f, 1.0f, 2.0f})
    {
        const double got = range(runEffect("VoicePitchShift", input, {0.0f, 1.0f, 1.0f, melody}));
        std::printf("  melody %.0f: moves over %.1f semitones, input %.1f\n", melody, got, plain);
        CHECK(std::fabs(got - melody * plain) < 0.25 * plain + 0.2);
    }
}

static void testFormant()
{
    const auto voice = make(1.5, voiceTone);
    const auto both = runEffect("VoicePitchShift", voice, {-7.0f, 1.0f, 1.17f});
    const double lowered = 200.0 * std::pow(2.0, -7.0 / 12.0);
    CHECK(std::fabs(pitchOf(both) / lowered - 1.0) < 0.02);
    CHECK(std::fabs(brightness(both, lowered) / brightness(voice, 200.0) * 1.17 - 1.0) < 0.15);
    for (const float size : {0.8f, 1.0f, 1.2f, 1.4f})
    {
        const auto shifted = runEffect("VoiceFormantShift", voice, {size});
        const double bright = brightness(shifted, 200.0) / brightness(voice, 200.0);
        std::printf("  size %.1f: %.1f Hz, formants x%.2f\n", size, pitchOf(shifted), bright);
        CHECK(std::fabs(pitchOf(shifted) - 200.0) < 4.0);
        CHECK(std::fabs(bright * size - 1.0) < 0.15);
    }
}

static void testGate()
{
    const auto quiet = make(1.0, [](double t) { return 0.002 * std::sin(2.0 * Pi * 200.0 * t); });
    const auto loud = make(1.0, pureTone);
    CHECK(loudness(runEffect("VoiceNoiseGate", quiet, {})) < 0.01 * loudness(quiet));
    CHECK(std::fabs(loudness(runEffect("VoiceNoiseGate", loud, {})) / loudness(loud) - 1.0) < 0.01);
}

static void testRadio()
{
    const auto play = [](double amplitude)
    {
        // All three at once: the block levels the voice, so a tone alone would just be turned up.
        std::vector<float> tones(48000);
        for (size_t i = 0; i < tones.size(); ++i)
            for (const double frequency : {60.0, 1000.0, 9000.0})
                tones[i] += static_cast<float>(amplitude * std::sin(2.0 * Pi * frequency * i / Rate));
        const auto out = runEffect("VoiceOldRadio", tones, {});
        CHECK(*std::max_element(out.begin(), out.end()) < 1.0f);
        return out;
    };
    const auto out = play(0.1);
    const double middle = level(out, 1000.0), low = level(out, 60.0), high = level(out, 9000.0), quiet = level(play(0.01), 1000.0);
    std::printf("  60 Hz x%.4f, 9 kHz x%.4f of 1 kHz; 20 dB quieter in, %.1f dB quieter out\n", low / middle, high / middle, 20.0 * std::log10(middle / quiet));
    CHECK(low < 0.05 * middle);
    CHECK(high < 0.05 * middle);
    CHECK(middle / quiet < 6.0);

    // Speech with pauses over a noise floor: the pauses must not come closer to the speech.
    std::vector<float> talk(4 * 48000);
    uint32_t state = 1;
    const auto speaking = [](size_t i) { return i / 24000 % 2 == 0; };
    for (size_t i = 0; i < talk.size(); ++i)
    {
        state = state * 1664525u + 1013904223u;
        talk[i] = 0.003f * static_cast<float>(static_cast<int32_t>(state)) / 2147483648.0f + (speaking(i) ? 0.15f * static_cast<float>(voiceTone(i / Rate)) : 0.0f);
    }
    const auto gap = [&](const std::vector<float>& samples)
    {
        double loud = 0.0, still = 0.0;
        for (size_t i = 96000; i < samples.size(); ++i)
            if (i % 24000 > 12000)
                (speaking(i) ? loud : still) += samples[i] * samples[i];
        return 10.0 * std::log10(loud / still);
    };
    const double before = gap(talk), after = gap(runEffect("VoiceOldRadio", talk, {}));
    std::printf("  pauses %.0f dB under speech before, %.0f dB after\n", before, after);
    CHECK(after >= before);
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

// 1 s of 1 kHz in the left channel of a 44100 Hz stereo file, so half as loud in mono
static std::string writeWav(const std::string& name)
{
    const auto path = (std::filesystem::temp_directory_path() / std::filesystem::u8path(name)).u8string();
    std::ofstream file(std::filesystem::u8path(path), std::ios::binary);
    const auto put = [&](auto value) { file.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const uint32_t frames = 44100;
    file << "RIFF"; put(uint32_t(36 + frames * 4)); file << "WAVEfmt "; put(uint32_t(16)); put(uint16_t(1)); put(uint16_t(2));
    put(uint32_t(44100)); put(uint32_t(44100 * 4)); put(uint16_t(4)); put(uint16_t(16)); file << "data"; put(uint32_t(frames * 4));
    for (uint32_t i = 0; i < frames; ++i)
    {
        put(int16_t(16000.0 * std::sin(2.0 * Pi * 1000.0 * i / 44100.0)));
        put(int16_t(0));
    }
    return std::string(path.begin(), path.end());
}

static void testFileInput()
{
    using namespace daq;
    using namespace std::chrono_literals;
    const std::string path = writeWav("voice fb \xC4\x8D test.wav");
    const auto instance = Instance();
    const auto file = instance.addFunctionBlock("VoiceFileInput");
    const auto status = [&] { return file.getStatusContainer().getStatus("ComponentStatus").getValue().toStdString(); };
    const auto reader = StreamReaderBuilder().setSignal(file.getSignals()[0]).setValueReadType(SampleType::Float32).setDomainReadType(SampleType::Int64).setSkipEvents(true).build();
    const auto collect = [&](std::chrono::milliseconds time)
    {
        std::vector<float> all, block(4800);
        for (const auto end = std::chrono::steady_clock::now() + time; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(5ms))
        {
            SizeT count = block.size();
            reader.read(block.data(), &count);
            all.insert(all.end(), block.begin(), block.begin() + count);
        }
        return all;
    };
    CHECK(status() == "Warning");

    // Loops, at the speed and pitch of the file
    file.setPropertyValue("File", "\"" + path + "\"");
    CHECK(status() == "Ok");
    CHECK(std::fabs(static_cast<double>(file.getPropertyValue("Length")) - 1.0) < 0.01);
    collect(50ms);
    const auto sound = collect(2500ms);
    std::printf("  %zu samples in 2.5 s, 1 kHz %.4f, all %.4f\n", sound.size(), level(sound, 1000.0), loudness(sound));
    CHECK(std::fabs(sound.size() / 120000.0 - 1.0) < 0.02);
    CHECK(std::fabs(loudness(sound) / (16000.0 / 32768.0 / 2.0 / std::sqrt(2.0)) - 1.0) < 0.03);
    CHECK(level(sound, 1000.0) > 20.0 * level(sound, 1500.0));

    file.setPropertyValue("Play", false);
    collect(50ms);
    const auto paused = collect(200ms);
    CHECK(paused.size() > 7000 && loudness(paused) == 0.0);

    // Without Loop it stops at the end, and switching Play off and on starts it over
    file.setPropertyValue("Loop", false);
    file.setPropertyValue("Play", true);
    collect(1200ms);
    CHECK(loudness(collect(100ms)) == 0.0);
    file.setPropertyValue("Play", false);
    file.setPropertyValue("Play", true);
    collect(20ms);
    CHECK(loudness(collect(100ms)) > 0.1);

    file.setPropertyValue("File", "missing.wav");
    CHECK(status() == "Error");
    std::printf("  refused: %s\n", file.getStatusContainer().getStatusMessage("ComponentStatus").toStdString().c_str());
    instance.removeFunctionBlock(file);
    std::filesystem::remove(std::filesystem::u8path(path));
}

// Whole numbers come out as the same sound as decimals
static void testWholeNumbers()
{
    using namespace daq;
    const auto instance = Instance();
    const auto context = instance.getContext();
    const auto time = SignalWithDescriptor(context, DataDescriptorBuilder().setSampleType(SampleType::Int64).setTickResolution(Ratio(1, 48000))
                                                        .setRule(LinearDataRule(1, 0)).setUnit(Unit("s", -1, "seconds", "time")).build(), nullptr, "time");
    for (const auto type : {SampleType::Int16, SampleType::Int32})
    {
        const auto source = SignalWithDescriptor(context, DataDescriptorBuilder().setSampleType(type).build(), nullptr, "source");
        source.setDomainSignal(time);
        const auto block = instance.addFunctionBlock("VoiceNoiseGate");
        block.setPropertyValue("Bypass", true);
        block.getInputPorts()[0].connect(source);
        const auto reader = PacketReader(block.getSignals()[0]);
        const auto packet = DataPacketWithDomain(DataPacket(time.getDescriptor(), 4, 0), source.getDescriptor(), 4);
        const double wanted[] = {0.0, 0.5, -0.5, -1.0};
        for (int i = 0; i < 4; ++i)
            if (type == SampleType::Int16)
                static_cast<int16_t*>(packet.getRawData())[i] = static_cast<int16_t>(wanted[i] * 32768.0);
            else
                static_cast<int32_t*>(packet.getRawData())[i] = static_cast<int32_t>(wanted[i] * 2147483648.0);
        source.sendPacket(packet);
        int checked = 0;
        for (const auto& received : reader.readAll())
            if (received.getType() == PacketType::Data)
                for (int i = 0; i < 4; ++i, ++checked)
                    CHECK(static_cast<const float*>(received.asPtr<IDataPacket>().getData())[i] == static_cast<float>(wanted[i]));
        CHECK(checked == 4);
        instance.removeFunctionBlock(block);
    }
}

static void testAiVoice()
{
    using namespace daq;
    using namespace std::chrono_literals;
    const std::string path = writeWav("voice fb ai test.wav");
    const auto instance = Instance();
    const auto file = instance.addFunctionBlock("VoiceFileInput");
    const auto ai = instance.addFunctionBlock("VoiceAiVoice");
    const auto status = [&] { return ai.getStatusContainer().getStatus("ComponentStatus").getValue().toStdString(); };
    const auto message = [&] { return ai.getStatusContainer().getStatusMessage("ComponentStatus").toStdString(); };
    const auto waitFor = [&](const std::string& wanted)
    {
        for (const auto end = std::chrono::steady_clock::now() + 20s; status() != wanted && std::chrono::steady_clock::now() < end;)
            std::this_thread::sleep_for(20ms);
        return status() == wanted;
    };
    // Nothing to play is no mistake of the blocks after it, and they start once there is something
    const auto gate = instance.addFunctionBlock("VoiceNoiseGate");
    const auto gateStatus = [&] { return gate.getStatusContainer().getStatus("ComponentStatus").getValue().toStdString(); };
    auto wavReader = instance.addFunctionBlock("AudioDeviceModuleWavReader");
    gate.getInputPorts()[0].connect(wavReader.getSignals()[0]);
    ai.getInputPorts()[0].connect(gate.getSignals()[0]);
    std::this_thread::sleep_for(50ms);
    CHECK(gateStatus() == "Warning" && message().find("Waiting for sound") != std::string::npos);
    wavReader.setPropertyValue("FilePath", path);
    std::this_thread::sleep_for(50ms);
    CHECK(gateStatus() == "Ok" && message().find("Waiting for sound") == std::string::npos);
    instance.removeFunctionBlock(gate);
    instance.removeFunctionBlock(wavReader);
    wavReader = nullptr; // it keeps the file open
    file.setPropertyValue("File", path);
    ai.getInputPorts()[0].connect(file.getSignals()[0]);
    const auto reader = StreamReaderBuilder().setSignal(ai.getSignals()[0]).setValueReadType(SampleType::Float32).setDomainReadType(SampleType::Int64).setSkipEvents(true).build();
    const auto collect = [&](std::chrono::milliseconds time)
    {
        std::vector<float> all, block(4800);
        for (const auto end = std::chrono::steady_clock::now() + time; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(5ms))
        {
            SizeT count = block.size();
            reader.read(block.data(), &count);
            all.insert(all.end(), block.begin(), block.begin() + count);
        }
        return all;
    };

    // Without a voice the sound passes, and says what is needed
    CHECK(status() == "Warning");
    collect(100ms);
    const auto same = collect(500ms);
    CHECK(std::fabs(loudness(same) / (16000.0 / 32768.0 / 2.0 / std::sqrt(2.0)) - 1.0) < 0.05);

    ai.setPropertyValue("VoiceFile", "missing.wav");
    CHECK(waitFor("Error"));
    std::printf("  missing: %s\n", message().c_str());
    ai.setPropertyValue("VoiceFile", path);
    std::this_thread::sleep_for(300ms);
    CHECK(waitFor("Error") && message().find("too short") != std::string::npos);
    std::printf("  one second: %s\n", message().c_str());
    collect(100ms);
    CHECK(loudness(collect(300ms)) > 0.1);

    // The model itself, with a voice given in VOICE_FB_TEST_VOICE. It is not in the repository.
    if (const char* voice = std::getenv("VOICE_FB_TEST_VOICE"))
    {
        ai.setPropertyValue("VoiceFile", voice);
        file.setPropertyValue("File", voice);
        CHECK(waitFor("Ok"));
        collect(1500ms);
        const auto sound = collect(8s);
        std::printf("  %zu samples in 8 s, all %.4f, late %d\n", sound.size(), loudness(sound), static_cast<int>(ai.getPropertyValue("LateCount")));
        CHECK(std::fabs(sound.size() / 384000.0 - 1.0) < 0.02);
        CHECK(loudness(sound) > 0.01);
        CHECK(static_cast<int>(ai.getPropertyValue("LateCount")) == 0);

        // The small model, and back
        for (const int model : {0, 1})
        {
            ai.setPropertyValue("Model", model);
            std::this_thread::sleep_for(100ms);
            CHECK(waitFor("Ok"));
            collect(1500ms);
            CHECK(loudness(collect(3s)) > 0.01);
            std::printf("  %s: delay %.0f ms, late %d\n", model ? "human" : "quick", static_cast<double>(ai.getPropertyValue("Delay")), static_cast<int>(ai.getPropertyValue("LateCount")));
            CHECK(static_cast<int>(ai.getPropertyValue("LateCount")) == 0);
        }

        // A wrong input is reported, and forgotten when it is right again
        const auto device = instance.addDevice("daqref://device0");
        ai.getInputPorts()[0].connect(device.getSignalsRecursive()[0]);
        CHECK(waitFor("Error"));
        ai.getInputPorts()[0].connect(file.getSignals()[0]);
        CHECK(waitFor("Ok"));
        // Removed while it learns
        ai.setPropertyValue("VoiceFile", voice);
        std::this_thread::sleep_for(50ms);
    }
    else
        std::printf("  VOICE_FB_TEST_VOICE is not set, the model was not tested\n");
    instance.removeFunctionBlock(ai);
    instance.removeFunctionBlock(file);
    std::filesystem::remove(std::filesystem::u8path(path));
}

// An app shows how a block looks without adding it. That must not open the microphone.
static void testMicOutsideGraph()
{
    const auto instance = daq::Instance(".");
    const auto modules = instance.getContext().getModuleManager().asPtr<daq::IModuleManagerUtils>();
    const daq::FunctionBlockPtr alone = modules.createFunctionBlock("VoiceMicInput", nullptr, nullptr, "alone");
    CHECK(static_cast<daq::Int>(alone.getPropertyValue("PeriodFrames")) == 0);
    CHECK(alone.getSignals()[0].getDescriptor().assigned());
    alone.remove();
    const auto added = instance.addFunctionBlock("VoiceMicInput");
    CHECK(static_cast<daq::Int>(added.getPropertyValue("PeriodFrames")) > 0);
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
        {"silence", testSilenceStaysSilent}, {"pitch", testPitch},
        {"formant", testFormant},              {"gate", testGate},
        {"radio", testRadio},                  {"blocks", testEffectBlocks},
        {"file", testFileInput},              {"ai", testAiVoice},
        {"numbers", testWholeNumbers},
        {"melody", testMelody},
        {"recording", testRecording},
        {"autotune", testAutotune},
        {"lift", testLift},
        {"robot", testRobot},
        {"hall", testHall},
        {"background", testBackground},
        {"keyboard", testKeyboard},
        {"preview", testMicOutsideGraph},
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
