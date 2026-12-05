#pragma once

#include "InputProcessor.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace lm
{
enum class FxType : uint8_t { Gain, HighPass, Drive, Chorus, Delay, Reverb, Wah, Count };

struct FxParameterSpec
{
    const char* name = "";
    const char* unit = "";
    float minimum = 0.0f, maximum = 0.0f, initial = 0.0f, step = 0.0f;
};

struct FxTypeInfo
{
    const char* id;
    const char* name;
    std::array<FxParameterSpec, 3> parameters;
    int numParameters;
    float initialMix;
};

const FxTypeInfo& fxTypeInfo (FxType type) noexcept;
std::optional<FxType> fxTypeFromId (std::string_view id) noexcept;

struct FxSlotConfig
{
    FxType type = FxType::Gain;
    bool bypassed = false;
    float mix = 1.0f;
    std::array<float, 3> values {};

    bool operator== (const FxSlotConfig&) const noexcept = default;
};

FxSlotConfig defaultFxSlot (FxType type) noexcept;

constexpr int kMaxFxSlots = 8;
using FxStackConfig = std::vector<FxSlotConfig>;

struct FxState
{
    std::array<FxSlotConfig, kMaxFxSlots> slots {};
    int count = 0;

    bool operator== (const FxState&) const noexcept;
};

/** A prepared serial insert stack with immutable slot order. Rebuild the stack for
    add/remove/reorder operations, then hand it to the engine's chain swap. Live
    parameter, mix and bypass updates are atomic and ramped in process(). */
class MixerFxStack final : public InputProcessor
{
public:
    explicit MixerFxStack (const FxStackConfig& config);
    ~MixerFxStack() override;

    void prepare (double sampleRate, int maxBlock) override;
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;
    int latencySamples() const noexcept override { return 0; }

    bool updateSlot (int index, const FxSlotConfig& slot) noexcept;
    bool updateConfig (const FxStackConfig& config) noexcept;
    std::optional<FxSlotConfig> readSlot (int index) const noexcept;
    FxState snapshot() const noexcept;
    bool toggleEffect (FxType type) noexcept override;
    bool setWahPosition (float position) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

/** Playback insert backed by a prepared bank with independent DSP history. */
class MixerFxPlayback final : public InputProcessor
{
public:
    MixerFxPlayback();
    ~MixerFxPlayback() override;

    void prepare (double sampleRate, int maxBlock) override;
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    void setState (const FxState&) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    FxState state;
};
} // namespace lm
