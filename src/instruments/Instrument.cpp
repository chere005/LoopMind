#include "Instrument.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lm
{
std::unique_ptr<Instrument> makePianoInstrument (int presetIndex);
std::unique_ptr<Instrument> makeFmKeysInstrument (int presetIndex);
std::unique_ptr<Instrument> makeOrganInstrument (int presetIndex);
std::unique_ptr<Instrument> makeSynthInstrument (int presetIndex);
std::unique_ptr<Instrument> makePadInstrument (int presetIndex);

namespace
{
using E = InstrumentEngine;
constexpr const char* kKeys = "Pianos & keys";
constexpr const char* kSynths = "Synths";
constexpr const char* kLadder = "Ladder synths";
constexpr const char* kPads = "Pads";

const InstrumentPresetInfo kPresets[] {
    { "grand",         "Concert Grand",    kKeys,   E::Piano,  0, { "Tone", "Hammer", "Resonance", "Release", "Room" },     { 0.5f, 0.5f, 0.5f, 0.5f, 0.25f }, 1.0f },
    { "grand-bright",  "Bright Grand",     kKeys,   E::Piano,  1, { "Tone", "Hammer", "Resonance", "Release", "Room" },     { 0.5f, 0.6f, 0.45f, 0.5f, 0.2f }, 2.75f },
    { "grand-mellow",  "Mellow Grand",     kKeys,   E::Piano,  2, { "Tone", "Hammer", "Resonance", "Release", "Room" },     { 0.5f, 0.35f, 0.6f, 0.55f, 0.35f }, -0.5f },
    { "ep-tine",       "Tine EP",          kKeys,   E::FmKeys, 0, { "Tone", "Bark", "Tremolo", "Release", "Space" },        { 0.5f, 0.35f, 0.0f, 0.5f, 0.2f }, -8.0f },
    { "ep-suitcase",   "Suitcase EP",      kKeys,   E::FmKeys, 1, { "Tone", "Bark", "Tremolo", "Release", "Space" },        { 0.5f, 0.55f, 0.45f, 0.5f, 0.2f }, -7.0f },
    { "ep-reed",       "Reed EP",          kKeys,   E::FmKeys, 2, { "Tone", "Bark", "Tremolo", "Release", "Space" },        { 0.5f, 0.45f, 0.3f, 0.5f, 0.2f }, -9.5f },
    { "organ-jazz",    "Jazz Organ",       kKeys,   E::Organ,  0, { "Drawbars", "Percussion", "Click", "Drive", "Leslie" }, { 0.5f, 0.7f, 0.4f, 0.1f, 0.3f }, 0.75f },
    { "organ-rock",    "Rock Organ",       kKeys,   E::Organ,  1, { "Drawbars", "Percussion", "Click", "Drive", "Leslie" }, { 0.5f, 0.0f, 0.5f, 0.55f, 0.3f }, -2.0f },
    { "organ-full",    "Full Organ",       kKeys,   E::Organ,  2, { "Drawbars", "Percussion", "Click", "Drive", "Leslie" }, { 0.6f, 0.0f, 0.3f, 0.25f, 0.75f }, 3.5f },
    { "pad-analog",    "Analog Pad",       kSynths, E::Synth,  0, { "Tone", "Attack", "Release", "Motion", "Space" },       { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f }, 10.25f },
    { "strings",       "String Ensemble",  kSynths, E::Synth,  1, { "Tone", "Attack", "Release", "Ensemble", "Space" },     { 0.5f, 0.5f, 0.5f, 0.6f, 0.45f }, 10.0f },
    { "lead-super",    "Super Lead",       kSynths, E::Synth,  2, { "Tone", "Attack", "Glide", "Detune", "Space" },         { 0.55f, 0.0f, 0.4f, 0.5f, 0.25f }, 16.75f },
    { "lead-poly",     "Poly Lead",        kSynths, E::Synth,  3, { "Tone", "Attack", "Release", "Detune", "Space" },       { 0.5f, 0.0f, 0.4f, 0.4f, 0.25f }, 11.0f },
    { "bass-sub",      "Sub Bass",         kSynths, E::Synth,  4, { "Tone", "Attack", "Release", "Drive", "Space" },        { 0.5f, 0.0f, 0.3f, 0.2f, 0.0f }, 9.5f },
    { "bass-analog",   "Analog Bass",      kSynths, E::Synth,  5, { "Tone", "Attack", "Release", "Resonance", "Space" },    { 0.5f, 0.0f, 0.3f, 0.45f, 0.0f }, 15.0f },
    { "pluck",         "Pluck Keys",       kSynths, E::Synth,  6, { "Tone", "Attack", "Release", "Decay", "Space" },        { 0.5f, 0.0f, 0.45f, 0.5f, 0.35f }, 16.5f },
    { "bell-fm",       "FM Bell",          kSynths, E::FmKeys, 3, { "Tone", "Decay", "Shimmer", "Release", "Space" },       { 0.5f, 0.5f, 0.3f, 0.5f, 0.4f }, -6.75f },
    // '70s-style three-oscillator ladder mono synth (original design, no trademarked names)
    { "ladder-bass",   "Ladder Bass",      kLadder, E::Synth,  7, { "Cutoff", "Resonance", "Env amount", "Glide", "Drive" }, { 0.5f, 0.32f, 0.55f, 0.15f, 0.35f }, 13.25f },
    { "ladder-lead",   "Mono Lead '70s",   kLadder, E::Synth,  8, { "Cutoff", "Resonance", "Env amount", "Glide", "Drive" }, { 0.5f, 0.41f, 0.42f, 0.35f, 0.3f }, 9.75f },
    { "ladder-scream", "Sync Scream Lead", kLadder, E::Synth,  9, { "Cutoff", "Resonance", "Env amount", "Glide", "Drive" }, { 0.5f, 0.6f, 0.35f, 0.3f, 0.55f }, 12.5f },
    { "ladder-brass",  "Ladder Brass",     kLadder, E::Synth, 10, { "Cutoff", "Resonance", "Env amount", "Glide", "Drive" }, { 0.5f, 0.18f, 0.5f, 0.0f, 0.25f }, 9.5f },
    { "ladder-pad",    "Wobble Pad",       kLadder, E::Synth, 11, { "Cutoff", "Resonance", "Env amount", "Glide", "Drive" }, { 0.5f, 0.5f, 0.17f, 0.0f, 0.2f }, 11.5f },
    // pads banks (one engine: switching banks never swaps the instrument)
    { "pads-analog",   "Analog Kit",       kPads,   E::Pads,   0, { "Tone", "Tune", "Decay", "-", "Room" },             { 0.5f, 0.5f, 0.5f, 0.5f, 0.1f }, 0.0f },
    { "pads-acoustic", "Acoustic Kit",     kPads,   E::Pads,   1, { "Tone", "Tune", "Decay", "-", "Room" },             { 0.5f, 0.5f, 0.5f, 0.5f, 0.2f }, 0.0f },
    { "pads-electro",  "Electro Kit",      kPads,   E::Pads,   2, { "Tone", "Tune", "Decay", "-", "Room" },             { 0.5f, 0.5f, 0.5f, 0.5f, 0.1f }, 0.0f },
    { "pads-bass",     "Pad Bass Notes",   kPads,   E::Pads,   3, { "Tone", "Tune", "Decay", "-", "Room" },             { 0.5f, 0.5f, 0.5f, 0.5f, 0.0f }, 0.0f },
    { "pads-stabs",    "Pad Chord Stabs",  kPads,   E::Pads,   4, { "Tone", "Tune", "Decay", "-", "Room" },             { 0.5f, 0.5f, 0.5f, 0.5f, 0.25f }, 0.0f },
    // the keyboard's own pads instrument: hardware pad bank A = drum kit, bank B = heavy mono synth bass
    { "pads-drums-bass", "Drums + Heavy Bass", kPads, E::Pads, 5, { "Drum tone", "Bass cutoff", "Bass drive", "Decay", "Room" }, { 0.5f, 0.5f, 0.55f, 0.5f, 0.12f }, 0.0f },
};
constexpr int kNumPresets = (int) (sizeof (kPresets) / sizeof (kPresets[0]));
} // namespace

namespace InstrumentPresets
{
int count() noexcept { return kNumPresets; }
const InstrumentPresetInfo& get (int index) noexcept { return kPresets[std::clamp (index, 0, kNumPresets - 1)]; }
int indexOf (const char* id) noexcept
{
    if (id == nullptr)
        return -1;
    for (int i = 0; i < kNumPresets; ++i)
        if (std::strcmp (kPresets[i].id, id) == 0)
            return i;
    return -1;
}
int defaultIndex() noexcept { return 0; }
int defaultPadsIndex() noexcept
{
    const auto i = indexOf ("pads-drums-bass");
    return i >= 0 ? i : indexOf ("pads-analog");
}
} // namespace InstrumentPresets

Instrument::Instrument (int index) : presetIndex (std::clamp (index, 0, kNumPresets - 1))
{
    const auto& p = InstrumentPresets::get (presetIndex);
    for (size_t i = 0; i < macros.size(); ++i)
        macros[i].store (p.macroDefaults[i]);
}

void Instrument::setMacro (int index, float value01) noexcept
{
    if (index >= 0 && index < kInstrumentMacros && std::isfinite (value01))
        macros[(size_t) index].store (std::clamp (value01, 0.0f, 1.0f), std::memory_order_relaxed);
}

float Instrument::getMacro (int index) const noexcept
{
    return index >= 0 && index < kInstrumentMacros ? macros[(size_t) index].load (std::memory_order_relaxed) : 0.0f;
}

void Instrument::handleMidi (const uint8_t* data, int size) noexcept
{
    if (data == nullptr || size < 1)
        return;
    const auto status = data[0] & 0xf0;
    const auto d1 = size > 1 ? (int) (data[1] & 0x7f) : 0;
    const auto d2 = size > 2 ? (int) (data[2] & 0x7f) : 0;
    switch (status)
    {
        case 0x90:
        case 0x80:
        {
            if (size < (status == 0x90 ? 3 : 2)) return;
            auto& depth = keyDepth[(size_t) d1];
            if (status == 0x90 && d2 > 0)
            {
                depth = (uint8_t) std::min (255, depth + 1);
                noteOn (d1, (float) d2 / 127.0f);
            }
            else if (depth > 1)
            {
                --depth;   // the key was struck again meanwhile: that newer note keeps sounding
            }
            else
            {
                depth = 0;
                noteOff (d1);
            }
            break;
        }
        case 0xb0:
            if (size < 3) return;
            if (d1 == 1)
                modWheel = (float) d2 / 127.0f;
            else if (d1 == 64)
            {
                const bool down = d2 >= 64;
                if (down != sustainDown)
                {
                    sustainDown = down;
                    sustainChanged (down);
                }
            }
            else if (d1 == 120 || d1 == 123)
            {
                if (sustainDown)
                {
                    sustainDown = false;
                    sustainChanged (false);
                }
                clearKeys();
                if (d1 == 120)
                    allSoundOff();
                else
                    for (int n = 0; n < 128; ++n)
                        noteOff (n);
            }
            else if (d1 == 121)
            {
                pitchBend = 0.0f;
                modWheel = 0.0f;
            }
            break;
        case 0xe0:
            if (size < 3) return;
            pitchBend = 2.0f * (float) (((d2 << 7) | d1) - 8192) / 8192.0f;
            break;
        default:
            break;
    }
}

void Instrument::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    if (channels == nullptr || numChannels < 1 || channels[0] == nullptr || numSamples <= 0)
        return;
    float* left = channels[0];
    float* right = numChannels > 1 && channels[1] != nullptr ? channels[1] : nullptr;
    const auto trim = std::pow (10.0f, preset().trimDb / 20.0f);

    // engines render at most 512 samples at a time (their scratch size)
    constexpr int kMaxRender = 512;
    std::array<float, kMaxRender> monoRight;
    for (int done = 0; done < numSamples;)
    {
        const auto n = std::min (kMaxRender, numSamples - done);
        float* l = left + done;
        float* r = right != nullptr ? right + done : monoRight.data();
        renderBlock (l, r, n);
        if (trim != 1.0f)
            for (int i = 0; i < n; ++i)
            {
                l[i] *= trim;
                r[i] *= trim;
            }

        // NaN / Inf guard: a broken state is reset rather than sent to the speakers
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
            sum += std::abs (l[i]) + std::abs (r[i]);
        if (! std::isfinite (sum))
        {
            clearKeys();
            panic();
            std::fill (l, l + n, 0.0f);
            std::fill (r, r + n, 0.0f);
        }
        else
        {
            // Link the knee across both channels so a loud strike stays in
            // place in the stereo image. Leave some room for the track FX.
            constexpr float threshold = 0.78f, knee = 0.16f;
            for (int i = 0; i < n; ++i)
            {
                const auto peak = std::max (std::abs (l[i]), std::abs (r[i]));
                if (peak <= threshold)
                    continue;
                const auto gain = (threshold + knee * std::tanh ((peak - threshold) / knee)) / peak;
                l[i] *= gain;
                r[i] *= gain;
            }
        }

        if (right == nullptr)
            for (int i = 0; i < n; ++i)
                l[i] = 0.5f * (l[i] + r[i]);
        done += n;
    }
}

std::unique_ptr<Instrument> createInstrument (int presetIndex)
{
    const auto& p = InstrumentPresets::get (presetIndex);
    const auto index = std::clamp (presetIndex, 0, kNumPresets - 1);
    switch (p.engine)
    {
        case InstrumentEngine::Piano:  return makePianoInstrument (index);
        case InstrumentEngine::FmKeys: return makeFmKeysInstrument (index);
        case InstrumentEngine::Organ:  return makeOrganInstrument (index);
        case InstrumentEngine::Synth:  return makeSynthInstrument (index);
        case InstrumentEngine::Pads:   return makePadInstrument (index);
    }
    return makePianoInstrument (index);
}
} // namespace lm
