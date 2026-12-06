// Acoustic grand piano: modal (additive) synthesis.
//
// Every note is a bank of damped complex resonators, one per string partial, at the
// stretched, inharmonic partial frequencies f_n = n f0 sqrt(1 + B n^2) (B grows from the
// wound bass strings to the short treble strings; octaves are stretch-tuned on top). The
// low partials get a second, slightly detuned resonator with a slower decay: the beating of
// the unison strings and the piano's double decay (a loud "prompt" sound and a long
// "aftersound"). Partial amplitudes come from the hammer position (comb), a velocity-
// dependent hammer-felt low-pass (soft = dark, hard = bright) and soundboard radiation.
// Each note adds a short filtered-noise hammer knock. Releasing a key drops its damper
// (the top 20 notes have none); the sustain pedal lifts them all and opens a small
// sympathetic-resonance network fed by everything that sounds.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
constexpr int kMaxPartials = 40;
constexpr int kDoubled = 12;                       // partials with a second, detuned resonator
constexpr int kMaxResonators = kMaxPartials + kDoubled;   // 52: a multiple of 4
constexpr int kBlock = 512;
constexpr int kFirstUndampedNote = 89;             // real grands have no dampers up here

struct PianoPatch
{
    float brightness;    // hammer-felt cutoff scale
    float hammer;        // knock level
    float decay;         // sustain time scale
    float stretch;       // octave stretch scale
    float level;
};

constexpr PianoPatch kPatches[] {
    { 1.0f, 1.0f, 1.0f, 1.0f, 0.95f },    // Concert Grand
    { 1.7f, 1.25f, 0.85f, 1.1f, 0.85f },  // Bright Grand
    { 0.55f, 0.6f, 1.15f, 0.9f, 1.1f },   // Mellow Grand
};

uint32_t hashNote (int note, int k) noexcept
{
    auto h = (uint32_t) (note * 7919 + k * 104729 + 12345);
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h;
}

float unitRandom (int note, int k) noexcept { return (float) (hashNote (note, k) & 0xffff) / 65535.0f * 2.0f - 1.0f; }

struct PianoVoice : VoiceBase
{
    int count = 0;
    std::array<float, kMaxResonators> re {}, im {}, c {}, s {}, cu {}, su {}, rDamped {};
    float gainL = 0.5f, gainR = 0.5f;
    bool damper = true;
    float energy = 0.0f;

    dsp::Noise noise;
    dsp::Svf knock;
    float knockEnv = 0.0f, knockK = 0.99f, knockLevel = 0.0f;
    dsp::OnePole thump;
    float thumpEnv = 0.0f, thumpK = 0.99f, thumpLevel = 0.0f;
    double sr = 48000.0;

    void release() noexcept
    {
        if (! damper)
            return;
        for (int k = 0; k < count; ++k)
        {
            c[(size_t) k] = rDamped[(size_t) k] * cu[(size_t) k];
            s[(size_t) k] = rDamped[(size_t) k] * su[(size_t) k];
        }
    }

    float loudness() const noexcept { return energy; }

    void start (int noteNumber, float velocity, const PianoPatch& patch, float tone, float hammerMacro,
                float releaseMacro, double sampleRate) noexcept
    {
        sr = sampleRate;
        const auto n0 = (float) noteNumber;
        // Railsback-style stretch: flat bass, sharp treble (cents)
        const auto fromMiddle = n0 - 60.0f;
        const auto stretchCents = patch.stretch * (fromMiddle > 0 ? 0.011f * fromMiddle * fromMiddle
                                                                  : -0.008f * fromMiddle * fromMiddle);
        const auto f0 = dsp::midiToHz (n0 + stretchCents * 0.01f);
        const auto inharm = 1.0e-4f * std::pow (10.0f, std::max (0.0f, n0 - 40.0f) / 68.0f * 2.2f);
        const auto t60 = std::clamp (24.0f * std::exp2 (-(n0 - 21.0f) / 17.0f) * patch.decay, 0.35f, 30.0f);
        const auto vel = std::clamp (velocity, 0.0f, 1.0f);
        const auto felt = (650.0f + 9000.0f * std::pow (vel, 1.7f)) * patch.brightness
                          * std::exp2 ((tone - 0.5f) * 2.4f) * (1.0f + std::max (0.0f, fromMiddle) / 40.0f);
        const auto limitHz = std::min ((float) (sampleRate * 0.45), 15000.0f);
        constexpr float strike = 0.118f;   // hammer at ~1/8.5 of the string

        const auto dampT60 = (noteNumber < 40 ? 0.55f : 0.28f) * std::exp2 ((releaseMacro - 0.5f) * 3.0f);
        damper = noteNumber < kFirstUndampedNote;

        std::array<float, kMaxPartials> amp {}, freq {}, decayT {};
        int partials = 0;
        float total = 0.0f;
        for (int n = 1; n <= kMaxPartials; ++n)
        {
            const auto fn = (float) n * f0 * std::sqrt (1.0f + inharm * (float) (n * n));
            if (fn > limitHz && n > 1)
                break;
            const auto comb = 0.2f + 0.8f * std::abs (std::sin (dsp::kPi * (float) n * strike));
            const auto a = comb * std::exp (-fn / felt) * (fn / (fn + 90.0f)) / std::pow ((float) n, 0.55f);
            amp[(size_t) partials] = a;
            freq[(size_t) partials] = std::min (fn, limitHz);
            decayT[(size_t) partials] = t60 / (1.0f + fn / 1400.0f);
            total += a;
            ++partials;
        }

        const auto velGain = 0.03f + 0.97f * vel * vel;
        const auto norm = total > 0.0f ? 0.32f * velGain * patch.level / total : 0.0f;
        count = 0;
        auto add = [&] (float a, float hz, float decaySeconds)
        {
            const auto k = (size_t) count++;
            const auto w = dsp::kTwoPi * hz / (float) sampleRate;
            cu[k] = std::cos (w);
            su[k] = std::sin (w);
            const auto r = dsp::decayCoeff (decaySeconds, sampleRate);
            rDamped[k] = std::min (r, dsp::decayCoeff (dampT60, sampleRate));
            c[k] = r * cu[k];
            s[k] = r * su[k];
            re[k] = a;
            im[k] = 0.0f;
        };
        for (int p = 0; p < partials; ++p)
        {
            const auto a = amp[(size_t) p] * norm;
            if (p < kDoubled)
            {
                const auto detune = (0.35f + 0.5f * std::abs (unitRandom (noteNumber, p))) * 0.01f / 12.0f;   // cents
                const auto up = std::exp2 (detune), down = std::exp2 (-detune * 0.7f);
                add (a * 0.72f, freq[(size_t) p] * up, std::max (0.08f, decayT[(size_t) p] * 0.2f));
                add (a * 0.28f, freq[(size_t) p] * down, std::max (0.2f, decayT[(size_t) p] * 1.1f));
            }
            else
            {
                add (a, freq[(size_t) p], std::max (0.05f, decayT[(size_t) p] * 0.45f));
            }
        }
        while ((count & 3) != 0)
        {
            const auto k = (size_t) count++;
            re[k] = im[k] = 0.0f;
            c[k] = cu[k] = 1.0f;
            s[k] = su[k] = 0.0f;
            rDamped[k] = 1.0f;
        }

        // hammer knock: band-passed noise (brighter and louder when hit harder) + a thump
        noise.state = hashNote (noteNumber, 99) | 1u;
        knock.reset();
        knock.set (std::min (900.0f + 3200.0f * vel + f0 * 1.5f, (float) (sampleRate * 0.4)), 0.9f, sampleRate);
        knockEnv = 1.0f;
        knockK = dsp::decayCoeff (0.035, sampleRate);
        knockLevel = 0.05f * patch.hammer * hammerMacro * 2.0f * velGain * (0.5f + 0.5f * vel);
        thump.setCutoff (120.0f + f0 * 0.5f, sampleRate);
        thump.z = 0.0f;
        thumpEnv = 1.0f;
        thumpK = dsp::decayCoeff (0.09, sampleRate);
        thumpLevel = 0.6f * knockLevel * (noteNumber < 60 ? 1.0f : 0.5f);

        const auto pan = std::clamp ((n0 - 64.0f) / 64.0f, -1.0f, 1.0f) * 0.45f;
        gainL = std::sqrt (0.5f * (1.0f - pan));
        gainR = std::sqrt (0.5f * (1.0f + pan));
        energy = 1.0f;
    }

    void render (float* left, float* right, float* tmp, int n) noexcept
    {
        std::fill (tmp, tmp + n, 0.0f);
        for (int k = 0; k < count; k += 4)
        {
            const auto i0 = (size_t) k;
            float r0 = re[i0], r1 = re[i0 + 1], r2 = re[i0 + 2], r3 = re[i0 + 3];
            float m0 = im[i0], m1 = im[i0 + 1], m2 = im[i0 + 2], m3 = im[i0 + 3];
            const float c0 = c[i0], c1 = c[i0 + 1], c2 = c[i0 + 2], c3 = c[i0 + 3];
            const float s0 = s[i0], s1 = s[i0 + 1], s2 = s[i0 + 2], s3 = s[i0 + 3];
            for (int i = 0; i < n; ++i)
            {
                const auto a0 = r0 * c0 - m0 * s0; m0 = r0 * s0 + m0 * c0; r0 = a0;
                const auto a1 = r1 * c1 - m1 * s1; m1 = r1 * s1 + m1 * c1; r1 = a1;
                const auto a2 = r2 * c2 - m2 * s2; m2 = r2 * s2 + m2 * c2; r2 = a2;
                const auto a3 = r3 * c3 - m3 * s3; m3 = r3 * s3 + m3 * c3; r3 = a3;
                tmp[i] += (m0 + m1) + (m2 + m3);
            }
            re[i0] = r0; re[i0 + 1] = r1; re[i0 + 2] = r2; re[i0 + 3] = r3;
            im[i0] = m0; im[i0 + 1] = m1; im[i0 + 2] = m2; im[i0 + 3] = m3;
        }

        if (knockEnv > 1.0e-4f)
        {
            for (int i = 0; i < n; ++i)
            {
                float bp = 0.0f;
                const auto x = noise.next();
                knock.process (x, bp);
                const auto th = thump.lp (x);
                tmp[i] += bp * knockEnv * knockLevel + th * thumpEnv * thumpLevel * 4.0f;
                knockEnv *= knockK;
                thumpEnv *= thumpK;
            }
            if (knockEnv <= 1.0e-4f)
                knockEnv = thumpEnv = 0.0f;
        }

        for (int i = 0; i < n; ++i)
        {
            const auto x = tmp[i] * nextFade();
            left[i] += x * gainL;
            right[i] += x * gainR;
        }

        float e = 0.0f;
        for (int k = 0; k < count; ++k)
            e += re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k];
        energy = e;
        if ((e < 1.0e-10f && knockEnv == 0.0f) || (dying && fade <= 0.0f))
            active = false;
    }
};

class PianoInstrument final : public Instrument
{
public:
    explicit PianoInstrument (int preset)
        : Instrument (preset), patch (kPatches[std::clamp (InstrumentPresets::get (preset).variant, 0, 2)])
    {
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        resonance.prepare (sampleRate, 0.43);
        room.prepare (sampleRate);
        room.setDecay (1.7f, 0.45f);
        tiltL.setCutoff (2500.0f, sampleRate);
        tiltR.setCutoff (2500.0f, sampleRate);
        resonanceT60 = -1.0f;
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }

    void panic() noexcept override
    {
        pool.killAll();
        resonance.reset();
        room.reset();
        tiltL.z = tiltR.z = 0.0f;
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        auto& v = pool.allocate (note);
        v.start (note, velocity, patch, macro (0), macro (1), macro (3), sr);
    }
    void noteOff (int note) noexcept override { pool.noteOff (note, sustainDown); }
    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);
        for (auto& v : pool.voices)
            if (v.active)
                v.render (left, right, scratch.data(), n);

        // sympathetic resonance: undamped strings ring along (long with the pedal down)
        const auto res = macro (2);
        const auto t60 = sustainDown ? 1.2f + 1.6f * res : 0.25f + 0.2f * res;
        if (std::abs (t60 - resonanceT60) > 0.01f)
        {
            resonanceT60 = t60;
            resonance.setDecay (t60, 0.55f);
        }
        const auto resMix = (sustainDown ? 0.10f : 0.04f) + 0.16f * res;
        resonance.process (left, right, n, resMix);

        // tone tilt: below the middle darker, above it a presence lift
        const auto tone = macro (0);
        const auto lowBlend = tone < 0.5f ? (0.5f - tone) * 1.4f : 0.0f;
        const auto lift = tone > 0.5f ? (tone - 0.5f) * 1.2f : 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const auto lpL = tiltL.lp (left[i]), lpR = tiltR.lp (right[i]);
            left[i] += lowBlend * (lpL - left[i]) + lift * (left[i] - lpL);
            right[i] += lowBlend * (lpR - right[i]) + lift * (right[i] - lpR);
        }

        room.process (left, right, n, macro (4) * 0.55f);
    }

private:
    const PianoPatch patch;
    double sr = 48000.0;
    VoicePool<PianoVoice> pool;
    std::array<float, kBlock> scratch {};
    dsp::Reverb resonance, room;
    dsp::OnePole tiltL, tiltR;
    float resonanceT60 = -1.0f;
};
} // namespace

std::unique_ptr<Instrument> makePianoInstrument (int presetIndex)
{
    return std::make_unique<PianoInstrument> (presetIndex);
}
} // namespace lm
