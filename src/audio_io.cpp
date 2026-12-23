#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifdef _WIN32
#include <combaseapi.h>
#endif

#define MA_COINIT_VALUE COINIT_MULTITHREADED
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio/miniaudio.h>

#include <voice_fb_module/audio_io.h>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

BEGIN_NAMESPACE_VOICE_FB_MODULE

namespace
{

// miniaudio needs COM on the calling thread for the WASAPI calls.
struct ComGuard
{
#ifdef _WIN32
    ComGuard() : initialized(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    ~ComGuard()
    {
        if (initialized)
            CoUninitialize();
    }
    bool initialized;
#endif
};

void check(ma_result result, const std::string& what)
{
    if (result != MA_SUCCESS)
        throw std::runtime_error(what + ": " + ma_result_description(result));
}

}

struct AudioContext::Native
{
    ma_context context{};
};

AudioContext::AudioContext()
    : impl(std::make_unique<Native>())
{
    ComGuard com;
    const char* backend = std::getenv("VOICE_FB_BACKEND");
    const ma_backend nullBackend[] = {ma_backend_null};
    const bool useNull = backend != nullptr && std::strcmp(backend, "null") == 0;
    check(ma_context_init(useNull ? nullBackend : nullptr, useNull ? 1 : 0, nullptr, &impl->context), "No audio backend");
}

AudioContext::~AudioContext()
{
    ma_context_uninit(&impl->context);
}

std::vector<AudioDeviceEntry> AudioContext::enumerate(AudioDirection direction)
{
    ComGuard com;
    std::vector<AudioDeviceEntry> devices{{"System default", nullptr}};

    ma_device_info* playback = nullptr;
    ma_device_info* capture = nullptr;
    ma_uint32 playbackCount = 0;
    ma_uint32 captureCount = 0;
    if (ma_context_get_devices(&impl->context, &playback, &playbackCount, &capture, &captureCount) != MA_SUCCESS)
        return devices;

    const ma_device_info* infos = direction == AudioDirection::Capture ? capture : playback;
    const ma_uint32 count = direction == AudioDirection::Capture ? captureCount : playbackCount;
    for (ma_uint32 i = 0; i < count; ++i)
        devices.push_back({infos[i].name, std::make_shared<ma_device_id>(infos[i].id)});
    return devices;
}

struct AudioStream::Native
{
    ma_device device{};

    static void callback(ma_device* device, void* output, const void* input, ma_uint32 frames)
    {
        auto* stream = static_cast<AudioStream*>(device->pUserData);
        if (input != nullptr && stream->onCapture)
            stream->onCapture(static_cast<const float*>(input), frames);
        if (output != nullptr && stream->onPlayback)
            stream->onPlayback(static_cast<float*>(output), frames);
    }
};

AudioStream::AudioStream()
    : impl(std::make_unique<Native>())
{
}

AudioStream::~AudioStream()
{
    close();
}

void AudioStream::openCapture(const std::shared_ptr<AudioContext>& ctx, const AudioDeviceEntry& device,
                              unsigned sampleRate, unsigned periodFrames, bool exclusive, CaptureCallback callback)
{
    close();
    onCapture = std::move(callback);
    onPlayback = nullptr;
    openStream(AudioDirection::Capture, ctx, device, sampleRate, periodFrames, exclusive);
}

void AudioStream::openPlayback(const std::shared_ptr<AudioContext>& ctx, const AudioDeviceEntry& device,
                               unsigned sampleRate, unsigned periodFrames, bool exclusive, PlaybackCallback callback)
{
    close();
    onPlayback = std::move(callback);
    onCapture = nullptr;
    openStream(AudioDirection::Playback, ctx, device, sampleRate, periodFrames, exclusive);
}

void AudioStream::openStream(AudioDirection direction, const std::shared_ptr<AudioContext>& ctx, const AudioDeviceEntry& device,
                             unsigned sampleRate, unsigned periodFrames, bool exclusive)
{
    ComGuard com;
    const bool isCapture = direction == AudioDirection::Capture;
    context = ctx;
    streamInfo = {};

    auto config = ma_device_config_init(isCapture ? ma_device_type_capture : ma_device_type_playback);
    config.sampleRate = sampleRate;
    config.periodSizeInFrames = periodFrames;
    config.periods = 2;
    config.performanceProfile = ma_performance_profile_low_latency;
    // Fixed size callbacks would add another buffer in front of ours.
    config.noFixedSizedCallback = MA_TRUE;
    // Without this miniaudio can not use the small periods of IAudioClient3 in shared mode.
    config.wasapi.noAutoConvertSRC = MA_TRUE;
    config.wasapi.usage = ma_wasapi_usage_pro_audio;
    config.dataCallback = &Native::callback;
    config.pUserData = this;

    auto& deviceId = isCapture ? config.capture.pDeviceID : config.playback.pDeviceID;
    auto& shareMode = isCapture ? config.capture.shareMode : config.playback.shareMode;
    deviceId = static_cast<const ma_device_id*>(device.id.get());
    (isCapture ? config.capture.format : config.playback.format) = ma_format_f32;
    (isCapture ? config.capture.channels : config.playback.channels) = 1;

    if (exclusive)
    {
        shareMode = ma_share_mode_exclusive;
        const ma_result result = ma_device_init(&ctx->native()->context, &config, &impl->device);
        if (result == MA_SUCCESS)
            open = true;
        else
            streamInfo.exclusiveError = ma_result_description(result);
    }
    if (!open)
    {
        shareMode = ma_share_mode_shared;
        const ma_result result = ma_device_init(&ctx->native()->context, &config, &impl->device);
        // The system default is always listed, so on its own it means there is nothing to open
        if (result != MA_SUCCESS && ctx->enumerate(direction).size() <= 1)
            throw std::runtime_error(isCapture ? "No microphone is connected" : "No headphones or speakers are connected");
        check(result, "Can not open \"" + device.name + "\"");
        open = true;
    }

    const auto fill = [&](const auto& side)
    {
        const double toStreamRate = side.internalSampleRate > 0 ? static_cast<double>(sampleRate) / side.internalSampleRate : 1.0;
        streamInfo.deviceName = side.name;
        streamInfo.exclusive = side.shareMode == ma_share_mode_exclusive;
        streamInfo.periodFrames = static_cast<unsigned>(side.internalPeriodSizeInFrames * toStreamRate + 0.5);
        streamInfo.bufferFrames = streamInfo.periodFrames * side.internalPeriods;
    };
    if (isCapture)
        fill(impl->device.capture);
    else
        fill(impl->device.playback);
}

void AudioStream::start()
{
    if (!open)
        return;
    ComGuard com;
    const ma_result result = ma_device_start(&impl->device);
    if (result != MA_SUCCESS)
    {
        close();
        check(result, "Can not start \"" + streamInfo.deviceName + "\"");
    }
}

void AudioStream::close()
{
    if (!open)
        return;
    ComGuard com;
    ma_device_uninit(&impl->device);
    open = false;
}

END_NAMESPACE_VOICE_FB_MODULE
