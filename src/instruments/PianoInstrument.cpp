// Concert Grand uses stereo samples. Bright and Mellow Grand, and the
// fallback when the bank is missing, use modal (additive) synthesis.
//
// Every note is a bank of damped complex resonators, one per string partial, at the
// stretched, inharmonic partial frequencies relative to the tuned fundamental. The
// low partials get a second, slightly detuned resonator with a slower decay: the beating of
// the unison strings and the piano's double decay (a loud "prompt" sound and a long
// "aftersound"). Partial amplitudes come from the hammer position (comb), a velocity-
// dependent hammer-felt low-pass (soft = dark, hard = bright) and soundboard radiation.
// Each note adds a short filtered-noise hammer knock. Releasing a key drops its damper
// (the top 20 notes have none); the sustain pedal lifts them all and opens a small
// sympathetic-resonance network fed by everything that sounds.

#include "Instrument.h"
#include "ConcertGrand.h"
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
    float attack = 0.0f, attackStep = 0.0f;

    dsp::Noise noise;
    dsp::Svf knock, keybed;
    float knockEnv = 0.0f, knockK = 0.99f, knockLevel = 0.0f;
    dsp::OnePole thump;
    float thumpEnv = 0.0f, thumpK = 0.99f, thumpLevel = 0.0f;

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
        const auto n0 = (float) noteNumber;
        // Anchor concert A. A low speaking length in the treble stretches the
        // partials, but the first partial should still be at the tuned pitch.
        const auto offset = n0 - 69.0f;
        const auto stretchCents = patch.stretch * offset * std::abs (offset) * (offset > 0.0f ? 0.014f : 0.007f);
        const auto f0 = dsp::midiToHz (n0 + stretchCents * 0.01f);
        const auto stiffness = 0.00007f * std::exp2 (std::max (0.0f, n0 - 44.0f) / 10.5f);
        const auto low = std::clamp ((55.0f - n0) / 31.0f, 0.0f, 1.0f);
        const auto high = std::clamp ((n0 - 58.0f) / 42.0f, 0.0f, 1.0f);
        const auto t60 = std::clamp (9.5f * std::exp2 ((60.0f - n0) / 23.0f) * patch.decay, 0.6f, 26.0f);
        const auto vel = std::clamp (velocity, 0.0f, 1.0f);
        const auto hardness = vel * vel;
        const auto felt = (470.0f + 2850.0f * hardness + 0.85f * f0) * patch.brightness
                          * std::exp2 ((tone - 0.5f) * 2.4f);
        const auto limitHz = std::min ((float) (sampleRate * 0.45), 15000.0f);
        const auto strike = 0.119f - high * 0.041f + 0.002f * unitRandom (noteNumber, 58);
        const auto slope = 1.32f - 0.14f * low + 0.18f * high - 0.30f * hardness;
        // Finite hammer contact: soft and wound strings speak a little more slowly.
        attack = 0.0f;
        attackStep = 1.0f / ((float) sampleRate * (0.0016f + 0.0042f * (1.0f - vel) + 0.0024f * low));

        const auto dampT60 = (noteNumber < 40 ? 0.55f : 0.28f) * std::exp2 ((releaseMacro - 0.5f) * 3.0f);
        damper = noteNumber < kFirstUndampedNote;

        std::array<float, kMaxPartials> amp {}, freq {}, decayT {};
        int partials = 0;
        float modePower = 0.0f;
        for (int n = 1; n <= kMaxPartials; ++n)
        {
            const auto harmonic = (float) n;
            const auto fn = f0 * harmonic * std::sqrt ((1.0f + stiffness * harmonic * harmonic) / (1.0f + stiffness));
            if (fn > limitHz && n > 1)
                break;
            const auto comb = 0.22f + 0.78f * std::abs (std::sin (dsp::kPi * harmonic * strike));
            // A broad soundboard response around the low mids, then progressively
            // less radiation above the bridge's efficient range.
            const auto body = fn / (fn + 52.0f) * (1.0f + 0.36f / (1.0f + std::pow ((fn - 275.0f) / 245.0f, 2.0f)));
            const auto colour = 1.0f + 0.12f * unitRandom (noteNumber, n + 67);
            const auto a = colour * body * comb * std::exp (-(fn - f0) / felt) / std::pow (harmonic, slope);
            amp[(size_t) partials] = a;
            freq[(size_t) partials] = std::min (fn, limitHz);
            decayT[(size_t) partials] = t60 / (1.0f + fn / 4100.0f + 0.048f * (harmonic - 1.0f));
            modePower += a * a;
            ++partials;
        }

        // Match the energy of the modes. Dividing by the sum of their peaks
        // starves bass notes, which have many more radiating partials.
        const auto velGain = 0.012f + 0.988f * std::pow (vel, 1.38f);
        const auto norm = 0.36f * velGain * patch.level * (1.0f + 0.06f * low - 0.08f * high)
                          / std::sqrt (std::max (modePower, 1.0e-12f));
        count = 0;
        auto add = [&] (float a, float hz, float decaySeconds, float phase)
        {
            const auto k = (size_t) count++;
            const auto w = dsp::kTwoPi * hz / (float) sampleRate;
            cu[k] = std::cos (w);
            su[k] = std::sin (w);
            const auto r = dsp::decayCoeff (decaySeconds, sampleRate);
            rDamped[k] = std::min (r, dsp::decayCoeff (dampT60, sampleRate));
            c[k] = r * cu[k];
            s[k] = r * su[k];
            re[k] = a * std::cos (phase);
            im[k] = a * std::sin (phase);
        };
        for (int p = 0; p < partials; ++p)
        {
            // The felt excites a brief bright attack above the sustaining modes.
            const auto edge = 1.0f + hardness * std::min (1.8f, 0.18f * (float) p);
            const auto a = amp[(size_t) p] * norm;
            // Each bridge mode has its own phase. The unison pair starts
            // together and gradually separates as the prompt sound decays.
            const auto phase = dsp::kPi * unitRandom (noteNumber, p + 123);
            const auto hz = freq[(size_t) p];
            const auto decay = decayT[(size_t) p];
            if (p < kDoubled)
            {
                const auto beats = (0.55f + 0.85f * std::abs (unitRandom (noteNumber, p))) * (1.0f - low * 0.85f);
                const auto ratio = std::exp2 (beats / 2400.0f);
                const auto tail = 0.48f / (1.0f + 0.14f * (float) p);
                add (a * (edge - tail), hz * ratio, decay * 0.32f / (1.0f + 0.31f * (float) p), phase);
                add (a * tail, hz / ratio, decay, phase + unitRandom (noteNumber, p + 173) * 0.32f);
            }
            else
                add (a * edge, hz, std::max (0.05f, decay * 0.11f), phase);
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
        noise.state = hashNote (noteNumber, 99 + (int) (age % 17)) | 1u;
        knock.reset();
        keybed.reset();
        keybed.set (176.0f + 0.19f * std::min (f0, 1200.0f), 2.8f, sampleRate);
        knock.set (std::min (520.0f + 2500.0f * hardness + f0 * 0.6f, (float) (sampleRate * 0.4)), 0.9f, sampleRate);
        knockEnv = 1.0f;
        knockK = dsp::decayCoeff (0.056, sampleRate);
        knockLevel = 0.132f * patch.hammer * hammerMacro * 2.0f * velGain * (0.55f + 0.45f * vel);
        thump.setCutoff (155.0f + std::min (f0 * 0.22f, 200.0f), sampleRate);
        thump.z = 0.0f;
        thumpEnv = 1.0f;
        thumpK = dsp::decayCoeff (0.09, sampleRate);
        thumpLevel = knockLevel * (0.70f + 0.25f * low);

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

        for (int i = 0; i < n && attack < 1.0f; ++i)
        {
            attack = std::min (1.0f, attack + attackStep);
            tmp[i] *= attack * attack * (3.0f - 2.0f * attack);
        }

        if (knockEnv > 1.0e-4f)
        {
            for (int i = 0; i < n; ++i)
            {
                float bp = 0.0f;
                const auto x = noise.next();
                knock.process (x, bp);
                const auto th = thump.lp (x);
                float wood = 0.0f;
                keybed.process (x, wood);
                tmp[i] += bp * knockEnv * knockLevel + (th * 3.0f + wood * 2.1f) * thumpEnv * thumpLevel;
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
        if (InstrumentPresets::get (preset).variant == 0)
            grand = ConcertGrand::create();
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        // Three octaves of open strings respond to harmonics transmitted
        // through the bridge with the sustain pedal down.
        for (size_t i = 0; i < strings.size(); ++i)
        {
            const auto hz = dsp::midiToHz (48.0f + (float) i);
            strings[i].set (hz, hz * 0.79f, sampleRate);
        }
        damperK = dsp::decayCoeff (0.16, sampleRate);
        resonance.prepare (sampleRate, 0.43);
        // Early arrivals from opposite ends of the soundboard. Feed no
        // low bass into the stereo difference so it stays centred in mono.
        board.prepare ((int) (sampleRate * 0.018));
        boardBass.setCutoff (190.0f, sampleRate);
        boardTreble.setCutoff (5400.0f, sampleRate);
        constexpr double arrivals[] { 0.0032, 0.0057, 0.0098, 0.0161 };
        for (size_t i = 0; i < taps.size(); ++i)
            taps[i] = std::max (1, (int) (arrivals[i] * sampleRate));
        room.prepare (sampleRate);
        room.setDecay (2.15f, 0.42f);
        tiltL.setCutoff (2500.0f, sampleRate);
        tiltR.setCutoff (2500.0f, sampleRate);
        resonanceT60 = -1.0f;
        panic();
    }

    int activeVoices() const noexcept override { return grand ? grand->count() : pool.countSounding(); }

    void allSoundOff() noexcept override
    {
        if (grand) grand->fadeAll();
        else pool.fadeAll();
    }

    void panic() noexcept override
    {
        clearKeys();
        pool.killAll();
        if (grand) grand->reset();
        for (auto& string : strings)
            string.reset();
        pedalRing = 0.0f;
        resonance.reset();
        room.reset();
        board.reset();
        boardBass.z = boardTreble.z = tiltL.z = tiltR.z = 0.0f;
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        if (grand)
            return grand->start (note, velocity, macro (1), macro (3), sr);
        auto& v = pool.allocate (note);
        v.start (note, velocity, patch, macro (0), macro (1), macro (3), sr);
    }
    void noteOff (int note) noexcept override
    {
        if (grand) grand->noteOff (note, sustainDown);
        else pool.noteOff (note, sustainDown);
    }
    void sustainChanged (bool down) noexcept override
    {
        if (grand) grand->sustain (down);
        else pool.sustain (down);
    }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);
        if (grand)
            grand->mix (left, right, n, pitchBend, macro (2));
        else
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
        // The narrow bands ring only at sympathetic pitches. Damp their
        // stored energy on pedal-up, including when the pedal is tapped again.
        if (sustainDown || pedalRing > 0.0f)
        {
            if (sustainDown) pedalRing = 1.0f;
            for (int i = 0; i < n; ++i)
            {
                const auto drive = sustainDown ? (left[i] + right[i]) * 0.5f : 0.0f;
                float sum = 0.0f;
                for (auto& string : strings)
                {
                    float bp = 0.0f;
                    string.process (drive, bp);
                    sum += bp * string.k;
                    if (! sustainDown)
                    {
                        string.ic1 *= damperK;
                        string.ic2 *= damperK;
                    }
                }
                left[i] += sum * res * 0.29f;
                right[i] += sum * res * 0.29f;
                if (! sustainDown) pedalRing *= damperK;
            }
            if (pedalRing < 1.0e-5f)
            {
                for (auto& string : strings) string.reset();
                pedalRing = 0.0f;
            }
        }
        const auto resMix = (sustainDown ? 0.17f : 0.115f) * res;
        resonance.process (left, right, n, grand ? resMix * 0.45f : resMix);

        // tone tilt: below the middle darker, above it a presence lift
        const auto tone = macro (0);
        const auto lowBlend = tone < 0.5f ? (0.5f - tone) * 1.4f : 0.0f;
        const auto lift = tone > 0.5f ? (tone - 0.5f) * 1.2f : 0.0f;
        for (int i = 0; i < n; ++i)
        {
            if (! grand)   // the recorded piano already has a stereo soundboard
            {
                const auto mid = 0.5f * (left[i] + right[i]);
                board.push (boardTreble.lp (mid - boardBass.lp (mid)));
                const auto side = (board.readInt (taps[0]) - board.readInt (taps[1])) * 0.105f
                                  + (board.readInt (taps[2]) - board.readInt (taps[3])) * 0.068f;
                left[i] += side;
                right[i] -= side;
            }
            const auto lpL = tiltL.lp (left[i]), lpR = tiltR.lp (right[i]);
            left[i] += lowBlend * (lpL - left[i]) + lift * (left[i] - lpL);
            right[i] += lowBlend * (lpR - right[i]) + lift * (right[i] - lpR);
        }

        room.process (left, right, n, macro (4) * (grand ? 0.30f : 0.64f));
    }

private:
    const PianoPatch patch;
    std::unique_ptr<ConcertGrand> grand;
    double sr = 48000.0;
    VoicePool<PianoVoice> pool;
    std::array<float, kBlock> scratch {};
    dsp::Reverb resonance, room;
    std::array<dsp::Svf, 36> strings {};
    float damperK = 0.0f, pedalRing = 0.0f;
    dsp::DelayLine board;
    std::array<int, 4> taps {};
    dsp::OnePole boardBass, boardTreble, tiltL, tiltR;
    float resonanceT60 = -1.0f;
};
} // namespace

std::unique_ptr<Instrument> makePianoInstrument (int presetIndex)
{
    return std::make_unique<PianoInstrument> (presetIndex);
}
} // namespace lm
