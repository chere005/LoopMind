#pragma once

#include "InputProcessor.h"

#include <juce_core/juce_core.h>

namespace lm
{
/** Where a user plugin sits in the fixed track chain. Stored by name in projects and
    presets ("preAmp", "postCab", "end"); buses and outputs only use End. */
enum class InsertPoint : uint8_t { PreAmp, PostCab, End };

/** The user plugins of one audio path (a track's live monitor path, its loop playback path,
    a bus or an output pair), grouped by insert point. Implemented in src/plugins; the engine
    only knows this interface. Swapped like an FX chain (Engine::setTrackInserts...).
    process() runs every point in order (the path has no built-in stack). */
struct FxInserts : InputProcessor, FxInsertTap
{
    void process (float* const* channels, int numChannels, int numSamples) noexcept override
    {
        for (int point = 0; point < kInsertPointCount; ++point)
            processPoint (point, channels, numChannels, numSamples);
    }

    /** Audio thread: an FBV effects-bank press (bank, bankSlot) on the live track. A plugin
        slot assigned to that switch flips its bypass; returns that slot's index, or -1. */
    virtual int toggleBoardSwitch (int /*bank*/, int /*bankSlot*/) noexcept { return -1; }
    /** -1 = no plugin on that switch, 0 = off, 1 = on. Any thread. */
    virtual int boardSwitchState (int /*bank*/, int /*bankSlot*/) const noexcept { return -1; }
    /** Name of the plugin on that switch (message thread), or empty. */
    virtual juce::String boardSwitchName (int /*bank*/, int /*bankSlot*/) const { return {}; }
};
} // namespace lm
