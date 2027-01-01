#include "VocalStyles.h"

namespace lm::VocalStyles
{
namespace
{
using Values = std::array<float, kMaxFxParameters>;

struct Builder
{
    FxStackConfig stack = vocalChain();

    Builder& on (int slot, Values values, float mix)
    {
        auto& fx = stack[(size_t) slot];
        fx.bypassed = false;
        fx.values = values;
        fx.mix = mix;
        return *this;
    }
    Builder& off (int slot)
    {
        stack[(size_t) slot].bypassed = true;
        return *this;
    }
    /** Evens the styles out: more compressor makeup, so going through them keeps the voice's level. */
    Builder& louder (float db)
    {
        stack[VocalSlot::Compressor].values[4] += db;
        return *this;
    }
    Builder& reverb (float size, float damping, float mix) { return on (VocalSlot::Reverb, { size, damping, 1.0f }, mix); }
    Builder& delay (float ms, float feedback, float damping, float mix) { return on (VocalSlot::Delay, { ms, feedback, damping }, mix); }
    /** chord: kVocoderChordNames; sound: kVocoderSoundNames. */
    Builder& vocoder (int chord, int octave, int sound, float formant, float consonants, float releaseMs, float mix = 1.0f)
    {
        return on (VocalSlot::Vocoder, { 0.0f, (float) chord, (float) octave, (float) sound, formant, consonants, releaseMs, 1.0f }, mix);
    }
    Builder& pitch (int mode, float mix) { return on (VocalSlot::Pitch, { (float) mode, 1.0f, 30.0f, 100.0f }, mix); }
};
} // namespace

const std::vector<VocalStyle>& all()
{
    const auto raw = []
    {
        auto stack = vocalChain();
        for (auto& slot : stack)
            slot.bypassed = true;
        return stack;
    };
    static const std::vector<VocalStyle> styles {
        { "Clean vocal", vocalChain() },
        { "Vocoder", Builder().vocoder (4, 3, 0, 0.0f, 0.5f, 40.0f).reverb (0.45f, 0.45f, 0.16f).louder (-2.0f).stack },
        { "Robot", Builder().vocoder (0, 2, 1, 0.0f, 0.35f, 15.0f).off (VocalSlot::Reverb).louder (5.0f).stack },
        { "Vocoder choir", Builder().vocoder (5, 3, 0, 2.0f, 0.4f, 160.0f)
                               .on (VocalSlot::Doubler, { 0.5f, 6.0f, 0.1f }, 0.4f).reverb (0.8f, 0.35f, 0.32f).stack },
        { "Whisper", Builder().vocoder (0, 3, 2, 0.0f, 0.6f, 30.0f).reverb (0.6f, 0.4f, 0.22f).louder (3.0f).stack },
        { "Doubled", Builder().on (VocalSlot::Doubler, { 0.35f, 5.0f, 0.0f }, 0.42f).louder (4.0f).stack },
        { "Fifth above", Builder().pitch (4, 0.4f).louder (3.5f).stack },
        { "Octave below", Builder().pitch (2, 0.45f).louder (4.0f).stack },
        { "Slapback", Builder().delay (115.0f, 0.12f, 4500.0f, 0.24f).reverb (0.25f, 0.5f, 0.10f).stack },
        { "Echo and hall", Builder().delay (380.0f, 0.38f, 3800.0f, 0.22f).reverb (0.85f, 0.35f, 0.30f).stack },
        { "Telephone", Builder().on (VocalSlot::Eq, { 0.0f, 1600.0f, 6.0f, 0.0f, 420.0f, 3000.0f }, 1.0f)
                           .on (VocalSlot::Drive, { 18.0f, 3200.0f, -11.0f }, 1.0f).off (VocalSlot::Reverb).stack },
        { kRawMic, raw() }
    };
    return styles;
}

std::vector<int> keyed()
{
    std::vector<int> found;
    for (size_t i = 0; i < all().size(); ++i)
        if (const auto& fx = all()[i].stack[VocalSlot::Vocoder];
            ! fx.bypassed && fx.values[VocoderParam::Keys] >= 0.5f && fx.values[VocoderParam::Sound] < 1.5f)   // (noise has no pitch)
            found.push_back ((int) i);
    return found;
}

const VocalStyle& original (const juce::String& name, const FxStackConfig& now)
{
    for (const auto& style : all())
        if (name == style.name)
            return style;
    for (const auto& style : all())
        if (now == style.stack)
            return style;
    const bool vocoder = isVocalChain (now) && ! now[VocalSlot::Vocoder].bypassed;
    return all()[vocoder ? (size_t) keyed().front() : 0];
}
} // namespace lm::VocalStyles
