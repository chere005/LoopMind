#pragma once

#include <cstdint>
#include <vector>

namespace lm
{
/** A preallocated, zero-filled block of audio for one clip (or its undo copy).

    Always created and destroyed on the message thread. The audio thread only reads and
    writes samples inside [0, capacity). Zero-filling at construction commits every page,
    so the audio thread never takes a first-touch page fault. */
struct ClipBuffer
{
    ClipBuffer (int channels, int64_t capacitySamples)
        : numChannels (channels), capacity (capacitySamples)
    {
        data.resize ((size_t) channels);
        for (auto& ch : data)
            ch.assign ((size_t) capacitySamples, 0.0f);
    }

    float* channel (int c) noexcept              { return data[(size_t) c].data(); }
    const float* channel (int c) const noexcept  { return data[(size_t) c].data(); }

    const int numChannels;
    const int64_t capacity;

private:
    std::vector<std::vector<float>> data;
};
} // namespace lm
