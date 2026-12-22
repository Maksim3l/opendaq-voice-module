#pragma once
#include <voice_fb_module/common.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

BEGIN_NAMESPACE_VOICE_FB_MODULE

/// Lock-free ring buffer for one writing and one reading thread.
class SampleRing
{
public:
    explicit SampleRing(size_t capacityPowerOfTwo)
        : samples(capacityPowerOfTwo)
        , mask(capacityPowerOfTwo - 1)
    {
    }

    /// Returns how many samples were stored. The rest did not fit.
    size_t write(const float* source, size_t count);
    bool pop(float& sample);
    size_t discard(size_t count);
    size_t available() const
    {
        return head.load(std::memory_order_acquire) - tail.load(std::memory_order_acquire);
    }

private:
    std::vector<float> samples;
    size_t mask;
    alignas(64) std::atomic<size_t> head{0};
    alignas(64) std::atomic<size_t> tail{0};
};

/// Joins the thread that delivers packets to the audio thread of the output device.
/// Keeps the fill near a target by reading slightly faster or slower than the device
/// asks, so two devices on different clocks neither drift apart nor grow the delay.
class PlaybackBuffer
{
public:
    explicit PlaybackBuffer(double sampleRate);

    // Writing thread. The time is in seconds, on the same clock as for read.
    void write(const float* samples, size_t count, double now);

    // Audio thread
    void read(float* output, size_t count, double now);

    // Any thread
    void setGain(float gain) { targetGain.store(gain, std::memory_order_relaxed); }
    void setMargin(size_t frames) { margin.store(frames, std::memory_order_relaxed); }
    double averageFill() const { return publishedFill.load(std::memory_order_relaxed); }
    size_t targetFill() const { return publishedTarget.load(std::memory_order_relaxed); }
    size_t largestWrite() const { return writeSize.load(std::memory_order_relaxed); }
    uint64_t underruns() const { return underrunCount.load(std::memory_order_relaxed); }
    uint64_t dropped() const { return droppedCount.load(std::memory_order_relaxed); }

    /// Output samples never exceed this, about -6 dBFS.
    static constexpr float Ceiling = 0.5f;

private:
    double estimateFill(double now) const;
    bool advance();
    float interpolate() const;
    float limit(float sample);

    const double sampleRate;
    SampleRing ring;

    std::atomic<float> targetGain{0.0f};
    std::atomic<size_t> margin{0};
    std::atomic<size_t> writeSize{0};
    std::atomic<double> writeTime{0.0};
    std::atomic<double> publishedFill{0.0};
    std::atomic<size_t> publishedTarget{0};
    std::atomic<uint64_t> underrunCount{0};
    std::atomic<uint64_t> droppedCount{0};

    // Audio thread only
    std::array<float, 4> history{};
    double position = 0.0;
    double fillAverage = 0.0;
    double integral = 0.0;
    size_t readSize = 0;
    bool filling = true;
    float gain = 0.0f;
    float fade = 0.0f;
    float reduction = 1.0f;
};

END_NAMESPACE_VOICE_FB_MODULE
