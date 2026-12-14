#pragma once

#include "FxPresetData.h"
#include "Project.h"

#include <functional>

namespace lm
{
namespace FxPresets
{
    /** Message thread. Replaces the stack the track plays in `scene` (its scene override
        when it has one, otherwise the shared track stack) and installs it in the engine. */
    void applyToTrack (Engine&, ProjectInfo&, int track, int scene, const FxStackConfig& stack);

    /** The track's plugin slots for a user preset (capture) and restoring them from one
        (apply). Installed by the app (PluginRack); unset = presets carry no plugins. */
    struct PluginHooks
    {
        std::function<juce::var (int track)> capture;
        std::function<void (int track, const juce::var&)> apply;
        /** How many plugins the track has (cheap: no state is serialised); unset: capture is used. */
        std::function<int (int track)> count;
    };
    PluginHooks& pluginHooks();
    /** applyToTrack, then the preset's plugins when it has any. */
    void applyPreset (Engine&, ProjectInfo&, int track, int scene, const FxPreset&);
}
} // namespace lm
