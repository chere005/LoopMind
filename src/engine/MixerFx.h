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
enum class FxType : uint8_t { Gain, HighPass, Drive, Chorus, Delay, Reverb, Count };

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
};

FxSlotConfig defaultFxSlot (FxType type) noexcept;

constexpr int kMaxFxSlots = 8;
using FxStackConfig = std::vector<FxSlotConfig>;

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
    bool toggleEffect (FxType type) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace lm
