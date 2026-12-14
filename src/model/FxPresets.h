#pragma once

#include "FxPresetData.h"
#include "Project.h"

#include <functional>

namespace lm
{
namespace FxPresets
{
    /** Message thread. Replaces the looper's input chain (docs/INPUT-FX.md) with `stack` (any
        older layout is mapped onto the track chain) and installs it in the engine. Loops
        already recorded keep their sound. */
    void applyToInput (Engine&, ProjectInfo&, const FxStackConfig& stack);

    /** The input chain's plugin slots for a user preset (capture) and restoring them from one
        (apply). Installed by the app (PluginRack); unset = presets carry no plugins. */
    struct PluginHooks
    {
        std::function<juce::var()> capture;
        std::function<void (const juce::var&)> apply;
        /** How many plugins the input chain has (cheap: no state is serialised); unset: capture is used. */
        std::function<int()> count;
    };
    PluginHooks& pluginHooks();
    /** applyToInput, then the preset's plugins when it has any. */
    void applyPreset (Engine&, ProjectInfo&, const FxPreset&);
}
} // namespace lm
