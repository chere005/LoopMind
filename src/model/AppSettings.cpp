#include "AppSettings.h"

namespace lm
{
juce::File AppSettings::defaultFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("LoopMind")
               .getChildFile ("settings.json");
}

bool AppSettings::load (const juce::File& file)
{
    if (! file.existsAsFile())
        return false;

    const auto v = juce::JSON::parse (file.loadFileAsString());
    if (! v.isObject())
        return false;

    audioDeviceState = v.getProperty ("audioDeviceState", "").toString();
    calibrationMs = (double) v.getProperty ("calibrationMs", 0.0);
    maxClipSeconds = juce::jlimit (5.0, 600.0, (double) v.getProperty ("maxClipSeconds", 120.0));
    feedback = juce::jlimit (0.0, 1.0, (double) v.getProperty ("feedback", 1.0));
    inputMonitorLevel = juce::jlimit (0.0, 1.0, (double) v.getProperty ("inputMonitorLevel", 1.0));
    metronomeOutput = (int) v.getProperty ("metronomeOutput", 0);
    midiMappings = v.getProperty ("midiMappings", {});
    lastProject = v.getProperty ("lastProject", "").toString();

    wantedMidiInputs.clear();
    if (const auto* list = v.getProperty ("midiInputs", {}).getArray())
        for (const auto& id : *list)
            wantedMidiInputs.add (id.toString());
    return true;
}

bool AppSettings::save (const juce::File& file) const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("audioDeviceState", audioDeviceState);
    o->setProperty ("calibrationMs", calibrationMs);
    o->setProperty ("maxClipSeconds", maxClipSeconds);
    o->setProperty ("feedback", feedback);
    o->setProperty ("inputMonitorLevel", inputMonitorLevel);
    o->setProperty ("metronomeOutput", metronomeOutput);
    o->setProperty ("midiMappings", midiMappings);
    o->setProperty ("lastProject", lastProject);

    juce::Array<juce::var> ids;
    for (const auto& id : wantedMidiInputs)
        ids.add (id);
    o->setProperty ("midiInputs", ids);

    file.getParentDirectory().createDirectory();
    return file.replaceWithText (juce::JSON::toString (juce::var (o)));   // writes a temp file and swaps it in
}
} // namespace lm
