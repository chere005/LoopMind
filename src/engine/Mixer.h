#pragma once

#include "Types.h"
#include <atomic>

namespace lm
{
constexpr int kMixerBusCount = 8;
constexpr int kMixerOutputCount = kMaxDeviceChannels / 2;
constexpr int kMixerHardware = -1;

/** Audio callback publishes peaks in linear units, including any signal above unity. */
struct MixerMeter
{
    std::atomic<float> peakLeft { 0.0f };
    std::atomic<float> peakRight { 0.0f };
};

struct MixerOutputParams
{
    std::atomic<float> volume { 1.0f };
    std::atomic<bool> mute { false };
    MixerMeter meter;
};

struct MixerBusParams : MixerOutputParams
{
    std::atomic<int> outputChannel { 0 };  // first hardware channel, when output is hardware
};
} // namespace lm
