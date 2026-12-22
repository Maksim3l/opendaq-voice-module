#pragma once
#include <voice_fb_module/common.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

enum class AudioDirection
{
    Capture,
    Playback
};

struct AudioDeviceEntry;

/// Shared miniaudio context. Setting the environment variable VOICE_FB_BACKEND=null
/// selects miniaudio's silent null backend, which the tests use.
class AudioContext
{
public:
    AudioContext();
    ~AudioContext();
    AudioContext(const AudioContext&) = delete;
    AudioContext& operator=(const AudioContext&) = delete;

    /// Entry 0 is always the system default device.
    std::vector<AudioDeviceEntry> enumerate(AudioDirection direction);

    struct Native;
    Native* native() const { return impl.get(); }

private:
    std::unique_ptr<Native> impl;
};

struct AudioDeviceEntry
{
    std::string name;
    std::shared_ptr<void> id;  // ma_device_id, empty for the system default
};

/// One mono Float32 stream. The callback runs on the audio thread and must not block.
class AudioStream
{
public:
    using CaptureCallback = std::function<void(const float* samples, size_t count)>;
    using PlaybackCallback = std::function<void(float* samples, size_t count)>;

    struct Info
    {
        std::string deviceName;
        bool exclusive = false;
        unsigned periodFrames = 0;    // in frames of the stream's sample rate
        unsigned bufferFrames = 0;    // whole device buffer
        std::string exclusiveError;   // why exclusive mode was refused, empty when it was not
    };

    AudioStream();
    ~AudioStream();
    AudioStream(const AudioStream&) = delete;
    AudioStream& operator=(const AudioStream&) = delete;

    /// Throws std::runtime_error when the device can not be opened in either mode.
    void openCapture(const std::shared_ptr<AudioContext>& context, const AudioDeviceEntry& device,
                     unsigned sampleRate, unsigned periodFrames, bool exclusive, CaptureCallback callback);
    void openPlayback(const std::shared_ptr<AudioContext>& context, const AudioDeviceEntry& device,
                      unsigned sampleRate, unsigned periodFrames, bool exclusive, PlaybackCallback callback);
    void start();
    /// Returns after the last callback has finished.
    void close();

    bool isOpen() const { return open; }
    const Info& info() const { return streamInfo; }

private:
    void openStream(AudioDirection direction, const std::shared_ptr<AudioContext>& context, const AudioDeviceEntry& device,
                    unsigned sampleRate, unsigned periodFrames, bool exclusive);

    struct Native;
    std::unique_ptr<Native> impl;
    std::shared_ptr<AudioContext> context;
    CaptureCallback onCapture;
    PlaybackCallback onPlayback;
    Info streamInfo;
    bool open = false;
};

END_NAMESPACE_VOICE_FB_MODULE
