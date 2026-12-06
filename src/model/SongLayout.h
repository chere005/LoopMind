#pragma once

#include "../engine/Song.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace lm
{
/** Pure helpers behind the SONG view (no GUI): snapping, drop placement, waveform peaks. */
namespace SongLayout
{
enum class Snap : uint8_t { Bar, Beat, Off };

/** `sample` snapped to the nearest bar or beat line (never below 0); Off leaves it. */
inline int64_t snapSample (int64_t sample, int64_t barSamples, int64_t beatSamples, Snap mode) noexcept
{
    sample = std::max<int64_t> (0, sample);
    if (mode == Snap::Off)
        return sample;
    const auto grid = std::max<int64_t> (1, mode == Snap::Bar ? barSamples : beatSamples);
    return (int64_t) std::llround ((double) sample / (double) grid) * grid;
}

/** Where a loop dropped on the song lands. `lane` is the lane under the mouse (-1: over the
    ruler or off the lanes: the loop's own track); `mouseSample` the timeline position under it. */
struct Drop
{
    int track = 0;
    int64_t start = 0;
};

inline Drop placeDrop (int lane, int ownTrack, int numTracks, int64_t mouseSample, int64_t barSamples,
                       int64_t beatSamples, Snap mode) noexcept
{
    Drop d;
    const auto last = std::max (0, numTracks - 1);
    d.track = std::clamp (lane >= 0 ? lane : ownTrack, 0, last);
    d.start = snapSample (mouseSample, barSamples, beatSamples, mode);
    return d;
}

/** Min / max of a take per `binSize` samples (channels mixed by extremes). */
struct Peaks
{
    int binSize = 256;
    std::vector<float> lo, hi;
    bool empty() const noexcept { return lo.empty(); }
};

inline Peaks computePeaks (const SongTake& take, int binSize = 256)
{
    Peaks p;
    p.binSize = std::max (1, binSize);
    const auto n = take.length();
    if (n <= 0)
        return p;
    const auto bins = (size_t) ((n + p.binSize - 1) / p.binSize);
    p.lo.assign (bins, 0.0f);
    p.hi.assign (bins, 0.0f);
    for (size_t b = 0; b < bins; ++b)
    {
        const auto from = (int64_t) b * p.binSize;
        const auto to = std::min<int64_t> (n, from + p.binSize);
        float lo = take.channels[0][(size_t) from], hi = lo;
        for (const auto& ch : take.channels)
            for (auto i = from; i < to; ++i)
            {
                lo = std::min (lo, ch[(size_t) i]);
                hi = std::max (hi, ch[(size_t) i]);
            }
        p.lo[b] = lo;
        p.hi[b] = hi;
    }
    return p;
}

/** Peaks over the take samples [from, to) (clamped to the take). */
inline void rangePeaks (const Peaks& p, int64_t n, int64_t from, int64_t to, float& lo, float& hi) noexcept
{
    from = std::clamp<int64_t> (from, 0, n);
    to = std::clamp<int64_t> (to, from, n);
    if (p.empty() || to <= from)
        return;
    const auto b0 = (size_t) (from / p.binSize);
    const auto b1 = std::min (p.lo.size() - 1, (size_t) ((to - 1) / p.binSize));
    for (auto b = b0; b <= b1; ++b)
    {
        lo = std::min (lo, p.lo[b]);
        hi = std::max (hi, p.hi[b]);
    }
}

/** What an item plays between `l0` and `l1` samples into it (offset, looping and reverse
    included), as a min / max pair. Silence gives 0 / 0. */
inline void itemPeaks (const Peaks& p, int64_t takeLength, int64_t offset, bool reverse, int64_t l0, int64_t l1,
                       float& lo, float& hi) noexcept
{
    lo = 1e9f;
    hi = -1e9f;
    const auto n = takeLength;
    const auto done = [&lo, &hi]
    {
        if (lo > hi)
            lo = hi = 0.0f;   // nothing played
    };
    if (n <= 0 || p.empty() || l1 <= l0)
        return done();
    if (l1 - l0 >= n)
    {
        rangePeaks (p, n, 0, n, lo, hi);
        return done();
    }
    auto a = (offset + l0) % n;
    if (a < 0)
        a += n;
    const auto b = a + (l1 - l0);
    const auto part = [&] (int64_t x, int64_t y)
    {
        if (reverse)
            rangePeaks (p, n, n - y, n - x, lo, hi);   // source index n-1-i
        else
            rangePeaks (p, n, x, y, lo, hi);
    };
    part (a, std::min (b, n));
    if (b > n)
        part (0, b - n);
    done();
}

/** Local sample positions (into the item) where a looped item starts its take again. */
inline std::vector<int64_t> repeatPoints (int64_t length, int64_t offset, int64_t takeLength)
{
    std::vector<int64_t> out;
    if (takeLength <= 0)
        return out;
    const auto first = takeLength - (((offset % takeLength) + takeLength) % takeLength);   // a full take when aligned
    for (auto at = first; at < length && out.size() < 4096; at += takeLength)
        out.push_back (at);
    return out;
}

/** Bars.beats text for a timeline position ("003.2"), and m:ss.t ("0:07.4"). */
inline std::pair<int, int> barBeat (int64_t sample, int64_t barSamples, int64_t beatSamples) noexcept
{
    sample = std::max<int64_t> (0, sample);
    barSamples = std::max<int64_t> (1, barSamples);
    beatSamples = std::max<int64_t> (1, beatSamples);
    return { (int) (sample / barSamples) + 1, (int) ((sample % barSamples) / beatSamples) + 1 };
}
} // namespace SongLayout
} // namespace lm
