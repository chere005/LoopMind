// Subtractive analog-style synths: pads, strings, leads, basses, pluck and the
// '70s-style ladder mono synths.
//
// Voice: up to three band-limited oscillators (polyBLEP saw / square, triangle, sine) with
// octave and detune, a unison stack on oscillator 1 (supersaw), optional hard sync of
// oscillator 2 to oscillator 1, a square sub and noise; a pre-filter drive into a 4-pole
// zero-delay-feedback transistor-ladder low-pass (tanh-saturated feedback path, resonance
// up to self-oscillation), filter and amp ADSRs, keyboard tracking, glide. Mono patches use
// last-note priority with legato glide; poly patches glide from the last note played. The
// LFO and the mod wheel drive vibrato and the filter. Chorus / ensemble and reverb follow.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
enum class Wave : uint8_t { Off, Saw, Square, Triangle, Sine };
enum class Role : uint8_t { Cutoff, Attack, Release, Detune, Motion, Ensemble, Drive, Resonance, Decay, Glide, EnvAmount, Space };

struct Osc { Wave wave; float semis; float cents; float level; };

struct SynthPatch
{
    Osc osc[3];
    int unison;              // voices stacked on oscillator 1
    float unisonCents;       // total detune spread
    bool sync;               // oscillator 2 hard-synced to oscillator 1
    float sub, noise;
    float cutoff, resonance, envOctaves, keyTrack, drive, velocityOctaves;
    float aA, aD, aS, aR;    // amp ADSR (seconds; D / R are T60s)
    float fA, fD, fS, fR;    // filter ADSR
    bool mono;
    float glide;             // seconds (patches without a Glide macro)
    float lfoRate, lfoOctaves, wheelVibrato, wheelOctaves;
    float chorus; int chorusTaps; float ensembleRate;
    float reverb, reverbSeconds;
    float level;
    Role roles[kInstrumentMacros];
};

using R = Role;
using W = Wave;
constexpr SynthPatch kPatches[] {
    // 0 Analog Pad
    { { { W::Saw, 0, 0, 1 }, { W::Saw, 0, 7, 0.6f }, { W::Off, 0, 0, 0 } }, 3, 14, false, 0, 0.02f,
      1400, 0.2f, 1.2f, 0.5f, 1.0f, 0.4f,  0.9f, 1.5f, 0.85f, 1.6f,  1.2f, 2.0f, 0.6f, 1.5f,  false, 0,
      0.25f, 0.35f, 0.25f, 0.8f,  0.5f, 2, 0, 0.45f, 3.0f, 0.9f, { R::Cutoff, R::Attack, R::Release, R::Motion, R::Space } },
    // 1 String Ensemble
    { { { W::Saw, 0, 0, 1 }, { W::Saw, 12, 5, 0.35f }, { W::Off, 0, 0, 0 } }, 3, 10, false, 0, 0,
      3500, 0.05f, 0.3f, 0.4f, 1.0f, 0.3f,  0.35f, 1.0f, 0.9f, 0.9f,  0.2f, 1.0f, 0.8f, 1.0f,  false, 0,
      0.2f, 0.0f, 0.2f, 0.6f,  0.6f, 3, 5.5f, 0.4f, 2.5f, 0.9f, { R::Cutoff, R::Attack, R::Release, R::Ensemble, R::Space } },
    // 2 Super Lead
    { { { W::Saw, 0, 0, 1 }, { W::Square, -12, 0, 0.3f }, { W::Off, 0, 0, 0 } }, 7, 28, false, 0, 0,
      3800, 0.25f, 1.0f, 0.4f, 1.2f, 0.6f,  0.003f, 0.3f, 0.9f, 0.25f,  0.002f, 0.4f, 0.5f, 0.3f,  true, 0.08f,
      5.0f, 0.0f, 0.4f, 0.6f,  0.15f, 1, 0, 0.2f, 1.8f, 0.85f, { R::Cutoff, R::Attack, R::Glide, R::Detune, R::Space } },
    // 3 Poly Lead
    { { { W::Saw, 0, 0, 1 }, { W::Square, 0, -7, 0.5f }, { W::Off, 0, 0, 0 } }, 3, 14, false, 0, 0,
      2600, 0.3f, 1.5f, 0.5f, 1.1f, 0.7f,  0.003f, 0.4f, 0.8f, 0.3f,  0.002f, 0.5f, 0.4f, 0.3f,  false, 0,
      5.0f, 0.0f, 0.35f, 0.6f,  0.2f, 1, 0, 0.2f, 1.8f, 0.85f, { R::Cutoff, R::Attack, R::Release, R::Detune, R::Space } },
    // 4 Sub Bass
    { { { W::Sine, 0, 0, 1 }, { W::Triangle, 0, 0, 0.25f }, { W::Off, 0, 0, 0 } }, 1, 0, false, 0, 0,
      900, 0.0f, 0.3f, 0.3f, 1.0f, 0.2f,  0.004f, 0.3f, 1.0f, 0.12f,  0.002f, 0.3f, 0.5f, 0.2f,  true, 0.03f,
      5.0f, 0.0f, 0.15f, 0.3f,  0.0f, 1, 0, 0.0f, 1.2f, 1.1f, { R::Cutoff, R::Attack, R::Release, R::Drive, R::Space } },
    // 5 Analog Bass
    { { { W::Saw, 0, 0, 1 }, { W::Square, -12, 4, 0.6f }, { W::Off, 0, 0, 0 } }, 1, 0, false, 0, 0,
      260, 0.45f, 3.2f, 0.3f, 1.3f, 0.8f,  0.002f, 0.5f, 0.8f, 0.1f,  0.001f, 0.25f, 0.1f, 0.15f,  true, 0.02f,
      5.0f, 0.0f, 0.15f, 0.8f,  0.0f, 1, 0, 0.0f, 1.2f, 1.0f, { R::Cutoff, R::Attack, R::Release, R::Resonance, R::Space } },
    // 6 Pluck Keys
    { { { W::Saw, 0, 0, 1 }, { W::Square, 12, 6, 0.3f }, { W::Off, 0, 0, 0 } }, 2, 8, false, 0, 0,
      450, 0.25f, 4.2f, 0.5f, 1.0f, 1.0f,  0.002f, 1.2f, 0.0f, 0.4f,  0.001f, 0.35f, 0.0f, 0.3f,  false, 0,
      5.0f, 0.0f, 0.25f, 0.6f,  0.3f, 1, 0, 0.35f, 2.0f, 0.95f, { R::Cutoff, R::Attack, R::Release, R::Decay, R::Space } },
    // 7 Ladder Bass: three oscillators, fat and round
    { { { W::Saw, 0, 0, 1 }, { W::Saw, 0, 6, 0.9f }, { W::Square, -12, -3, 0.7f } }, 1, 0, false, 0, 0,
      220, 0.32f, 3.5f, 0.3f, 1.5f, 0.6f,  0.002f, 0.4f, 0.85f, 0.08f,  0.001f, 0.35f, 0.2f, 0.12f,  true, 0.05f,
      5.0f, 0.0f, 0.3f, 1.0f,  0.0f, 1, 0, 0.0f, 1.2f, 0.9f, { R::Cutoff, R::Resonance, R::EnvAmount, R::Glide, R::Drive } },
    // 8 Mono Lead '70s
    { { { W::Saw, 0, 0, 1 }, { W::Square, 0, 5, 0.8f }, { W::Saw, 12, -4, 0.5f } }, 1, 0, false, 0, 0,
      900, 0.45f, 2.5f, 0.6f, 1.3f, 0.6f,  0.005f, 0.5f, 0.9f, 0.2f,  0.003f, 0.6f, 0.45f, 0.25f,  true, 0.1f,
      5.2f, 0.0f, 0.35f, 1.0f,  0.0f, 1, 0, 0.18f, 1.8f, 0.85f, { R::Cutoff, R::Resonance, R::EnvAmount, R::Glide, R::Drive } },
    // 9 Screaming Lead: hard-synced oscillator 2 a twelfth above, driven hard
    { { { W::Saw, 0, 0, 1 }, { W::Saw, 19, 0, 0.9f }, { W::Square, -12, 0, 0.3f } }, 1, 0, true, 0, 0,
      1600, 0.64f, 2.0f, 0.6f, 2.5f, 0.6f,  0.004f, 0.6f, 0.9f, 0.25f,  0.004f, 0.8f, 0.4f, 0.3f,  true, 0.1f,
      5.5f, 0.0f, 0.4f, 1.0f,  0.1f, 1, 0, 0.22f, 2.0f, 0.75f, { R::Cutoff, R::Resonance, R::EnvAmount, R::Glide, R::Drive } },
    // 10 Brass Poly
    { { { W::Saw, 0, 0, 1 }, { W::Saw, 0, 8, 0.9f }, { W::Square, -12, 0, 0.3f } }, 1, 0, false, 0, 0,
      500, 0.18f, 3.0f, 0.5f, 1.2f, 0.8f,  0.04f, 0.6f, 0.85f, 0.25f,  0.06f, 0.5f, 0.45f, 0.3f,  false, 0,
      5.0f, 0.0f, 0.25f, 0.8f,  0.25f, 1, 0, 0.25f, 2.0f, 0.75f, { R::Cutoff, R::Resonance, R::EnvAmount, R::Glide, R::Drive } },
    // 11 Wobbly Pad: the LFO sweeps a resonant ladder
    { { { W::Saw, 0, 0, 1 }, { W::Triangle, 12, 0, 0.4f }, { W::Off, 0, 0, 0 } }, 3, 12, false, 0, 0.01f,
      700, 0.5f, 1.0f, 0.4f, 1.2f, 0.4f,  0.6f, 1.0f, 0.9f, 1.4f,  0.5f, 1.5f, 0.7f, 1.4f,  false, 0,
      0.4f, 1.5f, 0.25f, 1.0f,  0.4f, 2, 0, 0.45f, 3.0f, 0.8f, { R::Cutoff, R::Resonance, R::EnvAmount, R::Glide, R::Drive } },
};
constexpr int kNumPatches = (int) (sizeof (kPatches) / sizeof (kPatches[0]));
constexpr int kMaxUnison = 7;
constexpr int kControlRate = 16;

/** Per-block parameters after the macros. */
struct Live
{
    float cutoff = 1000, resonance = 0, envOctaves = 0, drive = 1, unisonCents = 0, glide = 0, lfoOctaves = 0;
    float chorus = 0, reverb = 0;
    dsp::Adsr amp, filt;   // coefficient templates
};

struct SynthVoice : VoiceBase
{
    float pitch = 60.0f, target = 60.0f, glideK = 1.0f;
    float velocity = 1.0f;
    std::array<float, kMaxUnison> phase {}, inc {};
    std::array<float, 2> oscPhase {}, oscInc {};
    float subPhase = 0, subInc = 0;
    dsp::Adsr amp, filt;
    dsp::Ladder ladderL, ladderR;
    dsp::Noise noise;
    int controlCountdown = 0;

    float loudness() const noexcept { return amp.level; }
    void release() noexcept { amp.noteOff(); filt.noteOff(); }

    void start (int noteNumber, float vel, float fromPitch, bool legato, const Live& live, double sr) noexcept
    {
        target = (float) noteNumber;
        pitch = fromPitch;
        velocity = vel;
        copyEnvelopes (live);
        if (! legato)
        {
            amp.level = 0.0f;
            filt.level = 0.0f;
            ladderL.reset();
            ladderR.reset();
            noise.state = 0x1234567u + (uint32_t) noteNumber * 2654435761u;
            // free-running unison phases (the supersaw shimmer), deterministic per note
            for (size_t u = 0; u < phase.size(); ++u)
                phase[u] = (float) ((noteNumber * 37 + (int) u * 113) % 97) / 97.0f;
            oscPhase = { 0.0f, 0.0f };
            subPhase = 0.0f;
        }
        amp.noteOn (legato);
        filt.noteOn (legato);
        glideK = live.glide > 0.0f ? dsp::onePoleCoeff (live.glide / 3.0, sr / kControlRate) : 1.0f;
        controlCountdown = 0;
    }

    void copyEnvelopes (const Live& live) noexcept
    {
        auto copy = [] (dsp::Adsr& to, const dsp::Adsr& from)
        {
            to.attackStep = from.attackStep;
            to.decayK = from.decayK;
            to.sustain = from.sustain;
            to.releaseK = from.releaseK;
        };
        copy (amp, live.amp);
        copy (filt, live.filt);
    }

    void render (float* left, float* right, int n, const SynthPatch& p, const Live& live, float bend,
                 float vibrato, float filterMod, double sr) noexcept
    {
        const auto unison = std::clamp (p.unison, 1, kMaxUnison);
        const auto unisonGain = 1.0f / std::sqrt ((float) unison);
        const bool stereo = unison > 1;
        const auto nyquist = 0.45f;
        const auto ampGain = 0.22f * p.level * (0.25f + 0.75f * velocity) / std::sqrt (live.drive);

        for (int i = 0; i < n; ++i)
        {
            if (--controlCountdown <= 0)
            {
                controlCountdown = kControlRate;
                pitch += (target - pitch) * glideK;
                const auto basePitch = pitch + bend + vibrato;
                const auto baseHz = dsp::midiToHz (basePitch);
                for (int u = 0; u < unison; ++u)
                {
                    const auto spread = unison > 1 ? ((float) u / (float) (unison - 1) - 0.5f) * live.unisonCents : 0.0f;
                    inc[(size_t) u] = std::min (nyquist, baseHz * std::exp2 (spread / 1200.0f) / (float) sr);
                }
                for (int o = 0; o < 2; ++o)
                {
                    const auto& spec = p.osc[o + 1];
                    oscInc[(size_t) o] = std::min (nyquist, baseHz * std::exp2 ((spec.semis + spec.cents * 0.01f) / 12.0f) / (float) sr);
                }
                subInc = baseHz * 0.5f / (float) sr;

                const auto octaves = live.envOctaves * filt.level + p.keyTrack * (basePitch - 60.0f) / 12.0f
                                     + p.velocityOctaves * (velocity - 0.7f) + filterMod;
                const auto fc = std::clamp (live.cutoff * std::exp2 (octaves), 20.0f, (float) (sr * 0.42));
                ladderL.set (fc, live.resonance, sr);
                ladderR.G = ladderL.G; ladderR.inv1g = ladderL.inv1g; ladderR.k = ladderL.k; ladderR.comp = ladderL.comp;
            }

            // oscillator 1 (+ unison)
            float l = 0.0f, r = 0.0f;
            bool wrapped = false;
            float wrapFraction = 0.0f;
            const auto& o1 = p.osc[0];
            for (int u = 0; u < unison; ++u)
            {
                auto& ph = phase[(size_t) u];
                const auto dt = inc[(size_t) u];
                ph += dt;
                if (ph >= 1.0f)
                {
                    ph -= 1.0f;
                    if (u == 0) { wrapped = true; wrapFraction = ph / dt; }
                }
                const auto v = wave (o1.wave, ph, dt);
                if (! stereo) l += v;
                else if ((u & 1) == 0) l += v;
                else r += v;
                if (stereo && u == 0) r += v * 0.5f, l -= v * 0.5f;   // the centre voice on both sides
            }
            if (! stereo) r = l;
            l *= unisonGain * o1.level;
            r *= unisonGain * o1.level;

            // oscillators 2 and 3
            for (int o = 0; o < 2; ++o)
            {
                const auto& spec = p.osc[o + 1];
                if (spec.wave == Wave::Off)
                    continue;
                auto& ph = oscPhase[(size_t) o];
                const auto dt = oscInc[(size_t) o];
                ph += dt;
                if (o == 0 && p.sync && wrapped)
                    ph = wrapFraction * dt;   // hard sync to oscillator 1
                if (ph >= 1.0f) ph -= 1.0f;
                const auto v = wave (spec.wave, ph, dt) * spec.level;
                l += v;
                r += v;
            }
            if (p.sub > 0.0f)
            {
                subPhase = dsp::wrap01 (subPhase + subInc);
                const auto v = (subPhase < 0.5f ? 1.0f : -1.0f) * p.sub;
                l += v; r += v;
            }
            if (p.noise > 0.0f)
            {
                const auto v = noise.next() * p.noise;
                l += v; r += v;
            }

            const auto yl = ladderL.process (l * live.drive * 0.5f);
            const auto yr = stereo ? ladderR.process (r * live.drive * 0.5f) : yl;
            const auto a = amp.next() * ampGain * nextFade();
            filt.next();
            left[i] += yl * a;
            right[i] += yr * a;
        }
        if (! amp.active() || (dying && fade <= 0.0f))
            active = false;
    }

    static float wave (Wave w, float ph, float dt) noexcept
    {
        switch (w)
        {
            case Wave::Saw:      return 2.0f * ph - 1.0f - dsp::polyBlep (ph, dt);
            case Wave::Square:
            {
                auto v = ph < 0.5f ? 1.0f : -1.0f;
                v += dsp::polyBlep (ph, dt);
                v -= dsp::polyBlep (dsp::wrap01 (ph + 0.5f), dt);
                return v * 0.8f;
            }
            case Wave::Triangle: return 4.0f * std::abs (ph - 0.5f) - 1.0f;
            case Wave::Sine:     return dsp::sine01 (ph);
            case Wave::Off:      break;
        }
        return 0.0f;
    }
};

class SynthInstrument final : public Instrument
{
public:
    explicit SynthInstrument (int preset)
        : Instrument (preset), patch (kPatches[std::clamp (InstrumentPresets::get (preset).variant, 0, kNumPatches - 1)])
    {
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        pool.limit = patch.mono ? 1 : kInstrumentVoiceLimit;
        chorus.prepare (sampleRate);
        chorus.configure (patch.chorusTaps, patch.ensembleRate > 0 ? 0.7f : 0.45f, patch.ensembleRate > 0 ? 3.0f : 2.4f,
                          patch.ensembleRate > 0 ? 6.0f : 9.0f, patch.ensembleRate);
        reverb.prepare (sampleRate);
        reverb.setDecay (patch.reverbSeconds, 0.45f);
        lastMacros.fill (-1.0f);
        updateLive();
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }

    void panic() noexcept override
    {
        pool.killAll();
        held = 0;
        chorus.reset();
        reverb.reset();
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        updateLive();
        if (patch.mono)
        {
            removeHeld (note);
            if (held < (int) heldNotes.size())
                heldNotes[(size_t) held++] = note;
            auto* current = monoVoice();
            if (current != nullptr && current->keyDown)
            {
                // legato: glide to the new note, no retrigger
                current->target = (float) note;
                current->note = note;
                current->glideK = live.glide > 0.0f ? dsp::onePoleCoeff (live.glide / 3.0, sr / kControlRate) : 1.0f;
                lastPitch = (float) note;
                return;
            }
            auto& v = pool.voices[0];
            const auto from = current != nullptr && v.active ? v.pitch : (live.glide > 0.0f && lastPitch >= 0 ? lastPitch : (float) note);
            const bool keepPhase = v.active && ! v.dying;
            v.resetBase (note, ++monoAge);
            v.start (note, velocity, from, keepPhase, live, sr);
            lastPitch = (float) note;
            return;
        }

        auto& v = pool.allocate (note);
        const auto from = live.glide > 0.0f && lastPitch >= 0 ? lastPitch : (float) note;
        v.start (note, velocity, from, false, live, sr);
        lastPitch = (float) note;
    }

    void noteOff (int note) noexcept override
    {
        if (! patch.mono)
        {
            pool.noteOff (note, sustainDown);
            return;
        }
        removeHeld (note);
        auto& v = pool.voices[0];
        if (! v.active || v.note != note || ! v.keyDown)
            return;
        if (held > 0)
        {
            // last-note priority: back to the newest key still held
            const auto previous = heldNotes[(size_t) (held - 1)];
            v.target = (float) previous;
            v.note = previous;
            lastPitch = (float) previous;
            return;
        }
        pool.noteOff (note, sustainDown);
    }

    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);
        updateLive();

        lfoPhase = dsp::wrap01 (lfoPhase + patch.lfoRate * (float) n / (float) sr);
        vibPhase = dsp::wrap01 (vibPhase + 5.5f * (float) n / (float) sr);
        const auto lfo = dsp::sine01 (lfoPhase);
        const auto vibrato = modWheel * patch.wheelVibrato * dsp::sine01 (vibPhase);
        const auto filterMod = lfo * live.lfoOctaves + modWheel * patch.wheelOctaves * dsp::sine01 (vibPhase);

        for (auto& v : pool.voices)
            if (v.active)
            {
                v.copyEnvelopes (live);
                v.render (left, right, n, patch, live, pitchBend, vibrato, filterMod, sr);
            }

        chorus.process (left, right, n, live.chorus);
        reverb.process (left, right, n, live.reverb);
    }

private:
    SynthVoice* monoVoice() noexcept
    {
        auto& v = pool.voices[0];
        return v.active && ! v.dying ? &v : nullptr;
    }

    void removeHeld (int note) noexcept
    {
        int w = 0;
        for (int i = 0; i < held; ++i)
            if (heldNotes[(size_t) i] != note)
                heldNotes[(size_t) w++] = heldNotes[(size_t) i];
        held = w;
    }

    void updateLive() noexcept
    {
        std::array<float, kInstrumentMacros> m {};
        bool changed = false;
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            m[(size_t) i] = macro (i);
            changed = changed || m[(size_t) i] != lastMacros[(size_t) i];
        }
        if (! changed)
            return;
        lastMacros = m;

        auto scale = [] (float v) { return std::exp2 ((v - 0.5f) * 4.0f); };   // 1/4 .. 4
        float cutoff = patch.cutoff, res = patch.resonance, env = patch.envOctaves, drive = patch.drive;
        float detune = patch.unisonCents, glide = patch.glide, motion = patch.lfoOctaves;
        float attack = 1.0f, release = 1.0f, decay = 1.0f, space = 0.5f, ensemble = 0.5f;
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            const auto v = m[(size_t) i];
            switch (patch.roles[i])
            {
                case Role::Cutoff:    cutoff *= scale (v); break;
                case Role::Attack:    attack = scale (v); break;
                case Role::Release:   release = scale (v); break;
                case Role::Detune:    detune *= 2.0f * v; break;
                case Role::Motion:    motion *= 2.0f * v; break;
                case Role::Ensemble:  ensemble = v; break;
                case Role::Drive:     drive *= 0.4f + 2.4f * v; break;
                case Role::Resonance: res = v * 1.1f; break;
                case Role::Decay:     decay = scale (v); break;
                case Role::Glide:     glide = v * v * 0.6f; break;
                case Role::EnvAmount: env = v * 6.0f; break;
                case Role::Space:     space = v; break;
            }
        }
        live.cutoff = cutoff;
        live.resonance = res;
        live.envOctaves = env;
        live.drive = std::max (0.2f, drive);
        live.unisonCents = detune;
        live.glide = glide;
        live.lfoOctaves = motion;
        live.chorus = std::clamp (patch.chorus * 2.0f * (patch.ensembleRate > 0 ? ensemble : space), 0.0f, 1.0f);
        live.reverb = std::clamp (patch.reverb * 2.0f * space, 0.0f, 1.0f);
        live.amp.set (sr, patch.aA * attack, patch.aD * decay, patch.aS, patch.aR * release);
        live.filt.set (sr, patch.fA * attack, patch.fD * decay, patch.fS, patch.fR * release);
    }

    const SynthPatch patch;
    double sr = 48000.0;
    VoicePool<SynthVoice> pool;
    Live live;
    std::array<float, kInstrumentMacros> lastMacros {};
    std::array<int, 16> heldNotes {};
    int held = 0;
    uint32_t monoAge = 0;
    float lastPitch = -1.0f;
    float lfoPhase = 0.0f, vibPhase = 0.0f;
    dsp::Chorus chorus;
    dsp::Reverb reverb;
};
} // namespace

std::unique_ptr<Instrument> makeSynthInstrument (int presetIndex)
{
    return std::make_unique<SynthInstrument> (presetIndex);
}
} // namespace lm
