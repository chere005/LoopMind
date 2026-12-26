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
    projectsDirectory = v.getProperty ("projectsDirectory", "").toString();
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
    lastKeyboard = v.getProperty ("lastKeyboard", "").toString();
    lastTrackInput.reset();
    if (const auto input = v.getProperty ("lastTrackInput", {}); input.isObject())
    {
        const auto channel = input.getProperty ("channel", {});
        const auto stereo = (bool) input.getProperty ("stereo", false);
        if ((channel.isInt() || channel.isInt64() || channel.isDouble())
            && (int) channel >= 0 && (int) channel + (stereo ? 1 : 0) < kMaxDeviceChannels)
            lastTrackInput = TrackInput { (int) channel, stereo };
    }
    boardSwitchScenes = false;   // A-D start on TRACKS (an older file's saved SCENES is ignored)
    boardTrackPage = juce::jlimit (0, kMaxTracks / 4 - 1, (int) v.getProperty ("boardTrackPage", 0));
    boardScenePage = juce::jlimit (0, kMaxScenes / 4 - 1, (int) v.getProperty ("boardScenePage", 0));
    fcbTrackPage = juce::jlimit (0, Fcb1010Profile::kNumPages - 1, (int) v.getProperty ("fcbTrackPage", 0));
    fcbScenePage = juce::jlimit (0, Fcb1010Profile::kNumPages - 1, (int) v.getProperty ("fcbScenePage", 0));
    boardMode = v.getProperty ("boardMode", "looper").toString() == "pedalboard" ? BoardMode::Pedalboard : BoardMode::Loop;
    panes = PaneLayout::fromVar (v.getProperty ("panes", {}), boardMode);
    songMode = v.getProperty ("appMode", "loop").toString() == "song";
    footerBoard = footerBoardFromId (v.getProperty ("footerBoard", "auto").toString());
    pressMode = v.getProperty ("pressMode", "mute").toString() == "overdub" ? PressMode::Overdub : PressMode::Mute;
    {
        const auto timing = v.getProperty ("muteTiming", "instant").toString();
        muteTiming = timing == "beat" ? MuteTiming::NextBeat : timing == "bar" ? MuteTiming::NextBar : MuteTiming::Instant;
    }
    recordHoldSeconds = clampRecordHoldSeconds ((double) v.getProperty ("recordHoldSeconds", kDefaultRecordHoldSeconds));
    sceneSwitch = v.getProperty ("sceneSwitch", "loopEnd").toString() == "immediate" ? SceneSwitch::Immediate : SceneSwitch::LoopEnd;
    boardStompsRead = v.getProperty ("boardStomps", {}).clone();
    boardStomps = BoardStomps::appFromVar (boardStompsRead);
    updateAutoCheck = (bool) v.getProperty ("updateAutoCheck", true);
    updateSkippedVersion = v.getProperty ("updateSkippedVersion", "").toString();
    wantedMidiInputs.clear();
    if (const auto* list = v.getProperty ("midiInputs", {}).getArray())
        for (const auto& id : *list)
            wantedMidiInputs.add (id.toString());
    knownMidiInputs.clear();
    if (const auto* list = v.getProperty ("knownMidiInputs", {}).getArray())
        for (const auto& id : *list)
            knownMidiInputs.add (id.toString());
    takeMidiInputsFromDeviceState();
    keyboardControls = v.getProperty ("keyboardControls", {});
    lastInstrument = v.getProperty ("lastInstrument", "").toString();
    return true;
}

void AppSettings::takeMidiInputsFromDeviceState()
{
    const auto state = juce::parseXML (audioDeviceState);
    if (state == nullptr)
        return;
    bool changed = false;
    while (auto* input = state->getChildByName ("MIDIINPUT"))
    {
        // one the lists never saw is kept; one they know and do not want was turned off
        const auto name = input->getStringAttribute ("name");
        if (name.isNotEmpty() && ! knownMidiInputs.contains (name))
            wantedMidiInputs.addIfNotAlreadyThere (name);
        state->removeChildElement (input, true);
        changed = true;
    }
    for (const auto* output : { "defaultMidiOutput", "defaultMidiOutputDevice" })
        if (state->hasAttribute (output))
        {
            state->removeAttribute (output);
            changed = true;
        }
    if (changed)
        audioDeviceState = state->toString();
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

TrackInput AppSettings::newTrackInput (TrackInput selectedTrack,
                                       const std::function<bool (TrackInput)>& available) const
{
    const auto usable = [&] (TrackInput input)
    {
        return input.channel >= 0 && input.channel + (input.stereo ? 1 : 0) < kMaxDeviceChannels
               && (! available || available (input));
    };
    if (lastTrackInput && usable (*lastTrackInput))
        return *lastTrackInput;
    if (usable (selectedTrack))
        return selectedTrack;
    // never default to an input the device has disabled: the first enabled one
    for (int channel = 0; channel < kMaxDeviceChannels; ++channel)
        if (usable ({ channel, false }))
            return { channel, false };
    return {};
}

bool AppSettings::save (const juce::File& file) const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("audioDeviceState", audioDeviceState);
    o->setProperty ("calibrationMs", calibrationMs);
    o->setProperty ("projectsDirectory", projectsDirectory);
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
    o->setProperty ("lastKeyboard", lastKeyboard);
    if (lastTrackInput)
    {
        auto* input = new juce::DynamicObject();
        input->setProperty ("channel", lastTrackInput->channel);
        input->setProperty ("stereo", lastTrackInput->stereo);
        o->setProperty ("lastTrackInput", juce::var (input));
    }
    o->setProperty ("boardTrackPage", boardTrackPage);
    o->setProperty ("boardScenePage", boardScenePage);
    o->setProperty ("fcbTrackPage", fcbTrackPage);
    o->setProperty ("fcbScenePage", fcbScenePage);
    o->setProperty ("boardMode", boardMode == BoardMode::Pedalboard ? "pedalboard" : "looper");
    o->setProperty ("panes", panes.toVar());
    o->setProperty ("appMode", songMode ? "song" : "loop");
    o->setProperty ("footerBoard", footerBoardId (footerBoard));
    o->setProperty ("pressMode", pressMode == PressMode::Overdub ? "overdub" : "mute");
    o->setProperty ("muteTiming", muteTiming == MuteTiming::NextBeat ? "beat" : muteTiming == MuteTiming::NextBar ? "bar" : "instant");
    o->setProperty ("recordHoldSeconds", recordHoldSeconds);
    o->setProperty ("sceneSwitch", sceneSwitch == SceneSwitch::Immediate ? "immediate" : "loopEnd");
    o->setProperty ("boardStomps", BoardStomps::appToVar (boardStomps, boardStompsRead));
    o->setProperty ("updateAutoCheck", updateAutoCheck);
    if (updateSkippedVersion.isNotEmpty())
        o->setProperty ("updateSkippedVersion", updateSkippedVersion);
    juce::Array<juce::var> ids;
    for (const auto& id : wantedMidiInputs)
        ids.add (id);
    o->setProperty ("midiInputs", ids);
    juce::Array<juce::var> known;
    for (const auto& id : knownMidiInputs)
        known.add (id);
    o->setProperty ("knownMidiInputs", known);
    if (! keyboardControls.isVoid())
        o->setProperty ("keyboardControls", keyboardControls);
    if (lastInstrument.isNotEmpty())
        o->setProperty ("lastInstrument", lastInstrument);

    file.getParentDirectory().createDirectory();
    return file.replaceWithText (juce::JSON::toString (juce::var (o)));   // writes a temp file and swaps it in
}
} // namespace lm
