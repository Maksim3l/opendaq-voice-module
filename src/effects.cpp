#include <voice_fb_module/effects.h>
#include <algorithm>
#include <cmath>

BEGIN_NAMESPACE_VOICE_FB_MODULE

namespace
{

constexpr double Pi = 3.14159265358979323846;

float fromDb(double db)
{
    return static_cast<float>(std::pow(10.0, db / 20.0));
}

float smoothing(double seconds, double sampleRate)
{
    return static_cast<float>(1.0 - std::exp(-1.0 / (std::max(seconds, 1e-5) * sampleRate)));
}

class NoiseGate final : public Effect
{
public:
    void prepare(double rate) override
    {
        sampleRate = rate;
        level = gain = 0.0f;
        open = false;
        hold = 0;
    }

    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        const float openAt = fromDb(values[0]);
        const float closeAt = openAt * 0.6f;  // about 4 dB lower, so the gate does not flutter
        const float attack = smoothing(values[1] / 1000.0, sampleRate);
        const float release = smoothing(values[2] / 1000.0, sampleRate);
        const float fall = smoothing(0.01, sampleRate);

        for (size_t i = 0; i < count; ++i)
        {
            const float now = std::fabs(input[i]);
            level = now > level ? now : level + (now - level) * fall;
            if (level > openAt)
            {
                open = true;
                hold = static_cast<int>(0.03 * sampleRate);
            }
            else if (level < closeAt && --hold <= 0)
            {
                hold = 0;
                open = false;
            }
            gain += open ? (1.0f - gain) * attack : -gain * release;
            output[i] = input[i] * gain;
        }
    }

private:
    double sampleRate = 48000.0;
    float level = 0.0f;
    float gain = 0.0f;
    bool open = false;
    int hold = 0;
};

class PitchShift final : public Effect
{
public:
    void prepare(double rate) override
    {
        shifter.prepare(rate);
        sampleRate = rate;
        average = bend = 0.0;
        heard = sounding = pause = lift = 0.0;
    }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        for (size_t at = 0; at < count; at += Step)
        {
            const size_t part = std::min(Step, count - at);
            const double melody = followMelody(part / sampleRate) * (values[3] - 1.0) + followLift(part / sampleRate) * values[4];
            const double ratio = std::pow(2.0, values[0] / 12.0);
            // Without KeepVoiceSize the formants move along, as when a tape runs at another speed.
            shifter.process(input + at, output + at, part, ratio * std::pow(2.0, melody / 12.0),
                            std::pow(ratio, 1.0 - values[1]) / values[2]);
        }
    }

private:
    static constexpr size_t Step = 128;
    static constexpr double MostBend = 7.0;

    /// How many semitones the voice is above or below its own average right now.
    double followMelody(double seconds)
    {
        const double period = shifter.detectedPeriod();
        double wanted = 0.0;
        if (period > 0.0)
        {
            const double pitch = 12.0 * std::log2(sampleRate / period);
            // Learn the average quickly at first, then over a few sentences.
            heard += seconds;
            const double distance = heard <= seconds ? 0.0 : pitch - average;
            average = heard <= seconds ? pitch : average + distance * std::min(1.0, seconds / std::min(heard, 4.0));
            wanted = std::clamp(pitch - average, -MostBend, MostBend);
        }
        // Slow enough that one wrong reading does not make the voice jump
        bend += (wanted - bend) * (1.0 - std::exp(-seconds / (period > 0.0 ? 0.025 : 0.15)));
        return bend;
    }

    /// From 0 to 1 while one sound is held, so long vowels glide and short ones stay as they are.
    double followLift(double seconds)
    {
        if (shifter.detectedPeriod() > 0.0)
        {
            sounding += seconds;
            pause = 0.0;
        }
        else if ((pause += seconds) > 0.05)
            sounding = 0.0;
        const double part = std::clamp((sounding - 0.1) / 0.4, 0.0, 1.0);
        lift += (part * part * (3.0 - 2.0 * part) - lift) * (1.0 - std::exp(-seconds / 0.03));
        return lift;
    }

    GrainShifter shifter;
    double sampleRate = 48000.0;
    double average = 0.0, bend = 0.0, heard = 0.0;
    double sounding = 0.0, pause = 0.0, lift = 0.0;
};

/// Pulls the voice onto the notes of a scale.
class Autotune final : public Effect
{
public:
    void prepare(double rate) override
    {
        shifter.prepare(rate);
        sampleRate = rate;
        note = glide = 0.0;
        shift = 0.0;
        singing = false;
    }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        for (size_t at = 0; at < count; at += Step)
        {
            const size_t part = std::min(Step, count - at);
            shifter.process(input + at, output + at, part, std::pow(2.0, follow(part / sampleRate, values) / 12.0), 1.0);
        }
    }

private:
    static constexpr size_t Step = 128;

    double follow(double seconds, const std::vector<float>& values)
    {
        const double period = shifter.detectedPeriod();
        if (period <= 0.0)
        {
            singing = false;
            shift *= std::exp(-seconds / 0.05);
            return shift;
        }
        const double pitch = 69.0 + 12.0 * std::log2(sampleRate / period / 440.0);
        const double nearest = nearestNote(pitch, values[2] > 0.5f);
        // Stay on a note until the voice is clearly closer to another one
        if (!singing || std::fabs(pitch - nearest) + 0.3 < std::fabs(pitch - note))
            note = nearest;
        if (!singing)
            glide = values[1] > 1.0f ? pitch : note;
        singing = true;
        glide += (note - glide) * (1.0 - std::exp(-seconds / std::max(values[1] / 1000.0, 1e-4)));
        shift += ((glide - pitch) * values[0] - shift) * (1.0 - std::exp(-seconds / 0.004));
        return shift = std::clamp(shift, -7.0, 7.0);
    }

    static double nearestNote(double pitch, bool allNotes)
    {
        if (allNotes)
            return std::round(pitch);
        // C, D, E, G and A: far enough apart to be heard as a tune
        double best = pitch, distance = 100.0;
        for (int candidate = static_cast<int>(pitch) - 3; candidate <= static_cast<int>(pitch) + 4; ++candidate)
        {
            const int step = ((candidate % 12) + 12) % 12;
            if ((step == 0 || step == 2 || step == 4 || step == 7 || step == 9) && std::fabs(candidate - pitch) < distance)
            {
                best = candidate;
                distance = std::fabs(candidate - pitch);
            }
        }
        return best;
    }

    GrainShifter shifter;
    double sampleRate = 48000.0;
    double note = 0.0, glide = 0.0, shift = 0.0;
    bool singing = false;
};

/// Speaks on one note, with the ring of a metal tube.
class Robot final : public Effect
{
public:
    void prepare(double rate) override
    {
        shifter.prepare(rate);
        sampleRate = rate;
        ratio = 1.0;
        tube.assign(static_cast<size_t>(rate / 40.0) + 2, 0.0f);
        at = 0;
    }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        const double pitch = values[0];
        const size_t length = std::clamp<size_t>(static_cast<size_t>(sampleRate / pitch / 2.0), 1, tube.size() - 1);
        const float metal = values[1], ring = 0.85f * metal;
        for (size_t done = 0; done < count; done += Step)
        {
            const size_t part = std::min(Step, count - done);
            const double period = shifter.detectedPeriod();
            const double wanted = period > 0.0 ? std::clamp(pitch * period / sampleRate, 0.25, 4.0) : 1.0;
            ratio += (wanted - ratio) * (1.0 - std::exp(-static_cast<double>(part) / sampleRate / 0.004));
            shifter.process(input + done, output + done, part, ratio, 1.0);
        }
        for (size_t i = 0; i < count; ++i)
        {
            const float back = tube[(at + tube.size() - length) % tube.size()];
            const float sound = output[i] + ring * back;
            tube[at] = sound;
            at = (at + 1) % tube.size();
            output[i] = std::tanh(sound * (1.0f - 0.55f * metal));
        }
    }

private:
    static constexpr size_t Step = 128;
    GrainShifter shifter;
    double sampleRate = 48000.0, ratio = 1.0;
    std::vector<float> tube;
    size_t at = 0;
};

/// The echo of a room, from a bathroom to a stadium. The network is the public domain Freeverb.
class Hall final : public Effect
{
public:
    void prepare(double rate) override
    {
        static constexpr double Combs[] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}, Spreads[] = {556, 441, 341, 225};
        combs.clear();
        spreads.clear();
        for (const double length : Combs)
            combs.push_back({std::vector<float>(static_cast<size_t>(length * rate / 44100.0) + 1), 0, 0.0f});
        for (const double length : Spreads)
            spreads.push_back({std::vector<float>(static_cast<size_t>(length * rate / 44100.0) + 1), 0, 0.0f});
        before.assign(static_cast<size_t>(0.12 * rate) + 2, 0.0f);
        at = 0;
        sampleRate = rate;
    }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        const float size = values[0], soft = values[1], amount = values[2];
        const float again = 0.7f + 0.27f * size;
        // A larger room answers later
        const size_t wait = static_cast<size_t>((0.005 + 0.1 * size) * sampleRate);
        for (size_t i = 0; i < count; ++i)
        {
            const float x = std::isfinite(input[i]) ? input[i] : 0.0f;
            before[at] = x;
            const float sound = 0.03f * before[(at + before.size() - wait) % before.size()];
            at = (at + 1) % before.size();
            float echo = 0.0f;
            for (Line& line : combs)
            {
                float& cell = line.samples[line.at];
                echo += cell;
                line.last += (cell - line.last) * (1.0f - 0.8f * soft);
                if (std::fabs(line.last) < 1e-15f)
                    line.last = 0.0f;
                cell = sound + line.last * again;
                line.at = (line.at + 1) % line.samples.size();
            }
            for (Line& line : spreads)
            {
                float& cell = line.samples[line.at];
                const float back = cell;
                cell = echo + 0.5f * back;
                echo = back - echo;
                line.at = (line.at + 1) % line.samples.size();
            }
            output[i] = x + 3.0f * amount * echo;
        }
    }

private:
    struct Line
    {
        std::vector<float> samples;
        size_t at;
        float last;
    };
    std::vector<Line> combs, spreads;
    std::vector<float> before;
    size_t at = 0;
    double sampleRate = 48000.0;
};

class FormantShift final : public Effect
{
public:
    void prepare(double rate) override { shifter.prepare(rate); }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        // A larger speaker has lower formants.
        shifter.process(input, output, count, 1.0, 1.0 / values[0]);
    }

private:
    GrainShifter shifter;
};

// Second order filters after the Audio EQ Cookbook.
struct Filter
{
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    void set(double c0, double c1, double c2, double d0, double d1, double d2)
    {
        b0 = static_cast<float>(c0 / d0);
        b1 = static_cast<float>(c1 / d0);
        b2 = static_cast<float>(c2 / d0);
        a1 = static_cast<float>(d1 / d0);
        a2 = static_cast<float>(d2 / d0);
    }
    void highPass(double frequency, double q, double rate)
    {
        const double w = 2.0 * Pi * frequency / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
        set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + alpha, -2 * c, 1 - alpha);
    }
    void lowPass(double frequency, double q, double rate)
    {
        const double w = 2.0 * Pi * frequency / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
        set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + alpha, -2 * c, 1 - alpha);
    }
    void peak(double frequency, double q, double db, double rate)
    {
        const double w = 2.0 * Pi * frequency / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q), a = std::pow(10.0, db / 40.0);
        set(1 + alpha * a, -2 * c, 1 - alpha * a, 1 + alpha / a, -2 * c, 1 - alpha / a);
    }
    float run(float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/// People behind the speaker. Everyone in the crowd says random pieces of the recording, so it never repeats.
class Background final : public Effect
{
public:
    void prepare(double rate) override
    {
        sampleRate = rate;
        wall[0] = wall[1] = Filter{};
        lastMuffled = -1.0f;
        voice = place = 0.0;
        for (Person& person : people)
            person = Person{};
    }
    void useSound(std::shared_ptr<const std::vector<float>> sound) override
    {
        recording = std::move(sound);
        place = 0.0;
        for (Person& person : people)
            person = Person{};
        double sum = 0.0;
        for (const float sample : *recording)
            sum += sample * sample;
        // Every recording starts equally loud
        level = sum > 0.0 ? static_cast<float>(0.1 / std::sqrt(sum / static_cast<double>(recording->size()))) : 0.0f;
    }
    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        const int crowd = static_cast<int>(std::lround(values[1]));
        if (values[2] != lastMuffled)
        {
            lastMuffled = values[2];
            const double top = std::min(0.45 * sampleRate, 9000.0 * std::pow(0.07, lastMuffled));
            wall[0].lowPass(top, 0.541, sampleRate);
            wall[1].lowPass(top, 1.307, sampleRate);
        }
        const float loud = level * fromDb(values[0] + 20.0) * (crowd > 0 ? 1.0f / std::sqrt(static_cast<float>(crowd)) : 1.0f);
        const float rise = smoothing(0.02, sampleRate), fall = smoothing(0.6, sampleRate);
        const bool playing = recording && recording->size() > SoundRate / 2;
        const double step = SoundRate / sampleRate;
        for (size_t i = 0; i < count; ++i)
        {
            const float x = std::isfinite(input[i]) ? input[i] : 0.0f;
            float sound = 0.0f;
            if (playing && crowd == 0)
                sound = loop(step);
            else if (playing)
                for (int k = 0; k < crowd; ++k)
                    sound += speak(people[k], step);
            sound = loud * wall[1].run(wall[0].run(sound));
            // Make way for the speaker: half as loud, back again after a moment
            const float size = std::fabs(x);
            voice += (size - voice) * (size > voice ? rise : fall);
            const float speaking = std::clamp(static_cast<float>(voice) / 0.05f, 0.0f, 1.0f);
            output[i] = x + sound * (1.0f - 0.6f * values[3] * speaking);
        }
    }

private:
    static constexpr int Most = 60;
    struct Person
    {
        double at = 0.0, speed = 1.0;
        int length = 0, done = 0; // samples, silent while done is below 0
        float loudness = 0.0f;
    };

    float random()
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    }
    float read(double position) const
    {
        const size_t size = recording->size(), first = static_cast<size_t>(position) % size;
        const float part = static_cast<float>(position - std::floor(position));
        return (*recording)[first] * (1.0f - part) + (*recording)[(first + 1) % size] * part;
    }
    float speak(Person& person, double step)
    {
        if (person.done >= person.length)
        {
            const bool isNew = person.length == 0;
            person.length = static_cast<int>((1.0f + 4.0f * random()) * sampleRate);
            // A pause between two sentences, but at the start everyone is already talking
            person.done = isNew ? static_cast<int>(random() * 0.8f * person.length) : -static_cast<int>(random() * 1.5f * sampleRate);
            person.at = random() * static_cast<double>(recording->size());
            person.speed = 0.9 + 0.2 * random();
            const float near = random();
            person.loudness = 0.35f + 1.1f * near * near;
        }
        if (person.done++ < 0)
            return 0.0f;
        const float fade = static_cast<float>(0.15 * sampleRate);
        const float edge = std::min({1.0f, person.done / fade, std::max(0, person.length - person.done) / fade});
        person.at += step * person.speed;
        return read(person.at) * person.loudness * edge;
    }
    // The recording as it is, with its end faded into its start
    float loop(double step)
    {
        const double size = static_cast<double>(recording->size()), blend = std::min(size / 4.0, 1.0 * SoundRate);
        place += step;
        if (place >= size)
            place -= size - blend;
        const double left = size - place;
        if (left >= blend)
            return read(place);
        const float part = static_cast<float>(left / blend);
        return read(place) * std::sqrt(part) + read(blend - left) * std::sqrt(1.0f - part);
    }

    double sampleRate = 48000.0;
    std::shared_ptr<const std::vector<float>> recording;
    std::array<Person, Most> people;
    Filter wall[2];
    float level = 0.0f, lastMuffled = -1.0f;
    double voice = 0.0, place = 0.0;
    uint32_t seed = 1;
};

// Narrow band, heavy compression and valve-like distortion, with optional static.
class OldRadio final : public Effect
{
public:
    void prepare(double rate) override
    {
        sampleRate = rate;
        lowCut[0] = lowCut[1] = highCut[0] = highCut[1] = presence = hornPeak = smooth = dcBlock = hiss = Filter{};
        presence.peak(2500.0, 0.8, 5.0, rate);
        smooth.lowPass(std::min(7000.0, 0.45 * rate), 0.7, rate);
        dcBlock.highPass(80.0, 0.7, rate);
        hiss.lowPass(std::min(3000.0, 0.45 * rate), 0.7, rate);
        envelope = crackle = 0.0f;
        speech = QuietestSpeech;
        lastLow = lastHigh = lastHorn = 0.0f;
    }

    void process(const float* input, float* output, size_t count, const std::vector<float>& values) override
    {
        const float low = values[0], high = values[1], compression = values[2], drive = values[3], noise = values[4], horn = values[5];
        if (low != lastLow || high != lastHigh)
        {
            // The two Q values make one fourth order Butterworth filter.
            const double top = std::min<double>(high, 0.45 * sampleRate);
            lowCut[0].highPass(low, 0.541, sampleRate);
            lowCut[1].highPass(low, 1.307, sampleRate);
            highCut[0].lowPass(top, 0.541, sampleRate);
            highCut[1].lowPass(top, 1.307, sampleRate);
            lastLow = low;
            lastHigh = high;
        }
        if (horn != lastHorn)
        {
            hornPeak.peak(1250.0, 1.4, horn, sampleRate);
            lastHorn = horn;
        }
        const float attack = smoothing(0.004, sampleRate), release = smoothing(0.15, sampleRate);
        const float slope = 0.85f * compression;  // 1 would hold every sound at one level
        const float speechRise = smoothing(0.05, sampleRate), speechFall = smoothing(3.0, sampleRate);
        const float push = 1.0f + 7.0f * drive;
        const float bias = 0.15f * drive;
        const float level = 0.35f / std::tanh(0.35f * push);

        for (size_t i = 0; i < count; ++i)
        {
            float x = std::isfinite(input[i]) ? input[i] : 0.0f;
            x = hornPeak.run(presence.run(highCut[1].run(highCut[0].run(lowCut[1].run(lowCut[0].run(x))))));

            const float now = std::fabs(x);
            envelope += (now - envelope) * (now > envelope ? attack : release);
            // Bring the voice to one level first, so a quiet microphone sounds the same as a loud one.
            speech = std::max(QuietestSpeech, speech + (envelope - speech) * (envelope > speech ? speechRise : speechFall));
            const float relative = envelope / speech;
            x *= 0.22f / speech;
            // Even out the voice, but turn down what is far below it. Lifting that would only bring up noise.
            if (relative > NoiseLimit)
                x *= std::pow(relative, -0.6f * slope);
            else
                x *= std::pow(NoiseLimit, -0.6f * slope) * (relative / NoiseLimit) * (relative / NoiseLimit);

            x = dcBlock.run(level * (std::tanh(push * x + bias) - std::tanh(bias)));
            if (noise > 0.0f)
            {
                if (random() > 0.9998f)
                    crackle = 0.5f * random();
                crackle *= 0.97f;
                x += noise * (0.12f * hiss.run(random()) + crackle);
            }
            output[i] = smooth.run(x);
        }
    }

private:
    float random()
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<int32_t>(state)) / 2147483648.0f;
    }

    static constexpr float QuietestSpeech = 0.004f;
    static constexpr float NoiseLimit = 0.3f;  // about 10 dB under the voice

    double sampleRate = 48000.0;
    float speech = QuietestSpeech;
    Filter lowCut[2], highCut[2], presence, hornPeak, smooth, dcBlock, hiss;
    float envelope = 0.0f, crackle = 0.0f, lastLow = 0.0f, lastHigh = 0.0f, lastHorn = 0.0f;
    uint32_t state = 1;
};

template <typename T>
std::unique_ptr<Effect> make()
{
    return std::make_unique<T>();
}

}

const std::vector<EffectDefinition>& effectDefinitions()
{
    static const std::vector<EffectDefinition> definitions = {
        {"VoiceNoiseGate", "Noise Gate", "Silences the signal while it is quieter than the threshold",
         {{"Threshold", "dB", -45.0, -80.0, 0.0}, {"Attack", "ms", 2.0, 0.1, 100.0}, {"Release", "ms", 80.0, 5.0, 1000.0}}, false, &make<NoiseGate>},
        {"VoicePitchShift", "Pitch Shift", "Makes a voice higher or lower",
         {{"Semitones", "", 0.0, -12.0, 12.0}, {"KeepVoiceSize", "", 1.0, 0.0, 1.0, true},
          // The same as a Formant Shift block behind this one, without its delay.
          {"VoiceSize", "", 1.0, 0.6, 1.6},
          // Above 1 the voice rises and falls more than the speaker does, below 1 less.
          {"Melody", "", 1.0, 0.0, 3.0},
          // Semitones that a held sound glides up, or down below 0
          {"Lift", "", 0.0, -8.0, 8.0}}, true, &make<PitchShift>},
        {"VoiceAutotune", "Autotune", "Pulls the voice onto musical notes",
         {{"Strength", "", 1.0, 0.0, 1.0}, {"Speed", "ms", 10.0, 0.0, 300.0}, {"AllNotes", "", 0.0, 0.0, 1.0, true}}, true, &make<Autotune>},
        {"VoiceFormantShift", "Formant Shift", "Makes the speaker sound larger or smaller at the same pitch",
         {{"Size", "", 1.0, 0.6, 1.6}}, true, &make<FormantShift>},
        {"VoiceRobot", "Robot", "Speaks on one note, like a machine",
         {{"Pitch", "Hz", 110.0, 50.0, 300.0}, {"Metal", "", 0.5, 0.0, 1.0}}, true, &make<Robot>},
        {"VoiceHall", "Hall", "Adds the echo of a room, from a bathroom to a stadium",
         {{"Size", "", 0.6, 0.0, 1.0}, {"Softness", "", 0.4, 0.0, 1.0}, {"Echo", "", 0.35, 0.0, 1.0}}, false, &make<Hall>},
        {"VoiceBackground", "Background", "Puts a crowd or another recording behind the voice",
         {{"Loudness", "dB", -26.0, -60.0, 0.0},
          // 0 plays the recording as it is, over and over
          {"People", "", 30.0, 0.0, 60.0},
          {"Muffled", "", 0.4, 0.0, 1.0}, {"MakeWay", "", 1.0, 0.0, 1.0, true}}, false, &make<Background>, "crowd.wav"},
        {"VoiceOldRadio", "Old Radio", "Sounds like an announcer on a 1950s radio",
         {{"LowCut", "Hz", 280.0, 50.0, 1000.0}, {"HighCut", "Hz", 3800.0, 1500.0, 8000.0}, {"Compression", "", 0.6, 0.0, 1.0},
          {"Drive", "", 0.15, 0.0, 1.0}, {"Static", "", 0.0, 0.0, 1.0},
          // The narrow, nasal ring of an old horn speaker
          {"Horn", "dB", 6.0, 0.0, 15.0}}, true, &make<OldRadio>},
    };
    return definitions;
}

END_NAMESPACE_VOICE_FB_MODULE
