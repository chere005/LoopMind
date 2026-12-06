#include "AmpCab.h"
#include "CabIrLibrary.h"
#include "NamModel.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <numbers>

namespace lm
{
namespace
{
constexpr double pi = std::numbers::pi;

float dbToGain (float db) noexcept { return std::pow (10.0f, db / 20.0f); }

double clampHz (double hz, double rate) noexcept { return std::clamp (hz, 5.0, rate * 0.49); }
} // namespace

//==============================================================================
void Biquad::set (double nb0, double nb1, double nb2, double na0, double na1, double na2) noexcept
{
    b0 = nb0 / na0;
    b1 = nb1 / na0;
    b2 = nb2 / na0;
    a1 = na1 / na0;
    a2 = na2 / na0;
}

void Biquad::lowPass (double rate, double hz, double q) noexcept
{
    const auto w = 2.0 * pi * clampHz (hz, rate) / rate;
    const auto c = std::cos (w), alpha = std::sin (w) / (2.0 * q);
    set ((1.0 - c) * 0.5, 1.0 - c, (1.0 - c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

void Biquad::highPass (double rate, double hz, double q) noexcept
{
    const auto w = 2.0 * pi * clampHz (hz, rate) / rate;
    const auto c = std::cos (w), alpha = std::sin (w) / (2.0 * q);
    set ((1.0 + c) * 0.5, -(1.0 + c), (1.0 + c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

void Biquad::peak (double rate, double hz, double q, double db) noexcept
{
    const auto w = 2.0 * pi * clampHz (hz, rate) / rate;
    const auto c = std::cos (w), alpha = std::sin (w) / (2.0 * q);
    const auto a = std::pow (10.0, db / 40.0);
    set (1.0 + alpha * a, -2.0 * c, 1.0 - alpha * a, 1.0 + alpha / a, -2.0 * c, 1.0 - alpha / a);
}

void Biquad::lowShelf (double rate, double hz, double db) noexcept
{
    const auto w = 2.0 * pi * clampHz (hz, rate) / rate;
    const auto c = std::cos (w), a = std::pow (10.0, db / 40.0);
    const auto beta = 2.0 * std::sqrt (a) * std::sin (w) / 2.0 * std::sqrt (2.0);
    set (a * ((a + 1.0) - (a - 1.0) * c + beta), 2.0 * a * ((a - 1.0) - (a + 1.0) * c),
         a * ((a + 1.0) - (a - 1.0) * c - beta), (a + 1.0) + (a - 1.0) * c + beta,
         -2.0 * ((a - 1.0) + (a + 1.0) * c), (a + 1.0) + (a - 1.0) * c - beta);
}

void Biquad::highShelf (double rate, double hz, double db) noexcept
{
    const auto w = 2.0 * pi * clampHz (hz, rate) / rate;
    const auto c = std::cos (w), a = std::pow (10.0, db / 40.0);
    const auto beta = 2.0 * std::sqrt (a) * std::sin (w) / 2.0 * std::sqrt (2.0);
    set (a * ((a + 1.0) + (a - 1.0) * c + beta), -2.0 * a * ((a - 1.0) + (a + 1.0) * c),
         a * ((a + 1.0) + (a - 1.0) * c - beta), (a + 1.0) - (a - 1.0) * c + beta,
         2.0 * ((a - 1.0) - (a + 1.0) * c), (a + 1.0) - (a - 1.0) * c - beta);
}

double Biquad::magnitude (double rate, double hz) const noexcept
{
    const auto z1 = std::polar (1.0, -2.0 * pi * hz / rate);
    const auto z2 = z1 * z1;
    return std::abs ((b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2));
}

//==============================================================================
namespace
{
/** Passive treble-middle-bass tone stack (the Fender 5F6-A / Marshall topology):
        in -C1- A -[treble pot]- C -[bass pot]- D -[mid pot]- gnd, wiper = out,
        in -R4 (slope)- B, B -C2- C, B -C3- D, out -[load]- gnd.
    Solved per sample by nodal analysis with trapezoidal capacitor companions; the 5x5
    conductance matrix is inverted only when a knob or the rate changes. */
struct ToneStackParts { double r1, r2, r3, r4, c1, c2, c3; };
constexpr ToneStackParts kFenderStack { 250e3, 1e6, 25e3, 56e3, 250e-12, 20e-9, 20e-9 };
constexpr ToneStackParts kMarshallStack { 220e3, 1e6, 22e3, 33e3, 470e-12, 22e-9, 22e-9 };
constexpr double kStackLoad = 1e6;

class ToneStack
{
public:
    void configure (const ToneStackParts& p, double rate, double treble, double mid, double bass) noexcept
    {
        enum { A, O, C, B, D };
        const auto dt = 1.0 / rate;
        g1 = 2.0 * p.c1 / dt;
        g2 = 2.0 * p.c2 / dt;
        g3 = 2.0 * p.c3 / dt;
        g4 = 1.0 / p.r4;
        const auto t = std::clamp (treble, 0.0, 1.0), m = std::clamp (mid, 0.0, 1.0), l = std::clamp (bass, 0.0, 1.0);
        const auto gTop = 1.0 / ((1.0 - t) * p.r1 + 10.0);
        const auto gBottom = 1.0 / (t * p.r1 + 10.0);
        const auto gBass = 1.0 / (l * p.r2 + 10.0);
        const auto gMid = 1.0 / (m * p.r3 + 10.0);

        double g[5][5] {};
        const auto stamp = [&g] (int a, int b, double value)
        {
            g[a][a] += value;
            if (b >= 0)
            {
                g[b][b] += value;
                g[a][b] -= value;
                g[b][a] -= value;
            }
        };
        stamp (A, -1, g1);          // C1 to the (known) input
        stamp (A, O, gTop);
        stamp (O, C, gBottom);
        stamp (O, -1, 1.0 / kStackLoad);
        stamp (B, -1, g4);          // slope resistor to the input
        stamp (B, C, g2);
        stamp (B, D, g3);
        stamp (C, D, gBass);
        stamp (D, -1, gMid);
        invert (g);
    }

    void reset() noexcept { state = {}; }

    float process (float input, int channel) noexcept
    {
        enum { A, O, C, B, D };
        auto& s = state[(size_t) channel];
        const auto vin = (double) input;
        double rhs[5] {};
        rhs[A] = g1 * vin - s.j1;
        rhs[B] = g4 * vin + s.j2 + s.j3;
        rhs[C] = -s.j2;
        rhs[D] = -s.j3;
        double v[5] {};
        for (int r = 0; r < 5; ++r)
            for (int k = 0; k < 5; ++k)
                v[r] += inverse[r][k] * rhs[k];

        const auto update = [] (double g, double voltage, double& j)
        {
            const auto current = g * voltage - j;
            j = g * voltage + current;
        };
        update (g1, vin - v[A], s.j1);
        update (g2, v[B] - v[C], s.j2);
        update (g3, v[B] - v[D], s.j3);
        return (float) v[O];
    }

private:
    void invert (double (&g)[5][5]) noexcept
    {
        double a[5][10] {};
        for (int r = 0; r < 5; ++r)
        {
            for (int k = 0; k < 5; ++k)
                a[r][k] = g[r][k];
            a[r][5 + r] = 1.0;
        }
        for (int col = 0; col < 5; ++col)
        {
            int pivot = col;
            for (int r = col + 1; r < 5; ++r)
                if (std::abs (a[r][col]) > std::abs (a[pivot][col]))
                    pivot = r;
            if (pivot != col)
                for (int k = 0; k < 10; ++k)
                    std::swap (a[col][k], a[pivot][k]);
            const auto d = a[col][col];
            for (int k = 0; k < 10; ++k)
                a[col][k] /= d;
            for (int r = 0; r < 5; ++r)
                if (r != col && a[r][col] != 0.0)
                {
                    const auto f = a[r][col];
                    for (int k = 0; k < 10; ++k)
                        a[r][k] -= f * a[col][k];
                }
        }
        for (int r = 0; r < 5; ++r)
            for (int k = 0; k < 5; ++k)
                inverse[r][k] = a[r][5 + k];
    }

    struct State { double j1 = 0, j2 = 0, j3 = 0; };
    std::array<State, 2> state {};
    double inverse[5][5] {};
    double g1 = 0, g2 = 0, g3 = 0, g4 = 0;
};

constexpr int kMaxStages = 3;

struct Voicing
{
    float inputHpHz, brightHz, brightDb;            // coupling cap, bright cap (fades with gain)
    float gainMinDb, gainMaxDb;                     // pre-gain over the Gain knob
    int stages;
    std::array<float, kMaxStages> stageDb;          // gain into stages 2 and 3 (index 0 unused)
    std::array<float, kMaxStages> bias;             // grid bias: asymmetric clipping, even harmonics
    std::array<float, kMaxStages> couplingHz;       // coupling high-pass into stages 2 and 3
    std::array<float, kMaxStages> millerHz;         // Miller / plate low-pass after each stage
    std::array<float, kMaxStages> cathodeDb;        // partly bypassed cathode: low shelf per stage
    float cathodeHz;
    float gridShift;                                // grid-conduction bias shift (blocking) depth
    bool marshallStack;
    float stackMakeupDb;                            // recovery stage after the passive stack
    float resonanceHz, resonanceDb, presenceHz, presenceDb;
    float sag;                                      // supply rail sag depth
    float powerDb;                                  // drive into the push-pull power stage
    float powerImbalance;                           // push-pull half mismatch (even harmonics)
    float bumpHz, bumpDb, topDb;                    // speaker impedance on a low-damping output
    float levelling;                                // input leveller amount (0 off, 1 full)
    float outputDb;                                 // levels the voicings
};

// Order matches kAmpVoicingNames (the native ones).
constexpr Voicing voicings[] {
    // Clean: blackface-style. Bright cap, one stage, Fender stack, a power amp pushed into
    // gentle compression, some sag; negative feedback keeps the speaker bump modest.
    { 20.0f, 2200.0f, 5.0f,   -10.0f, 14.0f,   1, { 0, 0, 0 }, { 0.12f, 0, 0 }, { 0, 0, 0 },
      { 13000.0f, 0, 0 }, { 1.5f, 0, 0 }, 250.0f, 0.15f,   false, 20.0f,
      95.0f, 2.0f, 3800.0f, 2.5f,   0.45f, 0.0f, 0.06f,   105.0f, 2.0f, 1.0f,   1.0f, -7.0f },
    // Crunch: plexi / JCM800 style. Two stages with cathode-bypass shelves, Marshall stack,
    // no-feedback-ish power amp (bigger speaker interaction) with sag.
    { 75.0f, 2500.0f, 3.0f,   -8.0f, 26.0f,   2, { 0, 10.0f, 0 }, { 0.25f, -0.15f, 0 }, { 0, 150.0f, 0 },
      { 11000.0f, 8000.0f, 0 }, { 2.0f, 1.0f, 0 }, 180.0f, 0.25f,   true, 15.0f,
      90.0f, 2.0f, 3500.0f, 3.0f,   0.35f, 4.0f, 0.08f,   100.0f, 3.0f, 1.5f,   0.75f, -14.0f },
    // Lead: hot-rodded Marshall. Three stages, tightened between stages, mid-forward.
    { 70.0f, 2500.0f, 2.0f,   -8.0f, 28.0f,   3, { 0, 16.0f, 14.0f }, { 0.2f, -0.12f, 0.08f }, { 0, 140.0f, 180.0f },
      { 10000.0f, 7500.0f, 6500.0f }, { 2.5f, 1.5f, 0.5f }, 200.0f, 0.3f,   true, 12.0f,
      85.0f, 4.0f, 3200.0f, 2.5f,   0.25f, 1.0f, 0.06f,   100.0f, 2.5f, 1.5f,   0.45f, -16.0f },
    // Modern high gain: very tight input, three hot stages, scooped stack, big resonance.
    { 110.0f, 3000.0f, 1.0f,   -6.0f, 30.0f,   3, { 0, 20.0f, 18.0f }, { 0.1f, -0.06f, 0.05f }, { 0, 220.0f, 260.0f },
      { 9000.0f, 7000.0f, 6000.0f }, { 1.5f, 1.0f, 0.5f }, 220.0f, 0.3f,   true, 12.0f,
      80.0f, 5.0f, 3500.0f, 3.5f,   0.2f, 1.0f, 0.04f,   90.0f, 2.5f, 1.0f,   0.4f, -17.5f },
    // Bass: Bassman. Full low end, one stage, gentle grit and some sag.
    { 25.0f, 2000.0f, 2.0f,   -8.0f, 16.0f,   1, { 0, 0, 0 }, { 0.3f, 0, 0 }, { 0, 0, 0 },
      { 9000.0f, 0, 0 }, { 1.0f, 0, 0 }, 150.0f, 0.15f,   false, 20.0f,
      60.0f, 3.0f, 2500.0f, 0.0f,   0.35f, 3.0f, 0.06f,   70.0f, 1.5f, 0.0f,   1.0f, -10.0f },
};
static_assert (std::size (voicings) == (size_t) kNumNativeVoicings);

// Input leveller: the level detector (a peak follower with hold) aims at the pick peaks
// of a DI guitar peaking near -8 dBFS, the level the voicings were designed at.
constexpr float kLevellerReference = 0.24f;     // detector level of that DI (calibrated)
constexpr float kLevellerMaxBoostDb = 18.0f, kLevellerMaxCutDb = 6.0f;
constexpr float kLevellerGate = 0.002f;         // about -54 dBFS: below it the detector holds
// Input gate: the amp would amplify the hum and hiss of an idle guitar (by the leveller's held
// trim, a pre-amp compressor's make-up and the amp's own gain). It is a downward expander keyed
// by the guitar's own level (AmpSim::process's key: the chain input before the volume pedal),
// with its threshold over the input's measured noise floor rather than at a fixed level, so a
// ringing note fades on its own until it sinks into the hum and hiss.
// Noise floor: any 1.5 s stretch whose 20 ms powers stay within 3 dB (hum and hiss; a decaying
// note falls faster than that) and under kGateFloorCeilingDb sets it, up or down.
constexpr float kGateInitialFloorDb = -84.0f;            // until a steady stretch was heard
constexpr float kGateFloorCeilingDb = -54.0f;            // RMS; anything steadier and louder is playing
constexpr float kGateStableDb = 3.0f;
constexpr int kGateSegments = 75;                        // 20 ms each: 1.5 s
// Gate amount a (0..10, 0 = off): threshold 2 + a dB over the floor (RMS), within these bounds;
// under it the input is turned down 2 dB per dB for 3 dB (a gentle 1:3 expander), then 6 dB per
// dB (1:7), at most 20 + 4 a dB: at the default (5) the floor itself is about 30 dB down.
constexpr float kGateMinThresholdDb = -90.0f, kGateMaxThresholdDb = -50.0f;
constexpr float kGateHoldSeconds = 0.25f, kGateReleaseSeconds = 0.35f, kGateAttackSeconds = 0.0005f;
// The NAM voicing's output: the model's metadata loudness is brought to this level.
constexpr float kNamTargetLoudnessDb = -5.0f;

/** First-order antiderivative anti-aliasing (Parker, Zavalishin, Le Bivic, DAFx-16) of the
    biased algebraic sigmoid f(x) = g(x + bias) - g(bias), g(u) = u / sqrt(1 + u^2). Its
    antiderivative sqrt(1 + (x + bias)^2) - x g(bias) costs one square root, and the bias
    makes the clipping asymmetric (even harmonics, like a triode off its centre). Mono. */
struct AdaaClipper
{
    double bias = 0.0, offset = 0.0, x1 = 0.0, f1 = 0.0;

    static double shape (double u) noexcept { return u / std::sqrt (1.0 + u * u); }
    double antiderivative (double x) const noexcept { return std::sqrt (1.0 + (x + bias) * (x + bias)) - x * offset; }

    void setBias (double b) noexcept
    {
        bias = b;
        offset = shape (b);
        f1 = antiderivative (x1);
    }

    void reset() noexcept
    {
        x1 = 0.0;
        f1 = antiderivative (0.0);
    }

    float process (float input) noexcept
    {
        const auto x = (double) input;
        const auto dx = x - x1;
        const auto fx = antiderivative (x);
        const auto y = std::abs (dx) > 1.0e-5 ? (fx - f1) / dx : shape (0.5 * (x + x1) + bias) - offset;
        x1 = x;
        f1 = fx;
        return (float) y;
    }
};

struct Ramp
{
    float current = 1.0f, target = 1.0f;
    float at (int i, int n) const noexcept { return current + (target - current) * (float) (i + 1) / (float) n; }
    void finish() noexcept { current = target; }
};

/** Audio-taper pot (bass): about 10 % resistance at half rotation. */
double audioTaper (double knob01) noexcept { return (std::pow (10.0, 2.0 * knob01) - 1.0) / 99.0; }
} // namespace

struct AmpSim::Impl
{
    Impl() : oversampler (1, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, false, false) {}

    juce::dsp::Oversampling<float> oversampler;
    double rate = 48000.0;
    int maxBlock = 0;
    int voicing = -1;           // requested (may be kNamVoicing)
    int native = -1;            // the native voicing whose filters are set
    float lastBass = -1.0f, lastMid = -1.0f, lastTreble = -1.0f, lastGain = -1.0f;
    Biquad inputHp, bright, resonance, presence, bump, top, namLow, namMid, namHigh;
    std::array<Biquad, kMaxStages> coupling, miller, cathode;
    std::array<AdaaClipper, kMaxStages> stage;
    std::array<double, kMaxStages> gridShift {};
    double shiftCharge = 0.0, shiftDischarge = 0.0;
    ToneStack stack;
    Ramp gain, master;
    std::array<float, kMaxStages> stageGain {};
    float stackMakeup = 1.0f, powerGain = 1.0f, sag = 0.0f, imbalance = 0.0f, imbalanceOffset = 0.0f;
    float sagEnvelope = 0.0f, sagAttack = 0.0f, sagRelease = 0.0f;
    double dcIn = 0.0, dcOut = 0.0, dcCoefficient = 0.999;
    std::vector<float> mono;

    // Input leveller.
    float levelling = 1.0f;
    float detector = kLevellerReference, fastEnvelope = 0.0f;
    float detectAttack = 0.0f, detectRelease = 0.0f, fastRelease = 0.0f;

    // Input gate (expander).
    float gateAmount = -1.0f;
    float gate = 1.0f, gateAttack = 1.0f, gateRelease = 0.0f, gateDetect = 0.0f;
    int gateHoldSamples = 0, gateHold = 0;
    float gatePower = 0.0f;                     // the key's power envelope (10 ms)
    float gateThreshold = 0.0f;                 // threshold power; 0: the gate is off
    float gateDepth = 0.0f;                     // the lowest gain
    float gateFloorDb = kGateInitialFloorDb;    // the measured noise floor (RMS dBFS)
    std::array<float, kGateSegments> gateSegments {};   // 20 ms mean powers (dB), a ring
    int gateSegment = 0, gateSegmentsFilled = 0, gateSegmentLength = 960, gateSegmentCount = 0;
    double gateSegmentSum = 0.0;
    int holdSamples = 0, hold = 0, acquireSamples = 0, acquire = 0, silentSamples = 0, silence = 0;
    float levelDb = 0.0f;

    // NAM.
    NamRunner nam;
    uint32_t modelId = 0;
    const NamWeights* requested = nullptr;     // what the parameters ask for (null: native)
    float namGain = 1.0f, namInputDb = 0.0f;
    Ramp namTrim;
    // Model / mode switches dip: fade out, swap, fade in.
    float switchGain = 1.0f, switchStep = 0.0f;
    bool switching = false;
    bool runningNam = false;

    void resetFilters() noexcept
    {
        for (auto* filter : { &inputHp, &bright, &resonance, &presence, &bump, &top, &namLow, &namMid, &namHigh })
            filter->reset();
        for (auto& f : coupling)
            f.reset();
        for (auto& f : miller)
            f.reset();
        for (auto& f : cathode)
            f.reset();
        for (auto& s : stage)
            s.reset();
        gridShift = {};
        stack.reset();
        sagEnvelope = 0.0f;
        dcIn = dcOut = 0.0;
        oversampler.reset();
        detector = kLevellerReference;
        fastEnvelope = 0.0f;
        hold = 0;
        acquire = 0;
        silence = silentSamples;     // re-acquire the guitar's level on the first note
        gate = 0.0f;     // closed: the first pick opens it within a millisecond
        gateHold = 0;
        gatePower = 0.0f;
        gateSegmentsFilled = gateSegmentCount = 0;   // the floor itself is kept
        gateSegmentSum = 0.0;
        levelDb = 0.0f;
        if (nam.bound())
            nam.reset();
    }

    void applyVoicing (int index) noexcept
    {
        native = index;
        const auto& v = voicings[(size_t) index];
        const auto up = rate * 2.0;
        inputHp.highPass (rate, v.inputHpHz, 0.707);
        for (int i = 0; i < kMaxStages; ++i)
        {
            const auto s = (size_t) i;
            stage[s].setBias (v.bias[s]);
            stageGain[s] = dbToGain (v.stageDb[s]);
            if (i > 0 && i < v.stages)
                coupling[s].highPass (up, v.couplingHz[s], 0.707);
            else
                coupling[s].identity();
            if (i < v.stages)
                miller[s].lowPass (up, v.millerHz[s], 0.707);
            else
                miller[s].identity();
            if (i < v.stages && v.cathodeDb[s] != 0.0f)
                cathode[s].lowShelf (up, v.cathodeHz, v.cathodeDb[s]);
            else
                cathode[s].identity();
        }
        resonance.lowShelf (up, v.resonanceHz, v.resonanceDb);
        presence.highShelf (up, v.presenceHz, v.presenceDb);
        bump.peak (rate, v.bumpHz, 1.4, v.bumpDb);
        if (v.topDb != 0.0f)
            top.highShelf (rate, 2500.0, v.topDb);
        else
            top.identity();
        stackMakeup = dbToGain (v.stackMakeupDb);
        powerGain = dbToGain (v.powerDb);
        sag = v.sag;
        imbalance = v.powerImbalance;
        imbalanceOffset = std::tanh (imbalance);
        levelling = v.levelling;
        sagAttack = 1.0f - std::exp (-1.0f / (float) (up * 0.008));
        sagRelease = 1.0f - std::exp (-1.0f / (float) (up * 0.15));
        shiftCharge = 1.0 - std::exp (-1.0 / (up * 0.001));
        shiftDischarge = 1.0 - std::exp (-1.0 / (up * 0.04));
    }

    void applyGain (float knob) noexcept
    {
        const auto& v = voicings[(size_t) native];
        const auto k = std::clamp (knob, 0.0f, 10.0f) / 10.0f;
        gain.target = dbToGain (v.gainMinDb + (v.gainMaxDb - v.gainMinDb) * k);
        // A bright cap across the volume pot: full treble lift at low gain, none when maxed.
        if (v.brightDb != 0.0f)
            bright.highShelf (rate, v.brightHz, v.brightDb * (1.0f - k));
        else
            bright.identity();
        lastGain = knob;
    }

    /** The leveller's gain for one input sample (after the input high-pass). */
    float level (float x) noexcept
    {
        const auto magnitude = std::abs (x);
        fastEnvelope = magnitude > fastEnvelope ? magnitude : fastEnvelope * fastRelease;
        if (fastEnvelope < kLevellerGate)
        {
            // Silence: hold the level; after a long pause re-acquire on the next note.
            if (silence < silentSamples)
                ++silence;
        }
        else if (silence >= silentSamples)
        {
            // First note after a pause (or after reset): take its pick peak.
            silence = 0;
            acquire = acquireSamples;
            detector = magnitude;
            hold = holdSamples;
        }
        else
        {
            silence = 0;
            if (acquire > 0)
            {
                --acquire;
                detector = std::max (detector, magnitude);
            }
            else if (magnitude > detector)
            {
                detector += detectAttack * (magnitude - detector);
            }
            if (magnitude > 0.5f * detector)
                hold = holdSamples;
            else if (hold > 0)
                --hold;
            else
                detector *= detectRelease;
        }
        if (acquire > 0)
            return levelDb;   // still measuring the first pick: keep the previous trim
        const auto trimDb = std::clamp (20.0f * std::log10 (kLevellerReference / std::max (1.0e-6f, detector)),
                                        -kLevellerMaxCutDb, kLevellerMaxBoostDb);
        // The detector moves slowly; ease the gain toward it anyway (no zipper).
        levelDb += 0.002f * (levelling * trimDb - levelDb);
        return levelDb;
    }

    /** Threshold and depth from the gate amount and the measured floor. */
    void updateGate() noexcept
    {
        if (gateAmount <= 0.0f)
        {
            gateThreshold = 0.0f;
            gateDepth = 1.0f;
            return;
        }
        const auto thresholdDb = std::clamp (gateFloorDb + 2.0f + gateAmount, kGateMinThresholdDb, kGateMaxThresholdDb);
        gateThreshold = std::pow (10.0f, thresholdDb / 10.0f);
        gateDepth = dbToGain (-(20.0f + 4.0f * gateAmount));
    }

    /** One 20 ms segment of key power done: a steady 1.5 s under the ceiling is the noise floor. */
    void measureFloor (float segmentDb) noexcept
    {
        gateSegments[(size_t) gateSegment] = segmentDb;
        gateSegment = (gateSegment + 1) % kGateSegments;
        if (gateSegmentsFilled < kGateSegments)
        {
            ++gateSegmentsFilled;
            return;
        }
        float lowest = segmentDb, highest = segmentDb;
        double power = 0.0;
        for (const auto db : gateSegments)
        {
            lowest = std::min (lowest, db);
            highest = std::max (highest, db);
            power += std::pow (10.0, (double) db / 10.0);
        }
        const auto meanDb = (float) (10.0 * std::log10 (power / kGateSegments + 1.0e-30));
        if (highest - lowest <= kGateStableDb && meanDb <= kGateFloorCeilingDb && std::abs (meanDb - gateFloorDb) > 0.1f)
        {
            gateFloorDb = std::max (meanDb, -140.0f);
            updateGate();
        }
    }

    /** The input gate's gain for one sample keyed by `magnitude` (the guitar's level). */
    float gateGain (float magnitude) noexcept
    {
        const auto power = std::isfinite (magnitude) ? magnitude * magnitude : 0.0f;
        gateSegmentSum += (double) power;
        if (++gateSegmentCount >= gateSegmentLength)
        {
            measureFloor ((float) (10.0 * std::log10 (gateSegmentSum / gateSegmentCount + 1.0e-30)));
            gateSegmentSum = 0.0;
            gateSegmentCount = 0;
        }
        gatePower += gateDetect * (power - gatePower);
        if (gateThreshold <= 0.0f)
        {
            gate += gateAttack * (1.0f - gate);
            return gate;
        }
        // a pick opens it at once (its first samples are far over the envelope)
        const auto level = std::max (gatePower, 0.25f * power);
        float target = 1.0f;
        if (level >= gateThreshold)
        {
            gateHold = gateHoldSamples;
        }
        else
        {
            // As an amplitude: 2 dB down per dB under for the first 3 dB (where a tail fades into
            // the floor), then 6 dB per dB: the floor itself (2 + amount dB under) goes deep.
            const auto ratio = level / gateThreshold;     // power under the threshold
            const auto steep = 2.0f * ratio;              // 1 at 3 dB under
            target = std::max (gateDepth, ratio >= 0.5f ? ratio : 0.5f * steep * steep * steep);
        }
        if (target >= gate)
            gate += gateAttack * (target - gate);
        else if (gateHold > 0)
            --gateHold;
        else
            gate += gateRelease * (target - gate);
        if (gate < 1.0e-6f)
            gate = 0.0f;
        return gate;
    }

    void setNamTone (float bass, float mid, float treble) noexcept
    {
        const auto db = [] (float knob, float range) { return (std::clamp (knob, 0.0f, 10.0f) - 5.0f) / 5.0f * range; };
        namLow.lowShelf (rate, 120.0, db (bass, 8.0f));
        namMid.peak (rate, 650.0, 0.8, db (mid, 8.0f));
        namHigh.highShelf (rate, 3000.0, db (treble, 8.0f));
    }
};

AmpSim::AmpSim() : impl (std::make_unique<Impl>()) {}
AmpSim::~AmpSim() = default;

void AmpSim::prepare (double sampleRate, int maxBlock)
{
    auto& s = *impl;
    s.rate = sampleRate;
    s.maxBlock = std::max (1, maxBlock);
    s.oversampler.initProcessing ((size_t) s.maxBlock);
    s.mono.assign ((size_t) s.maxBlock, 0.0f);
    s.dcCoefficient = std::exp (-2.0 * pi * 8.0 / sampleRate);
    s.detectAttack = 1.0f - std::exp (-1.0f / (float) (sampleRate * 0.02));
    s.detectRelease = std::exp (-1.0f / (float) (sampleRate * 2.5));
    s.fastRelease = std::exp (-1.0f / (float) (sampleRate * 0.05));
    s.holdSamples = (int) (sampleRate * 1.5);
    s.acquireSamples = (int) (sampleRate * 0.1);
    s.silentSamples = (int) (sampleRate * 8.0);
    s.gateAttack = 1.0f - std::exp (-1.0f / (float) (sampleRate * kGateAttackSeconds));
    s.gateRelease = 1.0f - std::exp (-1.0f / (float) (sampleRate * kGateReleaseSeconds));
    s.gateDetect = 1.0f - std::exp (-1.0f / (float) (sampleRate * 0.01));
    s.gateHoldSamples = (int) (sampleRate * kGateHoldSeconds);
    s.gateSegmentLength = std::max (1, (int) (sampleRate * 0.02));
    s.gateFloorDb = kGateInitialFloorDb;
    if (s.gateAmount < 0.0f)
        s.gateAmount = kAmpGateDefault;
    s.updateGate();
    s.switchStep = 1.0f / (float) std::max (1.0, sampleRate * 0.01);
    // NAM state for the largest model in the library (the library was scanned by the owner).
    s.nam.prepare (NamLibrary::instance().maxStateFloats());
    s.requested = nullptr;
    s.runningNam = false;
    s.switching = false;
    s.switchGain = 1.0f;
    const auto voicing = std::max (0, s.voicing);
    const auto model = s.modelId;
    s.voicing = s.native = -1;
    s.modelId = 0;
    s.lastGain = -1.0f;
    setParameters (voicing, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f, true, model);
    reset();
}

void AmpSim::reset() noexcept
{
    impl->resetFilters();
    impl->gain.finish();
    impl->master.finish();
    impl->namTrim.finish();
}

void AmpSim::setParameters (int voicing, float gainKnob, float bassKnob, float midKnob, float trebleKnob,
                            float masterDb, bool immediate, uint32_t model) noexcept
{
    auto& s = *impl;
    voicing = std::clamp (voicing, 0, kNumAmpVoicings - 1);
    const bool namVoicing = voicing == kNamVoicing;
    const NamWeights* weights = nullptr;
    if (namVoicing && model != 0)
    {
        weights = NamLibrary::instance().find (model);
        // Only models at the device rate run (no resampler); others fall back to Clean.
        if (weights != nullptr && (std::abs (namSampleRate (*weights) - s.rate) > 1.0
                                   || namStateFloats (*weights) > s.nam.capacity()))
            weights = nullptr;
    }
    const auto nativeVoicing = namVoicing ? 0 : voicing;
    const bool voicingChanged = voicing != s.voicing || nativeVoicing != s.native;
    if (nativeVoicing != s.native)
        s.applyVoicing (nativeVoicing);
    s.voicing = voicing;
    s.modelId = model;

    const auto& v = voicings[(size_t) nativeVoicing];
    if (voicingChanged || gainKnob != s.lastGain)
        s.applyGain (gainKnob);

    if (weights != s.requested)
    {
        s.requested = weights;
        if (immediate)
        {
            s.runningNam = weights != nullptr && s.nam.bind (weights);
            s.switching = false;
            s.switchGain = 1.0f;
        }
        else
        {
            s.switching = true;   // process() fades out, swaps and fades back in
        }
    }
    if (weights != nullptr)
    {
        const auto loudness = namLoudnessDb (*weights);
        s.namGain = dbToGain (std::isfinite (loudness) ? kNamTargetLoudnessDb - loudness : 0.0f);
    }
    s.namTrim.target = dbToGain ((std::clamp (gainKnob, 0.0f, 10.0f) - 5.0f) / 5.0f * 12.0f);
    s.master.target = dbToGain (masterDb + (weights != nullptr ? 0.0f : v.outputDb));

    if (voicingChanged || bassKnob != s.lastBass || midKnob != s.lastMid || trebleKnob != s.lastTreble)
    {
        // In the NAM voicing Bass/Mid/Treble are a post EQ around flat, also when it falls back to the
        // native Clean: that plays with its stack at noon and the same post EQ.
        const auto knob = [namVoicing] (float k) { return namVoicing ? 0.5 : (double) std::clamp (k, 0.0f, 10.0f) / 10.0; };
        s.stack.configure (v.marshallStack ? kMarshallStack : kFenderStack, s.rate * 2.0,
                           knob (trebleKnob), knob (midKnob), audioTaper (knob (bassKnob)));
        s.setNamTone (bassKnob, midKnob, trebleKnob);
        s.lastBass = bassKnob;
        s.lastMid = midKnob;
        s.lastTreble = trebleKnob;
    }

    if (immediate)
    {
        s.gain.finish();
        s.master.finish();
        s.namTrim.finish();
    }
}

void AmpSim::setGate (float amount) noexcept
{
    auto& s = *impl;
    amount = std::isfinite (amount) ? std::clamp (amount, 0.0f, 10.0f) : kAmpGateDefault;
    if (amount == s.gateAmount)
        return;
    s.gateAmount = amount;
    s.updateGate();
}

float AmpSim::gateFloorDb() const noexcept { return impl->gateFloorDb; }
float AmpSim::gateGainDb() const noexcept { return 20.0f * std::log10 (std::max (1.0e-6f, impl->gate)); }

bool AmpSim::usingFallback() const noexcept { return impl->voicing == kNamVoicing && impl->requested == nullptr; }
float AmpSim::levellerDb() const noexcept { return impl->levelDb; }

void AmpSim::process (float* const* data, int channels, int samples, const float* key) noexcept
{
    auto& s = *impl;
    channels = std::min (channels, 2);
    if (channels <= 0 || samples <= 0 || samples > s.maxBlock || s.native < 0)
        return;
    const auto& v = voicings[(size_t) s.native];

    // The amp is mono: its input is the sum of the channels.
    auto* x = s.mono.data();
    for (int i = 0; i < samples; ++i)
    {
        const auto in = channels == 2 ? 0.5f * (data[0][i] + data[1][i]) : data[0][i];
        const auto y = s.inputHp.process (in, 0);
        const auto trim = dbToGain (s.level (y));
        x[i] = y * trim * s.gateGain (key != nullptr ? key[i] : std::abs (y));
    }

    if (s.runningNam)
    {
        for (int i = 0; i < samples; ++i)
            x[i] *= s.namTrim.at (i, samples) * s.namGain;
        s.nam.process (x, x, samples);
        for (int i = 0; i < samples; ++i)
            x[i] = s.namHigh.process (s.namMid.process (s.namLow.process (x[i], 0), 0), 0);
    }
    else
    {
        for (int i = 0; i < samples; ++i)
            x[i] = s.bright.process (x[i], 0) * s.gain.at (i, samples);

        float* monoChannel[] { x };
        juce::dsp::AudioBlock<float> block (monoChannel, 1, (size_t) samples);
        auto up = s.oversampler.processSamplesUp (block);
        auto* u = up.getChannelPointer (0);
        for (size_t i = 0; i < up.getNumSamples(); ++i)
        {
            // Preamp: triode stages. Each stage's grid conducts on strong positive swings and
            // charges its coupling cap, shifting the bias down (blocking: dynamic asymmetry
            // and touch compression); coupling, Miller and cathode filters around it.
            auto y = u[i];
            for (int st = 0; st < v.stages; ++st)
            {
                const auto k = (size_t) st;
                if (st > 0)
                    y = s.coupling[k].process (y, 0) * s.stageGain[k];
                const auto grid = (double) y - s.gridShift[k];
                const auto conduction = std::max (0.0, grid + s.stage[k].bias) * v.gridShift;
                s.gridShift[k] += (conduction > s.gridShift[k] ? s.shiftCharge : s.shiftDischarge) * (conduction - s.gridShift[k]);
                y = s.stage[k].process ((float) grid);
                y = s.cathode[k].process (s.miller[k].process (y, 0), 0);
            }

            // Passive tone stack, recovery gain, then the power amp: negative-feedback
            // resonance/presence shaping, then push-pull saturation against a sagging rail.
            y = s.stack.process (y, 0) * s.stackMakeup;
            y = s.presence.process (s.resonance.process (y, 0), 0) * s.powerGain;
            const auto magnitude = std::abs (y);
            s.sagEnvelope += (magnitude > s.sagEnvelope ? s.sagAttack : s.sagRelease) * (magnitude - s.sagEnvelope);
            const auto rail = 1.0f / (1.0f + s.sag * s.sagEnvelope);
            u[i] = rail * (std::tanh (y / rail + s.imbalance) - s.imbalanceOffset);
        }
        s.oversampler.processSamplesDown (block);

        for (int i = 0; i < samples; ++i)
        {
            const auto sample = (double) x[i];
            s.dcOut = sample - s.dcIn + s.dcCoefficient * s.dcOut;
            s.dcIn = sample;
            // Output transformer into the speaker's impedance (low bump, rising top).
            x[i] = s.top.process (s.bump.process ((float) s.dcOut, 0), 0);
        }
        if (s.voicing == kNamVoicing)   // the fallback keeps the NAM voicing's post EQ
            for (int i = 0; i < samples; ++i)
                x[i] = s.namHigh.process (s.namMid.process (s.namLow.process (x[i], 0), 0), 0);
    }
    s.gain.finish();
    s.namTrim.finish();

    for (int i = 0; i < samples; ++i)
    {
        auto y = x[i] * s.master.at (i, samples);
        if (s.switching || s.switchGain < 1.0f)
        {
            if (s.switching)
            {
                s.switchGain = std::max (0.0f, s.switchGain - s.switchStep);
                if (s.switchGain <= 0.0f)
                {
                    // Silent: swap the model (bind resets its state) and fade back in.
                    s.runningNam = s.requested != nullptr && s.nam.bind (s.requested);
                    s.switching = false;
                }
            }
            else
            {
                s.switchGain = std::min (1.0f, s.switchGain + s.switchStep);
            }
            y *= s.switchGain;
        }
        for (int c = 0; c < channels; ++c)
            data[c][i] = y;
    }
    s.master.finish();
}

float AmpSim::latencySamples() const noexcept
{
    // Each ADAA stage adds half a sample at the oversampled rate.
    const auto stages = impl->native >= 0 ? voicings[(size_t) impl->native].stages : 1;
    return impl->oversampler.getLatencyInSamples() + 0.25f * (float) stages;
}

//==============================================================================
// Built-in cabinets: minimum-phase FIRs designed from magnitude curves.
namespace
{
struct CabPeak { double hz, q, db; };

struct CabinetDesign
{
    double resonanceHz, resonanceQ;     // speaker free-air resonance in the box (2nd-order high-pass)
    double lowCutHz;                    // box / port low cut (2nd-order, Q 0.6)
    std::array<CabPeak, 7> peaks;       // cone and cabinet peaks and dips
    int numPeaks;
    double rollOffHz;                   // cone roll-off (Butterworth)
    int rollOffOrder;
    double breakupLowHz, breakupHighHz, breakupDb;   // irregular cone break-up region
    uint32_t seed;
    double ribbonShare;                 // off-axis ribbon in the mic blend
    double micOffsetMs;                 // path difference between the two mics
};

// Order matches kCabinetNames.
constexpr CabinetDesign cabinetDesigns[] {
    // 1x12 open back (Jensen-style): looser low end, glassy upper mids.
    { 100.0, 1.1, 70.0, {{ { 170.0, 1.0, 1.0 }, { 520.0, 0.9, -3.0 }, { 1300.0, 1.4, 1.0 }, { 2400.0, 1.2, 4.5 },
                           { 3600.0, 2.0, 3.0 }, { 4700.0, 3.0, 1.5 } }}, 6,
      6200.0, 4, 1600.0, 7000.0, 1.5, 11u, 0.30, 0.06 },
    // 2x12 open back (AC-style blue speakers): chimey 2.5 kHz, warm lows.
    { 90.0, 1.3, 65.0, {{ { 150.0, 1.0, 1.0 }, { 450.0, 1.0, -2.5 }, { 1200.0, 1.2, 1.5 }, { 2500.0, 1.3, 7.0 },
                          { 3600.0, 2.0, 4.5 }, { 5300.0, 4.0, -2.0 } }}, 6,
      5900.0, 4, 1600.0, 6500.0, 1.5, 23u, 0.35, 0.07 },
    // 4x12 closed (modern, V30-style): tight thump, low-mid scoop, aggressive 2.5 kHz.
    { 88.0, 1.6, 62.0, {{ { 115.0, 1.2, 1.5 }, { 400.0, 0.9, -3.5 }, { 1700.0, 1.6, 1.5 }, { 2600.0, 1.2, 7.0 },
                          { 3700.0, 2.0, 4.0 }, { 5600.0, 4.0, -3.0 } }}, 6,
      5400.0, 5, 1600.0, 6500.0, 1.8, 37u, 0.35, 0.08 },
    // 4x12 closed (vintage, Greenback-style): warm, mid-hump, early roll-off.
    { 82.0, 1.5, 60.0, {{ { 120.0, 1.2, 1.5 }, { 450.0, 1.0, -2.0 }, { 1500.0, 0.9, 3.5 }, { 2400.0, 1.4, 5.0 },
                          { 3300.0, 2.0, 3.0 } }}, 5,
      4900.0, 5, 1500.0, 6000.0, 1.5, 53u, 0.40, 0.08 },
    // 1x10 small combo: boxy, little bass, honky mids.
    { 120.0, 1.0, 85.0, {{ { 900.0, 1.0, 2.5 }, { 2200.0, 1.4, 5.5 }, { 3300.0, 2.0, 3.0 } }}, 3,
      4800.0, 4, 1600.0, 6000.0, 1.5, 71u, 0.25, 0.05 },
    // 4x10 bass: deep, flat low end, no tweeter.
    { 55.0, 1.1, 35.0, {{ { 75.0, 1.0, 1.5 }, { 600.0, 1.0, -2.5 }, { 2000.0, 1.4, 2.5 }, { 3000.0, 2.0, 1.0 } }}, 4,
      4300.0, 4, 1500.0, 5000.0, 1.0, 89u, 0.50, 0.06 },
};static_assert (std::size (cabinetDesigns) == (size_t) kNumBuiltInCabinets);

using Complex = std::complex<double>;

/** In-place iterative radix-2 FFT. inverse = true includes the 1/N scale. */
void fft (std::vector<Complex>& x, bool inverse)
{
    const auto n = x.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        auto bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap (x[i], x[j]);
    }
    for (size_t length = 2; length <= n; length <<= 1)
    {
        const auto angle = 2.0 * pi / (double) length * (inverse ? 1.0 : -1.0);
        const Complex step (std::cos (angle), std::sin (angle));
        for (size_t i = 0; i < n; i += length)
        {
            Complex w (1.0, 0.0);
            for (size_t k = 0; k < length / 2; ++k)
            {
                const auto u = x[i + k], v = x[i + k + length / 2] * w;
                x[i + k] = u + v;
                x[i + k + length / 2] = u - v;
                w *= step;
            }
        }
    }
    if (inverse)
        for (auto& v : x)
            v /= (double) n;
}

double highPassMagnitude (double f, double f0, double q)
{
    const auto r = f / f0;
    return r * r / std::sqrt ((1.0 - r * r) * (1.0 - r * r) + (r / q) * (r / q));
}

double peakMagnitude (double f, double f0, double q, double db)
{
    // Analog RBJ peaking prototype.
    const auto a = std::pow (10.0, db / 40.0);
    const Complex s (0.0, f / f0);
    return std::abs ((s * s + s * (a / q) + 1.0) / (s * s + s / (a * q) + 1.0));
}

double butterworthLowPass (double f, double fc, int order)
{
    return 1.0 / std::sqrt (1.0 + std::pow (f / fc, 2.0 * order));
}

/** Deterministic irregular ripple (dB) in log frequency: a few incommensurate sinusoids,
    windowed to the break-up region. Real cones show peaks and notches about 1/4-1/2 octave
    apart there. */
struct Breakup
{
    std::array<double, 5> cyclesPerOctave {}, phase {}, weight {};
    double lowHz = 1500.0, highHz = 6000.0, depthDb = 3.0;

    Breakup (const CabinetDesign& d) : lowHz (d.breakupLowHz), highHz (d.breakupHighHz), depthDb (d.breakupDb)
    {
        uint32_t state = d.seed * 747796405u + 2891336453u;
        const auto next = [&state]
        {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            return (double) state / 4294967295.0;
        };
        double total = 0.0;
        for (size_t i = 0; i < cyclesPerOctave.size(); ++i)
        {
            cyclesPerOctave[i] = 2.5 + 3.5 * next();
            phase[i] = 2.0 * pi * next();
            weight[i] = 0.5 + next();
            total += weight[i];
        }
        for (auto& w : weight)
            w /= total;
    }

    double db (double f) const
    {
        if (f <= lowHz * 0.7 || f >= highHz * 1.4)
            return 0.0;
        const auto octave = std::log2 (f / 1000.0);
        // Raised-cosine window over log frequency, a little wider than the region.
        const auto lo = std::log2 (lowHz * 0.7), hi = std::log2 (highHz * 1.4), x = std::log2 (f);
        const auto window = 0.5 - 0.5 * std::cos (2.0 * pi * (x - lo) / (hi - lo));
        double sum = 0.0;
        for (size_t i = 0; i < weight.size(); ++i)
            sum += weight[i] * std::sin (2.0 * pi * cyclesPerOctave[i] * octave + phase[i]);
        return depthDb * 2.0 * window * sum;
    }
};

/** Minimum-phase impulse response for a magnitude response sampled on an n-point FFT grid
    (homomorphic method: fold the real cepstrum). */
std::vector<double> minimumPhase (const std::vector<double>& magnitude)
{
    const auto n = magnitude.size();
    std::vector<Complex> x (n);
    for (size_t k = 0; k < n; ++k)
        x[k] = std::log (std::max (magnitude[k], 1.0e-5));
    fft (x, true);
    for (size_t k = 1; k < n / 2; ++k)
    {
        x[k] *= 2.0;
        x[n - k] = 0.0;
    }
    x[0] = x[0].real();
    x[n / 2] = x[n / 2].real();
    fft (x, false);
    for (auto& v : x)
        v = std::exp (v);
    fft (x, true);
    std::vector<double> h (n);
    for (size_t k = 0; k < n; ++k)
        h[k] = x[k].real();
    return h;
}
} // namespace

std::vector<float> designBuiltInCabinet (int model, double rate)
{
    const auto& d = cabinetDesigns[(size_t) std::clamp (model, 0, kNumBuiltInCabinets - 1)];
    const Breakup breakup (d);
    constexpr size_t n = 16384;

    // The two mics: a dynamic on the cap edge (proximity lift, presence peak) and a ribbon
    // off-axis (darker, smoother top, fuller lows).
    std::vector<double> dynamicMic (n), ribbonMic (n);
    for (size_t k = 0; k <= n / 2; ++k)
    {
        const auto f = std::max (1.0, (double) k * rate / (double) n);
        auto cab = highPassMagnitude (f, d.resonanceHz, d.resonanceQ) * highPassMagnitude (f, d.lowCutHz, 0.6);
        for (int p = 0; p < d.numPeaks; ++p)
            cab *= peakMagnitude (f, d.peaks[(size_t) p].hz, d.peaks[(size_t) p].q, d.peaks[(size_t) p].db);
        cab *= butterworthLowPass (f, d.rollOffHz, d.rollOffOrder) * butterworthLowPass (f, 11000.0, 2);
        cab *= std::pow (10.0, breakup.db (f) / 20.0);

        const auto dynamic = cab * peakMagnitude (f, 180.0, 0.7, 1.5) * peakMagnitude (f, 5500.0, 1.8, 3.0);
        const auto ribbon = cab * peakMagnitude (f, 160.0, 0.6, 2.5) * butterworthLowPass (f, 3500.0, 1);
        dynamicMic[k] = dynamic;
        ribbonMic[k] = ribbon;
        if (k > 0 && k < n / 2)
        {
            dynamicMic[n - k] = dynamic;
            ribbonMic[n - k] = ribbon;
        }
    }
    const auto a = minimumPhase (dynamicMic);
    const auto b = minimumPhase (ribbonMic);

    // About 21 ms: long enough for the resonance, short enough for direct convolution.
    const auto taps = (size_t) std::clamp ((int) std::lround (1024.0 * rate / 48000.0), 128, CabIrLibrary::kMaxTaps);
    const auto offset = (size_t) std::lround (d.micOffsetMs * 0.001 * rate);
    std::vector<float> ir (taps, 0.0f);
    for (size_t i = 0; i < taps; ++i)
    {
        auto v = (1.0 - d.ribbonShare) * a[i];
        if (i >= offset)
            v += d.ribbonShare * b[i - offset];
        ir[i] = (float) v;
    }
    const auto fade = taps / 3;
    for (size_t i = 0; i < fade; ++i)
        ir[taps - 1 - i] *= (float) (0.5 - 0.5 * std::cos (pi * (double) i / (double) fade));
    return ir;
}

//==============================================================================
namespace
{
// A missing user IR plays the AK UK 4x12 Vintage (the designed 2x12 if that is missing).
constexpr int kFallbackCabinet = kFirstAkCabinet + 4, kDesignedFallbackCabinet = 1;
}

CabSim::CabSim() = default;
CabSim::~CabSim() = default;

void CabSim::prepare (double rate, int block)
{
    sampleRate = rate;
    maxBlock = std::max (1, block);
    CabIrLibrary::instance().prepareBuiltIns (rate);
    const auto size = (size_t) (CabIrLibrary::kMaxTaps - 1 + kMaxAlign) + (size_t) std::max (4096, 4 * maxBlock);
    for (auto& channel : history)
        channel.assign (size, 0.0f);
    for (auto& channel : scratch)
        channel.assign ((size_t) maxBlock, 0.0f);
    mixScratch.assign ((size_t) maxBlock * 2, 0.0f);
    fadeLength = std::max (1, (int) (rate * 0.012));
    // The owner applies the real settings right after prepare (FxSlot::setTargets).
    voices = {};
    active = 0;
    lowCutHz = highCutHz = -1.0f;
    setParameters (kFallbackCabinet, 0, 20.0f, 20000.0f, true);
    reset();
}

void CabSim::reset() noexcept
{
    for (auto& channel : history)
        std::fill (channel.begin(), channel.end(), 0.0f);
    writePos = (size_t) (CabIrLibrary::kMaxTaps - 1 + kMaxAlign);
    lowCut.reset();
    highCut.reset();
    fadeRemaining = 0;
    identicalRun = 0;
    dualMono = false;
}

CabSim::Resolved CabSim::resolve (int cabinet, uint32_t irId) const noexcept
{
    cabinet = std::clamp (cabinet, 0, kNumCabinetChoices - 1);
    const auto& library = CabIrLibrary::instance();
    Resolved r { cabinet, nullptr, false };
    if (cabinet == kUserIrCabinet)
        r.ir = library.find (irId, sampleRate);
    else if (cabinet < kNumBuiltInCabinets || isAkCabinet (cabinet))
        r.ir = library.builtIn (cabinet, sampleRate);   // designed or embedded AK-SPKRS
    if (r.ir == nullptr)
    {
        // A missing user IR (or an AK IR that failed to decode): the AK US 2x12, else the
        // designed 2x12.
        r.missing = cabinet == kUserIrCabinet;
        r.model = kFallbackCabinet;
        r.ir = library.builtIn (kFallbackCabinet, sampleRate);
        if (r.ir == nullptr)
        {
            r.model = kDesignedFallbackCabinet;
            r.ir = library.builtIn (kDesignedFallbackCabinet, sampleRate);
        }
    }
    return r;
}

void CabSim::setParameters (int cabinet, uint32_t irId, float newLowCut, float newHighCut, bool immediate,
                            int rightCabinet, float stereo) noexcept
{
    const auto left = resolve (cabinet, irId);
    fallback = left.missing;
    stereo = std::isfinite (stereo) ? std::clamp (stereo, 0.0f, 1.0f) : 0.0f;
    Voice wanted { left.model, left.ir, nullptr, 0.0f, 1.0f };
    if (stereo > 0.001f && rightCabinet >= 0)
    {
        const auto right = resolve (rightCabinet, irId);
        if (right.ir != left.ir)
        {
            wanted.rightIr = right.ir;
            wanted.stereo = stereo;
            // Two measured cabinets (or mics) differ in polarity and arrival time: like an
            // engineer phase-aligning two mics, delay the right one by up to kMaxAlign
            // samples (never the left: no latency) and flip it, whichever correlates best,
            // so the pair sums in mono instead of comb-filtering.
            const auto& l = left.ir->taps;
            const auto& r = right.ir->taps;
            double best = 0.0;
            for (int lag = 0; lag <= kMaxAlign; ++lag)
            {
                double dot = 0.0;
                for (size_t k = (size_t) lag; k < l.size() && k - (size_t) lag < r.size(); ++k)
                    dot += (double) l[k] * r[k - (size_t) lag];
                if (std::abs (dot) > std::abs (best))
                {
                    best = dot;
                    wanted.rightDelay = lag;
                }
            }
            wanted.rightPolarity = best < 0.0 ? -1.0f : 1.0f;
        }
    }

    auto& current = voices[(size_t) active];
    if (current.model != wanted.model || current.ir != wanted.ir || current.rightIr != wanted.rightIr || current.rightPolarity != wanted.rightPolarity
        || current.rightDelay != wanted.rightDelay
        || std::abs (current.stereo - wanted.stereo) > 1.0e-4f)
    {
        auto& next = immediate ? current : voices[(size_t) (1 - active)];
        const bool first = current.model < 0;
        next = wanted;
        if (! immediate)
        {
            active = 1 - active;
            fadeRemaining = first ? 0 : fadeLength;
        }
    }

    // The ends of the ranges (20 Hz, 20 kHz) switch the filters off.
    newLowCut = std::clamp (newLowCut, 10.0f, 1000.0f);
    newHighCut = std::clamp (newHighCut, 1000.0f, 20000.0f);
    if (std::abs (newLowCut - lowCutHz) > 0.01f)
    {
        lowCutHz = newLowCut;
        if (lowCutHz <= 20.5f)
            lowCut.identity();
        else
            lowCut.highPass (sampleRate, lowCutHz, 0.707);
    }
    if (std::abs (newHighCut - highCutHz) > 0.01f)
    {
        highCutHz = newHighCut;
        if (highCutHz >= 19990.0f || highCutHz >= (float) sampleRate * 0.45f)
            highCut.identity();
        else
            highCut.lowPass (sampleRate, highCutHz, 0.707);
    }
}

namespace
{
/** Direct convolution: no block delay. `input` has CabIrLibrary::kMaxTaps - 1 past samples. */
void convolve (const CabIr* ir, const float* input, float* y, int samples) noexcept
{
    if (ir == nullptr)
    {
        std::copy_n (input, samples, y);
        return;
    }
    std::fill (y, y + samples, 0.0f);
    const auto& taps = ir->taps;
    for (size_t k = 0; k < taps.size(); ++k)
        juce::FloatVectorOperations::addWithMultiply (y, input - k, taps[k], samples);
}
} // namespace

void CabSim::render (Voice& voice, float* const* out, int channels, int samples) noexcept
{
    const auto* inLeft = history[0].data() + writePos;
    convolve (voice.ir, inLeft, out[0], samples);
    if (channels < 2)
        return;
    const auto* inRight = history[1].data() + writePos;
    const bool dual = voice.rightIr != nullptr && voice.stereo > 0.0f;
    if (! dual)
    {
        if (dualMono)
            std::copy_n (out[0], samples, out[1]);
        else
            convolve (voice.ir, inRight, out[1], samples);
        return;
    }

    // Mid/side dual cabinet: the difference D = B - A between the second cabinet (B,
    // phase-aligned) and the main one (A) goes to the sides only: L = A + kD, R = A - kD with
    // k = Stereo / 2. The mono sum is exactly the main cabinet (no comb filtering), and
    // the width is the tonal difference of the two cabinets or mics.
    const auto k = 0.5f * voice.stereo;
    const auto difference = [&] (const float* input, const float* main, float* d)
    {
        convolve (voice.rightIr, input - voice.rightDelay, d, samples);
        for (int i = 0; i < samples; ++i)
            d[i] = k * (voice.rightPolarity * d[i] - main[i]);
    };
    auto* d = mixScratch.data();
    difference (inLeft, out[0], d);
    if (dualMono)
    {
        for (int i = 0; i < samples; ++i)
        {
            out[1][i] = out[0][i] - d[i];
            out[0][i] += d[i];
        }
        return;
    }
    auto* dRight = mixScratch.data() + maxBlock;
    convolve (voice.ir, inRight, out[1], samples);
    difference (inRight, out[1], dRight);
    for (int i = 0; i < samples; ++i)
    {
        out[0][i] += d[i];
        out[1][i] -= dRight[i];
    }
}
void CabSim::process (float* const* data, int channels, int samples) noexcept
{
    channels = std::min (channels, 2);
    if (channels <= 0 || samples <= 0 || samples > maxBlock || history[0].empty())
        return;

    constexpr auto keep = (size_t) (CabIrLibrary::kMaxTaps - 1 + kMaxAlign);
    if (writePos + (size_t) samples > history[0].size())
    {
        for (auto& channel : history)
            std::memmove (channel.data(), channel.data() + writePos - keep, keep * sizeof (float));
        writePos = keep;
    }
    for (int c = 0; c < channels; ++c)
        std::copy_n (data[c], samples, history[(size_t) c].data() + writePos);
    // Identical channels (a mono amp feeding both) for the whole FIR length: convolve once.
    if (channels == 2 && std::equal (data[0], data[0] + samples, data[1]))
        identicalRun = std::min (identicalRun + samples, CabIrLibrary::kMaxTaps + kMaxAlign);
    else
        identicalRun = 0;
    dualMono = identicalRun >= CabIrLibrary::kMaxTaps + kMaxAlign;

    render (voices[(size_t) active], data, channels, samples);
    if (fadeRemaining > 0)
    {
        float* old[2] { scratch[0].data(), scratch[1].data() };
        render (voices[(size_t) (1 - active)], old, channels, samples);
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < samples; ++i)
            {
                const auto t = std::min (1.0f, (float) (fadeLength - fadeRemaining + i + 1) / (float) fadeLength);
                data[c][i] = old[c][i] + t * (data[c][i] - old[c][i]);
            }
        fadeRemaining = std::max (0, fadeRemaining - samples);
    }
    writePos += (size_t) samples;

    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < samples; ++i)
            data[c][i] = highCut.process (lowCut.process (data[c][i], c), c);
}
} // namespace lm
