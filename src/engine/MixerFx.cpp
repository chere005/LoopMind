#include "MixerFx.h"
#include "AmpCab.h"
#include "CabIrLibrary.h"
#include "NamModel.h"
#include "Vocoder.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>

namespace lm
{
namespace
{
static_assert (std::atomic<float>::is_always_lock_free);
static_assert (std::atomic<uint8_t>::is_always_lock_free);

constexpr size_t kNumFxTypes = (size_t) FxType::Count;
constexpr float tau = 2.0f * std::numbers::pi_v<float>;

constexpr const char* kPhaserStageNamesArray[] { "4 stages", "6 stages" };
constexpr const char* const* kPhaserStageNames = kPhaserStageNamesArray;
constexpr const char* kTremoloSyncNamesArray[] { "Free", "1/2", "1/4", "1/8", "1/8T", "1/16" };
constexpr const char* const* kTremoloSyncNames = kTremoloSyncNamesArray;
constexpr const char* kTremoloStereoNamesArray[] { "Mono", "Stereo" };
constexpr const char* const* kTremoloStereoNames = kTremoloStereoNamesArray;
constexpr const char* kAutoFunkFilterNamesArray[] { "Band up", "Band down", "Low-pass up", "Low-pass down" };
constexpr const char* const* kAutoFunkFilterNames = kAutoFunkFilterNamesArray;
constexpr const char* kWhammyModeNamesArray[] { "+1 oct", "+2 oct", "-1 oct", "-2 oct", "+5th", "+4th", "-5th",
                                                "Detune", "Dive bomb" };
constexpr const char* const* kWhammyModeNames = kWhammyModeNamesArray;
constexpr std::array<float, 9> kWhammySemitones { 12.0f, 24.0f, -12.0f, -24.0f, 7.0f, 5.0f, -7.0f, 0.15f, -36.0f };
constexpr int kWhammyDetuneMode = 7;
// Whammy granular shifter geometry (seconds)
constexpr double kWhammySearch = 0.006;      // +-: covers one period of the low E string
constexpr double kWhammyMaxSwing = 0.015;    // delay travel of one grain
constexpr double kWhammyMaxGrain = 0.030;
constexpr int kWhammyWindow = 128;           // samples compared when aligning a new grain

constexpr std::array<FxTypeInfo, kNumFxTypes> effects {{
    { "gain", "Gain", {{ { "Gain", "dB", -36.0f, 18.0f, 0.0f, 0.1f } }}, 1, 1.0f },
    { "highPass", "High-pass", {{ { "Cutoff", "Hz", 20.0f, 1200.0f, 80.0f, 1.0f } }}, 1, 1.0f },
    { "drive", "Drive", {{
        { "Drive", "dB", 0.0f, 36.0f, 12.0f, 0.1f },
        { "Tone", "Hz", 800.0f, 16000.0f, 5000.0f, 10.0f },
        { "Level", "dB", -24.0f, 12.0f, -3.0f, 0.1f } }}, 3, 1.0f },
    { "chorus", "Chorus", {{
        { "Rate", "Hz", 0.05f, 5.0f, 0.8f, 0.01f },
        { "Depth", "ms", 0.0f, 12.0f, 4.0f, 0.1f },
        { "Feedback", "", 0.0f, 0.65f, 0.15f, 0.01f } }}, 3, 0.35f },
    { "delay", "Delay", {{
        { "Time", "ms", 10.0f, 2000.0f, 330.0f, 1.0f },
        { "Feedback", "", 0.0f, 0.92f, 0.35f, 0.01f },
        { "Damping", "Hz", 300.0f, 18000.0f, 5000.0f, 10.0f } }}, 3, 0.25f },
    { "reverb", "Reverb", {{
        { "Size", "", 0.0f, 1.0f, 0.45f, 0.01f },
        { "Damping", "", 0.0f, 1.0f, 0.45f, 0.01f },
        { "Width", "", 0.0f, 1.0f, 1.0f, 0.01f } }}, 3, 0.20f },
    { "wah", "Wah", {{
        { "Position", "", 0.0f, 1.0f, 0.35f, 0.005f },
        { "Resonance", "Q", 0.7f, 4.0f, 1.8f, 0.05f } }}, 2, 0.85f },
    { "amp", "Amp", {{
        { "Voicing", "", 0.0f, (float) (kNumAmpVoicings - 1), 1.0f, 1.0f, kAmpVoicingNames, kNumAmpVoicings },
        { "Gain", "", 0.0f, 10.0f, 5.0f, 0.1f },
        { "Bass", "", 0.0f, 10.0f, 5.0f, 0.1f },
        { "Mid", "", 0.0f, 10.0f, 5.0f, 0.1f },
        { "Treble", "", 0.0f, 10.0f, 5.0f, 0.1f },
        { "Master", "dB", -30.0f, 12.0f, 0.0f, 0.1f },
        { "Model", "", 0.0f, 16777215.0f, 0.0f, 1.0f, nullptr, 0, true },
        { "Gate", "", 0.0f, 10.0f, kAmpGateDefault, 0.1f, nullptr, 0, false, true } }}, 8, 1.0f },
    { "cab", "Cab", {{
        { "Cabinet", "", 0.0f, (float) (kNumCabinetChoices - 1), 2.0f, 1.0f, kCabinetNames, kNumCabinetChoices },
        { "Low cut", "Hz", 20.0f, 400.0f, 60.0f, 1.0f },
        { "High cut", "Hz", 2000.0f, 20000.0f, 12000.0f, 10.0f },
        { "User IR", "", 0.0f, 16777215.0f, 0.0f, 1.0f, nullptr, 0, true },
        { "Right cab", "", 0.0f, (float) (kNumCabinetChoices - 1), (float) kFirstAkCabinet, 1.0f, kCabinetNames, kNumCabinetChoices },
        { "Stereo", "", 0.0f, 1.0f, 0.0f, 0.01f } }}, 6, 1.0f },
    { "comp", "Compressor", {{
        { "Threshold", "dB", -50.0f, 0.0f, -20.0f, 0.5f },
        { "Ratio", ":1", 1.0f, 20.0f, 4.0f, 0.1f },
        { "Attack", "ms", 0.1f, 100.0f, 10.0f, 0.1f },
        { "Release", "ms", 10.0f, 1000.0f, 150.0f, 1.0f },
        { "Makeup", "dB", -12.0f, 24.0f, 0.0f, 0.1f } }}, 5, 1.0f },
    { "eq", "EQ", {{
        { "Low", "dB", -15.0f, 15.0f, 0.0f, 0.1f },
        { "Mid freq", "Hz", 150.0f, 6000.0f, 800.0f, 10.0f },
        { "Mid", "dB", -15.0f, 15.0f, 0.0f, 0.1f },
        { "High", "dB", -15.0f, 15.0f, 0.0f, 0.1f },
        { "Low cut", "Hz", 20.0f, 500.0f, 20.0f, 1.0f },
        { "High cut", "Hz", 2000.0f, 20000.0f, 20000.0f, 10.0f } }}, 6, 1.0f },
    { "room", "Room", {{
        { "Size", "", 0.0f, 1.0f, 0.4f, 0.01f },
        { "Width", "", 0.0f, 1.0f, 0.8f, 0.01f },
        { "Tone", "Hz", 1000.0f, 12000.0f, 5000.0f, 10.0f } }}, 3, 0.25f },
    { "phaser", "Phaser", {{
        { "Rate", "Hz", 0.05f, 5.0f, 0.5f, 0.01f },
        { "Depth", "", 0.0f, 1.0f, 0.7f, 0.01f },
        { "Feedback", "", 0.0f, 0.85f, 0.3f, 0.01f },
        { "Stages", "", 0.0f, 1.0f, 0.0f, 1.0f, kPhaserStageNames, 2 },
        { "Stereo", "", 0.0f, 1.0f, 0.5f, 0.01f } }}, 5, 0.5f },
    { "tremolo", "Tremolo", {{
        { "Rate", "Hz", 0.5f, 15.0f, 5.0f, 0.01f },
        { "Depth", "", 0.0f, 1.0f, 0.5f, 0.01f },
        { "Shape", "", 0.0f, 1.0f, 0.0f, 0.01f },
        { "Sync", "", 0.0f, 5.0f, 0.0f, 1.0f, kTremoloSyncNames, 6 },
        { "Stereo", "", 0.0f, 1.0f, 0.0f, 1.0f, kTremoloStereoNames, 2 } }}, 5, 1.0f },
    { "autoFunk", "Auto-Funk", {{
        { "Filter", "", 0.0f, 3.0f, 0.0f, 1.0f, kAutoFunkFilterNames, 4 },
        { "Sensitivity", "dB", 0.0f, 40.0f, 20.0f, 0.5f },
        { "Attack", "ms", 0.5f, 50.0f, 4.0f, 0.1f },
        { "Release", "ms", 20.0f, 800.0f, 150.0f, 1.0f },
        { "Low", "Hz", 100.0f, 1500.0f, 300.0f, 1.0f },
        { "High", "Hz", 600.0f, 6000.0f, 2500.0f, 10.0f },
        { "Resonance", "Q", 0.7f, 12.0f, 4.0f, 0.1f } }}, 7, 1.0f },
    { "whammy", "Whammy", {{
        { "Mode", "", 0.0f, 8.0f, 0.0f, 1.0f, kWhammyModeNames, 9 },
        { "Pedal", "", 0.0f, 1.0f, 0.0f, 0.005f },
        { "Smoothing", "ms", 1.0f, 200.0f, 30.0f, 1.0f },
        { "Mix", "%", 0.0f, 100.0f, 100.0f, 1.0f } }}, 4, 1.0f },
    { "vocoder", "Vocoder", {{
        { "Key", "", 0.0f, 11.0f, 0.0f, 1.0f, kVocoderKeyNames, 12 },
        { "Chord", "", 0.0f, (float) (kNumVocoderChords - 1), 4.0f, 1.0f, kVocoderChordNames, kNumVocoderChords },
        { "Octave", "", 1.0f, 5.0f, 3.0f, 1.0f },
        { "Sound", "", 0.0f, 2.0f, 0.0f, 1.0f, kVocoderSoundNames, 3 },
        { "Formant", "st", -12.0f, 12.0f, 0.0f, 0.1f },
        { "Consonants", "", 0.0f, 1.0f, 0.5f, 0.01f },
        { "Release", "ms", 5.0f, 500.0f, 40.0f, 1.0f },
        { "Keyboard", "", 0.0f, 1.0f, 1.0f, 1.0f, kVocoderKeysNames, 2 } }}, 8, 1.0f },
}};

// Tremolo sync: LFO cycles per quarter note for each choice (0 = free rate).
constexpr std::array<float, 6> kTremoloCyclesPerQuarter { 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, 4.0f };

// Early reflections of the Room effect (ms at Size 1, gain). Left and right differ for width.
struct Reflection { float ms, gain; };
constexpr std::array<Reflection, 8> roomLeft {{ { 3.1f, 0.85f }, { 7.3f, -0.74f }, { 11.9f, 0.64f }, { 17.2f, 0.55f },
                                                { 23.5f, -0.47f }, { 29.8f, 0.40f }, { 37.1f, -0.33f }, { 44.6f, 0.27f } }};
constexpr std::array<Reflection, 8> roomRight {{ { 4.4f, -0.82f }, { 8.9f, 0.72f }, { 13.6f, 0.62f }, { 19.1f, -0.53f },
                                                 { 25.7f, 0.45f }, { 32.2f, -0.38f }, { 39.9f, 0.31f }, { 47.3f, 0.26f } }};
constexpr float kRoomMaxMs = 60.0f;
constexpr float kDrive1LevelDb = -14.6f;   // Drive 1 / Drive 2 alone at unity loudness vs bypass (DriveLevels)
constexpr float kDrive2LevelDb = -15.2f;

float bounded (float value, float minimum, float maximum, float fallback) noexcept
{
    return std::isfinite (value) ? std::clamp (value, minimum, maximum) : fallback;
}

float lowPassCoefficient (float hz, double sampleRate) noexcept
{
    return 1.0f - std::exp (-tau * std::min (0.48f, hz / (float) sampleRate));
}

class DelayLine
{
public:
    void prepare (double sampleRate, float seconds)
    {
        samples.assign ((size_t) std::ceil (sampleRate * seconds) + 2, 0.0f);
        reset();
    }

    void reset() noexcept
    {
        write = 0;
        history = 0;
    }

    float read (float delaySamples) const noexcept
    {
        const auto integral = (size_t) delaySamples;
        if (integral > history)
            return 0.0f;
        const auto fraction = delaySamples - (float) integral;
        const auto newest = write >= integral ? write - integral : write + samples.size() - integral;
        const auto oldest = newest == 0 ? samples.size() - 1 : newest - 1;
        return std::lerp (samples[newest], integral < history ? samples[oldest] : 0.0f, fraction);
    }

    void push (float sample) noexcept
    {
        samples[write] = sample;
        if (++write == samples.size())
            write = 0;
        if (history < samples.size() - 1)
            ++history;
    }

private:
    std::vector<float> samples;
    size_t write = 0, history = 0;
};

struct FxSlot
{
    explicit FxSlot (const FxSlotConfig& config) : type (config.type), ambience (fxIsAmbience (config.type))
    {
        update (config);
        if (type == FxType::Reverb)
            reverb = std::make_unique<juce::Reverb>();
        if (type == FxType::Amp)
            amp = std::make_unique<AmpSim>();
        if (type == FxType::Cab)
            cab = std::make_unique<CabSim>();
        if (type == FxType::Vocoder)
            vocoder = std::make_unique<Vocoder>();
    }

    FxSlotConfig read() const noexcept
    {
        FxSlotConfig config;
        config.type = type;
        config.bypassed = bypassed.load (std::memory_order_relaxed) != 0;
        config.mix = wet.load (std::memory_order_relaxed);
        for (size_t i = 0; i < config.values.size(); ++i)
            config.values[i] = values[i].load (std::memory_order_relaxed);
        return config;
    }

    void update (const FxSlotConfig& config) noexcept
    {
        const auto& info = fxTypeInfo (type);
        bypassed.store ((uint8_t) config.bypassed, std::memory_order_relaxed);
        wet.store (bounded (config.mix, 0.0f, 1.0f, info.initialMix), std::memory_order_relaxed);
        for (int i = 0; i < info.numParameters; ++i)
        {
            const auto& parameter = info.parameters[(size_t) i];
            const auto value = bounded (config.values[(size_t) i], parameter.minimum, parameter.maximum, parameter.initial);
            values[(size_t) i].store (value, std::memory_order_relaxed);
        }
    }

    void prepare (double newRate, int maxBlock)
    {
        sampleRate = newRate;
        if (amp != nullptr)
        {
            // NAM models are read and parsed here, on the message thread.
            NamLibrary::instance().scan();
            amp->prepare (sampleRate, maxBlock);
        }
        if (cab != nullptr)
        {
            // User IRs are read and resampled here, on the message thread.
            CabIrLibrary::instance().prepareRate (sampleRate);
            cab->prepare (sampleRate, maxBlock);
        }
        if (vocoder != nullptr)
            vocoder->prepare (sampleRate);
        clearState();
        hasHistory = false;
        if (type == FxType::Whammy)
        {
            size_t n = 1;
            while ((double) n < sampleRate * (2.0 * kWhammySearch + kWhammyMaxSwing + 0.01) + 4.0 * kWhammyWindow)
                n <<= 1;
            for (auto& buffer : whammyBuffer)
                buffer.assign (n, 0.0f);
            whammyMask = n - 1;
        }
        if (type == FxType::Chorus || type == FxType::Delay)
            for (auto& line : lines)
                line.prepare (sampleRate, type == FxType::Delay ? 2.0f : 0.030f);
        if (type == FxType::Room)
        {
            const auto powerOfTwo = [] (double minimum) { size_t n = 1; while ((double) n < minimum) n <<= 1; return n; };
            roomBuffer.assign (powerOfTwo (sampleRate * kRoomMaxMs / 1000.0 + 2.0), 0.0f);
            roomMask = roomBuffer.size() - 1;
            for (auto& line : diffuseBuffer)
                line.assign (powerOfTwo (sampleRate * 0.008 + 2.0), 0.0f);
            diffuseMask = diffuseBuffer[0].size() - 1;
        }
        hpCoefficient = lowPassCoefficient (type == FxType::Room ? 160.0f : type == FxType::Reverb ? 180.0f : 110.0f, sampleRate);
        reverbLpCoefficient = lowPassCoefficient (6500.0f, sampleRate);
        driveHpCoefficient = lowPassCoefficient (720.0f, sampleRate);

        mix.reset (sampleRate, 0.01);
        send.reset (sampleRate, 0.01);
        quietSamples = 0;
        sleeping = false;
        for (auto& control : controls)
            control.reset (sampleRate, type == FxType::Delay ? 0.025 : 0.01);
        setTargets (true);
        startSilent();

        if (reverb != nullptr)
        {
            // JUCE allocates its comb/all-pass buffers here, before the chain is published.
            reverb->setSampleRate (sampleRate);
            reverb->reset();
        }
    }

    void resetHistory() noexcept
    {
        if (! hasHistory)
            return;
        hasHistory = false;
        clearState();
        for (auto& line : lines)
            line.reset();
        std::fill (roomBuffer.begin(), roomBuffer.end(), 0.0f);
        for (auto& line : diffuseBuffer)
            std::fill (line.begin(), line.end(), 0.0f);
        if (reverb != nullptr)
            reverb->reset();
        if (amp != nullptr)
            amp->reset();
        if (cab != nullptr)
            cab->reset();
        if (vocoder != nullptr)
            vocoder->reset();
    }

    float latency() const noexcept { return amp != nullptr ? amp->latencySamples() : 0.0f; }

    void processWet (float* const* data, int channels, int samples, const float* key = nullptr) noexcept
    {
        hasHistory = true;
        switch (type)
        {
            case FxType::Gain:     return gain (data, channels, samples);
            case FxType::HighPass: return highPass (data, channels, samples);
            case FxType::Drive:    return drive (data, channels, samples);
            case FxType::Chorus:   return chorus (data, channels, samples);
            case FxType::Delay:    return delay (data, channels, samples);
            case FxType::Reverb:   return room (data, channels, samples);
            case FxType::Wah:      return wah (data, channels, samples);
            case FxType::Amp:      return amp->process (data, channels, samples, key);
            case FxType::Cab:      return cab->process (data, channels, samples);
            case FxType::Compressor: return compressor (data, channels, samples);
            case FxType::Eq:       return equaliser (data, channels, samples);
            case FxType::Room:     return earlyReflections (data, channels, samples);
            case FxType::Phaser:   return phaser (data, channels, samples);
            case FxType::Tremolo:  return tremolo (data, channels, samples);
            case FxType::AutoFunk: return autoFunk (data, channels, samples);
            case FxType::Whammy:   return whammy (data, channels, samples);
            case FxType::Vocoder:  return vocode (data, channels, samples);
            case FxType::Count:   return;
        }
    }

    void setTargets (bool immediate = false) noexcept
    {
        const auto config = read();
        if (! immediate && previousTargets && *previousTargets == config)
            return;
        previousTargets = config;
        auto targets = config.values;
        switch (type)
        {
            case FxType::Gain:
                targets[0] = juce::Decibels::decibelsToGain (targets[0]);
                break;
            case FxType::HighPass:
                targets[0] = lowPassCoefficient (targets[0], sampleRate);
                break;
            case FxType::Drive:
                targets[0] = juce::Decibels::decibelsToGain (targets[0]);
                targets[1] = lowPassCoefficient (targets[1], sampleRate);
                targets[2] = juce::Decibels::decibelsToGain (targets[2]);
                break;
            case FxType::Chorus:
                targets[0] *= tau / (float) sampleRate;
                targets[1] *= (float) sampleRate / 1000.0f;
                break;
            case FxType::Delay:
                targets[0] = std::max (1.0f, targets[0] * (float) sampleRate / 1000.0f);
                targets[2] = lowPassCoefficient (targets[2], sampleRate);
                break;
            case FxType::Wah:
            {
                const auto upper = std::min (2300.0f, (float) sampleRate * 0.42f);
                const auto lower = std::min (350.0f, upper * 0.75f);
                const auto frequency = lower * std::pow (upper / lower, targets[0]);
                targets[0] = std::tan (std::numbers::pi_v<float> * frequency / (float) sampleRate);
                targets[1] = 1.0f / targets[1];
                break;
            }
            case FxType::Amp:
                amp->setParameters ((int) std::lround (targets[AmpParam::Voicing]), targets[AmpParam::Gain],
                                    targets[AmpParam::Bass], targets[AmpParam::Mid], targets[AmpParam::Treble],
                                    targets[AmpParam::Master], immediate,
                                    (uint32_t) std::lround (targets[AmpParam::Model]));
                amp->setGate (targets[AmpParam::Gate]);
                break;
            case FxType::Cab:
                cab->setParameters ((int) std::lround (targets[CabParam::Cabinet]),
                                    (uint32_t) std::lround (targets[CabParam::UserIr]),
                                    targets[CabParam::LowCut], targets[CabParam::HighCut], immediate,
                                    (int) std::lround (targets[CabParam::RightCabinet]), targets[CabParam::Stereo]);
                break;
            case FxType::Compressor:
            {
                const auto timeConstant = [this] (float ms) { return std::exp (-1.0f / std::max (1.0f, ms * 0.001f * (float) sampleRate)); };
                targets[CompParam::Ratio] = 1.0f / std::max (1.0f, targets[CompParam::Ratio]) - 1.0f;
                // the shortest attack (0.1 ms) is instant: the gain is down on the pick's first
                // sample, so a compressor in front of the amp lets no spike through
                targets[CompParam::Attack] = targets[CompParam::Attack] <= 0.1f ? 0.0f : timeConstant (targets[CompParam::Attack]);
                targets[CompParam::Release] = timeConstant (targets[CompParam::Release]);
                break;
            }
            case FxType::Eq:
            {
                const auto& v = config.values;
                eq[0].lowShelf (sampleRate, 110.0, v[EqParam::Low]);
                eq[1].peak (sampleRate, v[EqParam::MidFreq], 0.9, v[EqParam::Mid]);
                eq[2].highShelf (sampleRate, 4000.0, v[EqParam::High]);
                if (v[EqParam::LowCut] <= 20.5f)
                    eq[3].identity();
                else
                    eq[3].highPass (sampleRate, v[EqParam::LowCut], 0.707);
                if (v[EqParam::HighCut] >= 19990.0f || v[EqParam::HighCut] >= (float) sampleRate * 0.45f)
                    eq[4].identity();
                else
                    eq[4].lowPass (sampleRate, v[EqParam::HighCut], 0.707);
                break;
            }
            case FxType::Room:
                targets[RoomParam::Size] = (0.25f + 0.75f * targets[RoomParam::Size]) * (float) sampleRate / 1000.0f;
                targets[RoomParam::Tone] = lowPassCoefficient (targets[RoomParam::Tone], sampleRate);
                break;
            case FxType::Reverb:
                break;
            case FxType::Phaser:
                targets[PhaserParam::Rate] /= (float) sampleRate;   // LFO cycles per sample
                break;
            case FxType::Tremolo:
                targets[TremoloParam::Rate] /= (float) sampleRate;
                break;
            case FxType::AutoFunk:
            case FxType::Whammy:
            case FxType::Vocoder:
                break;   // read per block in the DSP
            case FxType::Count:
                break;
        }

        // An ambience effect keeps its wet level when switched off and mutes its input instead,
        // so the delay repeats and the reverb tail ring out; every other effect fades to dry.
        const auto targetMix = config.bypassed && ! ambience ? 0.0f : config.mix;
        const auto targetSend = config.bypassed ? 0.0f : 1.0f;
        if (immediate)
            send.setCurrentAndTargetValue (targetSend);
        else
            send.setTargetValue (targetSend);
        if (immediate)
        {
            mix.setCurrentAndTargetValue (targetMix);
            for (size_t i = 0; i < targets.size(); ++i)
                controls[i].setCurrentAndTargetValue (targets[i]);
        }
        else
        {
            mix.setTargetValue (targetMix);
            for (size_t i = 0; i < targets.size(); ++i)
                controls[i].setTargetValue (targets[i]);
        }
        if (reverb != nullptr)
            reverb->setParameters (roomParameters());
    }

    void toggleBypass() noexcept { bypassed.fetch_xor (1, std::memory_order_relaxed); }
    bool isBypassed() const noexcept { return bypassed.load (std::memory_order_relaxed) != 0; }
    void setBypassed (bool shouldBypass) noexcept { bypassed.store ((uint8_t) shouldBypass, std::memory_order_relaxed); }
    void setMix (float amount) noexcept { wet.store (std::clamp (amount, 0.0f, 1.0f), std::memory_order_relaxed); }
    void setParameter (int index, float value) noexcept
    {
        const auto& info = fxTypeInfo (type);
        if (index < 0 || index >= info.numParameters)
            return;
        const auto& spec = info.parameters[(size_t) index];
        values[(size_t) index].store (bounded (value, spec.minimum, spec.maximum, spec.initial), std::memory_order_relaxed);
    }
    void setPlayedChord (const PlayedChord& chord) noexcept
    {
        if (vocoder != nullptr)
            vocoder->setPlayedChord (chord);
    }
    bool wantsKeys() const noexcept
    {
        return type == FxType::Vocoder && ! isBypassed() && values[VocoderParam::Keys].load (std::memory_order_relaxed) >= 0.5f;
    }
    void setHostTempo (double bpm) noexcept { hostBpm.store ((float) bpm, std::memory_order_relaxed); }

    void setWahPosition (float position) noexcept
    {
        const auto& spec = fxTypeInfo (FxType::Wah).parameters[0];
        values[0].store (bounded (position, spec.minimum, spec.maximum, spec.initial), std::memory_order_relaxed);
    }

    /** Switched off and silent: the render loop skips the slot (output = input), so a chain
        of switched-off effects costs next to nothing. An ambience effect sleeps only once its
        tail has rung out. */
    bool canSleep() const noexcept
    {
        if (! ambience)
            return mix.getTargetValue() == 0.0f && ! mix.isSmoothing();
        return send.getTargetValue() == 0.0f && ! send.isSmoothing() && quietSamples >= tailHoldSamples();
    }

    /** About to run again after sleeping: stale history (a chorus line, filter states) is
        cleared so nothing from before the sleep plays. */
    void wake() noexcept
    {
        if (! sleeping)
            return;
        sleeping = false;
        quietSamples = 0;
        resetHistory();
    }

    void sleep() noexcept { sleeping = true; }

    /** Fresh history: an effect that starts switched off has no tail to ring out. */
    void startSilent() noexcept
    {
        if (send.getTargetValue() == 0.0f)
            quietSamples = std::numeric_limits<int>::max() / 2;
    }

    /** Ambience: after a block with the input muted, note whether the tail is silent yet. */
    void noteTail (float* const* data, int channels, int samples) noexcept
    {
        if (send.getTargetValue() != 0.0f || send.isSmoothing())
        {
            quietSamples = 0;
            return;
        }
        float peak = 0.0f;
        for (int channel = 0; channel < channels; ++channel)
            for (int i = 0; i < samples; ++i)
                peak = std::max (peak, std::abs (data[channel][i]));
        quietSamples = peak < 1.0e-5f ? quietSamples + samples : 0;   // -100 dBFS
    }

    const FxType type;
    const bool ambience;
    juce::SmoothedValue<float> mix;
    juce::SmoothedValue<float> send;   // what feeds the effect: 0 while off (ambience: the tail rings out)
    uint32_t faults = 0;        // times the non-finite guard reset this effect

private:
    int tailHoldSamples() const noexcept
    {
        // a delay can be silent between two repeats: wait longer than one repeat
        const auto base = (int) (0.1 * sampleRate);
        if (type == FxType::Delay)
            return base + (int) controls[0].getTargetValue();
        return base;
    }

    void clearState() noexcept
    {
        state = {};
        wahLowState = {};
        highState = {};
        toneState = {};
        driveHp = {};
        driveClip = {};
        reduction = 0.0f;
        lfoPhase = 0.0f;
        for (auto& filter : eq)
            filter.reset();
        for (auto& channel : allPass)
            channel.fill (0.0f);
        phaserFeedback = {};
        funkEnvelope = 0.0f;
        funkIc1 = {};
        funkIc2 = {};
        for (auto& buffer : whammyBuffer)
            std::fill (buffer.begin(), buffer.end(), 0.0f);
        whammyWrite = 0;
        whammyTaps = {};
        whammySemis = 0.0f;
        whammyWet = 0.0f;
        whammyMix = 1.0f;
        whammyStarted = false;
    }

    void autoFunk (float* const* data, int channels, int samples) noexcept
    {
        // Envelope filter (Mu-Tron / Auto-Funk): a stereo-linked envelope follower sweeps a
        // resonant state-variable filter between Low and High (up, or down). No latency.
        const auto value = [this] (int i) { return values[(size_t) i].load (std::memory_order_relaxed); };
        const auto filter = std::clamp ((int) std::lround (value (AutoFunkParam::Filter)), 0, 3);
        const bool lowPass = filter >= 2;
        const bool down = (filter & 1) != 0;
        const auto sensitivity = juce::Decibels::decibelsToGain (value (AutoFunkParam::Sensitivity));
        const auto coefficient = [this] (float ms) { return 1.0f - std::exp (-1.0f / std::max (1.0f, ms * 0.001f * (float) sampleRate)); };
        const auto attack = coefficient (value (AutoFunkParam::Attack));
        const auto release = coefficient (value (AutoFunkParam::Release));
        const auto nyquistSafe = (float) sampleRate * 0.45f;
        const auto low = std::min (value (AutoFunkParam::Low), nyquistSafe);
        const auto high = std::clamp (value (AutoFunkParam::High), low, nyquistSafe);
        const auto k = 1.0f / std::max (0.5f, value (AutoFunkParam::Resonance));
        const auto lowGain = std::sqrt (k);
        for (int i = 0; i < samples; ++i)
        {
            float level = 0.0f;
            for (int channel = 0; channel < channels; ++channel)
                level = std::max (level, std::abs (data[channel][i]));
            level = std::min (1.0f, level * sensitivity);
            funkEnvelope += (level > funkEnvelope ? attack : release) * (level - funkEnvelope);
            const auto sweep = down ? 1.0f - funkEnvelope : funkEnvelope;
            const auto frequency = low * std::pow (high / low, sweep);
            const auto g = std::tan (std::numbers::pi_v<float> * frequency / (float) sampleRate);
            const auto a1 = 1.0f / (1.0f + g * (g + k));
            const auto a2 = g * a1;
            const auto a3 = g * a2;
            for (int channel = 0; channel < channels; ++channel)
            {
                auto& ic1 = funkIc1[(size_t) channel];
                auto& ic2 = funkIc2[(size_t) channel];
                const auto v3 = data[channel][i] - ic2;
                const auto v1 = a1 * ic1 + a2 * v3;
                const auto v2 = ic2 + a2 * ic1 + a3 * v3;
                ic1 = 2.0f * v1 - ic1;
                ic2 = 2.0f * v2 - ic2;
                data[channel][i] = lowPass ? v2 * lowGain : v1 * k * 1.4f;
            }
        }
    }

    void vocode (float* const* data, int channels, int samples) noexcept
    {
        const auto value = [this] (int i) { return values[(size_t) i].load (std::memory_order_relaxed); };
        const auto choice = [&] (int i) { return (int) std::lround (value (i)); };
        Vocoder::Settings settings;
        settings.key = choice (VocoderParam::Key);
        settings.chord = choice (VocoderParam::Chord);
        settings.octave = choice (VocoderParam::Octave);
        settings.sound = choice (VocoderParam::Sound);
        settings.formant = value (VocoderParam::Formant);
        settings.consonants = value (VocoderParam::Consonants);
        settings.releaseMs = value (VocoderParam::Release);
        settings.keys = choice (VocoderParam::Keys) != 0;
        vocoder->process (data, channels, samples, settings);
    }

    float whammyRead (size_t channel, float delay) const noexcept
    {
        const auto position = (double) whammyWrite - (double) delay;
        const auto base = std::floor (position);
        const auto fraction = (float) (position - base);
        const auto index = (size_t) (int64_t) base & whammyMask;
        const auto& buffer = whammyBuffer[channel];
        return std::lerp (buffer[index], buffer[(index + 1) & whammyMask], fraction);
    }

    /** A new grain starts: pick its delay near `target` so its waveform lines up with the
        other (sounding) grain, so the crossfade never slips phase (that is what keeps the
        pitch exact). Bounded work: about 2 * search / 2 * window / 2 multiply-adds. */
    float alignedDelay (float target, float otherDelay) const noexcept
    {
        const auto search = (int) std::lround (kWhammySearch * sampleRate);
        const auto& x = whammyBuffer[0];
        const auto other = (int64_t) whammyWrite - (int64_t) std::lround (otherDelay);
        const auto score = [&] (int delay, int stride)
        {
            const auto start = (int64_t) whammyWrite - delay;
            float dot = 0.0f, energy = 1.0e-9f;
            for (int m = 0; m < kWhammyWindow; m += stride)
            {
                const auto a = x[(size_t) (start - m) & whammyMask];
                dot += a * x[(size_t) (other - m) & whammyMask];
                energy += a * a;
            }
            return dot / std::sqrt (energy);
        };
        const auto centre = (int) std::lround (target);
        auto best = centre;
        auto bestScore = -1.0e30f;
        for (int d = centre - search; d <= centre + search; d += 2)
            if (const auto v = score (d, 2); v > bestScore) { bestScore = v; best = d; }
        const auto coarse = best;
        bestScore = score (coarse, 1);
        for (const auto d : { coarse - 1, coarse + 1 })
            if (const auto v = score (d, 1); v > bestScore) { bestScore = v; best = d; }
        return (float) best;
    }

    void whammy (float* const* data, int channels, int samples) noexcept
    {
        // Two crossfaded grains read a short delay line at the pitch ratio (sin^2 windows that
        // sum to one). Each new grain is aligned with the sounding one by correlation.
        const auto value = [this] (int i) { return values[(size_t) i].load (std::memory_order_relaxed); };
        const auto mode = std::clamp ((int) std::lround (value (WhammyParam::Mode)), 0, (int) kWhammySemitones.size() - 1);
        const auto interval = kWhammySemitones[(size_t) mode];
        const auto pedal = value (WhammyParam::Pedal);
        const auto smoothing = 1.0f - std::exp (-1.0f / std::max (1.0f, value (WhammyParam::Smoothing) * 0.001f * (float) sampleRate));
        const auto search = (float) (kWhammySearch * sampleRate);
        const auto minDelay = (float) kWhammyWindow + 2.0f;
        const auto sr = (float) sampleRate;
        const auto wetCoeff = 1.0f - std::exp (-1.0f / (0.005f * sr));   // ~5 ms dry <-> shifted
        const auto mixTarget = std::clamp (value (WhammyParam::Mix) * 0.01f, 0.0f, 1.0f);   // the wet / dry knob
        for (int i = 0; i < samples; ++i)
        {
            for (int channel = 0; channel < 2; ++channel)
                whammyBuffer[(size_t) channel][whammyWrite] = data[std::min (channel, channels - 1)][i];

            whammySemis += smoothing * (interval * pedal - whammySemis);
            whammyMix += wetCoeff * (mixTarget - whammyMix);
            // heel down (no shift): the dry input itself, so the heel adds no latency
            const auto wetTarget = std::abs (whammySemis) > 0.01f || std::abs (interval * pedal) > 0.01f ? 1.0f : 0.0f;
            whammyWet += wetCoeff * (wetTarget - whammyWet);
            if (std::abs (whammyWet - wetTarget) < 1.0e-5f)
                whammyWet = wetTarget;
            const auto ratio = std::exp2 (whammySemis / 12.0f);
            const auto travel = 1.0f - ratio;   // delay change per sample
            const auto grain = std::clamp ((float) kWhammyMaxSwing * sr / std::max (1.0e-3f, std::abs (travel)),
                                           0.006f * sr, (float) kWhammyMaxGrain * sr);
            const auto seedTarget = [&] { return minDelay + search + (travel < 0.0f ? -travel * grain : 0.0f); };
            if (! whammyStarted)
            {
                whammyStarted = true;
                for (size_t t = 0; t < whammyTaps.size(); ++t)
                    whammyTaps[t] = { seedTarget(), t == 0 ? 0.0f : 0.5f * grain, grain };
            }

            float out[2] {};
            for (size_t t = 0; t < whammyTaps.size(); ++t)
            {
                auto& tap = whammyTaps[t];
                const auto phase = tap.age / tap.life;
                const auto s = std::sin (std::numbers::pi_v<float> * phase);
                const auto weight = s * s;
                for (int channel = 0; channel < channels && channel < 2; ++channel)
                    out[channel] += weight * whammyRead ((size_t) channel, tap.delay);
                tap.delay = std::max (1.0f, tap.delay + travel);
                tap.age += 1.0f;
                if (tap.age >= tap.life)
                {
                    const auto& other = whammyTaps[1 - t];
                    tap = { alignedDelay (seedTarget(), other.delay), 0.0f, grain };
                }
            }
            whammyWrite = (whammyWrite + 1) & whammyMask;
            for (int channel = 0; channel < channels && channel < 2; ++channel)
            {
                const auto dry = data[channel][i];
                const auto shifted = mode == kWhammyDetuneMode ? 0.5f * (dry + out[channel]) : out[channel];
                data[channel][i] = dry + whammyWet * whammyMix * (shifted - dry);
            }
        }
    }

    void phaser (float* const* data, int channels, int samples) noexcept
    {
        // Classic swept all-pass phaser (Phase 90 / Roto Phase): a chain of first-order
        // all-passes whose corner sweeps exponentially 200 Hz..2 kHz; the slot mix (50 %)
        // sums it with the dry signal to make the moving notches. No latency.
        const auto stages = values[PhaserParam::Stages].load (std::memory_order_relaxed) >= 0.5f ? 6 : 4;
        const auto nyquistSafe = (float) sampleRate * 0.45f;
        for (int i = 0; i < samples; ++i)
        {
            const auto rate = controls[PhaserParam::Rate].getNextValue();
            const auto depth = controls[PhaserParam::Depth].getNextValue();
            const auto feedback = controls[PhaserParam::Feedback].getNextValue();
            const auto spread = controls[PhaserParam::Stereo].getNextValue();
            for (int channel = 0; channel < channels; ++channel)
            {
                auto phase = lfoPhase + (channel == 1 ? 0.25f * spread : 0.0f);
                phase -= std::floor (phase);
                const auto lfo = 0.5f - 0.5f * std::cos (tau * phase);   // 0..1
                const auto frequency = std::min (nyquistSafe, 200.0f * std::pow (10.0f, depth * lfo));
                const auto t = std::tan (std::numbers::pi_v<float> * frequency / (float) sampleRate);
                const auto a = (t - 1.0f) / (t + 1.0f);
                auto x = data[channel][i] + feedback * phaserFeedback[(size_t) channel];
                auto& z = allPass[(size_t) channel];
                for (int stage = 0; stage < stages; ++stage)
                {
                    const auto y = a * x + z[(size_t) stage];
                    z[(size_t) stage] = x - a * y;
                    x = y;
                }
                phaserFeedback[(size_t) channel] = x;
                data[channel][i] = x;
            }
            lfoPhase += rate;
            if (lfoPhase >= 1.0f)
                lfoPhase -= 1.0f;
        }
    }

    void tremolo (float* const* data, int channels, int samples) noexcept
    {
        // Amplitude tremolo: sine to square-ish (soft-clipped sine) LFO, optionally synced to
        // the scene tempo; Stereo offsets the right channel by half a cycle (auto-pan). No latency.
        const auto sync = (size_t) std::clamp ((int) std::lround (values[TremoloParam::Sync].load (std::memory_order_relaxed)), 0, 5);
        const auto stereo = values[TremoloParam::Stereo].load (std::memory_order_relaxed) >= 0.5f;
        const auto bpm = hostBpm.load (std::memory_order_relaxed);
        const bool synced = sync > 0 && bpm > 0.0f;
        const auto syncedRate = synced ? bpm / 60.0f * kTremoloCyclesPerQuarter[sync] / (float) sampleRate : 0.0f;
        for (int i = 0; i < samples; ++i)
        {
            const auto freeRate = controls[TremoloParam::Rate].getNextValue();
            const auto depth = controls[TremoloParam::Depth].getNextValue();
            const auto shape = controls[TremoloParam::Shape].getNextValue();
            const auto drive = 1.0f + 8.0f * shape;
            const auto norm = 1.0f / std::tanh (drive);
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto phase = lfoPhase + (stereo && channel == 1 ? 0.5f : 0.0f);
                const auto wave = std::tanh (drive * std::sin (tau * phase)) * norm;   // -1..1
                data[channel][i] *= 1.0f - depth * (0.5f - 0.5f * wave);
            }
            lfoPhase += synced ? syncedRate : freeRate;
            if (lfoPhase >= 1.0f)
                lfoPhase -= std::floor (lfoPhase);
        }
    }

    void compressor (float* const* data, int channels, int samples) noexcept
    {
        // Feed-forward, stereo-linked peak detector, 6 dB soft knee, smoothed in dB.
        constexpr float knee = 6.0f;
        for (int i = 0; i < samples; ++i)
        {
            const auto threshold = controls[CompParam::Threshold].getNextValue();
            const auto slope = controls[CompParam::Ratio].getNextValue();
            const auto attack = controls[CompParam::Attack].getNextValue();
            const auto release = controls[CompParam::Release].getNextValue();
            const auto makeup = controls[CompParam::Makeup].getNextValue();
            float peak = 0.0f;
            for (int channel = 0; channel < channels; ++channel)
                peak = std::max (peak, std::abs (data[channel][i]));
            const auto over = 20.0f * std::log10 (peak + 1.0e-9f) - threshold;
            float target = 0.0f;
            if (over >= knee * 0.5f)
                target = slope * over;
            else if (over > -knee * 0.5f)
                target = slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
            const auto coefficient = target < reduction ? attack : release;
            reduction = target + coefficient * (reduction - target);
            const auto gain = juce::Decibels::decibelsToGain (reduction + makeup, -200.0f);
            for (int channel = 0; channel < channels; ++channel)
            {
                // Without lookahead the first millisecond of a hard pick gets through before
                // the gain comes down; a soft ceiling (linear to -7 dBFS, never past -1 dBFS)
                // rounds those overshoots off instead of letting them hit the output limiter.
                auto y = data[channel][i] * gain;
                constexpr float knee = 0.447f, room = 0.891f - knee;
                if (const auto magnitude = std::abs (y); magnitude > knee)
                    y = std::copysign (knee + room * std::tanh ((magnitude - knee) / room), y);
                data[channel][i] = y;
            }
        }
    }

    void equaliser (float* const* data, int channels, int samples) noexcept
    {
        for (int channel = 0; channel < channels; ++channel)
            for (int i = 0; i < samples; ++i)
            {
                auto x = data[channel][i];
                for (auto& filter : eq)
                    x = filter.process (x, channel);
                data[channel][i] = x;
            }
    }

    void earlyReflections (float* const* data, int channels, int samples) noexcept
    {
        // A tapped delay of the mono sum: eight reflections per side, a short all-pass
        // diffuser, then the tone low-pass and a low cut so the room never muddies the lows.
        // The tap times follow Size once per block (integer taps, power-of-two ring buffers).
        const auto scale = controls[RoomParam::Size].getNextValue();
        controls[RoomParam::Size].skip (samples - 1);
        std::array<size_t, roomLeft.size()> tapLeft {}, tapRight {};
        for (size_t r = 0; r < roomLeft.size(); ++r)
        {
            tapLeft[r] = (size_t) std::max (1.0f, roomLeft[r].ms * scale);
            tapRight[r] = (size_t) std::max (1.0f, roomRight[r].ms * scale);
        }
        const size_t diffuseDelay[2] { (size_t) (0.0053 * sampleRate), (size_t) (0.0069 * sampleRate) };
        auto* buffer = roomBuffer.data();
        for (int i = 0; i < samples; ++i)
        {
            const auto width = controls[RoomParam::Width].getNextValue();
            const auto tone = controls[RoomParam::Tone].getNextValue();
            const auto input = channels == 2 ? 0.5f * (data[0][i] + data[1][i]) : data[0][i];
            buffer[roomWrite] = input;
            float out[2] {};
            for (size_t r = 0; r < roomLeft.size(); ++r)
            {
                out[0] += roomLeft[r].gain * buffer[(roomWrite - tapLeft[r]) & roomMask];
                out[1] += roomRight[r].gain * buffer[(roomWrite - tapRight[r]) & roomMask];
            }
            roomWrite = (roomWrite + 1) & roomMask;
            for (size_t s = 0; s < 2; ++s)
            {
                // Schroeder all-pass, 5.3 / 6.9 ms, g = 0.5.
                auto* diffuser = diffuseBuffer[s].data();
                const auto delayed = diffuser[(diffuseWrite - diffuseDelay[s]) & diffuseMask];
                const auto v = 0.55f * out[s] - 0.5f * delayed;
                diffuser[diffuseWrite] = v;
                auto y = delayed + 0.5f * v;
                toneState[s] += tone * (y - toneState[s]);
                y = toneState[s];
                highState[s] += hpCoefficient * (y - highState[s]);
                out[s] = y - highState[s];
            }
            diffuseWrite = (diffuseWrite + 1) & diffuseMask;
            if (channels == 2)
            {
                const auto middle = 0.5f * (out[0] + out[1]), sideSignal = 0.5f * (out[0] - out[1]) * width;
                data[0][i] = middle + sideSignal;
                data[1][i] = middle - sideSignal;
            }
            else
            {
                data[0][i] = 0.5f * (out[0] + out[1]);
            }
        }
    }
    void gain (float* const* data, int channels, int samples) noexcept
    {
        for (int i = 0; i < samples; ++i)
        {
            const auto amplitude = controls[0].getNextValue();
            for (int channel = 0; channel < channels; ++channel)
                data[channel][i] *= amplitude;
        }
    }

    void highPass (float* const* data, int channels, int samples) noexcept
    {
        for (int i = 0; i < samples; ++i)
        {
            const auto cutoff = controls[0].getNextValue();
            for (int channel = 0; channel < channels; ++channel)
            {
                auto& low = state[(size_t) channel];
                low += cutoff * (data[channel][i] - low);
                data[channel][i] -= low;
            }
        }
    }

    void drive (float* const* data, int channels, int samples) noexcept
    {
        // Tube Screamer style (TS808/TS9 clipping stage): the op-amp's gain applies only above
        // its 720 Hz feedback high-pass (4.7k / 47 nF), so the lows pass clean at unity and the
        // mids are boosted and clipped: the mid hump. Diodes in the feedback loop clip softly
        // and symmetrically (an asinh-like curve, odd harmonics); the 51 pF feedback cap
        // rolls the clipped part off lower as Drive rises. Then the tone low-pass and level.
        // The Drive knob (0-36 dB) sweeps the 500k drive pot: about +21 to +41 dB of gain.
        const auto potShare = std::clamp (std::log10 (std::max (1.0f, controls[0].getTargetValue())) / 1.8f, 0.0f, 1.0f);
        const auto feedbackHz = 1.0f / (tau * (51.0e3f + 500.0e3f * potShare) * 51.0e-12f);
        const auto clipLp = lowPassCoefficient (std::min (feedbackHz, 16000.0f), sampleRate);
        for (int i = 0; i < samples; ++i)
        {
            const auto amount = controls[0].getNextValue();
            const auto tone = controls[1].getNextValue();
            const auto level = controls[2].getNextValue();
            const auto share = std::clamp (std::log10 (std::max (1.0f, amount)) / 1.8f, 0.0f, 1.0f);
            const auto gain = 1.0f + (51.0e3f + 500.0e3f * share) / 4.7e3f;   // 1 + (51k + pot) / 4.7k
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto c = (size_t) channel;
                const auto input = data[channel][i];
                driveHp[c] += driveHpCoefficient * (input - driveHp[c]);
                const auto mids = (input - driveHp[c]) * gain;
                // Silicon diode pair in the feedback loop: soft, symmetric, about 0.6 V knee.
                const auto clipped = 0.45f * std::asinh (mids / 0.45f);
                driveClip[c] += clipLp * (clipped - driveClip[c]);
                const auto output = input + driveClip[c];
                // Tone: the 1 kHz-ish low-pass the treble pot opens up (set in Hz), then level
                // (scaled so Level 0 dB is near unity loudness at moderate drive).
                auto& low = state[c];
                low += tone * (output - low);
                data[channel][i] = low * level * 0.35f;
            }
        }
    }

    void chorus (float* const* data, int channels, int samples) noexcept
    {
        const auto center = (float) sampleRate * 0.014f;
        for (int i = 0; i < samples; ++i)
        {
            const auto depth = controls[1].getNextValue();
            const auto feedback = controls[2].getNextValue();
            const auto modulation = std::sin (lfoPhase) * depth;
            for (int channel = 0; channel < channels; ++channel)
            {
                auto& line = lines[(size_t) channel];
                const auto delaySamples = std::max (1.0f, center + (channel == 0 ? modulation : -modulation));
                const auto delayed = line.read (delaySamples);
                line.push (data[channel][i] + delayed * feedback);
                data[channel][i] = delayed;
            }
            lfoPhase += controls[0].getNextValue();
            if (lfoPhase >= tau)
                lfoPhase -= tau;
        }
    }

    void delay (float* const* data, int channels, int samples) noexcept
    {
        for (int i = 0; i < samples; ++i)
        {
            const auto time = controls[0].getNextValue();
            const auto feedback = controls[1].getNextValue();
            const auto damping = controls[2].getNextValue();
            for (int channel = 0; channel < channels; ++channel)
            {
                // Filtered repeats: the damping low-pass and a fixed low cut sit in the
                // loop and on the output, so every echo is darker and thinner than the last.
                auto& line = lines[(size_t) channel];
                auto& low = state[(size_t) channel];
                auto& high = highState[(size_t) channel];
                const auto echo = line.read (time);
                low += damping * (echo - low);
                high += hpCoefficient * (low - high);
                const auto filtered = low - high;
                line.push (data[channel][i] + filtered * feedback);
                data[channel][i] = filtered;
            }
        }
    }

    void wah (float* const* data, int channels, int samples) noexcept
    {
        // Trapezoidal state-variable band-pass. The ramp changes filter coefficients
        // without clearing the integrators as the pedal sweeps.
        for (int i = 0; i < samples; ++i)
        {
            const auto integrator = controls[0].getNextValue();
            const auto damping = controls[1].getNextValue();
            const auto inverse = 1.0f / (1.0f + integrator * (integrator + damping));
            const auto inputGain = integrator * inverse;
            for (int channel = 0; channel < channels; ++channel)
            {
                auto& bandState = state[(size_t) channel];
                auto& lowState = wahLowState[(size_t) channel];
                const auto band = inverse * bandState + inputGain * (data[channel][i] - lowState);
                const auto low = lowState + integrator * band;
                bandState = 2.0f * band - bandState;
                lowState = 2.0f * low - lowState;
                data[channel][i] = damping * band;
            }
        }
    }

    juce::Reverb::Parameters roomParameters() const noexcept
    {
        juce::Reverb::Parameters settings;
        settings.roomSize = controls[0].getTargetValue();
        settings.damping = controls[1].getTargetValue();
        settings.width = controls[2].getTargetValue();
        settings.dryLevel = 0.0f;
        settings.wetLevel = 0.33f;
        return settings;
    }

    void room (float* const* data, int channels, int samples) noexcept
    {
        // Band-limit what feeds the reverb (low cut and a gentle top cut): no boomy or fizzy tail.
        for (int channel = 0; channel < channels; ++channel)
        {
            auto& high = highState[(size_t) channel];
            auto& low = toneState[(size_t) channel];
            for (int i = 0; i < samples; ++i)
            {
                high += hpCoefficient * (data[channel][i] - high);
                low += reverbLpCoefficient * (data[channel][i] - high - low);
                data[channel][i] = low;
            }
        }
        if (channels == 2)
            reverb->processStereo (data[0], data[1], samples);
        else
            reverb->processMono (data[0], samples);
    }

    double sampleRate = 48000.0;
    float lfoPhase = 0.0f;
    bool hasHistory = false;
    std::array<float, 2> state {};
    std::array<std::array<float, 6>, 2> allPass {};
    std::array<float, 2> phaserFeedback {};
    float funkEnvelope = 0.0f;
    std::array<float, 2> funkIc1 {}, funkIc2 {};
    struct WhammyTap { float delay = 0.0f, age = 0.0f, life = 1.0f; };
    std::array<WhammyTap, 2> whammyTaps {};
    std::array<std::vector<float>, 2> whammyBuffer;
    size_t whammyWrite = 0, whammyMask = 0;
    float whammySemis = 0.0f;
    float whammyWet = 0.0f;   // 0 at the heel: the dry input, no shift and no delay
    float whammyMix = 1.0f;   // the Mix knob, smoothed
    bool whammyStarted = false;
    std::atomic<float> hostBpm { 0.0f };
    std::array<float, 2> wahLowState {};
    std::array<float, 2> highState {}, toneState {};
    float reduction = 0.0f;
    float hpCoefficient = 0.0f, reverbLpCoefficient = 0.0f, driveHpCoefficient = 0.0f;
    std::array<float, 2> driveHp {}, driveClip {};
    std::array<Biquad, 5> eq {};
    std::array<DelayLine, 2> lines;
    std::vector<float> roomBuffer;
    std::array<std::vector<float>, 2> diffuseBuffer;
    size_t roomMask = 0, roomWrite = 0, diffuseMask = 0, diffuseWrite = 0;
    std::unique_ptr<juce::Reverb> reverb;
    std::unique_ptr<AmpSim> amp;
    std::unique_ptr<CabSim> cab;
    std::unique_ptr<Vocoder> vocoder;
    std::array<juce::SmoothedValue<float>, kMaxFxParameters> controls;
    std::optional<FxSlotConfig> previousTargets;
    std::array<std::atomic<float>, kMaxFxParameters> values {};
    std::atomic<float> wet { 1.0f };
    std::atomic<uint8_t> bypassed { 0 };
    int quietSamples = 0;
    bool sleeping = false;
};

double safeSampleRate (double rate) noexcept
{
    return std::isfinite (rate) && rate > 0.0 ? std::clamp (rate, 1000.0, 768000.0) : 48000.0;
}

struct FxRenderBuffer
{
    void prepare (int numSamples)
    {
        maxBlock = std::max (1, numSamples);
        for (auto& channel : scratch)
            channel.assign ((size_t) maxBlock, 0.0f);
        sendGains.assign ((size_t) maxBlock, 0.0f);
        keys.assign ((size_t) maxBlock, 0.0f);
    }

    /** The amp gate's key for one process call of a whole stack: `external` (the guitar before
        the volume pedal) when given, else the chain input's per-sample peak. Taken once at the
        chain's start, so nothing in front of the amp (a compressor's make-up, a wah, a plugin)
        moves it. Null when the block is longer than prepared (the amp keys on its own input). */
    const float* gateKey (float* const* channels, int numChannels, int numSamples, const float* external) noexcept
    {
        if (external != nullptr)
            return external;
        if (maxBlock == 0 || channels == nullptr || numSamples <= 0 || numSamples > maxBlock)
            return nullptr;
        std::fill_n (keys.begin(), numSamples, 0.0f);
        for (int channel = 0; channel < std::min (numChannels, 2); ++channel)
            if (const auto* x = channels[channel])
                for (int i = 0; i < numSamples; ++i)
                    keys[(size_t) i] = std::max (keys[(size_t) i], std::abs (x[i]));
        return keys.data();
    }

    template <typename Slots>
    void process (const Slots& slots, float* const* channels, int numChannels, int numSamples,
                  bool updateTargets, const float* key) noexcept
    {
        if (maxBlock == 0 || channels == nullptr || numChannels <= 0 || numSamples <= 0)
            return;

        float* active[2] {};
        int count = 0;
        for (int channel = 0; channel < std::min (numChannels, 2); ++channel)
            if (channels[channel] != nullptr)
                active[count++] = channels[channel];
        if (count == 0)
            return;

        const juce::ScopedNoDenormals noDenormals;
        float* wet[2] { scratch[0].data(), scratch[1].data() };
        for (const auto& slot : slots)
        {
            if (slot == nullptr)
                continue;
            if (updateTargets)
                slot->setTargets();
            if (slot->canSleep())
            {
                slot->sleep();   // off (and its tail rung out): output = input, no DSP at all
                continue;
            }
            slot->wake();
            for (int offset = 0; offset < numSamples;)
            {
                const auto length = std::min (maxBlock, numSamples - offset);
                if (slot->ambience || slot->type == FxType::Chorus || slot->type == FxType::Whammy)
                {
                    // the send fades the input out when the effect is switched off. (And in when
                    // it is switched on: a chorus or whammy line that starts empty then starts on a fade,
                    // not on the input's full level one delay later.)
                    auto* sends = sendGains.data();
                    for (int i = 0; i < length; ++i)
                        sends[i] = slot->send.getNextValue();
                    for (int channel = 0; channel < count; ++channel)
                        for (int i = 0; i < length; ++i)
                            wet[channel][i] = active[channel][offset + i] * sends[i];
                }
                else
                {
                    for (int channel = 0; channel < count; ++channel)
                        std::copy_n (active[channel] + offset, length, wet[channel]);
                }

                slot->processWet (wet, count, length, key != nullptr ? key + offset : nullptr);
                // Guard: an effect whose state ever goes non-finite (or overflows) is reset and
                // muted for this block, so one bad filter can never latch into sustained noise.
                float check = 0.0f;
                for (int channel = 0; channel < count; ++channel)
                    for (int i = 0; i < length; ++i)
                        check += std::abs (wet[channel][i]);
                if (! std::isfinite (check))
                {
                    slot->resetHistory();
                    ++slot->faults;
                    for (int channel = 0; channel < count; ++channel)
                        std::fill_n (wet[channel], length, 0.0f);
                }
                if (slot->ambience)
                {
                    slot->noteTail (wet, count, length);
                    const auto* sends = sendGains.data();
                    for (int i = 0; i < length; ++i)
                    {
                        const auto mix = slot->mix.getNextValue();
                        // dry back to unity as the effect switches off; the wet tail keeps its level
                        const auto dryOn = std::min (1.0f, 2.0f - 2.0f * mix);
                        const auto dryGain = 1.0f - sends[i] * (1.0f - dryOn), wetGain = std::min (1.0f, 2.0f * mix);
                        for (int channel = 0; channel < count; ++channel)
                        {
                            auto& output = active[channel][offset + i];
                            output = output * dryGain + wet[channel][i] * wetGain;
                        }
                    }
                }
                else
                {
                    for (int i = 0; i < length; ++i)
                    {
                        const auto mix = slot->mix.getNextValue();
                        for (int channel = 0; channel < count; ++channel)
                        {
                            auto& output = active[channel][offset + i];
                            output = std::lerp (output, wet[channel][i], mix);
                        }
                    }
                }
                offset += length;
            }
        }
    }

    std::array<std::vector<float>, 2> scratch;
    std::vector<float> sendGains;
    std::vector<float> keys;   // the chain input's per-sample peak (amp gate key, gateKey())
    int maxBlock = 0;
};
} // namespace

bool fxIsAmbience (FxType type) noexcept
{
    return type == FxType::Delay || type == FxType::Reverb || type == FxType::Room;
}

const FxTypeInfo& fxTypeInfo (FxType type) noexcept
{
    const auto index = (size_t) type;
    return effects[index < effects.size() ? index : 0];
}

std::optional<FxType> fxTypeFromId (std::string_view id) noexcept
{
    for (size_t i = 0; i < effects.size(); ++i)
        if (id == effects[i].id)
            return (FxType) i;
    return {};
}

float whammySemitones (int mode) noexcept
{
    return kWhammySemitones[(size_t) std::clamp (mode, 0, (int) kWhammySemitones.size() - 1)];
}

double whammyNominalLatencyMs() noexcept
{
    return 1000.0 * (kWhammySearch + 0.5 * kWhammyMaxSwing) + 1000.0 * (kWhammyWindow + 2) / 48000.0;
}

FxSlotConfig driveInstance (int which) noexcept
{
    // Level-matched pair (see FxLevelTests): Drive 1 a little cleaner than Drive 2.
    auto config = defaultFxSlot (FxType::Drive);
    if (which <= 0)
        config.values = { 26.0f, 3600.0f, kDrive1LevelDb };
    else
        config.values = { 32.0f, 3600.0f, kDrive2LevelDb };
    return config;
}

int fxInstanceIndex (const std::vector<FxSlotConfig>& stack, size_t index) noexcept
{
    int instance = 0;
    for (size_t i = 0; i < index && i < stack.size(); ++i)
        instance += stack[i].type == stack[index].type;
    return instance;
}

std::string fxSlotLabel (const std::vector<FxSlotConfig>& stack, size_t index)
{
    if (index >= stack.size())
        return {};
    const auto type = stack[index].type;
    const auto count = std::count_if (stack.begin(), stack.end(), [type] (const FxSlotConfig& s) { return s.type == type; });
    std::string name = fxTypeInfo (type).name;
    if (count > 1)
        name += " " + std::to_string (fxInstanceIndex (stack, index) + 1);
    return name;
}

const std::array<FxType, kTrackChainSize>& trackChainOrder() noexcept
{
    using T = FxType;
    static constexpr std::array<FxType, kTrackChainSize> order {
        T::Whammy, T::Wah, T::AutoFunk, T::Compressor, T::Drive, T::Drive, T::Amp, T::Cab,
        T::Eq, T::Eq, T::Phaser, T::Chorus, T::Tremolo, T::Delay, T::Room, T::Reverb };
    return order;
}

FxStackConfig trackChain()
{
    FxStackConfig chain;
    chain.reserve (kTrackChainSize);
    int drives = 0;
    for (const auto type : trackChainOrder())
    {
        auto slot = type == FxType::Drive ? driveInstance (drives++) : defaultFxSlot (type);
        slot.bypassed = true;
        chain.push_back (slot);
    }
    return chain;
}

bool isTrackChain (const FxStackConfig& stack) noexcept
{
    if (stack.size() != (size_t) kTrackChainSize)
        return false;
    for (size_t i = 0; i < stack.size(); ++i)
        if (stack[i].type != trackChainOrder()[i])
            return false;
    return true;
}

bool fxStackIsDry (const FxStackConfig& stack) noexcept
{
    return fxActiveCount (stack) == 0;
}

int fxActiveCount (const FxStackConfig& stack) noexcept
{
    return (int) std::count_if (stack.begin(), stack.end(), [] (const FxSlotConfig& s) { return ! s.bypassed; });
}

TrackChainMapping toTrackChain (const FxStackConfig& stack)
{
    TrackChainMapping result;
    if (isTrackChain (stack))
    {
        result.chain = stack;
        return result;
    }
    result.chain = trackChain();
    std::array<bool, kTrackChainSize> taken {};
    for (size_t i = 0; i < stack.size(); ++i)
    {
        const auto& slot = stack[i];
        if ((size_t) slot.type >= kNumFxTypes)
            continue;
        bool placed = false;
        for (size_t c = 0; c < taken.size() && ! placed; ++c)
            if (! taken[c] && trackChainOrder()[c] == slot.type)
            {
                result.chain[c] = slot;
                taken[c] = true;
                placed = true;
            }
        if (! placed)
            result.dropped.push_back (fxSlotLabel (stack, i));
    }
    return result;
}

static constexpr std::array<FxType, kVocalChainSize> kVocalChainOrder {
    FxType::HighPass, FxType::Compressor, FxType::Eq, FxType::Whammy, FxType::Vocoder,
    FxType::Drive, FxType::Chorus, FxType::Delay, FxType::Reverb };

FxStackConfig vocalChain()
{
    FxStackConfig chain;
    chain.reserve (kVocalChainSize);
    for (const auto type : kVocalChainOrder)
    {
        chain.push_back (defaultFxSlot (type));
        chain.back().bypassed = true;
    }
    const auto on = [&] (int slot, std::array<float, kMaxFxParameters> values, float mix)
    {
        chain[(size_t) slot].bypassed = false;
        chain[(size_t) slot].values = values;
        chain[(size_t) slot].mix = mix;
    };
    on (VocalSlot::LowCut, { 90.0f }, 1.0f);
    on (VocalSlot::Compressor, { -24.0f, 3.0f, 5.0f, 120.0f, 5.0f }, 1.0f);
    on (VocalSlot::Eq, { -1.5f, 3200.0f, 2.0f, 2.0f, 20.0f, 20000.0f }, 1.0f);
    on (VocalSlot::Reverb, { 0.45f, 0.45f, 1.0f }, 0.14f);
    chain[VocalSlot::Pitch].values[WhammyParam::Pedal] = 1.0f;   // no pedal on it: at the interval
    chain[VocalSlot::Pitch].mix = 0.4f;
    return chain;
}

bool isVocalChain (const FxStackConfig& stack) noexcept
{
    return std::equal (stack.begin(), stack.end(), kVocalChainOrder.begin(), kVocalChainOrder.end(),
                       [] (const FxSlotConfig& slot, FxType type) { return slot.type == type; });
}

FxStackConfig toVocalChain (const FxStackConfig& stack)
{
    auto chain = vocalChain();
    for (auto& slot : chain)
    {
        const auto found = std::find_if (stack.begin(), stack.end(), [&] (const FxSlotConfig& s) { return s.type == slot.type; });
        if (found != stack.end())
            slot = *found;
        else
            slot.bypassed = true;
    }
    return chain;
}

FxSlotConfig defaultFxSlot (FxType type) noexcept
{
    const auto& info = fxTypeInfo (type);
    FxSlotConfig config;
    config.type = type;
    config.mix = info.initialMix;
    for (size_t i = 0; i < config.values.size(); ++i)
        config.values[i] = info.parameters[i].initial;
    return config;
}

bool FxState::operator== (const FxState& other) const noexcept
{
    if (count != other.count)
        return false;
    return std::equal (slots.begin(), slots.begin() + std::clamp (count, 0, kMaxFxSlots), other.slots.begin());
}

struct MixerFxStack::Impl
{
    std::vector<std::unique_ptr<FxSlot>> slots;
    FxRenderBuffer buffer;
    bool trackChain = false;   // the fixed track chain: plugin inserts sit at their points
};

MixerFxStack::MixerFxStack (const FxStackConfig& config) : impl (std::make_unique<Impl>())
{
    for (const auto& slot : config)
    {
        if ((int) impl->slots.size() == kMaxFxSlots)
            break;
        if ((size_t) slot.type < effects.size())
            impl->slots.push_back (std::make_unique<FxSlot> (slot));
    }
    impl->trackChain = isTrackChain (config);
}

MixerFxStack::~MixerFxStack() = default;

void MixerFxStack::prepare (double sampleRate, int maxBlock)
{
    const auto rate = safeSampleRate (sampleRate);
    impl->buffer.prepare (maxBlock);
    float total = 0.0f;
    for (auto& slot : impl->slots)
    {
        slot->prepare (rate, impl->buffer.maxBlock);
        total += slot->latency();
    }
    latency = (int) std::lround (total);
}

void MixerFxStack::resetHistory() noexcept
{
    for (auto& slot : impl->slots)
        slot->resetHistory();
}

int MixerFxStack::signalLatencySamples() const noexcept
{
    float total = 0.0f;
    for (const auto& slot : impl->slots)
        if (! slot->isBypassed())
            total += slot->latency();
    return (int) std::lround (total);
}

int MixerFxStack::signalLatencyWith (const FxState& state) const noexcept
{
    float total = 0.0f;
    for (size_t i = 0; i < impl->slots.size(); ++i)
        if (! ((int) i < state.count ? state.slots[i].bypassed : impl->slots[i]->isBypassed()))
            total += impl->slots[i]->latency();
    return (int) std::lround (total);
}

bool MixerFxStack::mayRing() const noexcept
{
    for (const auto& slot : impl->slots)
        if (slot->ambience && ! slot->canSleep())
            return true;
    return false;
}

FxStackConfig MixerFxStack::currentConfig() const
{
    FxStackConfig config;
    for (const auto& slot : impl->slots)
        config.push_back (slot->read());
    return config;
}

void MixerFxStack::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    const auto* key = impl->buffer.gateKey (channels, numChannels, numSamples, gateKey);
    gateKey = nullptr;
    impl->buffer.process (impl->slots, channels, numChannels, numSamples, true, key);
}

void MixerFxStack::processWithInserts (float* const* channels, int numChannels, int numSamples,
                                       FxInsertTap* inserts) noexcept
{
    if (inserts == nullptr || ! impl->trackChain)
    {
        InputProcessor::processWithInserts (channels, numChannels, numSamples, inserts);
        return;
    }
    const auto* key = impl->buffer.gateKey (channels, numChannels, numSamples, gateKey);
    gateKey = nullptr;
    const std::span<const std::unique_ptr<FxSlot>> slots (impl->slots);
    size_t from = 0;
    for (int point = 0; point < kInsertPointCount; ++point)
    {
        const auto to = std::clamp ((size_t) insertPointBoundary (point), from, slots.size());
        if (to > from)
            impl->buffer.process (slots.subspan (from, to - from), channels, numChannels, numSamples, true, key);
        inserts->processPoint (point, channels, numChannels, numSamples);
        from = to;
    }
    if (from < slots.size())
        impl->buffer.process (slots.subspan (from), channels, numChannels, numSamples, true, key);
}

bool MixerFxStack::updateSlot (int index, const FxSlotConfig& config) noexcept
{
    if (index < 0 || (size_t) index >= impl->slots.size())
        return false;
    auto& slot = *impl->slots[(size_t) index];
    if (slot.type != config.type)
        return false;
    slot.update (config);
    return true;
}

bool MixerFxStack::updateConfig (const FxStackConfig& config) noexcept
{
    if (config.size() != impl->slots.size())
        return false;

    for (size_t i = 0; i < config.size(); ++i)
        if (impl->slots[i]->type != config[i].type)
            return false;

    for (size_t i = 0; i < config.size(); ++i)
        impl->slots[i]->update (config[i]);
    return true;
}

std::optional<FxSlotConfig> MixerFxStack::readSlot (int index) const noexcept
{
    if (index < 0 || (size_t) index >= impl->slots.size())
        return {};
    return impl->slots[(size_t) index]->read();
}

FxState MixerFxStack::snapshot() const noexcept
{
    FxState state;
    state.count = (int) impl->slots.size();
    for (size_t i = 0; i < impl->slots.size(); ++i)
        state.slots[i] = impl->slots[i]->read();
    return state;
}

bool MixerFxStack::toggleEffect (FxType type) noexcept
{
    for (auto& slot : impl->slots)
        if (slot->type == type)
        {
            slot->toggleBypass();
            return true;
        }
    return false;
}

namespace
{
template <typename Slots>
FxSlot* findInstance (const Slots& slots, FxType type, int instance) noexcept
{
    for (auto& slot : slots)
        if (slot->type == type && instance-- == 0)
            return slot.get();
    return nullptr;
}
} // namespace

bool MixerFxStack::toggleEffect (FxType type, int instance) noexcept
{
    auto* slot = findInstance (impl->slots, type, instance);
    if (slot == nullptr)
        return false;
    slot->toggleBypass();
    return true;
}

int MixerFxStack::effectState (FxType type, int instance) const noexcept
{
    const auto* slot = findInstance (impl->slots, type, instance);
    return slot == nullptr ? -1 : (slot->isBypassed() ? 0 : 1);
}

bool MixerFxStack::setEffectBypassed (FxType type, bool bypassed, int instance) noexcept
{
    auto* slot = findInstance (impl->slots, type, instance);
    if (slot == nullptr)
        return false;
    slot->setBypassed (bypassed);
    return true;
}

bool MixerFxStack::setEffectParameter (FxType type, int parameter, float value, int instance) noexcept
{
    auto* slot = findInstance (impl->slots, type, instance);
    if (slot == nullptr)
        return false;
    slot->setParameter (parameter, value);
    return true;
}

void MixerFxStack::setHostTempo (double bpm) noexcept
{
    for (auto& slot : impl->slots)
        slot->setHostTempo (bpm);
}

void MixerFxStack::setPlayedChord (const PlayedChord& chord) noexcept
{
    for (auto& slot : impl->slots)
        slot->setPlayedChord (chord);
}

bool MixerFxStack::wantsKeys() const noexcept
{
    return std::any_of (impl->slots.begin(), impl->slots.end(), [] (const auto& slot) { return slot->wantsKeys(); });
}

namespace
{
constexpr std::array<int, 3> kVocoderKnobParams { VocoderParam::Formant, VocoderParam::Consonants, VocoderParam::Release };
static_assert (VocoderKnob::Formant == 0 && VocoderKnob::Consonants == 1 && VocoderKnob::Release == 2);

const auto& vocoderKnobSpec (int knob) noexcept
{
    return fxTypeInfo (FxType::Vocoder).parameters[(size_t) kVocoderKnobParams[(size_t) knob]];
}
} // namespace

const char* vocoderKnobName (int knob) noexcept
{
    static constexpr std::array<const char*, VocoderKnob::Count> names { "Formant", "Consonants", "Release", "Mix", "Reverb" };
    return knob >= 0 && knob < VocoderKnob::Count ? names[(size_t) knob] : "";
}

std::string vocoderKnobText (int knob, float value01)
{
    if (knob < 0 || knob >= VocoderKnob::Count)
        return {};
    char text[32];
    if (knob == VocoderKnob::Formant || knob == VocoderKnob::Release)
    {
        const auto& spec = vocoderKnobSpec (knob);
        const auto value = spec.minimum + value01 * (spec.maximum - spec.minimum);
        if (knob == VocoderKnob::Release)
            std::snprintf (text, sizeof (text), "%.0f ms", value);
        else
            std::snprintf (text, sizeof (text), std::abs (value) < 0.05f ? "0 st" : "%+.1f st", value);
    }
    else
        std::snprintf (text, sizeof (text), "%.0f %%", 100.0f * value01);
    return text;
}

float MixerFxStack::getVocoderKnob (int knob) const noexcept
{
    const auto* vocoder = findInstance (impl->slots, FxType::Vocoder, 0);
    if (vocoder == nullptr || knob < 0 || knob >= VocoderKnob::Count)
        return -1.0f;
    if (knob == VocoderKnob::Reverb)
    {
        const auto* reverb = findInstance (impl->slots, FxType::Reverb, 0);
        return reverb == nullptr ? -1.0f : reverb->isBypassed() ? 0.0f : reverb->read().mix;
    }
    const auto now = vocoder->read();
    if (knob == VocoderKnob::Mix)
        return now.mix;
    const auto& spec = vocoderKnobSpec (knob);
    return (now.values[(size_t) kVocoderKnobParams[(size_t) knob]] - spec.minimum) / (spec.maximum - spec.minimum);
}

bool MixerFxStack::setVocoderKnob (int knob, float value01) noexcept
{
    auto* vocoder = findInstance (impl->slots, FxType::Vocoder, 0);
    if (vocoder == nullptr || knob < 0 || knob >= VocoderKnob::Count)
        return false;
    value01 = std::clamp (value01, 0.0f, 1.0f);
    if (knob == VocoderKnob::Reverb)
    {
        auto* reverb = findInstance (impl->slots, FxType::Reverb, 0);
        if (reverb == nullptr)
            return false;
        if (value01 > 0.0f)
            reverb->setMix (value01);   // (off keeps its amount: the tail rings out)
        reverb->setBypassed (value01 <= 0.0f);
    }
    else if (knob == VocoderKnob::Mix)
        vocoder->setMix (value01);
    else
    {
        const auto& spec = vocoderKnobSpec (knob);
        vocoder->setParameter (kVocoderKnobParams[(size_t) knob], spec.minimum + value01 * (spec.maximum - spec.minimum));
    }
    return true;
}

bool MixerFxStack::setWahPosition (float position) noexcept
{
    for (auto& slot : impl->slots)
        if (slot->type == FxType::Wah)
        {
            slot->setWahPosition (position);
            return true;
        }
    return false;
}

struct MixerFxPlayback::Impl
{
    void prepare (double rate, int maxBlock)
    {
        buffer.prepare (maxBlock);
        for (auto& position : bank)
            for (size_t type = 0; type < position.size(); ++type)
            {
                auto& processor = position[type];
                if (processor == nullptr)
                    processor = std::make_unique<FxSlot> (defaultFxSlot ((FxType) type));
                processor->prepare (rate, buffer.maxBlock);
            }
        selected.fill (nullptr);
    }

    void select (const FxState& state, const FxState& previous) noexcept
    {
        for (int index = 0; index < state.count; ++index)
        {
            const auto i = (size_t) index;
            const auto& config = state.slots[i];
            if (index < previous.count && config == previous.slots[i])
                continue;

            auto*& slot = selected[i];
            const auto type = (size_t) config.type;
            if (type >= kNumFxTypes)
            {
                slot = nullptr;
                continue;
            }

            auto* next = bank[i][type].get();
            const auto activating = slot != next;
            if (activating)
                next->resetHistory();
            // The mix ramps in both directions; a switched-off effect sleeps once faded out
            // (an ambience effect once its tail has rung out).
            next->update (config);
            next->setTargets (activating);
            if (activating)
                next->startSilent();
            slot = next;
        }
        std::fill (selected.begin() + state.count, selected.end(), nullptr);
    }

    std::array<std::array<std::unique_ptr<FxSlot>, kNumFxTypes>, kMaxFxSlots> bank;
    std::array<FxSlot*, kMaxFxSlots> selected {};
    FxRenderBuffer buffer;
};

MixerFxPlayback::MixerFxPlayback() = default;
MixerFxPlayback::~MixerFxPlayback() = default;

void MixerFxPlayback::prepare (double sampleRate, int maxBlock)
{
    if (impl == nullptr)
        impl = std::make_unique<Impl>();
    impl->prepare (safeSampleRate (sampleRate), maxBlock);
    impl->select (state, FxState {});
}

void MixerFxPlayback::setState (const FxState& config) noexcept
{
    auto next = config;
    next.count = std::clamp (next.count, 0, kMaxFxSlots);
    if (next == state)
        return;
    if (impl != nullptr)
        impl->select (next, state);
    state = next;
}

void MixerFxPlayback::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    if (impl != nullptr && state.count > 0)
        impl->buffer.process (std::span (impl->selected.data(), (size_t) state.count),
                              channels, numChannels, numSamples, false,
                              impl->buffer.gateKey (channels, numChannels, numSamples, nullptr));
}

void MixerFxPlayback::processWithInserts (float* const* channels, int numChannels, int numSamples,
                                          FxInsertTap* inserts) noexcept
{
    // a track chain runs its plugins at the same insert points as the live one
    if (inserts == nullptr || impl == nullptr || state.count != kTrackChainSize)
    {
        InputProcessor::processWithInserts (channels, numChannels, numSamples, inserts);
        return;
    }
    // a recording has the pedal in it: its own level keys the gate
    const auto* key = impl->buffer.gateKey (channels, numChannels, numSamples, nullptr);
    const std::span<FxSlot* const> slots (impl->selected.data(), (size_t) state.count);
    size_t from = 0;
    for (int point = 0; point < kInsertPointCount; ++point)
    {
        const auto to = std::clamp ((size_t) insertPointBoundary (point), from, slots.size());
        if (to > from)
            impl->buffer.process (slots.subspan (from, to - from), channels, numChannels, numSamples, false, key);
        inserts->processPoint (point, channels, numChannels, numSamples);
        from = to;
    }
}
} // namespace lm

namespace lm
{
void MixerFxPlayback::setHostTempo (double bpm) noexcept
{
    if (impl == nullptr)
        return;
    for (auto& position : impl->bank)
        for (auto& processor : position)
            if (processor != nullptr)
                processor->setHostTempo (bpm);
}
} // namespace lm
