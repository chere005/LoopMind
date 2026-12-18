#pragma once

#include "MixerFx.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace lm
{
constexpr int kMaxFxAutomationPoints = 1024;

struct FxAutomationPoint
{
    int64_t sample = 0;
    FxState state;
};

/** Changes to the replay rack at zero-based sample positions inside the loop.
    Count zero uses the track rack. A recorded point with no effects is explicit dry audio. */
struct FxAutomation
{
    std::array<FxAutomationPoint, kMaxFxAutomationPoints> points;
    int count = 0;
};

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
    FxAutomation fxAutomation;
    /** Atomic: the audio thread marks a track's loops final (Command::MarkPrinted) while the message
        thread may read them (a save, a copy). */
    std::atomic<bool> printedFx { false }; // final audio: plays as recorded (an audio take, a converted or printed loop), never through a track rack
    /** Nonzero: this audio is the mix of a loop stack (model/LoopStack.h), which knows it by this
        tag. Copies of the clip keep it; anything that changes the audio drops it. */
    uint32_t stackTag = 0;
    /** Nonzero: this is an instrument take whose MIDI the model keeps (model/MidiTakes.h), known by
        this tag. Takes started on the audio thread get one with the high bit set (Engine::kMidiTagEngine),
        the model's own (a load, an edit's render) have it clear. Copies keep it, and so do buffer
        swaps of the same audio (compaction, the overshoot fold, layer undo); a changed loop (a region
        edit, a stack remix) does not. */
    uint32_t midiTag = 0;

private:
    std::vector<std::vector<float>> data;
};
} // namespace lm
