#include <voice_fb_module/audio_file.h>
#include <filesystem>
#include <stdexcept>
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#include <miniaudio/miniaudio.h>
#ifdef _WIN32
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr size_t LongestSeconds = 15 * 60;

static bool readWithMiniaudio(const std::filesystem::path& path, unsigned sampleRate, std::vector<float>& samples)
{
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 1, sampleRate);
    ma_decoder decoder;
#ifdef _WIN32
    if (ma_decoder_init_file_w(path.c_str(), &config, &decoder) != MA_SUCCESS)
#else
    if (ma_decoder_init_file(path.c_str(), &config, &decoder) != MA_SUCCESS)
#endif
        return false;

    constexpr size_t Block = 48000;
    ma_uint64 count = 0;
    do
    {
        const size_t have = samples.size();
        samples.resize(have + Block);
        count = 0;
        ma_decoder_read_pcm_frames(&decoder, samples.data() + have, Block, &count);
        samples.resize(have + static_cast<size_t>(count));
    } while (count > 0 && samples.size() <= LongestSeconds * sampleRate);
    ma_decoder_uninit(&decoder);
    return !samples.empty();
}

#ifdef _WIN32
static bool readWithWindows(const std::filesystem::path& path, unsigned sampleRate, std::vector<float>& samples)
{
    using Microsoft::WRL::ComPtr;
    struct Session
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        ~Session()
        {
            if (SUCCEEDED(mf))
                MFShutdown();
            if (SUCCEEDED(com))
                CoUninitialize();
        }
    } session;
    if (FAILED(session.mf))
        return false;

    constexpr DWORD Stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> wanted, actual;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)) || FAILED(MFCreateMediaType(&wanted)))
        return false;
    wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    if (FAILED(reader->SetCurrentMediaType(Stream, nullptr, wanted.Get())) || FAILED(reader->GetCurrentMediaType(Stream, &actual)))
        return false;
    UINT32 channels = 0, rate = 0;
    actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    if (channels == 0 || rate == 0)
        return false;

    std::vector<float> raw;
    while (raw.size() / channels <= LongestSeconds * rate)
    {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(Stream, 0, nullptr, &flags, nullptr, &sample)))
            return false;
        if (sample)
        {
            ComPtr<IMFMediaBuffer> buffer;
            BYTE* data = nullptr;
            DWORD bytes = 0;
            if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &bytes)))
                return false;
            raw.insert(raw.end(), reinterpret_cast<const float*>(data), reinterpret_cast<const float*>(data) + bytes / sizeof(float));
            buffer->Unlock();
        }
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED | MF_SOURCE_READERF_ERROR))
            break;
    }

    const ma_uint64 frames = raw.size() / channels;
    samples.resize(static_cast<size_t>(ma_convert_frames(nullptr, 0, ma_format_f32, 1, sampleRate, raw.data(), frames, ma_format_f32, channels, rate)));
    samples.resize(static_cast<size_t>(
        ma_convert_frames(samples.data(), samples.size(), ma_format_f32, 1, sampleRate, raw.data(), frames, ma_format_f32, channels, rate)));
    return !samples.empty();
}
#endif

std::vector<float> readAudioFile(const std::string& path, unsigned sampleRate)
{
    const auto file = std::filesystem::u8path(path);
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error))
        throw std::runtime_error("File not found: " + path);

    std::vector<float> samples;
    bool done = readWithMiniaudio(file, sampleRate, samples);
#ifdef _WIN32
    if (!done)
    {
        samples.clear();
        done = readWithWindows(file, sampleRate, samples);
    }
#endif
    if (!done)
        throw std::runtime_error("Cannot read this as a sound file: " + path);
    if (samples.size() > LongestSeconds * sampleRate)
        throw std::runtime_error("The recording is longer than 15 minutes");
    return samples;
}

END_NAMESPACE_VOICE_FB_MODULE
