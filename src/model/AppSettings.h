#pragma once

#include <juce_core/juce_core.h>

namespace lm
{
class MidiMapping;

/** App-wide settings (not per project), stored as JSON in the user app-data folder:
    Windows %APPDATA%\LoopMind\settings.json, macOS ~/Library/LoopMind/settings.json,
    Linux ~/.config/LoopMind/settings.json. */
struct AppSettings
{
    juce::String audioDeviceState;      // AudioDeviceManager::createStateXml() as text
    double calibrationMs = 0.0;
    double maxClipSeconds = 120.0;
    double feedback = 1.0;
    double inputMonitorLevel = 1.0;     // live input monitoring level
    int metronomeOutput = 0;
    juce::StringArray wantedMidiInputs; // device identifiers the user enabled
    juce::var midiMappings;             // MidiMapping::toVar()
    juce::String lastProject;

    static juce::File defaultFile();
    bool load (const juce::File& file = defaultFile());
    bool save (const juce::File& file = defaultFile()) const;
};
} // namespace lm
