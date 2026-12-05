#include "MixerFx.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <atomic>
#include <cmath>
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
}};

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
    explicit FxSlot (const FxSlotConfig& config) : type (config.type)
    {
        update (config);
        if (type == FxType::Reverb)
            reverb = std::make_unique<juce::Reverb>();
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

    void prepare (double newRate)
    {
        sampleRate = newRate;
        state = {};
        wahLowState = {};
        lfoPhase = 0.0f;
        hasHistory = false;
        if (type == FxType::Chorus || type == FxType::Delay)
            for (auto& line : lines)
                line.prepare (sampleRate, type == FxType::Delay ? 2.0f : 0.030f);

        mix.reset (sampleRate, 0.01);
        for (auto& control : controls)
            control.reset (sampleRate, type == FxType::Delay ? 0.025 : 0.01);
        setTargets (true);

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
        state = {};
        wahLowState = {};
        lfoPhase = 0.0f;
        for (auto& line : lines)
            line.reset();
        if (reverb != nullptr)
            reverb->reset();
    }

    void processWet (float* const* data, int channels, int samples) noexcept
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
            case FxType::Reverb:
                break;
            case FxType::Count:
                break;
        }

        const auto targetMix = config.bypassed ? 0.0f : config.mix;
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

    void setWahPosition (float position) noexcept
    {
        const auto& spec = fxTypeInfo (FxType::Wah).parameters[0];
        values[0].store (bounded (position, spec.minimum, spec.maximum, spec.initial), std::memory_order_relaxed);
    }

    const FxType type;
    juce::SmoothedValue<float> mix;

private:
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
        for (int i = 0; i < samples; ++i)
        {
            const auto amount = controls[0].getNextValue();
            const auto tone = controls[1].getNextValue();
            const auto level = controls[2].getNextValue();
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto input = amount * data[channel][i];
                const auto clipped = input / std::sqrt (1.0f + input * input);
                auto& low = state[(size_t) channel];
                low += tone * (clipped - low);
                data[channel][i] = low * level;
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
                auto& line = lines[(size_t) channel];
                auto& low = state[(size_t) channel];
                const auto echo = line.read (time);
                low += damping * (echo - low);
                line.push (data[channel][i] + low * feedback);
                data[channel][i] = echo;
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
        if (channels == 2)
            reverb->processStereo (data[0], data[1], samples);
        else
            reverb->processMono (data[0], samples);
    }

    double sampleRate = 48000.0;
    float lfoPhase = 0.0f;
    bool hasHistory = false;
    std::array<float, 2> state {};
    std::array<float, 2> wahLowState {};
    std::array<DelayLine, 2> lines;
    std::unique_ptr<juce::Reverb> reverb;
    std::array<juce::SmoothedValue<float>, 3> controls;
    std::optional<FxSlotConfig> previousTargets;
    std::array<std::atomic<float>, 3> values {};
    std::atomic<float> wet { 1.0f };
    std::atomic<uint8_t> bypassed { 0 };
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
    }

    template <typename Slots>
    void process (const Slots& slots, float* const* channels, int numChannels, int numSamples,
                  bool updateTargets) noexcept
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
            for (int offset = 0; offset < numSamples;)
            {
                const auto length = std::min (maxBlock, numSamples - offset);
                for (int channel = 0; channel < count; ++channel)
                    std::copy_n (active[channel] + offset, length, wet[channel]);

                slot->processWet (wet, count, length);
                for (int i = 0; i < length; ++i)
                {
                    const auto mix = slot->mix.getNextValue();
                    for (int channel = 0; channel < count; ++channel)
                    {
                        auto& output = active[channel][offset + i];
                        output = std::lerp (output, wet[channel][i], mix);
                    }
                }
                offset += length;
            }
        }
    }

    std::array<std::vector<float>, 2> scratch;
    int maxBlock = 0;
};
} // namespace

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
}

MixerFxStack::~MixerFxStack() = default;

void MixerFxStack::prepare (double sampleRate, int maxBlock)
{
    const auto rate = safeSampleRate (sampleRate);
    impl->buffer.prepare (maxBlock);
    for (auto& slot : impl->slots)
        slot->prepare (rate);
}

void MixerFxStack::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    impl->buffer.process (impl->slots, channels, numChannels, numSamples, true);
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
                processor->prepare (rate);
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
            // Keep the selected effect running at zero wet level during bypass.
            // Its mix ramps in both directions and its history stays in time.
            next->update (config);
            next->setTargets (activating);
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
                              channels, numChannels, numSamples, false);
}
} // namespace lm
