#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <functional>
#include <memory>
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

/** The device state to save. JUCE's own state XML only changes when a setup is applied as an
    explicit choice, so a sample rate, buffer or input set changed from the driver's control panel
    (an ASIO reset, the selector's Control Panel button) was never saved. This keeps the explicit
    device choice and MIDI inputs and writes the rate, buffer and channel masks of the device as it
    runs now. A fallback device opened because the chosen one was missing does not replace the
    chosen one. Null when nothing has been chosen or opened. */
std::unique_ptr<juce::XmlElement> deviceStateToSave (juce::AudioDeviceManager&);

/** Debounced save of every audio-device change (type, device, rate, buffer, enabled channels):
    each change message from the device manager marks the state dirty, and the save callback runs
    once the changes settle (or on flush()). The state found at construction is saved the same
    way: the device opened at app start before any listener existed, and JUCE drops a change
    message nobody listens to. A settled change whose device state equals the last one saved
    saves nothing. */
class DeviceStateSaver final : private juce::ChangeListener, private juce::Timer
{
public:
    DeviceStateSaver (juce::AudioDeviceManager&, std::function<void()> save, int settleMs = 250);
    ~DeviceStateSaver() override;

    bool isPending() const noexcept { return pending; }
    /** Runs a pending save now. */
    void flush();

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    juce::AudioDeviceManager& manager;
    std::function<void()> save;
    int settleMs;
    bool pending = false, savedOnce = false;
    juce::String lastSaved;   // deviceStateToSave as last saved: an unchanged state is not saved again
};
} // namespace lm::audio
