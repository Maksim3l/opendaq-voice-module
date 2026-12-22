#include <voice_fb_module/playback_buffer.h>
#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_VOICE_FB_MODULE

size_t SampleRing::write(const float* source, size_t count)
{
    const size_t start = head.load(std::memory_order_relaxed);
    const size_t space = samples.size() - (start - tail.load(std::memory_order_acquire));
    const size_t stored = std::min(count, space);
    for (size_t i = 0; i < stored; ++i)
        samples[(start + i) & mask] = source[i];
    head.store(start + stored, std::memory_order_release);
    return stored;
}

bool SampleRing::pop(float& sample)
{
    const size_t index = tail.load(std::memory_order_relaxed);
    if (index == head.load(std::memory_order_acquire))
        return false;
    sample = samples[index & mask];
    tail.store(index + 1, std::memory_order_release);
    return true;
}

size_t SampleRing::discard(size_t count)
{
    const size_t index = tail.load(std::memory_order_relaxed);
    const size_t removed = std::min(count, head.load(std::memory_order_acquire) - index);
    tail.store(index + removed, std::memory_order_release);
    return removed;
}

PlaybackBuffer::PlaybackBuffer(double sampleRate)
    : sampleRate(sampleRate)
    , ring(1 << 16)
{
}

void PlaybackBuffer::write(const float* samples, size_t count, double now)
{
    if (count > writeSize.load(std::memory_order_relaxed))
        writeSize.store(count, std::memory_order_relaxed);
    const size_t stored = ring.write(samples, count);
    writeTime.store(now, std::memory_order_relaxed);
    if (stored < count)
        droppedCount.fetch_add(count - stored, std::memory_order_relaxed);
}

// The ring fills in blocks. Counting the part of the next block that is already due gives
// the average fill, whatever the moment between two writes at which this is called.
double PlaybackBuffer::estimateFill(double now) const
{
    const auto block = static_cast<double>(writeSize.load(std::memory_order_relaxed));
    const double due = std::clamp((now - writeTime.load(std::memory_order_relaxed)) * sampleRate, 0.0, block);
    return static_cast<double>(ring.available()) + due - block / 2.0;
}

bool PlaybackBuffer::advance()
{
    float sample;
    if (!ring.pop(sample))
        return false;
    history = {history[1], history[2], history[3], sample};
    return true;
}

// Cubic Hermite between history[1] and history[2].
float PlaybackBuffer::interpolate() const
{
    const auto t = static_cast<float>(position);
    const float c1 = 0.5f * (history[2] - history[0]);
    const float c2 = history[0] - 2.5f * history[1] + 2.0f * history[2] - 0.5f * history[3];
    const float c3 = 0.5f * (history[3] - history[0]) + 1.5f * (history[1] - history[2]);
    return ((c3 * t + c2) * t + c1) * t + history[1];
}

// Turns down at once when a sample is too loud and recovers over about 100 ms.
float PlaybackBuffer::limit(float sample)
{
    if (!std::isfinite(sample))
        return 0.0f;
    const float level = std::fabs(sample);
    const float needed = level > Ceiling ? Ceiling / level : 1.0f;
    const float recovered = reduction + (1.0f - reduction) * static_cast<float>(1.0 / (0.1 * sampleRate));
    reduction = std::min(needed, recovered);
    return std::clamp(sample * reduction, -Ceiling, Ceiling);
}

void PlaybackBuffer::read(float* output, size_t count, double now)
{
    readSize = std::max(readSize, count);
    const double fill = estimateFill(now);
    // One read must fit even when the next block is about to arrive, half a block under the average.
    const size_t target = readSize + writeSize.load(std::memory_order_relaxed) / 2 + margin.load(std::memory_order_relaxed);
    publishedTarget.store(target, std::memory_order_relaxed);

    if (filling && fill >= static_cast<double>(target) && writeSize.load(std::memory_order_relaxed) > 0)
    {
        ring.discard(static_cast<size_t>(fill - static_cast<double>(target)));
        fillAverage = static_cast<double>(target);
        filling = false;
    }
    else if (!filling && fill > static_cast<double>(target) + 0.1 * sampleRate)
    {
        // The output stood still for a while. Jump back instead of playing late.
        droppedCount.fetch_add(ring.discard(static_cast<size_t>(fill - static_cast<double>(target))), std::memory_order_relaxed);
        fillAverage = static_cast<double>(target);
    }

    double ratio = 1.0;
    if (!filling)
    {
        const double seconds = static_cast<double>(count) / sampleRate;
        fillAverage += (estimateFill(now) - fillAverage) * std::min(1.0, seconds / 0.5);
        const double error = fillAverage - static_cast<double>(target);
        integral = std::clamp(integral + error * seconds * 1e-6, -0.002, 0.002);
        // 0.5 percent is under a tenth of a semitone.
        ratio = 1.0 + std::clamp(error * 1e-5 + integral, -0.005, 0.005);
    }
    publishedFill.store(filling ? static_cast<double>(ring.available()) : fillAverage, std::memory_order_relaxed);

    const float wantedGain = targetGain.load(std::memory_order_relaxed);
    const auto gainStep = static_cast<float>(1.0 / (0.01 * sampleRate));
    const auto fadeStep = static_cast<float>(1.0 / (0.005 * sampleRate));

    for (size_t i = 0; i < count; ++i)
    {
        if (!filling)
        {
            position += ratio;
            while (position >= 1.0)
            {
                if (!advance())
                {
                    underrunCount.fetch_add(1, std::memory_order_relaxed);
                    filling = true;
                    position = 0.0;
                    break;
                }
                position -= 1.0;
            }
        }
        fade = filling ? 0.0f : std::min(1.0f, fade + fadeStep);
        gain += (wantedGain - gain) * gainStep;
        if (std::fabs(gain) < 1e-6f && wantedGain == 0.0f)
            gain = 0.0f;
        output[i] = limit(filling ? 0.0f : interpolate() * gain * fade);
    }
}

END_NAMESPACE_VOICE_FB_MODULE
