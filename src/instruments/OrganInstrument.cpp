// Drawbar tonewheel organ with a rotary-speaker simulation.
//
// Nine contacts per key tap shared pitches at the drawbar footages 16', 5 1/3', 8', 4',
// 2 2/3', 2', 1 3/5', 1 1/3', 1'. Wheels above the top of the generator fold back an
// octave. The filtered contact noise and single-trigger third-harmonic percussion
// go through a tube-style overdrive with the drawbars. Horn and drum split at
// 800 Hz, each with Doppler and amplitude modulation at two virtual microphones.
// The mod wheel (above half way) toggles the rotor speed.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
// Footages share equal-tempered generator wheels, including the third and fifth harmonics.
constexpr std::array<int, 9> kWheelOffsets { -12, 7, 0, 12, 19, 24, 28, 31, 36 };

struct OrganPatch { std::array<float, 9> drawbars; float level; };   // drawbar settings 0..8

constexpr OrganPatch kPatches[] {
    { { 8, 8, 8, 0, 0, 0, 0, 0, 0 }, 1.0f },   // Jazz: 888 000 000 + percussion
    { { 8, 8, 8, 8, 0, 0, 0, 0, 0 }, 0.9f },   // Rock: 888 800 000, driven
    { { 8, 8, 8, 8, 6, 8, 0, 4, 8 }, 0.7f },   // Full: 888 868 048
};

struct OrganVoice : VoiceBase
{
    std::array<float, 9> phase {}, inc {}, contactLag {};
    float env = 0.0f;
    bool released = false;
    float clickEnv = 0.0f;
    float percEnv = 0.0f;
    dsp::Noise noise;
    dsp::Svf click;

    float loudness() const noexcept { return env; }
    void release() noexcept { released = true; clickEnv = std::max (clickEnv, 0.4f); }
};

class OrganInstrument final : public Instrument
{
public:
    explicit OrganInstrument (int preset)
        : Instrument (preset), patch (kPatches[std::clamp (InstrumentPresets::get (preset).variant, 0, 2)])
    {
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        envStep = 1.0f / (float) (0.0035 * sr);
        clickK = dsp::decayCoeff (0.016, sr);
        percK = dsp::decayCoeff (0.9, sr);
        crossL.setCutoff (800.0f, sr);
        hornLeft.setCutoff (2300.0f, sr);
        hornRight.setCutoff (2300.0f, sr);
        rotorBlendK = dsp::onePoleCoeff (0.008, sr);
        hornDelay.prepare ((int) (0.01 * sr));
        drumDelay.prepare ((int) (0.01 * sr));
        reverb.prepare (sampleRate);
        reverb.setDecay (1.4f, 0.5f);
        dc.setCutoff (15.0f, sr);
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }

    void allSoundOff() noexcept override { pool.fadeAll(); }

    void panic() noexcept override
    {
        clearKeys();
        pool.killAll();
        hornDelay.reset();
        drumDelay.reset();
        reverb.reset();
        crossL.z = hornLeft.z = hornRight.z = dc.z = 0.0f;
        wheelFrames = 0;
        rotorMix = macro (4) > 0.05f ? 1.0f : 0.0f;
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        // single-trigger percussion: only a note struck with no other key down sounds it
        const bool percussion = ! pool.anyKeyDown();
        auto& v = pool.allocate (note);
        const auto hz = dsp::midiToHz ((float) note);
        const auto top = std::min (5900.0f, (float) (sr * 0.45));
        for (size_t j = 0; j < kWheelOffsets.size(); ++j)
        {
            auto wheel = note + kWheelOffsets[j];
            auto f = dsp::midiToHz ((float) wheel);
            while (f > top)
            {
                wheel -= 12;
                f *= 0.5f;
            }
            v.inc[j] = f / (float) sr;
            // At contact, pick up the wheel wherever it has turned since the last
            // note, including time spent silent. Octaves can tap the same wheel.
            const auto turns = (double) wheelFrames * v.inc[j] + (wheel + 128) * 0.61803398875;
            v.phase[j] = (float) (turns - std::floor (turns));
            v.contactLag[j] = (float) ((note * 7 + (int) j * 11) % 17) * (0.45f - 0.2f * velocity) / 16.0f;
        }
        v.env = 0.0f;
        v.released = false;
        // Finger speed affects contact noise, not the sustained wheel level.
        v.clickEnv = 0.55f + 0.45f * velocity;
        v.percEnv = percussion ? 1.0f : 0.0f;
        v.noise.state = (0xabcdefu + (uint32_t) note * 7919u + (uint32_t) wheelFrames) | 1u;
        v.click.reset();
        v.click.set (std::min (2600.0f + hz, (float) (sr * 0.4)), 0.8f, sr);
    }
    void noteOff (int note) noexcept override { pool.noteOff (note, sustainDown); }
    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        wheelFrames += (uint64_t) n;
        // drawbar registration: the macro morphs from the lower footages to the full preset
        const auto tone = macro (0);
        std::array<float, 9> bars {};
        float total = 0.0f;
        for (size_t j = 0; j < 9; ++j)
        {
            const auto lower = j < 3 ? 1.0f : std::clamp (tone * 2.0f, 0.0f, 1.0f);
            const auto extra = j >= 3 ? std::max (0.0f, tone - 0.5f) * 2.0f * (j >= 5 ? 5.0f : 3.0f) : 0.0f;
            const auto bar = std::min (8.0f, patch.drawbars[j] * lower + extra);
            bars[j] = bar > 0.0f ? std::pow (10.0f, (bar - 8.0f) * 3.0f / 20.0f) : 0.0f;   // 3 dB per step
            total += bars[j];
        }
        const auto norm = 0.16f * patch.level / std::max (1.0f, std::sqrt (total * 1.5f));
        const auto percLevel = macro (1) * 0.5f;
        const auto clickLevel = macro (2) * 0.12f;

        std::fill (mono.begin(), mono.begin() + n, 0.0f);
        for (auto& v : pool.voices)
        {
            if (! v.active)
                continue;
            for (int i = 0; i < n; ++i)
            {
                v.env = v.released ? std::max (0.0f, v.env - envStep * 0.5f) : std::min (1.0f, v.env + envStep);
                float y = 0.0f;
                for (size_t j = 0; j < 9; ++j)
                {
                    v.phase[j] = dsp::wrap01 (v.phase[j] + v.inc[j]);
                    const auto contact = v.env >= 1.0f ? 1.0f : std::clamp ((v.env - v.contactLag[j]) * 2.0f, 0.0f, 1.0f);
                    y += bars[j] * contact * dsp::sine01 (v.phase[j]);
                }
                y *= norm;
                if (v.percEnv > 1.0e-4f)
                {
                    y += dsp::sine01 (v.phase[4]) * v.percEnv * percLevel * 0.3f * v.env;
                    v.percEnv *= percK;
                }
                if (v.clickEnv > 1.0e-4f)
                {
                    float bp = 0.0f;
                    v.click.process (v.noise.next(), bp);
                    y += bp * v.clickEnv * clickLevel;
                    v.clickEnv *= clickK;
                }
                mono[(size_t) i] += y * v.nextFade();
            }
            if ((v.released && v.env <= 0.0f && v.clickEnv < 1.0e-3f) || (v.dying && v.fade <= 0.0f))
                v.active = false;
        }

        // overdrive: asymmetric tube-ish clip, level compensated
        const auto drive = macro (3);
        if (drive > 0.02f)
        {
            const auto g = 1.0f + drive * 10.0f;
            const auto makeup = 1.0f / dsp::fastTanh (g * 0.35f + 0.1f);
            for (int i = 0; i < n; ++i)
            {
                const auto x = mono[(size_t) i] * g;
                mono[(size_t) i] = dc.hp (dsp::fastTanh (x + 0.1f) - dsp::fastTanh (0.1f)) * makeup * 0.35f;
            }
        }

        // rotary speaker
        const auto leslie = macro (4);
        const bool on = leslie > 0.05f;
        const bool fast = (leslie >= 0.5f) != (modWheel >= 0.5f);
        const auto hornTarget = fast ? 6.7f : 0.8f, drumTarget = fast ? 5.9f : 0.67f;
        const auto hornK = dsp::onePoleCoeff (fast ? 0.6 : 1.0, sr);
        const auto drumK = dsp::onePoleCoeff (fast ? 3.5 : 4.5, sr);
        const auto step = 1.0f / (float) sr;
        const auto msToSamples = (float) sr * 0.001f;
        auto horn = [&] (float facing, dsp::OnePole& cabinet)
        {
            // The horn loses its top end as it rotates away from each microphone.
            const auto sample = hornDelay.read ((1.25f - 0.38f * facing) * msToSamples);
            const auto offAxis = 0.32f * (1.0f - facing);
            return (sample + offAxis * (cabinet.lp (sample) - sample)) * (1.0f + 0.43f * facing);
        };
        auto drum = [&] (float facing)
        {
            return drumDelay.read ((1.25f - 0.18f * facing) * msToSamples) * (1.0f + 0.19f * facing);
        };
        for (int i = 0; i < n; ++i)
        {
            const auto x = mono[(size_t) i];
            const auto low = crossL.lp (x);
            hornDelay.push (x - low);
            drumDelay.push (low);
            // Separate motor inertia and opposite directions, with microphones 90 degrees apart.
            hornHz += hornK * (hornTarget - hornHz);
            drumHz += drumK * (drumTarget - drumHz);
            hornPhase = dsp::wrap01 (hornPhase + hornHz * step);
            drumPhase = dsp::wrap01 (drumPhase + drumHz * step);
            const auto l = horn (dsp::sine01 (hornPhase), hornLeft) + drum (dsp::sine01 (drumPhase));
            const auto r = horn (dsp::sine01 (dsp::wrap01 (hornPhase + 0.25f)), hornRight)
                         + drum (dsp::sine01 (dsp::wrap01 (drumPhase + 0.75f)));
            // Keep the delay lines warm during bypass so switching back cannot replay an old note.
            rotorMix += rotorBlendK * ((on ? 1.0f : 0.0f) - rotorMix);
            left[i] = x + rotorMix * (0.85f * l + 0.15f * r - x);
            right[i] = x + rotorMix * (0.85f * r + 0.15f * l - x);
        }
        reverb.process (left, right, n, 0.12f);
    }

private:
    const OrganPatch patch;
    double sr = 48000.0;
    VoicePool<OrganVoice> pool;
    std::array<float, 512> mono {};
    uint64_t wheelFrames = 0;
    float envStep = 0.01f, clickK = 0.99f, percK = 0.999f;
    float hornHz = 0.8f, drumHz = 0.67f, hornPhase = 0.0f, drumPhase = 0.3f;
    float rotorMix = 1.0f, rotorBlendK = 0.0f;
    dsp::OnePole crossL, dc, hornLeft, hornRight;
    dsp::DelayLine hornDelay, drumDelay;
    dsp::Reverb reverb;
};
} // namespace

std::unique_ptr<Instrument> makeOrganInstrument (int presetIndex)
{
    return std::make_unique<OrganInstrument> (presetIndex);
}
} // namespace lm
