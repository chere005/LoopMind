// Drawbar tonewheel organ with a rotary-speaker simulation.
//
// Nine sine "tonewheels" per key at the drawbar footages 16', 5 1/3', 8', 4', 2 2/3', 2',
// 1 3/5', 1 1/3', 1' (ratios 0.5, 1.5, 1, 2, 3, 4, 5, 6, 8; wheels above the top of the
// generator fold back an octave), a key click (a short burst of filtered noise at key
// contact), single-trigger percussion on the third harmonic, a tube-style overdrive and a
// rotary speaker: horn and drum split at 800 Hz, each with Doppler (a modulated delay) and
// amplitude modulation, two virtual mics, chorale / tremolo speeds with realistic
// spin-up / spin-down. The mod wheel (above half way) switches the rotor to fast.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
constexpr std::array<float, 9> kRatios { 0.5f, 1.5f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 8.0f };

struct OrganPatch { std::array<float, 9> drawbars; float level; };   // drawbar settings 0..8

constexpr OrganPatch kPatches[] {
    { { 8, 8, 8, 0, 0, 0, 0, 0, 0 }, 1.0f },   // Jazz: 888 000 000 + percussion
    { { 8, 8, 8, 8, 0, 0, 0, 0, 0 }, 0.9f },   // Rock: 888 800 000, driven
    { { 8, 8, 8, 8, 6, 8, 0, 4, 8 }, 0.7f },   // Full: 888 868 048
};

struct OrganVoice : VoiceBase
{
    std::array<float, 9> phase {}, inc {}, level {};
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
        envStep = 1.0f / (float) (0.004 * sr);
        clickK = dsp::decayCoeff (0.012, sr);
        percK = dsp::decayCoeff (0.9, sr);
        crossL.setCutoff (800.0f, sr);
        hornDelay.prepare ((int) (0.01 * sr));
        drumDelay.prepare ((int) (0.01 * sr));
        reverb.prepare (sampleRate);
        reverb.setDecay (1.4f, 0.5f);
        dc.setCutoff (15.0f, sr);
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }

    void panic() noexcept override
    {
        pool.killAll();
        hornDelay.reset();
        drumDelay.reset();
        reverb.reset();
        crossL.z = dc.z = 0.0f;
    }

protected:
    void noteOn (int note, float) noexcept override
    {
        // single-trigger percussion: only a note struck with no other key down sounds it
        const bool percussion = ! pool.anyKeyDown();
        auto& v = pool.allocate (note);
        const auto hz = dsp::midiToHz ((float) note);
        const auto top = std::min (5900.0f, (float) (sr * 0.45));
        for (size_t j = 0; j < 9; ++j)
        {
            auto f = hz * kRatios[j];
            while (f > top) f *= 0.5f;   // foldback
            v.inc[j] = f / (float) sr;
            v.phase[j] = (float) ((note * 31 + (int) j * 17) % 64) / 64.0f;   // wheels free-run
        }
        v.env = 0.0f;
        v.released = false;
        v.clickEnv = 1.0f;
        v.percEnv = percussion ? 1.0f : 0.0f;
        v.noise.state = 0xabcdefu + (uint32_t) note * 7919u;
        v.click.reset();
        v.click.set (std::min (2600.0f + hz, (float) (sr * 0.4)), 0.8f, sr);
    }
    void noteOff (int note) noexcept override { pool.noteOff (note, sustainDown); }
    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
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
                float y = 0.0f;
                for (size_t j = 0; j < 9; ++j)
                {
                    v.phase[j] = dsp::wrap01 (v.phase[j] + v.inc[j]);
                    y += bars[j] * dsp::sine01 (v.phase[j]);
                }
                y *= norm;
                if (v.percEnv > 1.0e-4f)
                {
                    y += dsp::sine01 (v.phase[4]) * v.percEnv * percLevel * 0.3f;
                    v.percEnv *= percK;
                }
                v.env = v.released ? std::max (0.0f, v.env - envStep * 0.5f) : std::min (1.0f, v.env + envStep);
                y *= v.env;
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
        const auto blockSeconds = (float) n / (float) sr;
        hornHz += (hornTarget - hornHz) * std::min (1.0f, blockSeconds / (fast ? 0.6f : 1.0f));
        drumHz += (drumTarget - drumHz) * std::min (1.0f, blockSeconds / (fast ? 3.5f : 4.5f));
        if (! on)
        {
            for (int i = 0; i < n; ++i)
                left[i] = right[i] = mono[(size_t) i];
        }
        else
        {
            const auto msToSamples = (float) sr * 0.001f;
            const auto hornInc = hornHz / (float) sr, drumInc = drumHz / (float) sr;
            for (int i = 0; i < n; ++i)
            {
                const auto x = mono[(size_t) i];
                const auto low = crossL.lp (x);
                const auto high = x - low;
                hornDelay.push (high);
                drumDelay.push (low);
                hornPhase = dsp::wrap01 (hornPhase + hornInc);
                drumPhase = dsp::wrap01 (drumPhase + drumInc);
                const auto hs = dsp::sine01 (hornPhase), hc = dsp::sine01 (dsp::wrap01 (hornPhase + 0.25f));
                const auto ds = dsp::sine01 (drumPhase), dcos = dsp::sine01 (dsp::wrap01 (drumPhase + 0.25f));
                // two mics 90 degrees apart: each hears its own Doppler and amplitude swing
                const auto hornL = hornDelay.read ((1.2f + 0.45f * hs) * msToSamples) * (1.0f + 0.45f * hc);
                const auto hornR = hornDelay.read ((1.2f + 0.45f * hc) * msToSamples) * (1.0f - 0.45f * hs);
                const auto drumL = drumDelay.read ((1.0f + 0.2f * ds) * msToSamples) * (1.0f + 0.22f * dcos);
                const auto drumR = drumDelay.read ((1.0f + 0.2f * dcos) * msToSamples) * (1.0f - 0.22f * ds);
                left[i] = 0.8f * (hornL + drumL) + 0.2f * (hornR + drumR);
                right[i] = 0.8f * (hornR + drumR) + 0.2f * (hornL + drumL);
            }
        }
        reverb.process (left, right, n, 0.12f);
    }

private:
    const OrganPatch patch;
    double sr = 48000.0;
    VoicePool<OrganVoice> pool;
    std::array<float, 512> mono {};
    float envStep = 0.01f, clickK = 0.99f, percK = 0.999f;
    float hornHz = 0.8f, drumHz = 0.67f, hornPhase = 0.0f, drumPhase = 0.3f;
    dsp::OnePole crossL, dc;
    dsp::DelayLine hornDelay, drumDelay;
    dsp::Reverb reverb;
};
} // namespace

std::unique_ptr<Instrument> makeOrganInstrument (int presetIndex)
{
    return std::make_unique<OrganInstrument> (presetIndex);
}
} // namespace lm
