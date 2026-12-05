#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <optional>

namespace lm::audio
{
juce::String recommendedDuplexDevice (juce::AudioDeviceManager&);
bool usesSplitDevices (juce::AudioDeviceManager&);
std::optional<double> driverRoundTripMs (juce::AudioIODevice&);

/** Open both directions on one interface when available, with all its usable inputs.
    Returns an error if the setup fails. A positive required rate keeps recorded clips
    at their current rate. The user-invoked profile also tries faster supported setups. */
juce::String configureLowLatency (juce::AudioDeviceManager&, double requiredSampleRate = 0.0,
                                  bool preferExternal = false, const std::function<bool()>& canApply = {},
                                  bool tryHigherRates = false);
} // namespace lm::audio
