// Electric pianos and the FM bell: two-operator phase-modulation voices.
//
// Tine EP (Rhodes-style): carrier and modulator at the same frequency; the modulation
// index jumps with velocity and decays fast (the "bark"). A high tine partial gives the
// attack ping, the tone bar rings near the fundamental and an asymmetric pickup adds
// even harmonics. Reed EP (Wurli-style): a symmetric reed clip (odd harmonics, the nasal
// bite), shorter decay and mono tremolo. FM Bell: inharmonic 1 : 3.5 pair plus a quieter
// 2.76 pair, slow index decay.

#include "Instrument.h"
#include "DspKit.h"
#include "VoicePool.h"

#include <cmath>

namespace lm
{
namespace
{
struct FmPatch
{
    float modRatio, index, indexVelocity, indexDecay, indexSustain;
    float tineRatio, tineLevel, tineDecay;
    float decay, release;          // T60 at middle C (seconds)
    float asymmetry, reedDrive;
    float tremoloRate;
    float pair2Ratio, pair2Level, pair2ModRatio, pair2Index;
    float level;
    bool bell;
};

constexpr FmPatch kPatches[] {
    // Tine EP
    { 1.0f, 1.25f, 0.85f, 1.1f, 0.12f,  7.13f, 0.12f, 0.23f,   7.0f, 0.34f,  0.30f, 0.0f,  4.6f,  0.0f, 0.0f, 0.0f, 0.0f,  0.95f, false },
    // Suitcase EP: more bark, built for the tremolo
    { 1.0f, 1.55f, 0.9f, 0.9f, 0.15f,   7.13f, 0.15f, 0.18f,   6.5f, 0.32f,  0.45f, 0.0f,  5.2f,  0.0f, 0.0f, 0.0f, 0.0f,  0.9f, false },
    // Reed EP
    { 1.0f, 0.85f, 1.1f, 0.55f, 0.3f,   3.0f, 0.045f, 0.12f,   3.8f, 0.21f,  0.12f, 1.0f,  5.6f,  0.0f, 0.0f, 0.0f, 0.0f,  0.85f, false },
    // FM Bell
    { 3.5f, 2.2f, 0.6f, 3.0f, 0.0f,     0.0f, 0.0f, 0.01f,     7.0f, 1.5f,   0.0f, 0.0f,   0.0f,  2.76f, 0.35f, 3.89f, 1.2f,  0.7f, true },
};

struct FmVoice : VoiceBase
{
    float baseHz = 440.0f;
    float pc = 0, pm = 0, pt = 0, pc2 = 0, pm2 = 0;
    float incC = 0, incM = 0, incT = 0, incC2 = 0, incM2 = 0;
    float index = 1.0f, indexSustain = 0.1f, modEnv = 1.0f, modK = 0.999f;
    float e1 = 0, e2 = 0, k1 = 0.999f, k2 = 0.999f;
    float tineEnv = 0, tineK = 0.99f, tineLevel = 0;
    float pair2Env = 0, pair2K = 0.999f, pair2Level = 0, pair2Index = 0;
    float attack = 0.0f, attackStep = 1.0f;
    float asym = 0, drive = 0, driveNorm = 1.0f;
    float gainL = 0.7f, gainR = 0.7f;
    bool released = false;

    float loudness() const noexcept { return e1 + e2; }
    void release() noexcept { released = true; }

    void start (int noteNumber, float vel, const FmPatch& p, float bark, float decayScale, double sr) noexcept
    {
        baseHz = dsp::midiToHz ((float) noteNumber);
        const auto fromMiddle = ((float) noteNumber - 60.0f) / 12.0f;
        const auto t60 = std::clamp (p.decay * decayScale * std::exp2 (-0.45f * fromMiddle), 0.35f, 20.0f);
        const auto velAmp = 0.012f + 0.988f * std::pow (vel, 1.42f);
        k1 = dsp::decayCoeff (t60 * 0.21f, sr);
        k2 = dsp::decayCoeff (t60, sr);
        e1 = 0.44f * velAmp * p.level;
        e2 = 0.56f * velAmp * p.level;
        released = false;
        attack = 0.0f;
        attackStep = 1.0f / (float) ((0.0014 + 0.0028 * (1.0 - vel)) * sr);

        // A light touch keeps the fundamental round. The extra sidebands arrive on
        // harder strikes and die away faster than the tone bar.
        const auto keyScale = std::clamp (1.0f - 0.16f * fromMiddle, 0.35f, 1.18f);
        const auto excitation = p.bell ? vel : vel * vel;
        index = p.index * (0.55f + 0.9f * bark) * keyScale * (0.3f + 1.3f * p.indexVelocity * excitation);
        indexSustain = p.indexSustain;
        modEnv = 1.0f;
        modK = dsp::decayCoeff (p.indexDecay * (p.bell ? decayScale : 1.0f), sr);

        tineLevel = p.tineLevel * vel * vel;
        tineEnv = 1.0f;
        tineK = dsp::decayCoeff (p.tineDecay, sr);

        pair2Level = p.pair2Level * (0.45f + 0.7f * vel);
        pair2Env = velAmp * p.level;
        pair2K = dsp::decayCoeff (t60 * 0.53f, sr);
        pair2Index = p.pair2Index * (0.5f + vel);

        asym = p.asymmetry * (0.3f + 1.4f * bark) * (0.5f + vel);
        drive = p.reedDrive * (0.5f + 1.5f * bark) * (0.4f + vel);
        driveNorm = 1.0f / dsp::fastTanh (1.0f + drive * 2.0f);

        pc = pm = pt = pc2 = pm2 = 0.0f;
        const auto pan = std::clamp (fromMiddle / 4.0f, -1.0f, 1.0f) * 0.25f;
        gainL = std::sqrt (0.5f * (1.0f - pan)) * 1.41f;
        gainR = std::sqrt (0.5f * (1.0f + pan)) * 1.41f;
    }

    void setPitch (float bendSemis, float vibrato, const FmPatch& p, double sr) noexcept
    {
        const auto hz = baseHz * std::exp2 ((bendSemis + vibrato) / 12.0f);
        const auto nyq = (float) (sr * 0.49);
        incC = std::min (hz, nyq) / (float) sr;
        incM = std::min (hz * p.modRatio, nyq) / (float) sr;
        incT = std::min (hz * p.tineRatio, nyq) / (float) sr;
        // The bell uses the second oscillator as a separate FM pair. In the tine
        // pianos it supplies the slower tone-bar mode, a fraction of a Hz higher.
        const auto second = p.bell ? hz * p.pair2Ratio : hz + std::min (0.42f, hz * 0.0013f);
        incC2 = std::min (second, nyq) / (float) sr;
        incM2 = std::min (hz * p.pair2ModRatio, nyq) / (float) sr;
    }

    void render (float* left, float* right, int n, float releaseK, bool bell) noexcept
    {
        const auto kA = released ? std::min (releaseK, k1) : k1;
        const auto kB = released ? std::min (releaseK, k2) : k2;
        const auto kPair = released ? std::min (releaseK, pair2K) : pair2K;
        const auto invTwoPi = 1.0f / dsp::kTwoPi;
        // Fade partials before Nyquist, including when a pitch bend crosses the boundary.
        auto rolloff = [] (float cycles) { return std::clamp ((0.46f - cycles) * 8.0f, 0.0f, 1.0f); };
        const auto mainIndex = index * rolloff (incC + incM * (1.0f + index)) * invTwoPi;
        const auto secondIndex = pair2Index * rolloff (incC2 + incM2 * (1.0f + pair2Index)) * invTwoPi;
        const auto secondLevel = pair2Level * rolloff (incC2);
        const auto ping = tineLevel * rolloff (incT);
        for (int i = 0; i < n; ++i)
        {
            pc = dsp::wrap01 (pc + incC);
            pm = dsp::wrap01 (pm + incM);
            const auto idx = mainIndex * (indexSustain + (1.0f - indexSustain) * modEnv);
            modEnv *= modK;
            const auto carrier = dsp::sineAny (pc + dsp::sine01 (pm) * idx);
            auto y = carrier * (e1 + e2);
            if (tineEnv > 0.0f && ! bell)
            {
                pt = dsp::wrap01 (pt + incT);
                y += dsp::sine01 (pt) * tineEnv * ping * (e1 + e2);
                tineEnv *= tineK;
            }
            if (bell)
            {
                pc2 = dsp::wrap01 (pc2 + incC2);
                pm2 = dsp::wrap01 (pm2 + incM2);
                y += dsp::sineAny (pc2 + dsp::sine01 (pm2) * secondIndex * modEnv) * pair2Env * secondLevel;
                pair2Env *= kPair;
            }
            else if (drive == 0.0f)
            {
                pc2 = dsp::wrap01 (pc2 + incC2);
                y += 0.23f * e2 * (dsp::sine01 (pc2) - carrier);
            }
            e1 *= kA;
            e2 *= kB;
            if (asym > 0.0f)
                y += asym * y * y / (1.0f + y * y);   // bounded pickup asymmetry, DC removed later
            if (drive > 0.0f)
                y = dsp::fastTanh (y * (1.0f + drive * 2.0f)) * driveNorm * 0.6f;
            if (attack < 1.0f)
            {
                attack = std::min (1.0f, attack + attackStep);
                y *= attack * attack * (3.0f - 2.0f * attack);
            }
            y *= nextFade();
            left[i] += y * gainL;
            right[i] += y * gainR;
        }
        if (tineEnv < 1.0e-5f) tineEnv = 0.0f;
        if (modEnv < 1.0e-6f) modEnv = 0.0f;
        if ((e1 + e2 < 2.0e-5f && (! bell || pair2Env < 2.0e-5f)) || (dying && fade <= 0.0f))
            active = false;
    }
};

class FmKeysInstrument final : public Instrument
{
public:
    explicit FmKeysInstrument (int preset)
        : Instrument (preset), patch (kPatches[std::clamp (InstrumentPresets::get (preset).variant, 0, 3)])
    {
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        pool.sampleRate = sampleRate;
        chorus.prepare (sampleRate);
        chorus.configure (patch.bell ? 2 : 1, patch.bell ? 0.35f : 0.5f, 2.2f, 9.0f);
        reverb.prepare (sampleRate);
        reverb.setDecay (patch.bell ? 2.6f : 1.6f, 0.4f);
        tiltL.setCutoff (2200.0f, sampleRate);
        tiltR.setCutoff (2200.0f, sampleRate);
        dcL.setCutoff (18.0f, sampleRate);
        dcR.setCutoff (18.0f, sampleRate);
        panic();
    }

    int activeVoices() const noexcept override { return pool.countSounding(); }

    void allSoundOff() noexcept override { pool.fadeAll(); }

    void panic() noexcept override
    {
        clearKeys();
        pool.killAll();
        chorus.reset();
        reverb.reset();
        tiltL.z = tiltR.z = dcL.z = dcR.z = 0.0f;
        tremPhase = vibPhase = 0.0f;
    }

protected:
    void noteOn (int note, float velocity) noexcept override
    {
        auto& v = pool.allocate (note);
        const auto decayScale = patch.bell ? std::exp2 ((macro (1) - 0.5f) * 3.0f) : 1.0f;
        v.start (note, velocity, patch, patch.bell ? 0.5f : macro (1), decayScale, sr);
        v.setPitch (pitchBend, 0.0f, patch, sr);
    }
    void noteOff (int note) noexcept override { pool.noteOff (note, sustainDown); }
    void sustainChanged (bool down) noexcept override { pool.sustain (down); }

    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);

        // vibrato from the mod wheel (a gentle 5.5 Hz), shared by all voices this block
        vibPhase = dsp::wrap01 (vibPhase + 5.5f * (float) n / (float) sr);
        const auto vibrato = modWheel * 0.35f * dsp::sine01 (vibPhase);
        const auto releaseK = dsp::decayCoeff (patch.release * std::exp2 ((macro (3) - 0.5f) * 3.0f), sr);
        for (auto& v : pool.voices)
            if (v.active)
            {
                v.setPitch (pitchBend, vibrato, patch, sr);
                v.render (left, right, n, releaseK, patch.bell);
            }

        const auto tone = macro (0);
        const auto lowBlend = tone < 0.5f ? (0.5f - tone) * 1.5f : 0.0f;
        const auto lift = tone > 0.5f ? (tone - 0.5f) * 1.3f : 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const auto l = dcL.hp (left[i]), r = dcR.hp (right[i]);
            const auto lpL = tiltL.lp (l), lpR = tiltR.lp (r);
            left[i] = l + lowBlend * (lpL - l) + lift * (l - lpL);
            right[i] = r + lowBlend * (lpR - r) + lift * (r - lpR);
        }

        // Constant-power suitcase pan. The reed piano has a single pulsing amp.
        if (! patch.bell)
        {
            const auto depth = macro (2);
            const auto inc = patch.tremoloRate / (float) sr;
            for (int i = 0; i < n; ++i)
            {
                tremPhase = dsp::wrap01 (tremPhase + inc);
                const auto m = depth * dsp::sine01 (tremPhase);
                if (patch.reedDrive > 0.0f)
                {
                    left[i] *= 1.0f + 0.55f * m;
                    right[i] *= 1.0f + 0.55f * m;
                }
                else
                {
                    left[i] *= std::sqrt (1.0f - 0.96f * m);
                    right[i] *= std::sqrt (1.0f + 0.96f * m);
                }
            }
        }

        const auto space = macro (4);
        chorus.process (left, right, n, patch.bell ? 0.3f + 0.6f * macro (2) : space * 0.7f);
        reverb.process (left, right, n, space * 0.5f);
    }

private:
    const FmPatch patch;
    double sr = 48000.0;
    VoicePool<FmVoice> pool;
    dsp::Chorus chorus;
    dsp::Reverb reverb;
    dsp::OnePole tiltL, tiltR, dcL, dcR;
    float tremPhase = 0.0f, vibPhase = 0.0f;
};
} // namespace

std::unique_ptr<Instrument> makeFmKeysInstrument (int presetIndex)
{
    return std::make_unique<FmKeysInstrument> (presetIndex);
}
} // namespace lm
