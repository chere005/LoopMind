#include "FxPresets.h"

namespace lm
{
namespace FxPresets
{
void applyToInput (Engine& engine, ProjectInfo& info, const FxStackConfig& stack)
{
    // the whole chain is replaced in place: same slots, same order, new on/off and settings
    info.inputFx = toTrackChain (stack).chain;
    info.applyFxStack (engine, MixerStripKind::Input, 0);
}

PluginHooks& pluginHooks()
{
    static PluginHooks hooks;
    return hooks;
}

void applyPreset (Engine& engine, ProjectInfo& info, const FxPreset& preset)
{
    applyToInput (engine, info, preset.stack);
    if (preset.plugins.isArray() && pluginHooks().apply)
        pluginHooks().apply (preset.plugins);
}
} // namespace FxPresets
} // namespace lm
