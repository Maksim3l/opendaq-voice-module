#include <voice_fb_module/human_voice.h>
#include <voice_fb_module/speech_finder.h>
#include "onnx_runtime.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr double Pi = 3.14159265358979323846;
// One window of sound: what was before, the part that is spoken, the overlap with the next part, and a look ahead
static constexpr int Window = 7680, Before = 1920, Part = 3840, Overlap = 320;
// Around the window, to see whether a sound at its edges belongs to speech
static constexpr int Past = 3200, Future = 1920;
static constexpr int RecordingLength = 8 * 16000;
static constexpr int LevelLength = 4 * 16000;
static constexpr float Silence = 1e-4f;

// Power of the frequencies of one frame. The frame may be shorter than the transform, zeros follow it.
class Spectrum
{
public:
    Spectrum(int transform, int length, int bins)
        : length(length)
        , bins(bins)
        , cosine(static_cast<size_t>(length) * bins)
        , sine(cosine.size())
    {
        for (int f = 0; f < bins; ++f)
            for (int i = 0; i < length; ++i)
            {
                const double angle = 2.0 * Pi * ((static_cast<int64_t>(f) * i) % transform) / transform;
                cosine[f * length + i] = static_cast<float>(std::cos(angle));
                sine[f * length + i] = static_cast<float>(std::sin(angle));
            }
    }

    void power(const float* frame, float* result) const
    {
        for (int f = 0; f < bins; ++f)
        {
            const float* c = &cosine[f * length];
            const float* s = &sine[f * length];
            std::array<float, 8> real{}, imaginary{};
            for (int i = 0; i + 8 <= length; i += 8)
                for (int k = 0; k < 8; ++k)
                {
                    real[k] += frame[i + k] * c[i + k];
                    imaginary[k] += frame[i + k] * s[i + k];
                }
            float re = 0.0f, im = 0.0f;
            for (int k = 0; k < 8; ++k)
            {
                re += real[k];
                im += imaginary[k];
            }
            result[f] = re * re + im * im;
        }
    }

private:
    int length, bins;
    std::vector<float> cosine, sine;
};

static std::vector<float> readNumbers(const std::filesystem::path& path, size_t count)
{
    std::vector<float> numbers(count);
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(numbers.data()), static_cast<std::streamsize>(count * sizeof(float)));
    if (!file)
        throw std::runtime_error("The AI model is not downloaded yet. Run \"Download AI voices\" next to the app, or download_models.ps1 of the voice module");
    return numbers;
}

// Everything that is the same for every voice. Loaded once and never freed: it takes seconds to load,
// and freeing it while the program closes is not safe.
struct HumanModel
{
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "human voice"};
    std::unique_ptr<Ort::Session> words, encoder, converter, decoder, speaker;
    std::vector<float> whisperMel, whisperWindow, frameMel, frameWindow, speakerMel, speakerWindow;
    Spectrum whisperSpectrum{400, 400, 201}, frameSpectrum{1024, 640, 513}, speakerSpectrum{512, 400, 256};

    HumanModel()
    {
        const auto assets = HumanVoice::folder() / "assets";
        whisperMel = readNumbers(assets / "whisper_mel_fb.bin", 201 * 128);
        whisperWindow = readNumbers(assets / "hann400.bin", 400);
        frameMel = readNumbers(assets / "frame_mel_fb.bin", 513 * 128);
        frameWindow = readNumbers(assets / "hann640.bin", 640);
        speakerMel = readNumbers(assets / "kaldi_mel_fb.bin", 80 * 256);
        speakerWindow = readNumbers(assets / "povey400.bin", 400);

        const auto open = [this](const char* name, int threads)
        {
            return std::async(std::launch::async, [this, name, threads]
            {
                const auto path = HumanVoice::folder() / name;
                if (!std::filesystem::exists(path))
                    throw std::runtime_error("The AI model is not downloaded yet. Run \"Download AI voices\" next to the app, or download_models.ps1 of the voice module");
                Ort::SessionOptions options;
                options.SetIntraOpNumThreads(threads);
                options.SetInterOpNumThreads(1);
                options.AddConfigEntry("session.intra_op.allow_spinning", "0");
                return std::make_unique<Ort::Session>(env, path.c_str(), options);
            });
        };
        auto a = open("semantic_tokenizer_480.onnx", 3), b = open("sac_encoder.onnx", 3), c = open("converter_480.onnx", 5),
             d = open("sac_decoder.onnx", 5), e = open("speaker_encoder.onnx", 3);
        words = a.get();
        encoder = b.get();
        converter = c.get();
        decoder = d.get();
        speaker = e.get();
    }

    static HumanModel& get()
    {
        static std::mutex mutex;
        static HumanModel* model = nullptr;
        std::scoped_lock lock(mutex);
        if (!model)
        {
            loadRuntime();
            model = new HumanModel();
        }
        return *model;
    }
};

struct HumanVoice::Impl
{
    struct Work
    {
        std::vector<int64_t> words;
        std::vector<float> latents; // empty for silence
        std::vector<int64_t> shape;
        Sink sink;
    };

    HumanModel& model = HumanModel::get();
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<float> speaker, timbre;
    std::vector<float> samples;
    std::deque<float> levels; // what was said lately, without the noise between
    SpeechFinder finder;
    bool ignoreNoise = true;
    std::array<double, 4> highPass{};

    // The second half of the work runs beside the first half of the next window
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Work> queue;
    bool busy = false, stopping = false;
    std::exception_ptr problem;
    std::vector<float> tail;
    float loudness = 0.0f;
    std::thread thread{[this] { speak(); }};

    ~Impl()
    {
        {
            std::scoped_lock lock(mutex);
            stopping = true;
            queue.clear();
        }
        changed.notify_all();
        thread.join();
    }

    template <typename T>
    Ort::Value view(std::vector<T>& data, const std::vector<int64_t>& shape)
    {
        return Ort::Value::CreateTensor<T>(memory, data.data(), data.size(), shape.data(), shape.size());
    }

    static Ort::Value run(Ort::Session& session, std::initializer_list<const char*> names, std::vector<Ort::Value> inputs, const char* output)
    {
        auto values = session.Run(Ort::RunOptions{nullptr}, names.begin(), inputs.data(), inputs.size(), &output, 1);
        return std::move(values[0]);
    }

    template <typename... Values>
    static std::vector<Ort::Value> list(Values&&... values)
    {
        std::vector<Ort::Value> all;
        (all.push_back(std::forward<Values>(values)), ...);
        return all;
    }

    template <typename T>
    static std::vector<T> copy(const Ort::Value& value)
    {
        const T* data = value.GetTensorData<T>();
        return {data, data + value.GetTensorTypeAndShapeInfo().GetElementCount()};
    }

    // How loud speech is, from the louder part of the samples but not the peaks. 0 for silence.
    static float speechLevel(std::vector<float> all)
    {
        float peak = 0.0f;
        for (float& sample : all)
            peak = std::max(peak, sample = std::fabs(sample));
        if (peak < Silence)
            return 0.0f;
        all.erase(std::remove_if(all.begin(), all.end(), [&](float sample) { return sample <= 0.05f * peak; }), all.end());
        std::sort(all.begin(), all.end());
        const size_t low = all.size() * 9 / 10, high = std::max(low + 1, all.size() * 99 / 100);
        double sum = 0.0;
        for (size_t i = low; i < high; ++i)
            sum += all[i];
        return static_cast<float>(sum / static_cast<double>(high - low));
    }

    static float gainFor(float level, float peak)
    {
        const float gain = level > 0.0f ? std::clamp(0.2f / level, 0.1f, 20.0f) : 1.0f;
        return peak * gain > 1.0f ? 1.0f / peak : gain;
    }

    static float peakOf(const std::vector<float>& all)
    {
        float peak = 0.0f;
        for (const float sample : all)
            peak = std::max(peak, std::fabs(sample));
        return peak;
    }

    // Takes away rumble below 40 Hz
    static float filter(float input, std::array<double, 4>& state)
    {
        static const double w = 2.0 * Pi * 40.0 / SampleRate, alpha = std::sin(w) / (2.0 * 0.707), c = std::cos(w);
        const double output = ((1.0 + c) / 2.0 * (input - 2.0 * state[0] + state[1]) + 2.0 * c * state[2] - (1.0 - alpha) * state[3]) / (1.0 + alpha);
        state = {input, state[0], output, state[2]};
        return static_cast<float>(output);
    }

    static std::vector<float> mirror(const std::vector<float>& sound, int pad)
    {
        std::vector<float> all(sound.size() + 2 * pad);
        std::copy(sound.begin(), sound.end(), all.begin() + pad);
        for (int i = 0; i < pad; ++i)
        {
            all[pad - 1 - i] = sound[i + 1];
            all[pad + sound.size() + i] = sound[sound.size() - 2 - i];
        }
        return all;
    }

    void learn(std::vector<float> voice)
    {
        const float gain = gainFor(speechLevel(voice), peakOf(voice));
        std::array<double, 4> state{};
        for (float& sample : voice)
            sample = filter(sample * gain, state);
        const size_t have = voice.size();
        voice.resize(RecordingLength);
        for (size_t i = have; i < voice.size(); ++i)
            voice[i] = voice[i - have];

        // Who speaks
        constexpr int frames = 1 + (RecordingLength - 400) / 160;
        std::vector<float> bands(frames * 80), frame(640), power(513);
        for (int t = 0; t < frames; ++t)
        {
            const float* from = &voice[t * 160];
            float mean = 0.0f;
            for (int i = 0; i < 400; ++i)
                mean += from[i] / 400.0f;
            for (int i = 0; i < 400; ++i)
                frame[i] = (from[i] - mean - 0.97f * (from[std::max(0, i - 1)] - mean)) * model.speakerWindow[i];
            model.speakerSpectrum.power(frame.data(), power.data());
            for (int m = 0; m < 80; ++m)
            {
                double sum = 0.0;
                for (int f = 0; f < 256; ++f)
                    sum += power[f] * model.speakerMel[m * 256 + f];
                bands[t * 80 + m] = static_cast<float>(std::log(std::max(sum, 1.1920928955078125e-07)));
            }
        }
        for (int m = 0; m < 80; ++m)
        {
            double mean = 0.0;
            for (int t = 0; t < frames; ++t)
                mean += bands[t * 80 + m] / frames;
            for (int t = 0; t < frames; ++t)
                bands[t * 80 + m] -= static_cast<float>(mean);
        }
        speaker = copy<float>(run(*model.speaker, {"fbank"}, list(view(bands, {1, frames, 80})), "embedding"));

        // How the voice sounds
        constexpr int columns = RecordingLength / 320 + 1;
        const auto padded = mirror(voice, 512);
        timbre.assign(128 * columns, 0.0f);
        float loudest = -1000.0f;
        for (int t = 0; t < columns; ++t)
        {
            for (int i = 0; i < 640; ++i)
                frame[i] = padded[t * 320 + 192 + i] * model.frameWindow[i];
            model.frameSpectrum.power(frame.data(), power.data());
            for (float& value : power)
                value = std::sqrt(value);
            for (int m = 0; m < 128; ++m)
            {
                double sum = 1e-9;
                for (int f = 0; f < 513; ++f)
                    sum += power[f] * model.frameMel[f * 128 + m];
                const float value = static_cast<float>(20.0 * std::log10(std::max(sum, 1e-10)));
                timbre[m * columns + t] = value;
                loudest = std::max(loudest, value);
            }
        }
        for (float& value : timbre)
            value = std::max(value, loudest - 80.0f);
    }

    // The next window, with everything but speech taken out
    std::vector<float> nextWindow()
    {
        std::vector<float> window(samples.begin() + Past, samples.begin() + Past + Window);
        if (!ignoreNoise)
            return window;
        constexpr float Fade = 160.0f;
        std::vector<float> open(Window, 0.0f);
        for (const auto& [start, end] : finder.find(samples.data(), Past + Window + Future, speechLevel({levels.begin(), levels.end()})))
            for (size_t i = std::max<size_t>(start, Past); i < std::min<size_t>(end, Past + Window); ++i)
            {
                const float in = start == 0 ? 1.0f : static_cast<float>(i - start) / Fade;
                const float out = static_cast<float>(end - i) / Fade;
                open[i - Past] = std::max(open[i - Past], std::min({1.0f, in, out}));
            }
        for (int i = 0; i < Window; ++i)
            window[i] *= open[i];
        return window;
    }

    // First half: what is being said, and how
    Work listen(std::vector<float> window)
    {
        Work work;
        const float peak = peakOf(window);
        if (peak < Silence)
            return work;
        std::vector<float> lately(levels.begin(), levels.end());
        lately.insert(lately.end(), window.begin(), window.end());
        const float gain = gainFor(speechLevel(std::move(lately)), peak);
        levels.insert(levels.end(), window.begin() + Before, window.begin() + Before + Part);
        while (levels.size() > LevelLength)
            levels.pop_front();
        for (float& sample : window)
            sample *= gain;

        auto sound = std::async(std::launch::async, [&] { return run(*model.encoder, {"waveform"}, list(view(window, {1, 1, Window})), "latents"); });

        constexpr int frames = Window / 160;
        const auto padded = mirror(window, 200);
        std::vector<float> mel(128 * frames), frame(400), power(201);
        float loudest = -100.0f;
        for (int t = 0; t < frames; ++t)
        {
            for (int i = 0; i < 400; ++i)
                frame[i] = padded[t * 160 + i] * model.whisperWindow[i];
            model.whisperSpectrum.power(frame.data(), power.data());
            for (int m = 0; m < 128; ++m)
            {
                double sum = 0.0;
                for (int f = 0; f < 201; ++f)
                    sum += power[f] * model.whisperMel[f * 128 + m];
                const float value = static_cast<float>(std::log10(std::max(sum, 1e-10)));
                mel[m * frames + t] = value;
                loudest = std::max(loudest, value);
            }
        }
        for (float& value : mel)
            value = (std::max(value, loudest - 8.0f) + 4.0f) / 4.0f;
        std::vector<int32_t> mask(frames, 1);
        work.words = copy<int64_t>(run(*model.words, {"input_features", "attention_mask"}, list(view(mel, {1, 128, frames}), view(mask, {1, frames})), "speech_tokens"));
        const auto latents = sound.get();
        work.shape = latents.GetTensorTypeAndShapeInfo().GetShape();
        work.latents = copy<float>(latents);
        return work;
    }

    // Second half: the same in the new voice
    std::vector<float> render(Work& work)
    {
        std::vector<float> wave(Window);
        if (!work.latents.empty())
        {
            const auto words = static_cast<int64_t>(work.words.size());
            auto converted = run(*model.converter, {"speech_tokens", "source_latents", "frame_condition", "speaker_condition"},
                                 list(view(work.words, {1, words}), view(work.latents, work.shape),
                                      view(timbre, {1, 128, static_cast<int64_t>(timbre.size() / 128)}), view(speaker, {1, 192})), "converted_latents");
            wave = copy<float>(run(*model.decoder, {"latents"}, list(std::move(converted)), "waveform"));
            wave.resize(Window);
        }
        std::vector<float> output(wave.begin() + Before, wave.begin() + Before + Part);
        if (!tail.empty())
            for (int i = 0; i < Overlap; ++i)
            {
                const float part = static_cast<float>(0.5 * (1.0 - std::cos(Pi * i / (Overlap - 1))));
                output[i] = tail[i] * (1.0f - part) + output[i] * part;
            }
        tail.assign(wave.begin() + Before + Part, wave.begin() + Before + Part + Overlap);
        level(output);
        return output;
    }

    // The model says some words much louder than others. This brings them closer together, as a radio studio does.
    void level(std::vector<float>& sound)
    {
        constexpr float Target = 0.12f, MostGain = 4.0f;
        static const float rise = 1.0f - std::exp(-1.0f / (0.008f * SampleRate)), fall = 1.0f - std::exp(-1.0f / (0.12f * SampleRate));
        for (float& sample : sound)
        {
            const float power = sample * sample;
            loudness += (power - loudness) * (power > loudness ? rise : fall);
            const float level = std::sqrt(loudness);
            // Below this it is breath or nothing, which should stay quiet
            const float wanted = level > 0.01f ? std::pow(Target / level, 0.6f) : std::pow(Target / 0.01f, 0.6f);
            sample *= std::min(wanted, MostGain);
            const float size = std::fabs(sample);
            if (size > 0.7f)
                sample = std::copysign(0.7f + 0.3f * std::tanh((size - 0.7f) / 0.3f), sample);
        }
    }

    void speak()
    {
        std::unique_lock lock(mutex);
        for (;;)
        {
            changed.wait(lock, [this] { return stopping || !queue.empty(); });
            if (stopping)
                return;
            Work work = std::move(queue.front());
            queue.pop_front();
            busy = true;
            lock.unlock();
            std::exception_ptr failed;
            try
            {
                work.sink(render(work));
            }
            catch (...)
            {
                failed = std::current_exception();
            }
            lock.lock();
            busy = false;
            if (failed)
                problem = failed;
            changed.notify_all();
        }
    }

    void reset()
    {
        std::unique_lock lock(mutex);
        queue.clear();
        changed.wait(lock, [this] { return !busy; });
        problem = nullptr;
        tail.clear();
        loudness = 0.0f;
        samples.assign(Past + Before, 0.0f);
        levels.clear();
        highPass = {};
    }

    void process(const float* input, size_t count, const Sink& sink)
    {
        for (size_t i = 0; i < count; ++i)
            samples.push_back(filter(input[i], highPass));
        while (samples.size() >= Past + Window + Future)
        {
            Work work = listen(nextWindow());
            samples.erase(samples.begin(), samples.begin() + Part);
            work.sink = sink;
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return problem || queue.size() < 2; });
            if (problem)
                std::rethrow_exception(std::exchange(problem, nullptr));
            queue.push_back(std::move(work));
            changed.notify_all();
        }
    }
};

std::filesystem::path HumanVoice::folder()
{
    if (const char* chosen = std::getenv("VOICE_FB_HUMAN_MODEL"))
        return std::filesystem::u8path(chosen);
    return moduleFolder() / "human_model";
}

HumanVoice::HumanVoice()
    : impl(std::make_unique<Impl>())
{
    impl->reset();
}

HumanVoice::~HumanVoice() = default;

void HumanVoice::learn(const std::vector<float>& recording)
{
    impl->reset();
    impl->learn(recording);
}

void HumanVoice::ignoreNoise(bool ignore)
{
    impl->ignoreNoise = ignore;
}

void HumanVoice::reset()
{
    impl->reset();
}

void HumanVoice::process(const float* samples, const Sink& sink)
{
    impl->process(samples, chunk(), sink);
}

END_NAMESPACE_VOICE_FB_MODULE
