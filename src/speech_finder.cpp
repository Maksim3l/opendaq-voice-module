#include <voice_fb_module/speech_finder.h>
#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_VOICE_FB_MODULE

// In samples at 8 kHz, which is enough to hear a tone
static constexpr size_t Frame = 320, Hop = 80, ShortestPeriod = 20, LongestPeriod = 115;
static constexpr size_t ShortestTone = 6; // frames in a row
static constexpr float Similar = 0.7f, Quietest = 0.0015f;
// In samples at 16 kHz
static constexpr size_t RoomBefore = 2400, RoomAfter = 3200;

std::vector<std::pair<size_t, size_t>> SpeechFinder::find(const float* samples, size_t count, float speechLevel)
{
    half.resize(count / 2);
    for (size_t i = 0; i < half.size(); ++i)
        half[i] = 0.5f * (samples[2 * i] + samples[2 * i + 1]);

    const auto product = [](const float* a, const float* b)
    {
        float sums[8] = {};
        for (size_t i = 0; i < Frame; i += 8)
            for (size_t k = 0; k < 8; ++k)
                sums[k] += a[i + k] * b[i + k];
        float sum = 0.0f;
        for (const float part : sums)
            sum += part;
        return sum;
    };
    const float quietest = std::max(Quietest, 0.08f * speechLevel);
    const auto hasTone = [&](const float* frame)
    {
        const float own = product(frame, frame);
        if (own < quietest * quietest * Frame)
            return false;
        float before = 0.0f, last = 1.0f;
        for (size_t period = ShortestPeriod; period <= LongestPeriod; ++period)
        {
            const float other = product(frame + period, frame + period);
            const float now = product(frame, frame + period) / std::sqrt(own * other + 1e-12f);
            // A peak, not the slope that every low sound has at short periods
            if (last > Similar && last >= before && last >= now && period > ShortestPeriod + 1)
                return true;
            before = last;
            last = now;
        }
        return false;
    };

    std::vector<std::pair<size_t, size_t>> parts;
    size_t tone = 0;
    for (size_t at = 0; at + Frame + LongestPeriod <= half.size(); at += Hop)
    {
        tone = hasTone(&half[at]) ? tone + 1 : 0;
        if (tone < ShortestTone)
            continue;
        const size_t first = 2 * (at - (tone - 1) * Hop), end = std::min(count, 2 * (at + Frame) + RoomAfter);
        const size_t start = first > RoomBefore ? first - RoomBefore : 0;
        if (!parts.empty() && start <= parts.back().second)
            parts.back().second = std::max(parts.back().second, end);
        else
            parts.emplace_back(start, end);
    }
    return parts;
}

END_NAMESPACE_VOICE_FB_MODULE
