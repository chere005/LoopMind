#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace lm
{
/** Offline band-limited resampler (message / worker thread only).

    A Kaiser-windowed sinc kernel whose cut-off follows the lower of the two rates, so
    downsampling (e.g. 96 kHz files, or 48 -> 44.1 kHz projects) is anti-aliased instead of
    folding everything above the new Nyquist back into the audio band. The output length is
    chosen by the caller, so a loop can be mapped onto an exact target length. With
    `cyclic`, the input is treated as one period of a loop (taps wrap around), which keeps
    the loop seam seamless. */
class Resampler
{
public:
    /** Resample `in` (inLength samples) to `out` (outLength samples). The step through the
        input is inLength / outLength for cyclic loops, and `sourceRate / targetRate`
        otherwise. */
    static void process (const float* in, int64_t inLength, float* out, int64_t outLength,
                         double step, bool cyclic) noexcept
    {
        if (inLength <= 0 || outLength <= 0)
            return;

        if (std::abs (step - 1.0) < 1.0e-12 && outLength <= inLength)
        {
            std::copy (in, in + outLength, out);
            return;
        }

        const auto& table = kernelTable();
        const double cutoff = std::min (1.0, 1.0 / step) * kPassband;     // relative to the input Nyquist
        const double reach = (double) kZeroCrossings / cutoff;            // kernel half-width in input samples

        for (int64_t j = 0; j < outLength; ++j)
        {
            const double x = (double) j * step;
            const auto first = (int64_t) std::ceil (x - reach);
            const auto last = (int64_t) std::floor (x + reach);
            double acc = 0.0, wsum = 0.0;

            for (auto k = first; k <= last; ++k)
            {
                int64_t idx = k;
                if (cyclic)
                {
                    idx %= inLength;
                    if (idx < 0) idx += inLength;
                }
                else if (k < 0 || k >= inLength)
                {
                    // outside the file: zero input, but the weight still counts for DC
                    wsum += weight (table, (x - (double) k) * cutoff);
                    continue;
                }

                const auto w = weight (table, (x - (double) k) * cutoff);
                acc += w * (double) in[idx];
                wsum += w;
            }

            out[j] = wsum > 1.0e-9 ? (float) (acc / wsum) : 0.0f;
        }
    }

private:
    static constexpr int kZeroCrossings = 24;
    static constexpr int kResolution = 512;   // table points per zero crossing
    static constexpr double kPassband = 0.94;
    static constexpr int kTableSize = kZeroCrossings * kResolution + 2;

    using Table = std::array<float, (size_t) kTableSize>;

    static double besselI0 (double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 64; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
            if (term < 1.0e-12 * sum)
                break;
        }
        return sum;
    }

    static const Table& kernelTable()
    {
        static const Table table = []
        {
            Table t {};
            constexpr double beta = 9.0;
            const double norm = besselI0 (beta);
            constexpr double pi = 3.14159265358979323846;
            for (int i = 0; i < kTableSize; ++i)
            {
                const double u = (double) i / kResolution;   // in zero crossings
                if (u >= kZeroCrossings)
                {
                    t[(size_t) i] = 0.0f;
                    continue;
                }
                const double sinc = u == 0.0 ? 1.0 : std::sin (pi * u) / (pi * u);
                const double r = u / kZeroCrossings;
                const double window = besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / norm;
                t[(size_t) i] = (float) (sinc * window);
            }
            return t;
        }();
        return table;
    }

    static double weight (const Table& t, double u) noexcept
    {
        u = std::abs (u) * kResolution;
        const auto i = (int) u;
        if (i >= kTableSize - 1)
            return 0.0;
        const auto f = u - (double) i;
        return (double) t[(size_t) i] + f * (double) (t[(size_t) i + 1] - t[(size_t) i]);
    }
};
} // namespace lm
