#include "FxPresets.h"

namespace lm
{
namespace FxPresets
{
void applyToTrack (Engine& engine, ProjectInfo& info, int track, int scene, const FxStackConfig& stack)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    // the whole track chain is replaced in place: same slots, same order, new on/off and settings
    auto limited = toTrackChain (stack).chain;
    if (scene >= 0 && scene < kMaxScenes)
        if (auto& custom = info.sceneTrackFx[(size_t) track][(size_t) scene])
        {
            *custom = std::move (limited);
            info.applyFxStack (engine, MixerStripKind::Track, track, scene);
            return;
        }
    info.trackFx[(size_t) track] = std::move (limited);
    info.applyFxStack (engine, MixerStripKind::Track, track);
}

PluginHooks& pluginHooks()
{
    static PluginHooks hooks;
    return hooks;
}

void applyPreset (Engine& engine, ProjectInfo& info, int track, int scene, const FxPreset& preset)
{
    applyToTrack (engine, info, track, scene, preset.stack);
    if (preset.plugins.isArray() && pluginHooks().apply)
        pluginHooks().apply (track, preset.plugins);
}
} // namespace FxPresets
} // namespace lm
