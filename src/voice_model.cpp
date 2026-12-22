#include <voice_fb_module/voice_model.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <random>
#include <stdexcept>
#include <string>
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr int Mels = 80;
static constexpr int Features = 256;
static constexpr int AsrWindow = 19;
static constexpr int AsrStride = 16;
static constexpr int AsrCache = 8;
static constexpr int StepFrames = 12;    // frames made at a time
static constexpr int AheadFrames = 4;    // frames looked ahead
static constexpr int BothFrames = StepFrames + AheadFrames;
static constexpr int VocoderOverlap = 2;
static constexpr int Hop = 160;
static constexpr int FrameLength = 400;
static constexpr int Steps = 3;
static constexpr int RestartOffset = 4000;

static std::filesystem::path moduleFolder()
{
#ifdef _WIN32
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&moduleFolder), &module);
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
    return std::filesystem::path(path).parent_path();
#else
    Dl_info info{};
    dladdr(reinterpret_cast<void*>(&moduleFolder), &info);
    return std::filesystem::path(info.dli_fname ? info.dli_fname : "").parent_path();
#endif
}

// Loaded by its full path on first use. Windows has an older onnxruntime.dll of its own that must not be picked up,
// and without the runtime the other voice blocks still have to work.
static void loadRuntime()
{
    static const bool loaded = []
    {
        using GetApiBase = const OrtApiBase*(ORT_API_CALL*)();
#ifdef _WIN32
        const HMODULE library = LoadLibraryW((moduleFolder() / "onnxruntime.dll").c_str());
        const auto getApiBase = library ? reinterpret_cast<GetApiBase>(GetProcAddress(library, "OrtGetApiBase")) : nullptr;
#else
        void* library = dlopen((moduleFolder() / "libonnxruntime.so").c_str(), RTLD_NOW);
        const auto getApiBase = library ? reinterpret_cast<GetApiBase>(dlsym(library, "OrtGetApiBase")) : nullptr;
#endif
        const OrtApi* api = getApiBase ? getApiBase()->GetApi(ORT_API_VERSION) : nullptr;
        if (api)
            Ort::InitApi(api);
        return api != nullptr;
    }();
    if (!loaded)
        throw std::runtime_error("ONNX Runtime is missing beside the voice module");
}

struct Tensor
{
    std::vector<int64_t> shape;
    std::vector<float> data;

    Tensor() = default;
    explicit Tensor(std::vector<int64_t> dims)
        : shape(std::move(dims))
    {
        size_t size = 1;
        for (const auto dim : shape)
            size *= static_cast<size_t>(dim);
        data.assign(size, 0.0f);
    }
};

struct VoiceModel::Impl
{
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "voice"};
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::unique_ptr<Ort::Session> fbank, asr, gtm, dit, vocos;

    Tensor speaker, keyMemory, valueMemory;

    std::vector<float> samples;
    std::vector<float> frames; // log mel frames not used yet
    Tensor attention, convolution;
    int64_t asrOffset = 0;
    std::vector<float> lastFeature;
    std::vector<float> features;
    std::array<Tensor, 8> caches;
    int64_t offset = 0;
    std::vector<float> lastNoise;
    std::vector<float> lastMel;
    std::vector<float> lastWave;
    std::mt19937 random{1};

    std::unique_ptr<Ort::Session> open(const char* name, int threads)
    {
        const auto path = folder() / name;
        if (!std::filesystem::exists(path))
            throw std::runtime_error("The voice model is not downloaded, " + path.u8string() + " is missing");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(threads);
        options.SetInterOpNumThreads(1);
        // Waiting threads would otherwise keep two processor cores busy all the time
        options.AddConfigEntry("session.intra_op.allow_spinning", "0");
        return std::make_unique<Ort::Session>(env, path.c_str(), options);
    }

    Ort::Value view(Tensor& tensor) { return Ort::Value::CreateTensor<float>(memory, tensor.data.data(), tensor.data.size(), tensor.shape.data(), tensor.shape.size()); }
    Ort::Value view(int64_t& number) { return Ort::Value::CreateTensor<int64_t>(memory, &number, 1, nullptr, 0); }

    static std::vector<Tensor> run(Ort::Session& session, const std::vector<const char*>& names, const std::vector<Ort::Value>& inputs)
    {
        Ort::AllocatorWithDefaultOptions allocator;
        std::vector<Ort::AllocatedStringPtr> keep;
        std::vector<const char*> outputs;
        for (size_t i = 0; i < session.GetOutputCount(); ++i)
        {
            keep.push_back(session.GetOutputNameAllocated(i, allocator));
            outputs.push_back(keep.back().get());
        }
        const auto values = session.Run(Ort::RunOptions{nullptr}, names.data(), inputs.data(), inputs.size(), outputs.data(), outputs.size());
        std::vector<Tensor> results;
        for (const auto& value : values)
        {
            Tensor result;
            const auto info = value.GetTensorTypeAndShapeInfo();
            result.shape = info.GetShape();
            const float* data = value.GetTensorData<float>();
            result.data.assign(data, data + info.GetElementCount());
            results.push_back(std::move(result));
        }
        return results;
    }

    template <typename... Values>
    static std::vector<Ort::Value> list(Values&&... values)
    {
        std::vector<Ort::Value> all;
        (all.push_back(std::forward<Values>(values)), ...);
        return all;
    }

    void clearCaches()
    {
        for (auto& cache : caches)
            cache = Tensor({1, 2, 0, 64});
        offset = 0;
    }

    void reset()
    {
        samples.clear();
        frames.clear();
        attention = Tensor({6, 4, AsrCache, 128});
        convolution = Tensor({6, 1, Features, 8});
        asrOffset = AsrCache;
        lastFeature.clear();
        features.clear();
        lastNoise.clear();
        lastMel.clear();
        lastWave.clear();
        clearCaches();
    }

    // What is being said, 16 frames for every chunk
    void listen(const float* input)
    {
        samples.insert(samples.end(), input, input + Chunk);
        const int64_t count = 1 + (static_cast<int64_t>(samples.size()) - FrameLength) / Hop;
        Tensor cut({count, FrameLength});
        for (int64_t i = 0; i < count; ++i)
            for (int j = 0; j < FrameLength; ++j)
                cut.data[i * FrameLength + j] = samples[i * Hop + j] * 32768.0f;
        samples.erase(samples.begin(), samples.begin() + count * Hop);
        const auto mel = run(*fbank, {"frames"}, list(view(cut)));
        frames.insert(frames.end(), mel[0].data.begin(), mel[0].data.end());

        if (asrOffset >= RestartOffset)
            asrOffset = std::max<int64_t>(AsrCache, asrOffset - RestartOffset);
        std::vector<float> heard = lastFeature;
        while (frames.size() >= AsrWindow * Mels)
        {
            Tensor window({1, AsrWindow, Mels});
            std::copy_n(frames.begin(), AsrWindow * Mels, window.data.begin());
            int64_t cacheSize = AsrCache;
            auto result = run(*asr, {"xs", "offset", "required_cache_size", "att_cache", "cnn_cache"},
                              list(view(window), view(asrOffset), view(cacheSize), view(attention), view(convolution)));
            heard.insert(heard.end(), result[0].data.begin(), result[0].data.end());
            attention = std::move(result[1]);
            convolution = std::move(result[2]);
            asrOffset += 4;
            frames.erase(frames.begin(), frames.begin() + AsrStride * Mels);
        }
        const size_t have = heard.size() / Features;
        if (have == 0)
            return;
        lastFeature.assign(heard.end() - Features, heard.end());
        if (have < 2)
            return;

        // Stretch to 17 frames, the first was already used
        for (int i = 1; i <= AsrStride; ++i)
        {
            const float position = static_cast<float>(i) * static_cast<float>(have - 1) / AsrStride;
            const size_t low = std::min(static_cast<size_t>(position), have - 2);
            const float part = position - static_cast<float>(low);
            for (int k = 0; k < Features; ++k)
                features.push_back(heard[low * Features + k] * (1.0f - part) + heard[(low + 1) * Features + k] * part);
        }
    }

    // The same in the new voice, as StepFrames mel frames
    std::vector<float> speak()
    {
        Tensor condition({1, BothFrames, Features});
        std::copy_n(features.begin(), BothFrames * Features, condition.data.begin());
        features.erase(features.begin(), features.begin() + StepFrames * Features);

        std::normal_distribution<float> normal;
        Tensor x({1, BothFrames, Mels});
        for (auto& value : x.data)
            value = normal(random);
        std::copy(lastNoise.begin(), lastNoise.end(), x.data.begin());
        lastNoise.assign(x.data.end() - AheadFrames * Mels, x.data.end());
        if (offset >= RestartOffset)
            clearCaches();

        for (int step = 0; step < Steps; ++step)
        {
            Tensor from({1}), to({1});
            from.data[0] = 1.0f - static_cast<float>(step) / Steps;
            to.data[0] = std::max(0.0f, from.data[0] - 1.0f / Steps);
            auto inputs = list(view(x), view(from), view(to), view(condition), view(speaker), view(keyMemory), view(valueMemory), view(offset));
            for (auto& cache : caches)
                inputs.push_back(view(cache));
            auto result = run(*dit, {"x", "t", "r", "cond", "spks", "k_mem", "v_mem", "offset", "k_cache0", "v_cache0", "k_cache1", "v_cache1", "k_cache2",
                                     "v_cache2", "k_cache3", "v_cache3"}, inputs);
            for (size_t i = 0; i < x.data.size(); ++i)
                x.data[i] -= result[0].data[i] / Steps;
            if (step == Steps - 1)
                for (size_t i = 0; i < caches.size(); ++i)
                    caches[i] = std::move(result[i + 1]);
        }
        offset += StepFrames;
        x.data.resize(StepFrames * Mels);
        return std::move(x.data);
    }

    void sound(const std::vector<float>& mel, std::vector<float>& output)
    {
        std::vector<float> all = lastMel;
        all.insert(all.end(), mel.begin(), mel.end());
        lastMel.assign(all.end() - VocoderOverlap * Mels, all.end());
        const size_t count = all.size() / Mels;
        Tensor turned({1, Mels, static_cast<int64_t>(count)});
        for (size_t i = 0; i < count; ++i)
            for (int k = 0; k < Mels; ++k)
                turned.data[k * count + i] = (all[i * Mels + k] + 1.0f) / 2.0f;
        const auto wave = run(*vocos, {"mel"}, list(view(turned)))[0].data;

        size_t start = 0;
        if (!lastWave.empty())
        {
            for (int i = 0; i < Hop; ++i)
            {
                const float part = static_cast<float>(i) / (Hop - 1);
                output.push_back(lastWave[i] * (1.0f - part) + wave[i] * part);
            }
            start = Hop;
        }
        output.insert(output.end(), wave.begin() + start, wave.end() - Hop);
        lastWave.assign(wave.end() - Hop, wave.end());
    }
};

std::filesystem::path VoiceModel::folder()
{
    if (const char* chosen = std::getenv("VOICE_FB_MODEL"))
        return std::filesystem::u8path(chosen);
    return moduleFolder() / "voice_model";
}

VoiceModel::VoiceModel()
{
    loadRuntime();
    impl = std::make_unique<Impl>();
    impl->fbank = impl->open("fbank.onnx", 1);
    impl->asr = impl->open("asr.onnx", 2);
    impl->gtm = impl->open("gtm.onnx", 1);
    impl->dit = impl->open("dit.onnx", 2);
    impl->vocos = impl->open("vocos.onnx", 2);
    impl->reset();
}

VoiceModel::~VoiceModel() = default;

void VoiceModel::learn(const std::vector<float>& recording)
{
    // Only needed here and large, so it does not stay in memory
    const auto session = impl->open("speaker/speaker.int8.onnx", 4);
    Tensor wave({1, static_cast<int64_t>(recording.size())});
    wave.data = recording;
    impl->speaker = std::move(Impl::run(*session, {"wav"}, Impl::list(impl->view(wave)))[0]);
    auto memory = Impl::run(*impl->gtm, {"spks"}, Impl::list(impl->view(impl->speaker)));
    impl->keyMemory = std::move(memory[0]);
    impl->valueMemory = std::move(memory[1]);
    impl->reset();
}

void VoiceModel::reset()
{
    impl->reset();
}

void VoiceModel::process(const float* samples, std::vector<float>& output)
{
    impl->listen(samples);
    while (impl->features.size() >= BothFrames * Features)
        impl->sound(impl->speak(), output);
}

END_NAMESPACE_VOICE_FB_MODULE
