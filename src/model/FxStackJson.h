#pragma once

#include "../engine/MixerFx.h"

#include <juce_core/juce_core.h>

namespace lm
{
/** The JSON form of an effect stack used by projects and presets. Pure data (no engine), so the
    app, the tests and the plugins (plugins/<name>/) all read and write the same thing.
    Unknown effect types (e.g. from a newer LoopMind) are skipped; missing parameters keep their
    defaults; out-of-range or non-finite numbers are clamped / replaced. */
namespace FxJson
{
    juce::var slotToVar (const FxSlotConfig&);
    juce::var stackToVar (const FxStackConfig&);
    FxStackConfig stackFromVar (const juce::var&);
    /** `value` as a number in [minimum, maximum], else `fallback` (not a number, NaN, infinite). */
    float clampedNumber (const juce::var& value, float fallback, float minimum, float maximum);
}
} // namespace lm
