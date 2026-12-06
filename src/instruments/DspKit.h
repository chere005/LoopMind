#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

/** Small real-time DSP building blocks for the built-in instruments. Everything here is
    allocation-free after prepare(), branch-light and denormal-safe (the engine runs the
    callback with FTZ/DAZ, and every decaying state is snapped to zero at the end). */
namespace lm::dsp
{
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline float midiToHz (float note) noexcept { return 440.0f * std::exp2 ((note - 69.0f) * (1.0f / 12.0f)); }

/** exp(-6.9 / (t60 * sr)): the per-sample multiplier that falls 60 dB in t60 seconds. */
inline float decayCoeff (double t60Seconds, double sampleRate) noexcept
{
    return (float) std::exp (-6.907755 / (std::max (1.0e-4, t60Seconds) * sampleRate));
}

/** One-pole smoothing coefficient for a time constant in seconds. */
inline float onePoleCoeff (double seconds, double sampleRate) noexcept
{
    return (float) (1.0 - std::exp (-1.0 / (std::max (1.0e-5, seconds) * sampleRate)));
}

/** Pade tanh, exact at 0, saturating at +-1 (|x| > 3 is clipped). */
inline float fastTanh (float x) noexcept
{
    x = std::clamp (x, -3.0f, 3.0f);
    const auto x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

/** Sine table, 4096 points + guard, filled at static-init time (no heap). */
struct SineTable
{
    static constexpr int kSize = 4096;
    std::array<float, kSize + 1> table {};
    SineTable() noexcept
    {
        for (int i = 0; i <= kSize; ++i)
            table[(size_t) i] = (float) std::sin (6.283185307179586 * (double) i / (double) kSize);
    }
};
inline const SineTable kSineTable;

/** sin(2 pi phase), phase in [0, 1). */
inline float sine01 (float phase) noexcept
{
    const auto x = phase * (float) SineTable::kSize;
    auto i = (int) x;
    const auto f = x - (float) i;
    i &= SineTable::kSize - 1;
    const auto* t = kSineTable.table.data();
    return t[i] + f * (t[i + 1] - t[i]);
}

/** sin(2 pi phase) for any phase (wraps). */
inline float sineAny (float phase) noexcept
{
    phase -= (float) (int) phase;
    if (phase < 0.0f) phase += 1.0f;
    return sine01 (phase);
}

inline float wrap01 (float p) noexcept { return p >= 1.0f ? p - 1.0f : p; }

inline float polyBlep (float t, float dt) noexcept
{
    if (t < dt)
    {
        t /= dt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt)
    {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

/** xorshift32 white noise in [-1, 1). */
struct Noise
{
    uint32_t state = 0x9e3779b9u;
    float next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (float) (int32_t) state * (1.0f / 2147483648.0f);
    }
};

/** ADSR with a linear attack and exponential decay / release (times are T60s). */
struct Adsr
{
    enum class Stage : uint8_t { Idle, Attack, Decay, Sustain, Release };
    Stage stage = Stage::Idle;
    float level = 0.0f;
    float attackStep = 1.0f, decayK = 0.999f, sustain = 1.0f, releaseK = 0.999f;

    void set (double sr, float attackS, float decayS, float sustainLevel, float releaseS) noexcept
    {
        attackStep = (float) (1.0 / (std::max (0.001, (double) attackS) * sr));
        decayK = decayCoeff (std::max (0.005f, decayS), sr);
        sustain = std::clamp (sustainLevel, 0.0f, 1.0f);
        releaseK = decayCoeff (std::max (0.005f, releaseS), sr);
    }
    void noteOn (bool legatoKeepLevel = false) noexcept
    {
        if (! legatoKeepLevel)
            level = std::min (level, 1.0f);
        stage = Stage::Attack;
    }
    void noteOff() noexcept { if (stage != Stage::Idle) stage = Stage::Release; }
    bool active() const noexcept { return stage != Stage::Idle; }
    float next() noexcept
    {
        switch (stage)
        {
            case Stage::Attack:
                level += attackStep;
                if (level >= 1.0f) { level = 1.0f; stage = Stage::Decay; }
                break;
            case Stage::Decay:
                level = sustain + (level - sustain) * decayK;
                if (level - sustain < 1.0e-4f) { level = sustain; stage = Stage::Sustain; }
                if (sustain <= 0.0f && level < 1.0e-5f) { level = 0.0f; stage = Stage::Idle; }
                break;
            case Stage::Sustain:
                break;
            case Stage::Release:
                level *= releaseK;
                if (level < 1.0e-5f) { level = 0.0f; stage = Stage::Idle; }
                break;
            case Stage::Idle:
                break;
        }
        return level;
    }
};

/** TPT state-variable filter (Zavalishin / Simper). */
struct Svf
{
    float a1 = 0, a2 = 0, a3 = 0, k = 1.4f, ic1 = 0, ic2 = 0;
    void set (float cutoffHz, float q, double sr) noexcept
    {
        const auto fc = std::clamp (cutoffHz, 10.0f, (float) (sr * 0.45));
        const auto g = (float) std::tan (3.141592653589793 * (double) fc / sr);
        k = 1.0f / std::max (0.05f, q);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    void reset() noexcept { ic1 = ic2 = 0.0f; }
    /** Returns low-pass; band-pass in `bp`. */
    float process (float x, float& bp) noexcept
    {
        const auto v3 = x - ic2;
        const auto v1 = a1 * ic1 + a2 * v3;
        const auto v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        bp = v1;
        return v2;
    }
};

/** 4-pole TPT transistor-ladder low-pass: the zero-delay feedback is resolved with the
    linear estimate, then the ladder input (signal minus feedback) is tanh-saturated, so the
    filter drives warmly and self-oscillates (resonance >= 1) without ever blowing up. */
struct Ladder
{
    float G = 0.5f, inv1g = 0.5f, k = 0.0f, comp = 1.0f;
    float s1 = 0, s2 = 0, s3 = 0, s4 = 0;
    void set (float cutoffHz, float resonance01, double sr) noexcept
    {
        const auto fc = std::clamp (cutoffHz, 16.0f, (float) (sr * 0.42));
        const auto g = (float) std::tan (3.141592653589793 * (double) fc / sr);
        G = g / (1.0f + g);
        inv1g = 1.0f / (1.0f + g);
        // 4.0 is the linear self-oscillation point; the tanh in the loop keeps it bounded
        k = 4.0f * std::clamp (resonance01, 0.0f, 1.1f);
        comp = 1.0f + 0.5f * k;   // keep the pass band level as the resonance rises
    }
    void reset() noexcept { s1 = s2 = s3 = s4 = 0.0f; }
    float process (float x) noexcept
    {
        const auto G2 = G * G, G3 = G2 * G, G4 = G3 * G;
        const auto sigma = (G3 * s1 + G2 * s2 + G * s3 + s4) * inv1g;
        const auto y4est = (G4 * x * comp + sigma) / (1.0f + k * G4);
        const auto u = fastTanh (x * comp - k * y4est);
        auto stage = [this] (float in, float& s) noexcept
        {
            const auto v = (in - s) * G;
            const auto y = v + s;
            s = y + v;
            return y;
        };
        const auto y1 = stage (u, s1);
        const auto y2 = stage (y1, s2);
        const auto y3 = stage (y2, s3);
        return stage (y3, s4);
    }
};

/** One-pole low-pass / high-pass helpers. */
struct OnePole
{
    float a = 0.1f, z = 0.0f;
    void setCutoff (float hz, double sr) noexcept { a = (float) (1.0 - std::exp (-6.283185307179586 * std::max (1.0f, hz) / sr)); }
    float lp (float x) noexcept { z += a * (x - z); return z; }
    float hp (float x) noexcept { return x - lp (x); }
};

/** Fractional delay line (power-of-two buffer, allocated in prepare). */
struct DelayLine
{
    std::vector<float> buffer;
    int mask = 0, write = 0;
    void prepare (int maxSamples)
    {
        int size = 1;
        while (size < maxSamples + 4) size <<= 1;
        buffer.assign ((size_t) size, 0.0f);
        mask = size - 1;
        write = 0;
    }
    void reset() noexcept { std::fill (buffer.begin(), buffer.end(), 0.0f); }
    void push (float x) noexcept { buffer[(size_t) write] = x; write = (write + 1) & mask; }
    /** Sample `delay` samples ago (>= 1). */
    float read (float delay) noexcept
    {
        const auto d = std::max (1.0f, delay);
        const auto di = (int) d;
        const auto f = d - (float) di;
        const auto i0 = (write - di) & mask;
        const auto i1 = (i0 - 1) & mask;
        return buffer[(size_t) i0] + f * (buffer[(size_t) i1] - buffer[(size_t) i0]);
    }
    float readInt (int delay) const noexcept { return buffer[(size_t) ((write - delay) & mask)]; }
};

/** Stereo chorus / ensemble: 1-3 modulated taps per side. */
struct Chorus
{
    DelayLine left, right;
    double sr = 48000.0;
    float phase = 0.0f, fastPhase = 0.0f;
    float rate = 0.6f, fastRate = 0.0f, depthMs = 2.5f, baseMs = 8.0f;
    int taps = 1;

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        left.prepare ((int) (0.05 * sr));
        right.prepare ((int) (0.05 * sr));
    }
    void reset() noexcept { left.reset(); right.reset(); }
    void configure (int numTaps, float rateHz, float depthMilliseconds, float baseMilliseconds, float fastRateHz = 0.0f) noexcept
    {
        taps = std::clamp (numTaps, 1, 3);
        rate = rateHz;
        depthMs = depthMilliseconds;
        baseMs = baseMilliseconds;
        fastRate = fastRateHz;
    }
    /** In-place, `mix` 0..1 (equal-ish power: dry stays, wet is added). */
    void process (float* l, float* r, int n, float mix) noexcept
    {
        if (mix <= 0.0001f)
        {
            for (int i = 0; i < n; ++i) { left.push (l[i]); right.push (r[i]); }
            return;
        }
        const auto inc = rate / (float) sr;
        const auto fastInc = fastRate / (float) sr;
        const auto msToSamples = (float) sr * 0.001f;
        const auto wetGain = mix * (taps == 1 ? 0.7f : 0.5f);
        const auto dryGain = 1.0f - 0.35f * mix;
        for (int i = 0; i < n; ++i)
        {
            left.push (l[i]);
            right.push (r[i]);
            phase = wrap01 (phase + inc);
            fastPhase = wrap01 (fastPhase + fastInc);
            float wl = 0.0f, wr = 0.0f;
            for (int t = 0; t < taps; ++t)
            {
                const auto offset = (float) t / (float) taps;
                const auto modL = sineAny (phase + offset) + 0.25f * sineAny (fastPhase + offset);
                const auto modR = sineAny (phase + offset + 0.25f) + 0.25f * sineAny (fastPhase + offset + 0.33f);
                wl += left.read ((baseMs + depthMs * modL) * msToSamples);
                wr += right.read ((baseMs + depthMs * modR) * msToSamples);
            }
            l[i] = l[i] * dryGain + wl * wetGain;
            r[i] = r[i] * dryGain + wr * wetGain;
        }
    }
};

/** Compact stereo FDN reverb: two input diffusers + four delay lines with a Householder
    matrix and damping. ~40 operations per sample. */
struct Reverb
{
    std::array<DelayLine, 4> lines;
    std::array<DelayLine, 2> diffusers;
    std::array<int, 4> lengths {};
    std::array<int, 2> diffLengths {};
    std::array<float, 4> gains {}, damp {};
    double sr = 48000.0;
    float t60 = 1.8f, damping = 0.35f;

    /** `size` scales the delay lengths (1 = a room; ~0.4 = a dense, short body). */
    void prepare (double sampleRate, double size = 1.0)
    {
        sr = sampleRate;
        constexpr double ms[4] { 31.3, 37.9, 43.1, 49.7 };
        for (size_t i = 0; i < 4; ++i)
        {
            lengths[i] = std::max (8, (int) (ms[i] * size * 0.001 * sr));
            lines[i].prepare (lengths[i] + 2);
        }
        diffLengths = { (int) (0.0047 * sr), (int) (0.0113 * sr) };
        for (size_t i = 0; i < 2; ++i)
            diffusers[i].prepare (diffLengths[i] + 2);
        setDecay (t60, damping);
    }
    void reset() noexcept
    {
        for (auto& l : lines) l.reset();
        for (auto& d : diffusers) d.reset();
        damp.fill (0.0f);
    }
    void setDecay (float seconds, float dampingAmount) noexcept
    {
        t60 = seconds;
        damping = std::clamp (dampingAmount, 0.0f, 0.95f);
        for (size_t i = 0; i < 4; ++i)
            gains[i] = (float) std::pow (10.0, -3.0 * (double) lengths[i] / (std::max (0.1, (double) seconds) * sr));
    }
    /** Adds the wet signal of (l + r) into l / r at `mix`. */
    void process (float* l, float* r, int n, float mix) noexcept
    {
        if (mix <= 0.0001f)
            return;
        for (int i = 0; i < n; ++i)
        {
            auto x = (l[i] + r[i]) * 0.5f;
            for (size_t d = 0; d < 2; ++d)
            {
                const auto delayed = diffusers[d].readInt (diffLengths[d]);
                const auto v = x + 0.6f * delayed;
                diffusers[d].push (v);
                x = delayed - 0.6f * v;
            }
            float o[4];
            for (size_t k = 0; k < 4; ++k)
            {
                const auto raw = lines[k].readInt (lengths[k]);
                damp[k] += (1.0f - damping) * (raw - damp[k]);
                o[k] = damp[k] * gains[k];
            }
            const auto sum = (o[0] + o[1] + o[2] + o[3]) * 0.5f;
            for (size_t k = 0; k < 4; ++k)
                lines[k].push (o[k] - sum + x);
            l[i] += mix * (o[0] + o[2]) * 0.6f;
            r[i] += mix * (o[1] + o[3]) * 0.6f;
        }
    }
};
} // namespace lm::dsp
