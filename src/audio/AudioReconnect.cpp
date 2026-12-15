#include "AudioReconnect.h"

#include <algorithm>
#include <cmath>

namespace lm::audio
{
AudioReconnect::AudioReconnect (juce::AudioDeviceManager& dm, Hooks h)
    : AudioReconnect (dm, std::move (h), Timing {})
{
}

AudioReconnect::AudioReconnect (juce::AudioDeviceManager& dm, Hooks h, Timing t)
    : manager (dm), hooks (std::move (h)), timing (t)
{
    if (! hooks.clock)
        hooks.clock = [] { return juce::Time::getMillisecondCounterHiRes(); };
}

ClipRateStep clipRateStep (double clipRate, double deviceRate, bool chosenAway, double awayMs, double graceMs) noexcept
{
    if (clipRate <= 0.0 || deviceRate <= 0.0 || std::abs (clipRate - deviceRate) < 0.5)
        return ClipRateStep::nothing;   // (back at the clips' rate: nothing was converted)
    if (chosenAway && awayMs < graceMs)
        return ClipRateStep::wait;
    return ClipRateStep::convert;
}

AudioReconnect::Choice AudioReconnect::choiceOf (const juce::XmlElement* xml)
{
    if (xml == nullptr || ! xml->hasTagName ("DEVICESETUP"))
        return {};
    Choice c;
    c.type = xml->getStringAttribute ("deviceType");
    if (const auto single = xml->getStringAttribute ("audioDeviceName"); single.isNotEmpty())
        c.input = c.output = single;
    else
    {
        c.input = xml->getStringAttribute ("audioInputDeviceName");
        c.output = xml->getStringAttribute ("audioOutputDeviceName");
    }
    return c;
}

juce::AudioDeviceManager::AudioDeviceSetup AudioReconnect::setupOf (const juce::XmlElement& xml)
{
    const auto choice = choiceOf (&xml);
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.inputDeviceName = choice.input;
    setup.outputDeviceName = choice.output;
    setup.bufferSize = xml.getIntAttribute ("audioDeviceBufferSize", setup.bufferSize);
    setup.sampleRate = xml.getDoubleAttribute ("audioDeviceRate", setup.sampleRate);
    setup.inputChannels.parseString (xml.getStringAttribute ("audioDeviceInChans", "11"), 2);
    setup.outputChannels.parseString (xml.getStringAttribute ("audioDeviceOutChans", "11"), 2);
    setup.useDefaultInputChannels = ! xml.hasAttribute ("audioDeviceInChans");
    setup.useDefaultOutputChannels = ! xml.hasAttribute ("audioDeviceOutChans");
    return setup;
}

bool AudioReconnect::runsChosen (juce::AudioIODevice* device) const
{
    if (device == nullptr || manager.getCurrentAudioDeviceType() != target.type)
        return false;
    const auto setup = manager.getAudioDeviceSetup();
    return setup.inputDeviceName == target.input && setup.outputDeviceName == target.output;
}

bool AudioReconnect::listedInOwnType() const
{
    for (auto* type : manager.getAvailableDeviceTypes())
        if (type->getTypeName() == target.type)
            return (target.input.isEmpty() || type->getDeviceNames (true).contains (target.input))
                   && (target.output.isEmpty() || type->getDeviceNames (false).contains (target.output));
    return false;
}

juce::StringArray AudioReconnect::otherEndpoints() const
{
    // the cached lists (kept current by each type's own change notifications): no rescan
    juce::StringArray names;
    for (auto* type : manager.getAvailableDeviceTypes())
        if (type->getTypeName() != target.type)
            for (const auto input : { true, false })
                for (const auto& name : type->getDeviceNames (input))
                    names.addIfNotAlreadyThere (type->getTypeName() + ": " + name);
    return names;
}

void AudioReconnect::announce (const juce::String& text) const
{
    if (hooks.message)
        hooks.message (text);
}

void AudioReconnect::becomeLost (double nowMs, juce::AudioIODevice* current)
{
    state = Status::lost;
    lostAt = nowMs;
    // give the other types' lists a moment to drop the interface's endpoints before the first
    // open (Windows reports a removal about half a second late)
    nextAttempt = nowMs + std::min (timing.retryMs, 1000.0);
    endpointsBefore = otherEndpoints();
    listedBefore = listedInOwnType();

    if (! everHealthy)
    {
        announce ("Audio interface not found: " + target.name() + " - it connects when it is plugged in");
        return;
    }
    auto text = "Audio interface lost: " + target.name() + " - reconnecting when it returns";
    if (current != nullptr && ! runsChosen (current) && current->isOpen())
        text << " (playing through " << current->getName() << " meanwhile)";
    announce (text);
}

bool AudioReconnect::attempt()
{
    auto* current = manager.getCurrentAudioDevice();
    const bool fallbackRunning = current != nullptr && ! runsChosen (current) && current->isOpen();
    const auto before = manager.getAudioDeviceSetup();

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    if (lastGood)
        setup = *lastGood;   // exactly what ran: rate, buffer and masks (never a forced profile)
    else if (const auto xml = manager.createStateXml())
        setup = setupOf (*xml);
    setup.inputDeviceName = target.input;
    setup.outputDeviceName = target.output;

    ++attemptCount;
    manager.closeAudioDevice();   // the dead or stalled object (a fresh one reloads the driver), or the fallback
    const auto error = manager.setAudioDeviceSetup (setup, false);   // never an explicit choice
    auto* opened = manager.getCurrentAudioDevice();
    const bool ok = error.isEmpty() && opened != nullptr && runsChosen (opened) && opened->isOpen() && opened->isPlaying();
    if (! ok)
    {
        manager.closeAudioDevice();
        if (fallbackRunning)
            manager.setAudioDeviceSetup (before, false);   // keep what was playing meanwhile
    }
    manager.sendChangeMessage();   // channel names, routes and the saved state follow
    return ok;
}

void AudioReconnect::tick (double nowMs)
{
    if (! firstCheck && nowMs < nextCheck)
        return;
    firstCheck = false;
    nextCheck = nowMs + timing.checkMs;

    const auto xml = manager.createStateXml();
    if (const auto choice = choiceOf (xml.get()); choice != target)
    {
        // a new explicit choice (Audio Settings) or the first look: start over for it
        target = choice;
        state = Status::idle;
        everHealthy = false;
        lastGood.reset();
        healthyEndpoints.clear();
        companions.clear();
        standDown = false;
    }

    auto* device = manager.getCurrentAudioDevice();
    const bool paused = hooks.paused && hooks.paused();
    const bool running = runsChosen (device) && device->isOpen() && device->isPlaying();
    if (paused && ! wasPaused)
        runningAtPause = running || state == Status::healthy;   // (the pick may come before this tick)
    if (! paused && wasPaused && runningAtPause && device == nullptr && target.any())
    {
        // Audio Settings closed with no device at all while the chosen one is still there: the
        // player picked another one and it failed to open (JUCE then closes everything and keeps
        // the former explicit choice). An unplug leaves a fallback or a dead device object.
        const auto setup = manager.getAudioDeviceSetup();
        if (setup.inputDeviceName.isEmpty() && setup.outputDeviceName.isEmpty() && listedInOwnType())
        {
            standDown = true;
            announce ("Audio: the interface picked in Audio Settings did not open - " + target.name()
                      + " stays closed until you pick one that opens");
        }
    }
    wasPaused = paused;
    const auto beat = hooks.heartbeat ? hooks.heartbeat() : 0;
    if (! hooks.heartbeat || beat != lastBeat || ! running || paused)
    {
        lastBeat = beat;
        lastBeatAt = nowMs;
    }

    if (! target.any() || manager.getCurrentAudioDeviceType() != target.type)
    {
        state = Status::idle;   // nothing chosen, or the player switched to another driver type
        return;
    }

    if (running && nowMs - lastBeatAt < timing.stallMs)
    {
        standDown = false;   // the chosen one runs again (picked again in Audio Settings)
        if (state == Status::lost)
            announce ("Audio interface back: " + target.name());
        state = Status::healthy;
        everHealthy = true;
        auto setup = manager.getAudioDeviceSetup();
        setup.sampleRate = device->getCurrentSampleRate();
        setup.bufferSize = device->getCurrentBufferSizeSamples();
        setup.inputChannels = device->getActiveInputChannels();
        setup.outputChannels = device->getActiveOutputChannels();
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
        lastGood = setup;
        // what was listed in the last few seconds: a loss is seen only once the device is
        // known dead (stallMs), and its endpoints may have left the lists before that
        const auto endpoints = otherEndpoints();
        if (nowMs >= endpointsRotateAt)
        {
            recentEndpoints = endpoints;
            endpointsRotateAt = nowMs + timing.stallMs + 2000.0;
        }
        healthyEndpoints = endpoints;
        healthyEndpoints.mergeArray (recentEndpoints);
        endpointsBefore = endpoints;
        companions.clear();
        return;
    }

    if (paused)
        return;   // the player is changing the setup (or a driver control panel is open)
    if (standDown)
    {
        state = Status::idle;   // the player's failed pick: the former choice is not fought back in
        return;
    }

    if (state != Status::lost)
        becomeLost (nowMs, device);

    // the other types' endpoints that vanished with the interface stand in for it
    const auto endpoints = otherEndpoints();
    for (const auto& name : healthyEndpoints)
        if (! endpoints.contains (name))
            companions.addIfNotAlreadyThere (name);
    bool arrived = false;
    for (const auto& name : endpoints)
        arrived = arrived || ! endpointsBefore.contains (name);
    endpointsBefore = endpoints;

    const bool listed = listedInOwnType();
    arrived = arrived || (listed && ! listedBefore);
    listedBefore = listed;
    if (! listed)
        return;   // its own type says it is gone: nothing to open (and a fallback keeps playing)

    bool stillMissing = ! companions.isEmpty();
    for (const auto& name : companions)
        stillMissing = stillMissing && ! endpoints.contains (name);

    if (arrived)
        nextAttempt = std::min (nextAttempt, nowMs);
    if (nowMs < nextAttempt)
        return;

    const auto started = hooks.clock();
    const bool ok = attempt();
    const auto took = std::max (0.0, hooks.clock() - started);
    if (ok)
    {
        state = Status::healthy;
        lastBeat = hooks.heartbeat ? hooks.heartbeat() : 0;
        lastBeatAt = nowMs;
        healthyEndpoints = otherEndpoints();
        endpointsBefore = healthyEndpoints;
        companions.clear();
        announce ("Audio interface back: " + target.name());
        return;
    }
    const auto pace = stillMissing ? timing.absentRetryMs
                    : nowMs - lostAt < timing.quickPhaseMs ? timing.retryMs : timing.slowRetryMs;
    // `took` is real time the message thread was held: the next attempt waits at least
    // slowOpenFactor times as long (nowMs is the tick's time, from before the attempt)
    nextAttempt = nowMs + took + std::max (pace, took * timing.slowOpenFactor);
}
} // namespace lm::audio
