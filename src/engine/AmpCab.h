#pragma once

#include <array>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string_view>
#include <vector>

namespace lm
{
struct CabIr;

/** Transposed direct form II biquad (RBJ cookbook designs), two channels of state.
    Coefficient design does no allocation, so it may run on the audio thread. */
struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    std::array<std::array<double, 2>, 2> z {};

    void reset() noexcept { z = {}; }
    void identity() noexcept { b0 = 1.0; b1 = b2 = a1 = a2 = 0.0; }
    void lowPass (double rate, double hz, double q) noexcept;
    void highPass (double rate, double hz, double q) noexcept;
    void peak (double rate, double hz, double q, double db) noexcept;
    void lowShelf (double rate, double hz, double db) noexcept;
    void highShelf (double rate, double hz, double db) noexcept;
    double magnitude (double rate, double hz) const noexcept;

    float process (float x, int channel) noexcept
    {
        auto& s = z[(size_t) channel];
        const auto in = (double) x;
        const auto y = b0 * in + s[0];
        s[0] = b1 * in - a1 * y + s[1];
        s[1] = b2 * in - a2 * y;
        return (float) y;
    }

private:
    void set (double nb0, double nb1, double nb2, double na0, double na1, double na2) noexcept;
};

inline constexpr const char* kAmpVoicingNames[] { "Clean", "Crunch", "Lead", "Modern high gain", "Bass", "NAM model" };
inline constexpr int kNumAmpVoicings = (int) std::size (kAmpVoicingNames);
/** The voicing that plays a Neural Amp Modeler file (AmpParam::Model) instead of the
    native amp; a missing model falls back to the Clean voicing. */
inline constexpr int kNamVoicing = 5;
inline constexpr int kNumNativeVoicings = kNamVoicing;
/** The amp input gate's default amount (AmpParam::Gate, 0 = off .. 10). */
inline constexpr float kAmpGateDefault = 5.0f;

/** A guitar amp is a mono device: the amp runs once on the mono sum of its input and
    writes the result to every channel (width comes after the cabinet).

    Native voicings: input coupling, an input leveller (a slow peak-hold detector that
    trims a quiet or hot guitar towards the level the voicing was designed for, by up to
    +12/-6 dB, more for clean voicings), a gain-dependent bright cap and pre-gain, then at
    2x (polyphase IIR oversampler): one to three ADAA triode stages (biased sigmoid with
    grid-conduction bias shift, coupling high-pass, cathode-bypass low shelf and Miller
    low-pass per stage), a passive Fender/Marshall treble-middle-bass tone stack (nodal
    circuit model), a push-pull power stage (negative-feedback resonance/presence shaping,
    rail sag that lowers the clipping point, slight half imbalance), then the output
    transformer / speaker-impedance interaction (low bump and rising top).

    The NAM voicing runs a Neural Amp Modeler file (NamLibrary) at the device rate after
    the same leveller, levelled by the model's loudness metadata; Gain trims its input
    (+-12 dB), Bass/Mid/Treble are a post EQ. A missing model plays the Clean voicing. */
class AmpSim
{
public:
    AmpSim();
    ~AmpSim();

    /** Message thread (allocates the oversampler and NAM state buffers). */
    void prepare (double sampleRate, int maxBlock);
    void reset() noexcept;
    /** Audio thread safe. Knobs are 0..10, master in dB. `model` is the NAM model id
        (AmpParam::Model), used by kNamVoicing. */
    void setParameters (int voicing, float gain, float bass, float mid, float treble, float masterDb,
                        bool immediate = false, uint32_t model = 0) noexcept;
    /** Input gate amount 0..10 (0 = off). The gate is a downward expander whose threshold sits
        2 + amount dB over the input's measured noise floor (hum and hiss), so a ringing note
        is never cut while it is above that floor; it holds 250 ms and releases over 350 ms.
        Audio thread safe. */
    void setGate (float amount) noexcept;
    /** `key`: optional per-sample level of the guitar (the chain's own input, before the volume
        pedal and any compressor) that keys the input gate; null keys it on the amp's input. */
    void process (float* const* data, int channels, int samples, const float* key = nullptr) noexcept;
    /** Group delay of the oversampler at low frequencies, in samples at the device rate. */
    float latencySamples() const noexcept;
    /** True when the NAM voicing is selected but its model is not loaded (plays Clean). */
    bool usingFallback() const noexcept;
    /** The leveller's current input trim in dB (tests and metering). */
    float levellerDb() const noexcept;
    /** The input gate's measured noise floor (RMS dBFS of its key) and current gain (dB). */
    float gateFloorDb() const noexcept;
    float gateGainDb() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

/** Cabinet choices, stored by index in projects and presets, so existing indices never
    move: the six designed cabinets, "User IR" (6), then the bundled Adventure Kid AK-SPKRS
    measured cabinets (CC BY 4.0, see ThirdPartyNotices) appended after it. */
inline constexpr const char* kCabinetNames[] {
    "1x12 open back", "2x12 open back", "4x12 closed (modern)", "4x12 closed (vintage)",
    "1x10 small combo", "4x10 bass", "User IR",
    "AK US 2x12 Vintage open", "AK US 4x12 80s", "AK US 4x12 Modern", "AK US 4x12 Modern warm",
    "AK UK 4x12 Vintage", "AK UK 4x12 80s", "AK UK 4x12 Modern", "AK Lo-fi radio" };
inline constexpr int kNumCabinetChoices = (int) std::size (kCabinetNames);
inline constexpr int kUserIrCabinet = 6;
/** The designed (procedural) cabinets, 0 .. kNumBuiltInCabinets - 1. */
inline constexpr int kNumBuiltInCabinets = kUserIrCabinet;
inline constexpr int kFirstAkCabinet = kUserIrCabinet + 1;
inline constexpr int kNumAkCabinets = kNumCabinetChoices - kFirstAkCabinet;
/** Embedded IR file (assets/ir/ak-spkrs) of each AK cabinet, in kCabinetNames order. */
inline constexpr const char* kAkCabinetFiles[] {
    "AK-SPKRS_VinUs_002.wav", "AK-SPKRS_80sUs_002.wav", "AK-SPKRS_ModUs_003.wav", "AK-SPKRS_ModUs_002.wav",
    "AK-SPKRS_VinUk_002.wav", "AK-SPKRS_80sUk_002.wav", "AK-SPKRS_ModUk_002.wav", "AK-SPKRS_Radio_001.wav" };
static_assert ((int) std::size (kAkCabinetFiles) == kNumAkCabinets);
static_assert (std::string_view (kCabinetNames[kUserIrCabinet]) == "User IR");
constexpr bool isAkCabinet (int cabinet) noexcept { return cabinet >= kFirstAkCabinet && cabinet < kNumCabinetChoices; }

/** Designs built-in cabinet `model` at `rate`: a minimum-phase FIR (about 21 ms) from a
    measured-style speaker magnitude curve (resonance bump, box low cut, cone peaks and
    dips, irregular cone break-up, steep roll-off), miked with a blend of a dynamic on the
    cap edge and an off-axis ribbon. Message thread only (allocates, runs FFTs). */
std::vector<float> designBuiltInCabinet (int model, double rate);

/** Zero-latency speaker cabinet. Every cabinet is a direct-form FIR (<= CabIrLibrary::kMaxTaps
    taps): the designed ones and the embedded AK-SPKRS ones are prepared per rate by
    CabIrLibrary::prepareBuiltIns, a "User IR" is a file the library loaded and resampled
    off the audio thread. Changing cabinet crossfades. */
class CabSim
{
public:
    /** The most the right cabinet is delayed to phase-align it with the left. */
    static constexpr int kMaxAlign = 48;

    CabSim();
    ~CabSim();

    void prepare (double sampleRate, int maxBlock);
    void reset() noexcept;
    /** Audio thread safe: a user or AK IR is looked up lock-free; a missing user IR falls
        back to the AK US 2x12 Vintage open. Stereo (0..1) blends the right channel from
        `cabinet` to `rightCabinet` (a second cabinet or mic panned right; the left stays
        on `cabinet`): 0 is the mono cabinet on both sides. The convolution stays mono-
        compatible (both IRs start at once, no added delay). */
    void setParameters (int cabinet, uint32_t irId, float lowCutHz, float highCutHz, bool immediate = false,
                        int rightCabinet = -1, float stereo = 0.0f) noexcept;
    void process (float* const* data, int channels, int samples) noexcept;
    /** True when a requested user IR is not loaded (the UI shows it as missing). */
    bool usingFallback() const noexcept { return fallback; }

private:
    struct Voice
    {
        int model = -1;
        const CabIr* ir = nullptr;
        const CabIr* rightIr = nullptr;
        float stereo = 0.0f;
        float rightPolarity = 1.0f;
        int rightDelay = 0;
    };
    struct Resolved
    {
        int model;
        const CabIr* ir;
        bool missing;
    };

    Resolved resolve (int cabinet, uint32_t irId) const noexcept;
    void render (Voice&, float* const* out, int channels, int samples) noexcept;

    double sampleRate = 48000.0;
    int maxBlock = 0;
    std::array<Voice, 2> voices {};
    int active = 0;
    int fadeLength = 1, fadeRemaining = 0;
    Biquad lowCut, highCut;
    float lowCutHz = -1.0f, highCutHz = -1.0f;
    bool fallback = false;

    std::array<std::vector<float>, 2> history;   // input history for the FIR path
    size_t writePos = 0;
    std::array<std::vector<float>, 2> scratch;
    std::vector<float> mixScratch;
    int identicalRun = 0;
    bool dualMono = false;
};
} // namespace lm
