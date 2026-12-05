#pragma once

#include "../engine/Metronome.h"
#include <juce_core/juce_core.h>
#include <map>

namespace lm
{
class MidiMapping;

/** App-wide settings (not per project), stored as JSON in the user app-data folder:
    Windows %APPDATA%\LoopMind\settings.json, macOS ~/Library/Application Support/LoopMind/settings.json,
    Linux ~/.config/LoopMind/settings.json. */
struct AppSettings
{
    using MetronomeRoutes = std::array<MetronomeRoute, kMetronomeRouteCount>;

    juce::String audioDeviceState;      // AudioDeviceManager::createStateXml() as text
    double calibrationMs = 0.0;
    double maxClipSeconds = 120.0;
    double feedback = 1.0;
    double inputMonitorLevel = 1.0;     // live input monitoring level
    int metronomeOutput = -1;           // v0 single stereo output, migrated on first use
    bool hasMetronomeRoutes = false;
    juce::String metronomeRouteDevice;
    MetronomeRoutes metronomeRoutes = defaultMetronomeRoutes();
    juce::StringArray wantedMidiInputs; // device identifiers the user enabled
    juce::var midiMappings;             // MidiMapping::toVar()
    juce::String lastProject;

    static juce::File defaultFile();
    bool load();
    bool load (const juce::File& file);
    bool save (const juce::File& file = defaultFile()) const;
    bool selectMetronomeRoutes (const juce::String& device, const MetronomeRoutes& defaults);
    void setMetronomeRoute (int index, MetronomeRoute);

private:
    std::map<juce::String, MetronomeRoutes> otherMetronomeRoutes;
};
} // namespace lm
