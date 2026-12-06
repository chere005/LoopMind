#pragma once

// Offline tone analysis shared by the LoopMindRender tool and the tone tests: a synthetic
// DI guitar (Karplus-Strong strings through a bridge humbucker), a stack renderer and
// loudness / spectrum metrics.

#include "engine/MixerFx.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace tonerig
{
using namespace lm;
constexpr double pi = std::numbers::pi;

struct Stereo
{
    std::vector<float> left, right;
    size_t size() const noexcept { return left.size(); }
};

/** Deterministic noise (xorshift). */
struct Noise
{
    uint32_t state = 0x9e3779b9u;
    float next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (float) ((double) state / 4294967295.0 * 2.0 - 1.0);
    }
};

inline double midiHz (int note) { return 440.0 * std::pow (2.0, (note - 69) / 12.0); }

/** One plucked string, added into `out` from `start`. Extended Karplus-Strong: a pick-shaped
    noise burst with a pluck-position comb, a loss filter and an all-pass tuner. `decay` is
    the T60 in seconds; a short decay with extra damping is a palm mute. */
inline void pluck (std::vector<float>& out, double rate, double startSeconds, int note, float velocity,
                   double decaySeconds, double brightness, uint32_t seed)
{
    const auto hz = midiHz (note);
    const auto period = rate / hz;
    const auto length = (int) std::floor (period - 0.5);
    const auto fraction = period - 0.5 - length;
    const auto allpass = (1.0 - fraction) / (1.0 + fraction);
    std::vector<double> line ((size_t) length + 2, 0.0);

    Noise noise { seed * 2654435761u + 12345u };
    // Pick: the string's triangular displacement plucked at 1/5.5 of its length (harmonics
    // fall as 1/n^2), rounded by the pick (a one-pole low-pass run both ways) plus a little
    // pick noise.
    std::vector<double> excite ((size_t) length, 0.0);
    const auto pluckAt = 0.12;
    for (int i = 0; i < length; ++i)
    {
        const auto x = (double) i / length;
        excite[(size_t) i] = (x < pluckAt ? x / pluckAt : (1.0 - x) / (1.0 - pluckAt)) + 0.04 * noise.next();
    }
    const auto pickCoeff = std::clamp (0.25 + 0.7 * brightness, 0.05, 0.95);
    for (int pass = 0; pass < 2; ++pass)
    {
        double lp = excite[pass == 0 ? 0 : (size_t) length - 1];
        for (int k = 0; k < length; ++k)
        {
            auto& e = excite[(size_t) (pass == 0 ? k : length - 1 - k)];
            lp += pickCoeff * (e - lp);
            e = lp;
        }
    }
    double mean = 0.0;
    for (const auto e : excite)
        mean += e;
    mean /= length;
    double peak = 1.0e-9;
    for (auto& e : excite)
    {
        e -= mean;
        peak = std::max (peak, std::abs (e));
    }
    for (int i = 0; i < length; ++i)
        line[(size_t) i] = excite[(size_t) i] / peak;

    // Loop gain for the requested T60, frequency-dependent loss via a one-zero average.
    const auto loopGain = std::pow (10.0, -3.0 / (decaySeconds * hz));
    const auto damping = std::clamp (0.5 - 0.35 * brightness, 0.1, 0.5);
    const auto startSample = (size_t) (startSeconds * rate);
    const auto total = std::min (out.size() - std::min (out.size(), startSample),
                                 (size_t) (rate * std::min (decaySeconds * 1.6, 8.0)));
    size_t pos = 0;
    double previous = 0.0, apState = 0.0;
    // Bridge humbucker: velocity sensing at ~1/8 of the string length (a comb).
    const auto pickupDelay = std::max (1, (int) (period * 0.07));
    std::vector<double> history ((size_t) pickupDelay + 1, 0.0);
    size_t h = 0;
    for (size_t n = 0; n < total; ++n)
    {
        const auto current = line[pos];
        const auto filtered = loopGain * ((1.0 - damping) * current + damping * previous);
        previous = current;
        // First-order all-pass for the fractional part of the period.
        const auto tuned = allpass * filtered + apState;
        apState = filtered - allpass * tuned;
        line[pos] = tuned;
        pos = pos + 1 >= (size_t) length ? 0 : pos + 1;

        const auto delayed = history[h];
        history[h] = current;
        h = h + 1 >= history.size() ? 0 : h + 1;
        const auto picked = current - delayed;
        // Short fade-in avoids an unrealistically sharp first sample.
        const auto attack = std::min (1.0, (double) n / (rate * 0.0008));
        out[startSample + n] += (float) (velocity * attack * picked);
    }
}

/** Pickup inductance + cable capacitance: a resonant low-pass near 3.2 kHz (Q 2.4), then
    a gentle 30 Hz high-pass. Applied once to the whole DI. */
inline void pickupFilter (std::vector<float>& signal, double rate)
{
    auto lp = juce::dsp::IIR::Coefficients<float>::makeLowPass (rate, 3200.0f, 2.4f);
    auto hp = juce::dsp::IIR::Coefficients<float>::makeHighPass (rate, 30.0f, 0.707f);
    juce::dsp::IIR::Filter<float> a (lp), b (hp);
    for (auto& s : signal)
        s = b.processSample (a.processSample (s));
}

/** About 12 s of DI guitar at Scarlett Hi-Z level (peaks at `peakDb`, -8 dBFS by default):
    single notes, palm-muted power-chord chugs, ringing power chords, strummed open chords
    and a tail. */
inline std::vector<float> diGuitar (double rate = 48000.0, float peakDb = -8.0f)
{
    std::vector<float> out ((size_t) (rate * 12.0), 0.0f);
    uint32_t seed = 1;
    auto note = [&] (double t, int midi, float vel, double decay, double bright)
    { pluck (out, rate, t, midi, vel, decay, bright, seed++); };

    // 1. Single-note line (E minor pentatonic), alternate picking at 140 bpm eighths.
    const int line[] { 52, 55, 57, 59, 62, 64, 62, 59, 57, 55, 57, 59, 64, 67, 69, 71 };
    for (int i = 0; i < 16; ++i)
        note (0.0 + i * 0.214, line[i], i % 2 == 0 ? 1.0f : 0.85f, 2.5, 0.75);

    // 2. Palm-muted chugs on E5 then a ringing A5 and E5.
    for (int i = 0; i < 8; ++i)
    {
        const auto t = 3.6 + i * 0.16;
        note (t, 40, 0.95f, 0.18, 0.35);
        note (t + 0.004, 47, 0.8f, 0.18, 0.35);
    }
    for (const auto& [t, root] : { std::pair { 4.9, 45 }, std::pair { 5.7, 40 } })
    {
        note (t, root, 1.0f, 3.0, 0.7);
        note (t + 0.006, root + 7, 0.9f, 3.0, 0.7);
        note (t + 0.012, root + 12, 0.8f, 3.0, 0.7);
    }

    // 3. Strummed open chords: E major, A minor 7, G major (down strums, 9 ms per string).
    const std::vector<std::vector<int>> chords {
        { 40, 47, 52, 56, 59, 64 }, { 45, 52, 55, 60, 64 }, { 43, 47, 50, 55, 59, 67 } };
    for (size_t c = 0; c < chords.size(); ++c)
    {
        const auto t = 6.8 + (double) c * 1.3;
        for (size_t s = 0; s < chords[c].size(); ++s)
            note (t + (double) s * 0.009, chords[c][s], 0.75f, c + 1 == chords.size() ? 4.0 : 2.0, 0.8);
    }

    pickupFilter (out, rate);
    float peak = 0.0f;
    for (const auto v : out)
        peak = std::max (peak, std::abs (v));
    const auto target = std::pow (10.0f, peakDb / 20.0f);
    for (auto& v : out)
        v *= target / std::max (1.0e-6f, peak);
    return out;
}

struct RenderResult
{
    Stereo audio;
    double secondsTaken = 0.0;
};

/** Runs `stack` over `input` in `block`-sample blocks. Stereo mode feeds the mono DI to
    both channels (what the engine does for a mono Hi-Z input); mono mode runs one channel
    and copies it, like the engine before stereo monitoring. */
inline RenderResult render (const FxStackConfig& config, const std::vector<float>& input, double rate,
                            int block = 128, bool stereo = true)
{
    MixerFxStack stack (config);
    stack.prepare (rate, block);
    RenderResult result;
    result.audio.left = input;
    result.audio.right = input;
    const auto begin = std::chrono::steady_clock::now();
    for (size_t offset = 0; offset < input.size(); offset += (size_t) block)
    {
        const auto n = (int) std::min<size_t> ((size_t) block, input.size() - offset);
        float* channels[] { result.audio.left.data() + offset, result.audio.right.data() + offset };
        stack.process (channels, stereo ? 2 : 1, n);
    }
    result.secondsTaken = std::chrono::duration<double> (std::chrono::steady_clock::now() - begin).count();
    if (! stereo)
        result.audio.right = result.audio.left;
    return result;
}

struct Metrics
{
    double lufs = -120.0, peakDb = -120.0, centroidHz = 0.0, sideDb = -120.0;
    // Share of the total power, in dB: sub <80, low 80-250, lowMid 250-800, mid 800-2.5k,
    // presence 2.5-5k, fizz >6k.
    double sub = 0, low = 0, lowMid = 0, mid = 0, presence = 0, fizz = 0;
    // Short-term loudness (3 s windows, 100 ms hop): the 90th percentile of the gated
    // windows. True peak (4x interpolated, dBTP). Crest factor: true peak over the RMS of
    // the gated (playing) 400 ms blocks. Mono-sum loss: power of (L+R)/2 against the mean
    // channel power (0 dB for dual mono, -3 dB for uncorrelated channels).
    double shortTerm = -120.0, truePeakDb = -120.0, crestDb = 0.0, monoLossDb = 0.0;
};

/** The level presets are matched on: short-term loudness, less 0.25 dB per dB of crest
    factor above 12 dB. At equal LUFS a dense, compressed (distorted) tone sounds louder
    than a spiky clean one, so a clean needs its short-term level up and its crest down
    (compression) to sit level with a lead. */
inline double perceivedLoudness (const Metrics& m) { return m.shortTerm - 0.25 * std::max (0.0, m.crestDb - 12.0); }

/** Approximate true peak (BS.1770 style): the sample peak and three windowed-sinc
    interpolated points between each pair of samples (4x). */
inline double truePeakDb (const std::vector<float>& x)
{
    constexpr int half = 8;
    std::array<std::array<double, 2 * half>, 3> kernel {};
    for (int phase = 1; phase <= 3; ++phase)
        for (int k = -half + 1; k <= half; ++k)
        {
            const auto t = (double) k - phase / 4.0;   // distance from the interpolated point
            const auto sinc = std::sin (pi * t) / (pi * t);
            const auto window = 0.5 + 0.5 * std::cos (pi * t / (half + 0.5));
            kernel[(size_t) phase - 1][(size_t) (k + half - 1)] = sinc * window;
        }
    double peak = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        peak = std::max (peak, (double) std::abs (x[i]));
        if (i + 1 < (size_t) half || i + (size_t) half >= x.size())
            continue;
        for (const auto& kern : kernel)
        {
            double sum = 0.0;
            for (int k = -half + 1; k <= half; ++k)
                sum += kern[(size_t) (k + half - 1)] * x[i + (size_t) k];
            peak = std::max (peak, std::abs (sum));
        }
    }
    return 20.0 * std::log10 (std::max (1.0e-9, peak));
}

/** ITU-R BS.1770 K-weighting at `rate` (pre-filter shelf + RLB high-pass). */
inline void kWeight (std::vector<float>& x, double rate)
{
    const auto shelf = [&] {
        // The standard's 48 kHz coefficients, re-derived for any rate (Brecht De Man).
        const double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan (pi * f0 / rate), vh = std::pow (10.0, g / 20.0), vb = std::pow (vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        return std::array<double, 5> { (vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
                                       2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0 };
    }();
    const auto highpass = [&] {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan (pi * f0 / rate);
        const double a0 = 1.0 + k / q + k * k;
        return std::array<double, 5> { 1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0 };
    }();
    for (const auto& c : { shelf, highpass })
    {
        double z1 = 0, z2 = 0;
        for (auto& v : x)
        {
            const auto in = (double) v;
            const auto y = c[0] * in + z1;
            z1 = c[1] * in - c[3] * y + z2;
            z2 = c[2] * in - c[4] * y;
            v = (float) y;
        }
    }
}

/** Gated integrated loudness (BS.1770-4: 400 ms blocks, 75 % overlap, -70 LUFS absolute
    and -10 LU relative gates), summed over both channels. */
inline double integratedLufs (const Stereo& audio, double rate)
{
    auto l = audio.left, r = audio.right;
    kWeight (l, rate);
    kWeight (r, rate);
    const auto window = (size_t) (rate * 0.4), hop = window / 4;
    std::vector<double> blocks;
    for (size_t start = 0; start + window <= l.size(); start += hop)
    {
        double sum = 0.0;
        for (size_t i = start; i < start + window; ++i)
            sum += (double) l[i] * l[i] + (double) r[i] * r[i];
        blocks.push_back (sum / (double) window);
    }
    const auto loudness = [] (double ms) { return -0.691 + 10.0 * std::log10 (std::max (1.0e-12, ms)); };
    const auto gatedMean = [&] (double gate)
    {
        double sum = 0.0;
        int count = 0;
        for (const auto b : blocks)
            if (loudness (b) > gate)
            {
                sum += b;
                ++count;
            }
        return count > 0 ? sum / count : 0.0;
    };
    const auto relative = loudness (gatedMean (-70.0)) - 10.0;
    return loudness (gatedMean (std::max (-70.0, relative)));
}

/** Short-term loudness (3 s windows, 100 ms hop), the 90th percentile of the windows above
    the -70 LUFS absolute and -20 LU relative gates (the EBU loudness-range gating). */
inline double shortTermLufs (const Stereo& audio, double rate)
{
    auto l = audio.left, r = audio.right;
    kWeight (l, rate);
    kWeight (r, rate);
    const auto hop = (size_t) (rate * 0.1), window = hop * 30;
    // Running power per 100 ms hop, then 30-hop sums.
    std::vector<double> hops;
    for (size_t start = 0; start + hop <= l.size(); start += hop)
    {
        double sum = 0.0;
        for (size_t i = start; i < start + hop; ++i)
            sum += (double) l[i] * l[i] + (double) r[i] * r[i];
        hops.push_back (sum);
    }
    const auto loudness = [] (double ms) { return -0.691 + 10.0 * std::log10 (std::max (1.0e-12, ms)); };
    std::vector<double> windows;
    for (size_t h = 0; h + 30 <= hops.size(); ++h)
    {
        double sum = 0.0;
        for (size_t k = h; k < h + 30; ++k)
            sum += hops[k];
        windows.push_back (sum / (double) window);
    }
    std::vector<double> gated;
    double mean = 0.0;
    for (const auto w : windows)
        if (loudness (w) > -70.0)
            gated.push_back (w), mean += w;
    if (gated.empty())
        return -120.0;
    const auto relative = loudness (mean / (double) gated.size()) - 20.0;
    std::vector<double> levels;
    for (const auto w : gated)
        if (loudness (w) > relative)
            levels.push_back (loudness (w));
    std::sort (levels.begin(), levels.end());
    return levels[(size_t) std::lround (0.9 * (double) (levels.size() - 1))];
}

inline Metrics analyse (const Stereo& audio, double rate)
{
    Metrics m;
    m.lufs = integratedLufs (audio, rate);
    m.shortTerm = shortTermLufs (audio, rate);
    m.truePeakDb = std::max (truePeakDb (audio.left), truePeakDb (audio.right));
    {
        // Crest: RMS of the 400 ms blocks within 20 dB of the loudest (the playing parts).
        const auto block = (size_t) (rate * 0.4);
        std::vector<double> powers;
        for (size_t start = 0; start + block <= audio.size(); start += block)
        {
            double sum = 0.0;
            for (size_t i = start; i < start + block; ++i)
                sum += 0.5 * ((double) audio.left[i] * audio.left[i] + (double) audio.right[i] * audio.right[i]);
            powers.push_back (sum / (double) block);
        }
        const auto loudest = powers.empty() ? 0.0 : *std::max_element (powers.begin(), powers.end());
        double sum = 0.0;
        int count = 0;
        for (const auto p : powers)
            if (p > loudest * 0.01)
                sum += p, ++count;
        const auto rms = count > 0 ? sum / count : 1.0e-12;
        m.crestDb = m.truePeakDb - 10.0 * std::log10 (std::max (1.0e-12, rms));
    }
    float peak = 0.0f;
    double midPower = 0.0, sidePower = 0.0;
    for (size_t i = 0; i < audio.size(); ++i)
    {
        peak = std::max ({ peak, std::abs (audio.left[i]), std::abs (audio.right[i]) });
        const auto mid = 0.5 * ((double) audio.left[i] + audio.right[i]);
        const auto side = 0.5 * ((double) audio.left[i] - audio.right[i]);
        midPower += mid * mid;
        sidePower += side * side;
    }
    m.peakDb = 20.0 * std::log10 (std::max (1.0e-9f, peak));
    m.sideDb = 10.0 * std::log10 (std::max (1.0e-12, sidePower) / std::max (1.0e-12, midPower));
    // L^2 + R^2 = 2 (mid^2 + side^2): mean channel power is mid + side power.
    m.monoLossDb = 10.0 * std::log10 (std::max (1.0e-12, midPower) / std::max (1.0e-12, midPower + sidePower));

    // Average power spectrum of the mid signal (4096-point Hann, 50 % overlap).
    constexpr int order = 12, size = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> frame ((size_t) size * 2);
    std::vector<double> power ((size_t) size / 2 + 1, 0.0);
    for (size_t start = 0; start + size <= audio.size(); start += size / 2)
    {
        std::fill (frame.begin(), frame.end(), 0.0f);
        for (int i = 0; i < size; ++i)
        {
            const auto w = 0.5 - 0.5 * std::cos (2.0 * pi * i / size);
            frame[(size_t) i] = (float) (w * 0.5 * (audio.left[start + (size_t) i] + audio.right[start + (size_t) i]));
        }
        fft.performFrequencyOnlyForwardTransform (frame.data(), true);
        for (size_t k = 0; k < power.size(); ++k)
            power[k] += (double) frame[k] * frame[k];
    }
    double total = 0.0, weighted = 0.0;
    double bands[6] {};
    for (size_t k = 1; k < power.size(); ++k)
    {
        const auto hz = (double) k * rate / size;
        total += power[k];
        weighted += power[k] * hz;
        const int band = hz < 80 ? 0 : hz < 250 ? 1 : hz < 800 ? 2 : hz < 2500 ? 3 : hz < 5000 ? 4 : hz >= 6000 ? 5 : -1;
        if (band >= 0)
            bands[band] += power[k];
    }
    m.centroidHz = weighted / std::max (1.0e-12, total);
    const auto share = [total] (double p) { return 10.0 * std::log10 (std::max (1.0e-12, p) / std::max (1.0e-12, total)); };
    m.sub = share (bands[0]);
    m.low = share (bands[1]);
    m.lowMid = share (bands[2]);
    m.mid = share (bands[3]);
    m.presence = share (bands[4]);
    m.fizz = share (bands[5]);
    return m;
}
} // namespace tonerig
