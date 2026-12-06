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

/** Stream out: a copy of one output pair's mix (after its effects, before its fader) added to another
    pair, e.g. a virtual device's channels for Zoom or Discord. Off while `destination` is -1 or equals
    `source`. The click joins the copy only with `includeClick`. The destination's own fader, master and
    limiter still apply; `volume`/`mute` set the copy's level and the meter shows it. */
struct MixerStreamParams : MixerOutputParams
{
    std::atomic<int> source { 0 };         // output pair
    std::atomic<int> destination { -1 };   // output pair, -1 = off
    std::atomic<bool> includeClick { false };
};

struct MixerBusParams : MixerOutputParams
{
    std::atomic<int> outputChannel { 0 };  // first hardware channel, when output is hardware
};
} // namespace lm
