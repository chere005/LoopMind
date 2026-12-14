// Pads instrument: what the keyboard's drum pads play. Banks (switchable live, from the
// controller or the screen, with no object swap):
//   - three synthesised drum kits (808-style analog, acoustic-style, electro) - kick,
//     snare, closed / open hat (the closed hat chokes the open one), clap, toms, rim, crash;
//   - Bass Notes: the pads play a bass line scale (C minor pentatonic) on a mono-ish
//     saw + sub voice through a ladder filter;
//   - Chord Stabs: each pad a triad (C minor diatonic), short and punchy;
//   - Drums + Heavy Bass (the default): pads 1-8 (notes 36-43, the hardware's pad bank A) are the
//     analog kit, pads 9-16 (notes 44-51, bank B) a mono heavy synth bass - sub sine, three
//     detuned saws, a drive stage and an enveloped ladder low-pass, with a short glide - on
//     an E minor pentatonic from E1.
// Pad k arrives as MIDI note 36 + k (KeyboardHub normalises the pads' own note numbers).
// Keys played on a pads track: notes 36-45 are the pads, other notes chromatic (bass /
// stabs) or wrapped onto the ten drum sounds.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
constexpr int kPadBase = 36;
constexpr int kDrumSounds = 10;
enum class Bank : uint8_t { Analog, Acoustic, Electro, Bass, Stabs, DrumsBass };

/** One synthesised drum: a pitched body (sine with a pitch drop), filtered noise, an
    optional metallic square cluster (hats, cymbals), a click, and clap bursts. */
struct DrumSpec
{
    float startHz, endHz, pitchDecay;   // body pitch sweep (T60 of the sweep, s)
    float bodyDecay, bodyLevel;
    float noiseHz, noiseQ, noiseDecay, noiseLevel; bool noiseHighPass;
    float metalLevel, metalDecay;
    float click;
    int bursts;                          // clap: retriggered noise bursts
    float drive;
    float pan;
    int chokeGroup;                      // 1 = hats
};

// pad order: kick, snare, closed hat, open hat, clap, low tom, rim, crash, high tom, mid tom
constexpr DrumSpec kKits[3][kDrumSounds] {
    {   // Analog (808-style)
        { 160, 48, 0.12f, 1.4f, 1.0f,   200, 0.7f, 0.01f, 0.0f, false,   0, 0, 0.15f, 0, 0.6f, 0, 0 },
        { 330, 180, 0.08f, 0.18f, 0.45f, 5200, 0.6f, 0.22f, 0.65f, true,  0, 0, 0.1f, 0, 0.0f, -0.1f, 0 },
        { 0, 0, 0, 0.05f, 0.0f,          8800, 0.8f, 0.05f, 0.25f, true, 0.4f, 0.06f, 0, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.4f, 0.0f,           8000, 0.8f, 0.5f, 0.22f, true,  0.4f, 0.55f, 0, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.1f, 0.0f,           1200, 1.5f, 0.35f, 0.9f, false, 0, 0, 0, 3, 0, -0.2f, 0 },
        { 120, 85, 0.25f, 0.9f, 0.9f,    300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.05f, 0, 0.2f, -0.35f, 0 },
        { 1700, 1650, 0.02f, 0.06f, 0.5f, 3000, 1.2f, 0.03f, 0.3f, false, 0, 0, 0.3f, 0, 0, 0.15f, 0 },
        { 0, 0, 0, 0.1f, 0.0f,           6000, 0.6f, 2.2f, 0.35f, true,  0.45f, 2.0f, 0, 0, 0, 0.4f, 0 },
        { 220, 160, 0.2f, 0.7f, 0.85f,   300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.05f, 0, 0.2f, 0.35f, 0 },
        { 165, 120, 0.22f, 0.8f, 0.85f,  300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.05f, 0, 0.2f, 0.0f, 0 },
    },
    {   // Acoustic-style: short punchy kick with beater click, crisp snare wires
        { 110, 55, 0.05f, 0.45f, 1.0f,   3000, 0.8f, 0.02f, 0.15f, false, 0, 0, 0.6f, 0, 0.3f, 0, 0 },
        { 240, 190, 0.05f, 0.15f, 0.5f,  3800, 0.5f, 0.28f, 0.8f, false, 0, 0, 0.35f, 0, 0.1f, -0.1f, 0 },
        { 0, 0, 0, 0.05f, 0.0f,          9500, 1.0f, 0.06f, 0.2f, true,  0.55f, 0.07f, 0.1f, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.5f, 0.0f,           9000, 1.0f, 0.7f, 0.18f, true,  0.55f, 0.75f, 0.1f, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.1f, 0.0f,           1500, 1.2f, 0.25f, 0.8f, false, 0, 0, 0, 3, 0, -0.2f, 0 },
        { 95, 75, 0.12f, 0.6f, 0.85f,    900, 0.8f, 0.08f, 0.12f, false, 0, 0, 0.3f, 0, 0.1f, -0.35f, 0 },
        { 900, 880, 0.02f, 0.05f, 0.4f,  2500, 2.0f, 0.04f, 0.5f, false, 0, 0, 0.6f, 0, 0, 0.15f, 0 },
        { 0, 0, 0, 0.1f, 0.0f,           5000, 0.5f, 2.6f, 0.4f, true,   0.6f, 2.4f, 0.2f, 0, 0, 0.4f, 0 },
        { 160, 130, 0.12f, 0.5f, 0.8f,   900, 0.8f, 0.08f, 0.12f, false, 0, 0, 0.3f, 0, 0.1f, 0.35f, 0 },
        { 125, 100, 0.12f, 0.55f, 0.8f,  900, 0.8f, 0.08f, 0.12f, false, 0, 0, 0.3f, 0, 0.1f, 0.0f, 0 },
    },
    {   // Electro: hard, driven, short
        { 220, 45, 0.06f, 0.6f, 1.0f,    200, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.4f, 0, 2.5f, 0, 0 },
        { 400, 200, 0.03f, 0.12f, 0.4f,  6500, 0.7f, 0.16f, 0.8f, true,  0, 0, 0.2f, 0, 1.5f, -0.1f, 0 },
        { 0, 0, 0, 0.03f, 0.0f,          11000, 1.0f, 0.03f, 0.3f, true, 0.2f, 0.03f, 0, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.25f, 0.0f,          10000, 1.0f, 0.3f, 0.28f, true, 0.2f, 0.3f, 0, 0, 0, 0.3f, 1 },
        { 0, 0, 0, 0.1f, 0.0f,           1800, 2.0f, 0.2f, 1.0f, false,  0, 0, 0, 4, 0.8f, -0.2f, 0 },
        { 150, 70, 0.1f, 0.5f, 0.9f,     300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.1f, 0, 1.2f, -0.35f, 0 },
        { 2200, 2000, 0.01f, 0.04f, 0.5f, 4000, 2.0f, 0.02f, 0.4f, true, 0, 0, 0.5f, 0, 0.5f, 0.15f, 0 },
        { 0, 0, 0, 0.1f, 0.0f,           7000, 0.6f, 1.4f, 0.4f, true,   0.3f, 1.2f, 0, 0, 0.3f, 0.4f, 0 },
        { 260, 120, 0.1f, 0.4f, 0.85f,   300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.1f, 0, 1.2f, 0.35f, 0 },
        { 200, 95, 0.1f, 0.45f, 0.85f,   300, 0.7f, 0.01f, 0.0f, false,  0, 0, 0.1f, 0, 1.2f, 0.0f, 0 },
    },
};

constexpr const char* kDrumNames[kDrumSounds] { "Kick", "Snare", "Closed hat", "Open hat", "Clap", "Low tom", "Rim", "Crash", "High tom", "Mid tom" };
constexpr int kBassScale[8] { 36, 39, 41, 43, 46, 48, 51, 53 };   // C minor pentatonic
constexpr int kStabRoots[8] { 48, 50, 51, 53, 55, 56, 58, 60 };   // C natural minor
constexpr int kHeavyScale[8] { 28, 31, 33, 35, 38, 40, 43, 45 };  // E1 minor pentatonic: E G A B D E G A
constexpr const char* kHeavyNames[8] { "E1", "G1", "A1", "B1", "D2", "E2", "G2", "A2" };

struct PadVoice : VoiceBase
{
    // drum
    bool drum = true;
    DrumSpec spec {};
    float level = 1.0f;
    float bodyPhase = 0, bodyHz = 0, pitchEnv = 1, pitchK = 0.99f, bodyEnv = 0, bodyK = 0.99f;
    float shellPhase = 0, shellEnv = 0, shellK = 0, stickK = 0;
    float noiseEnv = 0, noiseK = 0.99f, metalEnv = 0, metalK = 0.99f, clickEnv = 0, metalHp = 0;
    std::array<float, 6> metalPhase {}, metalInc {};
    int burst = 0, burstCountdown = 0;
    dsp::Noise noise;
    dsp::Svf filter;
    float gainL = 0.7f, gainR = 0.7f;
    // tone (bass / stabs)
    std::array<float, 3> phase {}, inc {};
    int numOsc = 1;
    float subPhase = 0, subInc = 0, subLevel = 0;
    dsp::Adsr amp, filt;
    dsp::Ladder ladder;
    float cutoff = 400, envOct = 3;
    int countdown = 0;
    // heavy bass (mono: one voice, later notes glide)
    bool heavy = false;
    float hz = 40, targetHz = 40, glideK = 0.001f, drive = 4.0f;
    double sr = 48000.0;

    float loudness() const noexcept { return drum ? bodyEnv + noiseEnv + metalEnv : amp.level; }
    void release() noexcept { if (! drum) { amp.noteOff(); filt.noteOff(); } }   // drums are one-shots
};

class PadInstrument final : public Instrument
{
public:
    explicit PadInstrument (int preset) : Instrument (preset)
    {
        bank.store (InstrumentPresets::get (preset).variant);
        current.store (preset);
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        reverb.prepare (sampleRate);
        reverb.setDecay (1.2f, 0.5f);
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }
    void panic() noexcept override { clearKeys(); pool.killAll(); reverb.reset(); }
    void allSoundOff() noexcept override { pool.fadeAll(); }

    int activePresetIndex() const noexcept override { return current.load(); }
    bool selectVariant (int index) noexcept override
    {
        const auto& p = InstrumentPresets::get (index);
        if (p.engine != InstrumentEngine::Pads)
            return false;
        bank.store (p.variant);
        current.store (index);
        return true;
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        const auto b = (Bank) std::clamp (bank.load (std::memory_order_relaxed), 0, 5);
        const auto padIndex = note - kPadBase;
        if (b == Bank::DrumsBass)
        {
            if (padIndex >= 0 && padIndex < 8)
                startDrum (note, padIndex, kKits[0][padIndex], velocity, true);
            else   // pads 9-16 the scale; other keys a chromatic bass from E1 (note 52) on
                startHeavy (note, padIndex >= 8 && padIndex < 16 ? kHeavyScale[padIndex - 8] : std::max (24, note - 24), velocity);
            return;
        }
        if (b == Bank::Bass || b == Bank::Stabs)
        {
            // pads 9-16 (the controller's second pad bank) play the same eight an octave up
            const bool isPad = padIndex >= 0 && padIndex < 16;
            const auto up = padIndex >= 8 ? 12 : 0;
            if (b == Bank::Bass)
                startTone (note, isPad ? kBassScale[padIndex % 8] + up : note, velocity, false);
            else
                startTone (note, isPad ? kStabRoots[padIndex % 8] + up : note, velocity, true);
            return;
        }
        const auto drumIndex = ((padIndex % kDrumSounds) + kDrumSounds) % kDrumSounds;
        startDrum (note, drumIndex, kKits[(int) b][drumIndex], velocity);
    }
    void noteOff (int note) noexcept override { pool.noteOff (note, sustainDown); }
    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);
        const auto tone = macro (0);
        for (auto& v : pool.voices)
            if (v.active)
            {
                if (v.drum) renderDrum (v, left, right, n);
                else if (v.heavy) renderHeavy (v, left, right, n);
                else renderTone (v, left, right, n, tone);
            }
        reverb.process (left, right, n, macro (4) * 0.5f);
    }

private:
    void startDrum (int note, int index, const DrumSpec& s, float vel, bool combo = false) noexcept
    {
        if (s.chokeGroup != 0)
            for (auto& other : pool.voices)
                if (other.active && other.drum && other.spec.chokeGroup == s.chokeGroup && ! other.dying)
                    other.beginFade (0.01f, sr);
        auto& v = pool.allocate (note);
        v.drum = true;
        v.heavy = false;
        v.spec = s;
        v.sr = sr;
        // Tune macro (the combined preset's "Drum tone"): +-6 semitones
        const auto pitch = std::exp2 (((combo ? macro (0) : macro (1)) - 0.5f) * 1.0f);
        const auto decay = std::exp2 (((combo ? macro (3) : macro (2)) - 0.5f) * 2.0f);   // Decay macro
        // Balance the short hits against a longer kick. Let quiet strokes lose
        // some wire and stick attack before the drum itself disappears.
        constexpr float weight[kDrumSounds] { 1.0f, 1.38f, 1.20f, 1.12f, 1.16f, 1.0f, 1.1f, 0.9f, 1.0f, 1.0f };
        const bool acoustic = bank.load (std::memory_order_relaxed) == (int) Bank::Acoustic;
        const auto colour = std::exp2 (((combo ? 0.5f : macro (0)) - 0.5f) * 1.8f);
        const auto edge = (0.42f + 0.7f * vel) * std::sqrt (colour);
        v.level = (0.09f + 0.91f * vel) * (acoustic ? 0.63f : 0.57f) * weight[index];
        v.bodyPhase = 0.0f;
        v.bodyHz = s.endHz * pitch;
        v.pitchEnv = s.startHz > 0 ? (s.startHz / std::max (1.0f, s.endHz)) - 1.0f : 0.0f;
        v.pitchK = dsp::decayCoeff (std::max (0.005f, s.pitchDecay), sr);
        v.bodyEnv = s.bodyLevel;
        v.bodyK = dsp::decayCoeff (s.bodyDecay * decay, sr);
        v.shellPhase = 0.0f;
        v.shellEnv = acoustic ? s.bodyLevel * 0.33f : 0.0f;
        v.shellK = dsp::decayCoeff (0.52f * s.bodyDecay * decay, sr);
        v.noiseEnv = s.noiseLevel * edge;
        v.noiseK = dsp::decayCoeff (std::max (0.005f, s.noiseDecay * decay), sr);
        v.metalEnv = s.metalLevel;
        v.metalK = dsp::decayCoeff (std::max (0.005f, s.metalDecay * decay), sr);
        v.clickEnv = s.click * edge;
        v.stickK = dsp::decayCoeff (acoustic ? 0.0024 : 0.0011, sr);
        v.metalHp = 0.0f;
        v.burst = s.bursts;
        v.burstCountdown = (int) (0.011 * sr);
        v.noise.state = (0x51f15eedu ^ ((uint32_t) index * 2654435761u) ^ v.age) | 1u;
        v.filter.reset();
        v.filter.set (std::min (s.noiseHz * pitch * colour, (float) (sr * 0.42)), s.noiseQ, sr);
        constexpr float metal[6] { 205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f };
        for (size_t k = 0; k < 6; ++k)
        {
            v.metalPhase[k] = (float) k * 0.17f;
            v.metalInc[k] = std::min (0.45f, metal[k] * 2.0f * pitch / (float) sr);
        }
        const auto pan = s.pan;
        v.gainL = std::sqrt (0.5f * (1.0f - pan)) * 1.41f;
        v.gainR = std::sqrt (0.5f * (1.0f + pan)) * 1.41f;
    }

    void startTone (int note, int playNote, float vel, bool chord) noexcept
    {
        auto& v = pool.allocate (note);
        v.drum = false;
        v.heavy = false;
        v.sr = sr;
        const auto hz = dsp::midiToHz ((float) playNote);
        const int intervals[3] { 0, isMajorDegree (playNote) ? 4 : 3, 7 };
        v.numOsc = chord ? 3 : 1;
        for (int k = 0; k < 3; ++k)
        {
            v.phase[(size_t) k] = (float) k * 0.31f;
            v.inc[(size_t) k] = std::min (0.45f, hz * std::exp2 ((float) intervals[k] / 12.0f) / (float) sr);
        }
        v.subLevel = chord ? 0.0f : 0.6f;
        v.subPhase = 0.0f;
        v.subInc = hz * 0.5f / (float) sr;
        // Voice the pitched pads at the source so their tails keep the right
        // level during a bank change.
        v.level = (0.15f + 0.85f * vel) * (chord ? 0.78f : 0.53f);
        const auto decay = std::exp2 ((macro (2) - 0.5f) * 2.0f);
        v.amp.set (sr, 0.002f, (chord ? 0.85f : 1.1f) * decay, chord ? 0.0f : 0.74f, 0.19f);
        v.filt.set (sr, 0.001f, (chord ? 0.25f : 0.3f) * decay, 0.1f, 0.2f);
        v.amp.level = v.filt.level = 0.0f;
        v.amp.noteOn();
        v.filt.noteOn();
        v.ladder.reset();
        v.cutoff = chord ? 940.0f : 240.0f;
        v.envOct = chord ? 1.6f + 1.7f * vel : 2.8f + vel;
        v.countdown = 0;
        v.gainL = v.gainR = 1.0f;
    }

    /** The heavy bass: one mono voice. A note struck while it sounds (held or releasing) glides
        the same voice to the new pitch and re-triggers its envelopes; a note-off only releases
        the voice when it is for the note it plays now. */
    void startHeavy (int note, int playNote, float vel) noexcept
    {
        const auto hz = dsp::midiToHz ((float) playNote);
        const auto decay = std::exp2 ((macro (3) - 0.5f) * 2.0f);
        PadVoice* v = nullptr;
        for (auto& other : pool.voices)
            if (other.active && other.heavy && ! other.dying)
                v = &other;
        const bool legato = v != nullptr;
        if (! legato)
        {
            v = &pool.allocate (note);
            v->drum = false;
            v->heavy = true;
            v->sr = sr;
            v->hz = hz;
            for (int k = 0; k < 3; ++k)
                v->phase[(size_t) k] = (float) k * 0.31f;
            v->subPhase = 0.0f;
            v->ladder.reset();
            v->amp.level = v->filt.level = 0.0f;
            v->countdown = 0;
            v->gainL = v->gainR = 1.0f;
        }
        else
        {
            v->note = note;
            v->keyDown = true;
            v->sustained = false;
        }
        v->targetHz = hz;
        v->glideK = 1.0f - std::exp (-1.0f / (0.045f * (float) sr));   // ~45 ms glide
        v->level = (0.18f + 0.82f * vel) * 0.40f;
        v->amp.set (sr, 0.003f, 1.4f * decay, 0.8f, 0.14f * decay);
        v->filt.set (sr, 0.001f, 0.24f * decay, 0.12f, 0.16f);
        v->amp.noteOn (legato);
        v->filt.noteOn (legato);
        v->cutoff = 80.0f;
        v->envOct = 2.6f + 1.2f * vel;
    }

    void renderHeavy (PadVoice& v, float* left, float* right, int n) noexcept
    {
        const auto cutScale = std::exp2 ((macro (1) - 0.5f) * 3.5f);   // Bass cutoff
        const auto drive = 1.0f + macro (2) * 9.0f;                    // Bass drive
        const auto makeup = 1.0f / dsp::fastTanh (drive * 0.6f);
        constexpr float detune[3] { 0.9948f, 1.0f, 1.0052f };           // about +-9 cents
        for (int i = 0; i < n; ++i)
        {
            v.hz += (v.targetHz - v.hz) * v.glideK;
            if (--v.countdown <= 0)
            {
                v.countdown = 16;
                v.ladder.set (v.cutoff * cutScale * std::exp2 (v.envOct * v.filt.level), 0.3f, sr);
            }
            const auto inc = v.hz / (float) sr;
            float saws = 0.0f;
            for (size_t k = 0; k < 3; ++k)
            {
                auto& ph = v.phase[k];
                const auto dt = std::min (0.45f, inc * detune[k]);
                ph += dt;
                if (ph >= 1.0f) ph -= 1.0f;
                saws += 2.0f * ph - 1.0f - dsp::polyBlep (ph, dt);
            }
            v.subPhase = dsp::wrap01 (v.subPhase + std::min (0.45f, inc));
            const auto sub = dsp::sine01 (v.subPhase);
            const auto body = v.ladder.process (saws * 0.3f);
            const auto driven = dsp::fastTanh ((body + sub * 0.8f) * drive * 0.6f) * makeup;
            const auto y = driven * v.amp.next() * v.level * v.nextFade();
            v.filt.next();
            left[i] += y;
            right[i] += y;
        }
        if (! v.amp.active() || (v.dying && v.fade <= 0.0f))
            v.active = false;
    }

    static bool isMajorDegree (int note) noexcept
    {
        // C natural minor: III (Eb), VI (Ab), VII (Bb) are major triads
        const auto pc = ((note % 12) + 12) % 12;
        return pc == 3 || pc == 8 || pc == 10;
    }

    void renderDrum (PadVoice& v, float* left, float* right, int n) noexcept
    {
        const auto& s = v.spec;
        for (int i = 0; i < n; ++i)
        {
            float y = 0.0f;
            if (v.bodyEnv > 1.0e-5f)
            {
                const auto hz = v.bodyHz * (1.0f + v.pitchEnv);
                v.pitchEnv *= v.pitchK;
                v.bodyPhase = dsp::wrap01 (v.bodyPhase + std::min (0.45f, hz / (float) sr));
                y += dsp::sine01 (v.bodyPhase) * v.bodyEnv;
                v.bodyEnv *= v.bodyK;
                if (v.shellEnv > 1.0e-5f)
                {
                    // The first non-harmonic mode of a struck head.
                    v.shellPhase = dsp::wrap01 (v.shellPhase + std::min (0.45f, 1.59f * hz / (float) sr));
                    y += dsp::sine01 (v.shellPhase) * v.shellEnv;
                    v.shellEnv *= v.shellK;
                }
            }
            if (v.noiseEnv > 1.0e-5f || v.burst > 0)
            {
                float bp = 0.0f;
                const auto x = v.noise.next();
                const auto lp = v.filter.process (x, bp);
                const auto shaped = s.noiseHighPass ? x - lp - bp * 0.5f : bp;
                y += shaped * v.noiseEnv;
                v.noiseEnv *= v.noiseK;
                if (v.burst > 0 && --v.burstCountdown <= 0)
                {
                    --v.burst;
                    v.burstCountdown = (int) (0.011 * sr);
                    v.noiseEnv = s.noiseLevel;
                }
            }
            if (v.metalEnv > 1.0e-5f)
            {
                float m = 0.0f;
                for (size_t k = 0; k < 6; ++k)
                {
                    v.metalPhase[k] = dsp::wrap01 (v.metalPhase[k] + v.metalInc[k]);
                    const auto ph = v.metalPhase[k];
                    m += (ph < 0.5f ? 1.0f : -1.0f) + dsp::polyBlep (ph, v.metalInc[k])
                         - dsp::polyBlep (dsp::wrap01 (ph + 0.5f), v.metalInc[k]);
                }
                v.metalHp += 0.5f * (m - v.metalHp);   // crude high-pass: keep the fizz
                y += (m - v.metalHp) * 0.12f * v.metalEnv;
                v.metalEnv *= v.metalK;
            }
            if (v.clickEnv > 1.0e-4f)
            {
                y += v.clickEnv * v.noise.next();
                v.clickEnv *= v.stickK;
            }
            if (s.drive > 0.0f)
                y = dsp::fastTanh (y * (1.0f + s.drive)) / dsp::fastTanh (1.0f + s.drive * 0.5f);
            y *= v.level * v.nextFade();
            left[i] += y * v.gainL;
            right[i] += y * v.gainR;
        }
        if ((v.bodyEnv <= 1.0e-5f && v.noiseEnv <= 1.0e-5f && v.metalEnv <= 1.0e-5f && v.burst <= 0)
             || (v.dying && v.fade <= 0.0f))
            v.active = false;
    }

    void renderTone (PadVoice& v, float* left, float* right, int n, float tone) noexcept
    {
        const auto toneScale = std::exp2 ((tone - 0.5f) * 3.0f);
        for (int i = 0; i < n; ++i)
        {
            if (--v.countdown <= 0)
            {
                v.countdown = 16;
                v.ladder.set (v.cutoff * toneScale * std::exp2 (v.envOct * v.filt.level), 0.35f, sr);
            }
            float x = 0.0f;
            for (int k = 0; k < v.numOsc; ++k)
            {
                auto& ph = v.phase[(size_t) k];
                const auto dt = v.inc[(size_t) k];
                ph += dt;
                if (ph >= 1.0f) ph -= 1.0f;
                x += 2.0f * ph - 1.0f - dsp::polyBlep (ph, dt);
                if (v.numOsc == 3)
                    x -= 0.22f * dsp::sine01 (ph);   // keep the triad underneath the bright attack
            }
            if (v.subLevel > 0.0f)
            {
                v.subPhase = dsp::wrap01 (v.subPhase + v.subInc);
                x += dsp::sine01 (v.subPhase) * v.subLevel * 2.0f;
            }
            const auto y = v.ladder.process (x * 0.5f) * v.amp.next() * v.level * v.nextFade();
            v.filt.next();
            left[i] += y;
            right[i] += y;
        }
        if (! v.amp.active() || (v.dying && v.fade <= 0.0f))
            v.active = false;
    }

    double sr = 48000.0;
    VoicePool<PadVoice> pool;
    dsp::Reverb reverb;
    std::atomic<int> bank { 0 }, current { 0 };
};
} // namespace

const char* padSoundName (int presetIndex, int pad) noexcept
{
    const auto& p = InstrumentPresets::get (presetIndex);
    if (p.engine != InstrumentEngine::Pads || pad < 0)
        return "";
    static constexpr const char* bass[8] { "C", "Eb", "F", "G", "Bb", "C+", "Eb+", "F+" };
    static constexpr const char* stabs[8] { "Cm", "Dm", "Eb", "Fm", "Gm", "Ab", "Bb", "Cm+" };
    if (p.variant == (int) Bank::DrumsBass) return pad < 8 ? kDrumNames[pad] : (pad < 16 ? kHeavyNames[pad - 8] : "");
    if (p.variant == (int) Bank::Bass) return pad < 16 ? bass[pad % 8] : "";
    if (p.variant == (int) Bank::Stabs) return pad < 16 ? stabs[pad % 8] : "";
    return kDrumNames[pad % kDrumSounds];
}

const char* padBankName (int presetIndex, int bank) noexcept
{
    const auto& p = InstrumentPresets::get (presetIndex);
    if (p.engine == InstrumentEngine::Pads && p.variant == (int) Bank::DrumsBass)
        return bank == 0 ? "Drums" : (bank == 1 ? "Bass" : "");
    return "";
}

std::unique_ptr<Instrument> makePadInstrument (int presetIndex)
{
    return std::make_unique<PadInstrument> (presetIndex);
}
} // namespace lm
