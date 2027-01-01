#pragma once

#include "../engine/MixerFx.h"

#include <string_view>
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
    /** Every effect off: the microphone as it is, heard and recorded (never the Input FX). */
    constexpr const char* kRawMic = "Raw mic (no effects)";
    /** The styles that take an instrument's place in Keys: a Vocoder that sings the notes played (indices in all()). */
    std::vector<int> keyed();
    /** The style called `name`; else, for settings saved without one, the style they are, Vocoder when
        theirs is on, or the first. */
    const VocalStyle& original (std::string_view name, const FxStackConfig& now);
}
} // namespace lm
