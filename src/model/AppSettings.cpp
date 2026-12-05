#include "AppSettings.h"
#include "../engine/Types.h"

namespace lm
{
namespace
{
bool readRoutes (const juce::var& saved, AppSettings::MetronomeRoutes& routes)
{
    const auto* list = saved.getArray();
    if (list == nullptr || list->size() != kMetronomeRouteCount)
        return false;

    for (int i = 0; i < kMetronomeRouteCount; ++i)
    {
        const auto& item = list->getReference (i);
        const auto channels = juce::jlimit (1, 2, (int) item.getProperty ("channels", 2));
        routes[(size_t) i] = {
            juce::jlimit (0, kMaxDeviceChannels - channels, (int) item.getProperty ("channel", 0)),
            channels,
            juce::jlimit (-60.0f, 6.0f, (float) item.getProperty ("levelDb", 0.0)),
            (bool) item.getProperty ("enabled", false)
        };
    }
    return true;
}

juce::Array<juce::var> writeRoutes (const AppSettings::MetronomeRoutes& routes)
{
    juce::Array<juce::var> list;
    for (const auto& route : routes)
    {
        auto* destination = new juce::DynamicObject();
        destination->setProperty ("channel", route.channel);
        destination->setProperty ("channels", route.channels);
        destination->setProperty ("levelDb", route.levelDb);
        destination->setProperty ("enabled", route.enabled);
        list.add (juce::var (destination));
    }
    return list;
}
} // namespace

juce::File AppSettings::defaultFile()
{
    auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    folder = folder.getChildFile ("Application Support");
   #endif
    return folder.getChildFile ("LoopMind").getChildFile ("settings.json");
}

bool AppSettings::load()
{
    const auto file = defaultFile();
   #if JUCE_MAC
    if (! file.exists())
        return load (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                         .getChildFile ("LoopMind").getChildFile ("settings.json"));
   #endif
    return load (file);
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
    metronomeOutput = (int) v.getProperty ("metronomeOutput", -1);
    metronomeRouteDevice = v.getProperty ("metronomeRouteDevice", "").toString();
    metronomeRoutes = defaultMetronomeRoutes();
    hasMetronomeRoutes = readRoutes (v.getProperty ("metronomeRoutes", {}), metronomeRoutes);
    otherMetronomeRoutes.clear();
    const auto savedDevices = v.getProperty ("otherMetronomeRoutes", {});
    if (const auto* devices = savedDevices.getArray())
    {
        for (const auto& entry : *devices)
        {
            const auto device = entry.getProperty ("device", "").toString();
            MetronomeRoutes routes {};
            if (device.isNotEmpty() && device != metronomeRouteDevice
                && readRoutes (entry.getProperty ("routes", {}), routes))
                otherMetronomeRoutes.insert_or_assign (device, routes);
        }
    }
    midiMappings = v.getProperty ("midiMappings", {});
    lastProject = v.getProperty ("lastProject", "").toString();

    wantedMidiInputs.clear();
    if (const auto* list = v.getProperty ("midiInputs", {}).getArray())
        for (const auto& id : *list)
            wantedMidiInputs.add (id.toString());
    return true;
}

bool AppSettings::selectMetronomeRoutes (const juce::String& device, const MetronomeRoutes& defaults)
{
    if (hasMetronomeRoutes && metronomeRouteDevice == device)
        return false;

    if (hasMetronomeRoutes && metronomeRouteDevice.isNotEmpty())
        otherMetronomeRoutes.insert_or_assign (metronomeRouteDevice, metronomeRoutes);

    const auto saved = otherMetronomeRoutes.find (device);
    metronomeRoutes = saved == otherMetronomeRoutes.end() ? defaults : saved->second;
    if (saved != otherMetronomeRoutes.end())
        otherMetronomeRoutes.erase (saved);
    metronomeRouteDevice = device;
    hasMetronomeRoutes = true;
    return true;
}

void AppSettings::setMetronomeRoute (int index, MetronomeRoute route)
{
    if (index >= 0 && index < kMetronomeRouteCount)
    {
        metronomeRoutes[(size_t) index] = route;
        hasMetronomeRoutes = true;
    }
}

bool AppSettings::save (const juce::File& file) const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("audioDeviceState", audioDeviceState);
    o->setProperty ("calibrationMs", calibrationMs);
    o->setProperty ("maxClipSeconds", maxClipSeconds);
    o->setProperty ("feedback", feedback);
    o->setProperty ("inputMonitorLevel", inputMonitorLevel);
    if (hasMetronomeRoutes)
    {
        o->setProperty ("metronomeRouteDevice", metronomeRouteDevice);
        o->setProperty ("metronomeRoutes", writeRoutes (metronomeRoutes));
        juce::Array<juce::var> devices;
        for (const auto& [device, routes] : otherMetronomeRoutes)
        {
            auto* entry = new juce::DynamicObject();
            entry->setProperty ("device", device);
            entry->setProperty ("routes", writeRoutes (routes));
            devices.add (juce::var (entry));
        }
        o->setProperty ("otherMetronomeRoutes", devices);
    }
    else if (metronomeOutput >= 0)
    {
        o->setProperty ("metronomeOutput", metronomeOutput);
    }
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
