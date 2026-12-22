#include <voice_fb_module/effects.h>
#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_VOICE_FB_MODULE

static constexpr double Pi = 3.14159265358979323846;
static constexpr double LowestPitch = 70.0;
static constexpr double HighestPitch = 500.0;
// Grain spacing for noise such as "s", which has no pitch.
static constexpr double UnvoicedSeconds = 0.005;

void GrainShifter::prepare(double rate)
{
    sampleRate = rate;
    history.assign(Size, 0.0f);
    sum.assign(Size, 0.0f);
    coarse.assign(Size, 0.0f);
    // Starting one buffer in keeps every read index positive.
    received = Size;
    coarseCount = Size;
    coarseSum = 0.0f;
    period = UnvoicedSeconds * rate;
    mark = static_cast<double>(received) - 4.0 * period;
    nextGrain = static_cast<double>(received);
    voiced = markIsVoiced = false;
}

float GrainShifter::at(double position) const
{
    const double whole = std::floor(position);
    const auto i = static_cast<size_t>(whole);
    const auto t = static_cast<float>(position - whole);
    const float a = history[(i - 1) & Mask], b = history[i & Mask], c = history[(i + 1) & Mask], d = history[(i + 2) & Mask];
    const float c1 = 0.5f * (c - a);
    const float c2 = a - 2.5f * b + 2.0f * c - 0.5f * d;
    const float c3 = 0.5f * (d - a) + 1.5f * (b - c);
    return ((c3 * t + c2) * t + c1) * t + b;
}

void GrainShifter::detect()
{
    const double coarseRate = sampleRate / Decimation;
    const int shortest = static_cast<int>(coarseRate / HighestPitch);
    const int longest = static_cast<int>(coarseRate / LowestPitch) + 1;
    const int window = static_cast<int>(coarseRate * 0.021);

    const auto sample = [this](int64_t back) { return coarse[static_cast<size_t>(coarseCount - 1 - back) & Mask]; };

    double energy = 0.0;
    for (int i = 0; i < window; ++i)
        energy += sample(i) * sample(i);
    if (energy / window < 1e-7)
    {
        voiced = false;
        return;
    }

    std::vector<double>& match = matches;
    match.assign(static_cast<size_t>(longest) + 2, 0.0);
    double best = 0.0;
    for (int lag = shortest - 1; lag <= longest + 1; ++lag)
    {
        double product = 0.0, shifted = 0.0;
        for (int i = 0; i < window; ++i)
        {
            const float other = sample(i + lag);
            product += sample(i) * other;
            shifted += other * other;
        }
        match[static_cast<size_t>(lag)] = 2.0 * product / (energy + shifted + 1e-12);
        if (lag >= shortest && lag <= longest)
            best = std::max(best, match[static_cast<size_t>(lag)]);
    }

    voiced = false;
    if (best < 0.6)
        return;
    // The first strong peak is the pitch. Later ones are its multiples.
    for (int lag = shortest; lag <= longest; ++lag)
    {
        const double here = match[lag], before = match[lag - 1], after = match[lag + 1];
        if (here < 0.85 * best || here < before || here < after)
            continue;
        const double curve = before - 2.0 * here + after;
        const double shift = std::fabs(curve) > 1e-12 ? 0.5 * (before - after) / curve : 0.0;
        period = (lag + std::clamp(shift, -0.5, 0.5)) * Decimation;
        voiced = true;
        return;
    }
}

double GrainShifter::similarity(double first, double second, double length) const
{
    double product = 0.0, a = 1e-12, b = 1e-12;
    const auto start = static_cast<int64_t>(std::lround(first - length / 2.0));
    const auto other = static_cast<int64_t>(std::lround(second - length / 2.0));
    for (int64_t i = 0; i < static_cast<int64_t>(length); i += 2)
    {
        const float x = history[static_cast<size_t>(start + i) & Mask];
        const float y = history[static_cast<size_t>(other + i) & Mask];
        product += x * y;
        a += x * x;
        b += y * y;
    }
    return product / std::sqrt(a * b);
}

// Moves the mark period by period to the newest place where a whole grain can be read.
void GrainShifter::advanceMark(double reach)
{
    const double newest = static_cast<double>(received) - 4.0;
    if (newest - mark > Size / 4.0)
        mark = newest - reach - 2.0 * period;

    const double slack = voiced ? 0.15 * period : 0.0;
    while (mark + period + slack + std::max(reach, 0.5 * period) <= newest)
    {
        const double next = mark + period;
        if (!voiced)
        {
            mark = next;
            markIsVoiced = false;
            continue;
        }
        double chosen = next;
        if (!markIsVoiced)
        {
            // First period of a voiced sound: centre the grains on its loudest point.
            float loudest = -1.0f;
            for (double p = next - 0.5 * period; p <= next + slack; p += 1.0)
            {
                const float level = std::fabs(history[static_cast<size_t>(p) & Mask]);
                if (level > loudest)
                {
                    loudest = level;
                    chosen = p;
                }
            }
            markIsVoiced = true;
        }
        else
        {
            double best = -2.0;
            for (double offset = -std::floor(slack); offset <= slack; offset += 1.0)
            {
                const double match = similarity(mark, next + offset, period) - 0.02 * std::fabs(offset) / (slack + 1.0);
                if (match > best)
                {
                    best = match;
                    chosen = next + offset;
                }
            }
        }
        mark = std::max(chosen, mark + 1.0);
    }
}

double GrainShifter::layGrain(double pitch, double formant)
{
    if (!voiced)
        period = UnvoicedSeconds * sampleRate;
    const double half = period;
    advanceMark(half * formant);

    const double ratio = voiced ? pitch : 1.0;
    const auto gain = static_cast<float>(1.0 / std::sqrt(ratio));
    const auto start = static_cast<int64_t>(std::ceil(nextGrain));
    const double centre = nextGrain + half;
    for (int64_t out = start; static_cast<double>(out) < nextGrain + 2.0 * half; ++out)
    {
        const double distance = static_cast<double>(out) - centre;
        const auto window = static_cast<float>(0.5 + 0.5 * std::cos(Pi * distance / half));
        sum[static_cast<size_t>(out) & Mask] += gain * window * at(mark + distance * formant);
    }
    return half / ratio;
}

void GrainShifter::process(const float* input, float* output, size_t count, double pitch, double formant)
{
    for (size_t i = 0; i < count; ++i)
    {
        const float sample = std::isfinite(input[i]) ? input[i] : 0.0f;
        history[static_cast<size_t>(received) & Mask] = sample;
        coarseSum += sample;
        if ((received + 1) % Decimation == 0)
        {
            coarse[static_cast<size_t>(coarseCount++) & Mask] = coarseSum / Decimation;
            coarseSum = 0.0f;
        }
        if (received % 256 == 0)
            detect();

        while (nextGrain <= static_cast<double>(received))
            nextGrain += layGrain(pitch, formant);

        float& out = sum[static_cast<size_t>(received) & Mask];
        output[i] = out;
        out = 0.0f;
        ++received;
    }
}

END_NAMESPACE_VOICE_FB_MODULE
