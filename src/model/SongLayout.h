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

/** One bar of the ruler in samples: 2 s without a tempo. */
inline int64_t barSamples (double bpm, int numerator, int denominator, double rate) noexcept
{
    rate = rate > 0.0 ? rate : 48000.0;
    if (! (bpm > 1.0))
        return (int64_t) std::llround (2.0 * rate);
    const auto beat = 60.0 / bpm * 4.0 / (double) std::max (1, denominator);
    return std::max<int64_t> (1, (int64_t) std::llround (beat * std::max (1, numerator) * rate));
}

/** The one length of every file in the Stems folder: from the start of the song to the bar line at or
    after its last item's `end`, and one bar more for the effects to ring out. 0 without items. */
constexpr int64_t stemsLength (int64_t end, int64_t bar) noexcept
{
    return end <= 0 || bar <= 0 ? 0 : ((end + bar - 1) / bar + 1) * bar;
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

/** Min / max of a take per `binSize` samples (channels mixed by extremes; `channel` >= 0: that one). */
struct Peaks
{
    int binSize = 256;
    std::vector<float> lo, hi;
    bool empty() const noexcept { return lo.empty(); }
};

inline Peaks computePeaks (const SongTake& take, int binSize = 256, int channel = -1)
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
        const auto first = (size_t) std::clamp (channel, 0, take.numChannels() - 1);
        float lo = take.channels[first][(size_t) from], hi = lo;
        for (size_t c = 0; c < take.channels.size(); ++c)
        {
            if (channel >= 0 && c != first)
                continue;
            for (auto i = from; i < to; ++i)
            {
                lo = std::min (lo, take.channels[c][(size_t) i]);
                hi = std::max (hi, take.channels[c][(size_t) i]);
            }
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

//==============================================================================
// Gain, normalize and bounce (the EDIT view)

constexpr float kMinDb = -60.0f;   // the bottom of the gain scale: -inf
constexpr float kMaxDb = 12.0f;

inline float dbToGain (float db) noexcept { return db <= kMinDb ? 0.0f : std::pow (10.0f, db / 20.0f); }
inline float gainToDb (float gain) noexcept { return gain <= 1e-3f ? kMinDb : std::max (kMinDb, 20.0f * std::log10 (gain)); }

/** The loudest sample (any channel, absolute) the item actually plays: its offset, repeats
    and length decide which part of the take that is; fades and gain do not count. */
inline float playedPeak (const SongItem& item) noexcept
{
    const auto n = item.take != nullptr ? item.take->length() : 0;
    if (n <= 0 || item.length <= 0)
        return 0.0f;
    float peak = 0.0f;
    const auto scan = [&] (int64_t from, int64_t to)
    {
        for (const auto& ch : item.take->channels)
            for (auto i = from; i < to; ++i)
                peak = std::max (peak, std::abs (ch[(size_t) i]));
    };
    if (item.length >= n)
    {
        scan (0, n);
        return peak;
    }
    const auto a = ((item.offset % n) + n) % n;
    const auto b = a + item.length;
    scan (a, std::min (b, n));
    if (b > n)
        scan (0, b - n);
    return peak;
}

/** The gain that puts `peak` at `targetDb` (`fallback` for silence). The model caps gain at +12 dB. */
inline float normalizeGain (float peak, float targetDb = -1.0f, float fallback = 1.0f) noexcept
{
    return peak > 1e-9f ? dbToGain (targetDb) / peak : fallback;
}

/** The item as one flat recording: offset, repeats, reverse, fades and gain baked in, as long
    as the item. Null when there is nothing to play. */
inline std::shared_ptr<SongTake> renderItem (const SongItem& item)
{
    if (item.take == nullptr || item.take->length() <= 0 || item.length <= 0)
        return nullptr;
    auto out = std::make_shared<SongTake>();
    out->channels.resize ((size_t) item.take->numChannels());
    for (size_t c = 0; c < out->channels.size(); ++c)
    {
        auto& dst = out->channels[c];
        const auto& src = item.take->channels[c];
        dst.resize ((size_t) item.length);
        for (int64_t i = 0; i < item.length; ++i)
            dst[(size_t) i] = src[(size_t) item.sourceIndex (i)] * item.envelope (i);
    }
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
