#pragma once

#include "../engine/MixerFx.h"

#include <vector>

namespace lm
{
/** A ready-made setting of the vocal chain (MixerFx.h vocalChain): what the VOX menu of a track
    and the Presets menu of its vocal FX offer. The first is what VOX starts with. */
struct VocalStyle
{
    const char* name;
    FxStackConfig stack;
};

namespace VocalStyles
{
    const std::vector<VocalStyle>& all();
}
} // namespace lm
