#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <cstdint>
#include <functional>
#include <optional>

namespace lm::audio
{
/** Keeps the player's chosen audio interface open: when it drops off (USB unplug, a driver reset
    that failed, a driver left "open" whose callbacks stopped) it is reopened, with the exact setup
    it ran with (type, device, rate, buffer, channel masks), as soon as it is back.

    - The chosen interface is the device manager's explicit choice (createStateXml): a pick in
      Audio Settings, or the saved state at app start. A fallback JUCE opened on its own (Windows
      Audio picks the default device when the chosen one vanishes) is never adopted: the chosen
      one is restored when it returns. Reopening is never an explicit choice, so neither a
      fallback nor a failed state reaches the saved settings (see deviceStateToSave).
    - A deliberate choice wins: another device, or none, becomes the new target at once; nothing
      is reopened while `paused` (Audio Settings or a driver control panel is open), and nothing
      while the player switched to another driver type.
    - Cheap first: an absent device that its own type no longer lists is not opened. ASIO lists
      a driver from the registry even while its unit is unplugged, and opening it then can block
      the message thread for seconds, so the endpoints of the other device types that vanished
      with the interface (a USB interface also shows Windows Audio endpoints) stand in for it:
      while all of them are still missing it is retried only every `absentRetryMs`, and an
      endpoint arriving makes the next check try at once. A slow open widens the interval
      (Timing). A pick in Audio Settings that fails to open leaves no device: the former choice
      is not reopened then (JUCE still names it as the explicit choice).

    Driven by tick() from a message-thread timer; never touches the audio thread. */
class AudioReconnect
{
public:
    struct Hooks
    {
        /** Advances while audio callbacks arrive (the engine's processed-block counter). */
        std::function<uint64_t()> heartbeat;
        /** True while the player is changing the setup (Audio Settings, a driver control panel). */
        std::function<bool()> paused;
        /** A status line for the player. */
        std::function<void (const juce::String&)> message;
        /** Milliseconds, to time an open (default: the high-resolution counter). Tests pass a
            fake clock that a slow fake driver advances. */
        std::function<double()> clock;
    };

    /** Retry pacing. An open of an absent ASIO unit can hold the message thread for seconds, so
        blind retries are rare and an attempt that took t waits at least t * slowOpenFactor (a
        3 s open: 90 s or more, about 3 % of the time). The cheap signals (the interface's
        own type listing it again, its other endpoints coming back) trigger an attempt at once. */
    struct Timing
    {
        double checkMs = 250.0;          // tick() looks this often (it may be called more often)
        double stallMs = 2000.0;         // no callbacks this long while "running": dead
        double retryMs = 2000.0;         // between reopen attempts, the first minute
        double quickPhaseMs = 60000.0;   // ... after that:
        double slowRetryMs = 15000.0;    // between attempts of a long absence with nothing to watch
        double absentRetryMs = 300000.0; // while the interface's other endpoints are still missing
        double slowOpenFactor = 30.0;    // an attempt that took t waits at least t * this
    };

    enum class Status
    {
        idle,     // no interface chosen, or the player switched to another driver type
        healthy,  // the chosen interface runs and its callbacks arrive
        lost      // waiting for the chosen interface to come back
    };

    AudioReconnect (juce::AudioDeviceManager&, Hooks);
    AudioReconnect (juce::AudioDeviceManager&, Hooks, Timing);

    /** Check the interface and reopen it when due. `nowMs` is a monotonic clock. */
    void tick (double nowMs);

    Status status() const noexcept { return state; }
    /** The interface being waited for (empty unless lost). */
    juce::String lostName() const { return state == Status::lost ? target.name() : juce::String(); }
    /** Reopen attempts made (each one opened the device). */
    int attempts() const noexcept { return attemptCount; }
    /** How long the chosen interface has been lost (0 unless lost). */
    double lostForMs (double nowMs) const noexcept { return state == Status::lost ? nowMs - lostAt : 0.0; }

    struct Choice
    {
        juce::String type, input, output;
        bool any() const { return input.isNotEmpty() || output.isNotEmpty(); }
        juce::String name() const { return output.isNotEmpty() ? output : input; }
        bool operator== (const Choice&) const = default;
    };

    /** The explicit choice in a device-state XML (empty when there is none). */
    static Choice choiceOf (const juce::XmlElement*);
    /** The setup a device-state XML asks for, as AudioDeviceManager::initialise reads it. */
    static juce::AudioDeviceManager::AudioDeviceSetup setupOf (const juce::XmlElement&);

private:
    bool runsChosen (juce::AudioIODevice*) const;
    bool listedInOwnType() const;
    juce::StringArray otherEndpoints() const;
    void becomeLost (double nowMs, juce::AudioIODevice* current);
    bool attempt();
    void announce (const juce::String&) const;

    juce::AudioDeviceManager& manager;
    Hooks hooks;
    Timing timing;

    Status state = Status::idle;
    Choice target;
    bool everHealthy = false, firstCheck = true;
    double nextCheck = 0.0, nextAttempt = 0.0;
    uint64_t lastBeat = 0;
    double lastBeatAt = 0.0;
    int attemptCount = 0;
    std::optional<juce::AudioDeviceManager::AudioDeviceSetup> lastGood;
    juce::StringArray healthyEndpoints, recentEndpoints, companions, endpointsBefore;
    double endpointsRotateAt = 0.0, lostAt = 0.0;
    bool listedBefore = true;
    // a pick in Audio Settings that failed to open: JUCE keeps the former explicit choice, which
    // the player just left, so it is not reopened until a choice opens (or a new one is made)
    bool wasPaused = false, runningAtPause = false, standDown = false;
};

/** After the device's sample rate changed (MainComponent::convertClipsAfterRateChange): convert
    the clips to the device rate, wait, or nothing to do. While the chosen interface is away and
    a fallback runs at another rate, the conversion waits up to `graceMs`: the interface usually
    returns at the clips' rate, and converting to the fallback's rate and back would resample
    every clip twice. A longer absence converts (the transport was stopped at the change). */
enum class ClipRateStep { nothing, wait, convert };
constexpr double kClipRateGraceMs = 30000.0;
ClipRateStep clipRateStep (double clipRate, double deviceRate, bool chosenAway, double awayMs,
                           double graceMs = kClipRateGraceMs) noexcept;
} // namespace lm::audio
