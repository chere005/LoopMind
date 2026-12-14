#include "InstrumentTracks.h"
#include "FxPresets.h"
#include "../instruments/KeyboardHub.h"

#include <algorithm>
#include <cstring>

namespace lm
{
namespace InstrumentTracks
{
FxStackConfig defaultFx (InstrumentEngine engine)
{
    // the fixed track chain with no guitar stages on: EQ (and a compressor for the pads);
    // delay and reverb are there, off, one click away
    auto stack = trackChain();
    stack[(size_t) TrackSlot::Eq1].bypassed = false;
    if (engine == InstrumentEngine::Pads)
        stack[(size_t) TrackSlot::Compressor].bypassed = false;
    return stack;
}

void setInstrument (Engine& engine, ProjectInfo& info, int track, int presetIndex, const float* macros, bool freshFx)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    presetIndex = juce::jlimit (0, InstrumentPresets::count() - 1, presetIndex);
    auto* current = engine.getTrackInstrument (track);
    if (current != nullptr && ! current->isPlugin() && current->getPresetIndex() != presetIndex && current->selectVariant (presetIndex))
    {
        // a pads bank: same instrument, new bank
    }
    else if (current == nullptr || current->isPlugin() || current->getPresetIndex() != presetIndex)
    {
        auto instrument = createInstrument (presetIndex);
        if (macros != nullptr)
            for (int i = 0; i < kInstrumentMacros; ++i)
                instrument->setMacro (i, macros[i]);
        engine.setTrackInstrument (track, std::move (instrument));
        current = nullptr;
    }
    if (current != nullptr && macros != nullptr)
        for (int i = 0; i < kInstrumentMacros; ++i)
            current->setMacro (i, macros[i]);

    if (freshFx)
    {
        info.trackFx[(size_t) track] = defaultFx (InstrumentPresets::get (presetIndex).engine);
        for (auto& scene : info.sceneTrackFx[(size_t) track])
            scene.reset();
        info.applyFxStack (engine, MixerStripKind::Track, track);
        for (int scene = 0; scene < kMaxScenes; ++scene)
            info.applyFxStack (engine, MixerStripKind::Track, track, scene);
    }
}

void clearInstrument (Engine& engine, int track)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    if (engine.getTrackInstrument (track) != nullptr)
        engine.setTrackInstrument (track, nullptr);
    engine.setTrackMidiInput (track, 0);
    engine.trackParams (track).instrumentOn.store (true);
}

const char* pickerCategoryName (PickerCategory category) noexcept
{
    switch (category)
    {
        case PickerCategory::Pianos:    return "Pianos";
        case PickerCategory::Organs:    return "Organs";
        case PickerCategory::Synths:    return "Synths";
        case PickerCategory::MoogStyle: return "Moog-style";
        case PickerCategory::PadsDrums: return "Pads / Drums";
        case PickerCategory::Plugins:   return "Plugins";
        case PickerCategory::Count:     break;
    }
    return "";
}

PickerCategory pickerCategory (int presetIndex) noexcept
{
    const auto& p = InstrumentPresets::get (presetIndex);
    if (p.engine == InstrumentEngine::Pads)
        return PickerCategory::PadsDrums;
    if (p.engine == InstrumentEngine::Organ)
        return PickerCategory::Organs;
    if (std::strcmp (p.category, "Ladder synths") == 0)
        return PickerCategory::MoogStyle;
    if (std::strcmp (p.category, "Synths") == 0)
        return PickerCategory::Synths;
    return PickerCategory::Pianos;
}

std::vector<int> presetsIn (PickerCategory category)
{
    std::vector<int> list;
    if (category == PickerCategory::Plugins || category == PickerCategory::Count)
        return list;
    for (int i = 0; i < InstrumentPresets::count(); ++i)
        if (pickerCategory (i) == category)
            list.push_back (i);
    return list;
}

std::vector<int> pickerOrder()
{
    std::vector<int> order;
    for (int c = 0; c < (int) PickerCategory::Plugins; ++c)
        for (auto preset : presetsIn ((PickerCategory) c))
            order.push_back (preset);
    return order;
}

bool chooseSlot (Engine& engine, ProjectInfo& info, int track, int presetIndex)
{
    if (track < 0 || track >= kMaxTracks)
        return false;
    auto* current = engine.getTrackInstrument (track);
    auto& params = engine.trackParams (track);
    if (presetIndex < 0)
    {
        if (current == nullptr)
            return false;
        clearInstrument (engine, track);
        info.trackMidiInputs[(size_t) track].clear();
        // back to the audio input it had (an input lost along the way: the first one)
        if (params.inputChannel.load() < 0 || params.inputChannel.load() >= kMaxDeviceChannels)
            params.inputChannel.store (0);
        // its MON as an audio track: off when the player had it off. Else it takes the input back
        // when it is the selected track (the board's live track: you hear what you play through
        // it), otherwise only when no other track monitors that input (the rule of a track moved
        // onto an input: the selected track keeps what the board edits)
        const auto& stashed = info.audioFxBeforeInstrument[(size_t) track];
        if (stashed && stashed->monitor && ! *stashed->monitor)
            engine.setTrackMonitor (track, false);
        else if (engine.transport().selectedTrack.load() == track)
            engine.setTrackMonitor (track, true);
        else
            engine.setTrackInput (track, params.inputChannel.load(), params.stereoInput.load());
        // the FX it had as an audio track (the guitar's amp / cab), when it became an
        // instrument track in place
        if (auto& stash = info.audioFxBeforeInstrument[(size_t) track])
        {
            info.trackFx[(size_t) track] = std::move (stash->track);
            info.sceneTrackFx[(size_t) track] = std::move (stash->scenes);
            // its user plugins too, when the track no longer holds the ones it had (comparing
            // what would be saved: the same plugins are not loaded again)
            const auto& hooks = FxPresets::pluginHooks();
            if (stash->plugins.isArray() && stash->plugins.size() > 0 && hooks.apply
                 && (! hooks.capture || juce::JSON::toString (hooks.capture (track), true) != juce::JSON::toString (stash->plugins, true)))
                hooks.apply (track, stash->plugins);
            stash.reset();
            info.applyFxStack (engine, MixerStripKind::Track, track);
            for (int scene = 0; scene < kMaxScenes; ++scene)
                info.applyFxStack (engine, MixerStripKind::Track, track, scene);
        }
        else
        {
            // It never was an audio track here (created as an instrument track, or a project
            // saved before the stash was): the instrument's chain is not an audio sound. The
            // track starts over with no FX, and the board gives it the sound a new track would
            // get (BoardController::update). Its user plugins stay.
            info.trackFx[(size_t) track] = trackChain();
            info.sceneTrackFx[(size_t) track] = {};
            info.wantsAudioSound[(size_t) track] = true;
            info.applyFxStack (engine, MixerStripKind::Track, track);
            for (int scene = 0; scene < kMaxScenes; ++scene)
                info.applyFxStack (engine, MixerStripKind::Track, track, scene);
        }
        return true;
    }
    presetIndex = juce::jlimit (0, InstrumentPresets::count() - 1, presetIndex);
    const bool changed = current == nullptr || current->isPlugin() || current->getPresetIndex() != presetIndex
                         || ! params.instrumentOn.load();
    // an audio track becoming an instrument track that monitored its input: a track that stays on
    // that input takes the monitor over (the board moves there, and the player still hears it)
    int successor = -1;
    if (current == nullptr && params.monitor.load())
        successor = engine.monitorSuccessor (track, engine.transport().numTracks.load(), engine.transport().liveTrack.load());
    if (current == nullptr)
    {
        info.wantsAudioSound[(size_t) track] = false;
        // an audio track becoming an instrument track: keep its FX to go back to. What it plays
        // now, not the stored copy: the board's switches, the pedal and TAP act on the live
        // chain on the audio thread (ProjectIO::liveTrackFx, what Save preset writes)
        ProjectInfo::AudioFxStash stash;
        stash.track = ProjectIO::liveTrackFx (engine, info, track, -1);
        for (int scene = 0; scene < kMaxScenes; ++scene)
            if (info.sceneTrackFx[(size_t) track][(size_t) scene])
                stash.scenes[(size_t) scene] = ProjectIO::liveTrackFx (engine, info, track, scene);
        // its MON: on, or off by the player. Off because another track on its input holds it (the
        // rule's doing, not the player's) is not kept: going back, the track follows the rule
        bool heldElsewhere = false;
        for (int t = 0, n = engine.transport().numTracks.load(); t < n && ! heldElsewhere; ++t)
        {
            const auto& other = engine.trackParams (t);
            heldElsewhere = t != track && engine.getTrackInstrument (t) == nullptr && other.monitor.load()
                            && other.inputChannel.load() == params.inputChannel.load()
                            && other.stereoInput.load() == params.stereoInput.load();
        }
        if (params.monitor.load() || ! heldElsewhere)
            stash.monitor = params.monitor.load();
        // and its user plugins (a plugin amp), as a preset keeps them: they stay on the track,
        // the copy is what a + Track beside it gets and what "Back to an audio input" restores
        if (const auto& hooks = FxPresets::pluginHooks(); hooks.capture)
            if (const auto plugins = hooks.capture (track); plugins.isArray() && plugins.size() > 0)
                stash.plugins = plugins;
        info.audioFxBeforeInstrument[(size_t) track] = std::move (stash);
    }
    setInstrument (engine, info, track, presetIndex, nullptr, current == nullptr);
    params.instrumentOn.store (true);
    if (successor >= 0)
        engine.setTrackMonitor (successor, true);
    if (current == nullptr)
        params.monitor.store (true);   // a keys track has no input to share: it is heard (the rule may have turned its MON off as an audio track)
    return changed;
}

void setSlotOn (Engine& engine, int track, bool on)
{
    if (track >= 0 && track < kMaxTracks)
        engine.trackParams (track).instrumentOn.store (on);
}

bool isSlotOn (const Engine& engine, int track)
{
    return track >= 0 && track < kMaxTracks && engine.trackParams (track).instrumentOn.load();
}

int stepPreset (Engine& engine, ProjectInfo& info, int track, int step)
{
    auto* current = engine.getTrackInstrument (track);
    if (current == nullptr || current->isPlugin() || step == 0)
        return -1;
    const auto order = pickerOrder();
    const auto it = std::find (order.begin(), order.end(), current->getPresetIndex());
    const auto at = it == order.end() ? 0 : (int) (it - order.begin());
    const auto count = (int) order.size();
    const auto next = order[(size_t) (((at + step) % count + count) % count)];
    setInstrument (engine, info, track, next, nullptr, false);
    return next;
}

int keysTrack (const Engine& engine)
{
    const auto n = juce::jlimit (1, kMaxTracks, engine.transport().numTracks.load());
    const auto selected = juce::jlimit (0, n - 1, engine.transport().selectedTrack.load());
    if (engine.getTrackInstrument (selected) != nullptr)
        return selected;
    const auto focus = engine.keyboardHub().getFocusTrack();
    if (focus >= 0 && focus < n && engine.getTrackInstrument (focus) != nullptr)
        return focus;
    return selected;
}

bool isLegacyVar (const juce::var& v)
{
    return v.isObject() && ! v.hasProperty ("slot");
}

bool addInstrumentTrack (Engine& engine, ProjectInfo& info, int presetIndex, int& created, juce::String& error)
{
    const auto& ts = engine.transport();
    const auto target = ts.numTracks.load();
    if (target >= kMaxTracks)
    {
        error = "All " + juce::String (kMaxTracks) + " tracks are in use.";
        return false;
    }
    for (int scene = 0; scene < kMaxScenes; ++scene)
        if (engine.slotStatus (target, scene).getState() != ClipState::Empty)
        {
            error = "Track " + juce::String (target + 1) + " still holds clips, so it cannot be reused.";
            return false;
        }

    const auto& preset = InstrumentPresets::get (presetIndex);
    auto& tp = engine.trackParams (target);
    tp.monitor.store (true);
    tp.liveFx.store (true);
    tp.replayFx.store (true);
    tp.mute.store (false);
    tp.solo.store (false);
    info.trackNames[(size_t) target] = preset.engine == InstrumentEngine::Pads ? juce::String ("Pads") : juce::String (preset.name);
    info.clipNames[(size_t) target] = {};
    info.audioFxBeforeInstrument[(size_t) target].reset();
    info.wantsAudioSound[(size_t) target] = false;
    engine.setTrackMidiInput (target, 0);
    setInstrument (engine, info, target, presetIndex, nullptr, true);

    Command grid;
    grid.type = Command::Type::SetGridSize;
    grid.track = target + 1;
    grid.scene = ts.numScenes.load();
    engine.post (grid);
    Command select;
    select.type = Command::Type::Select;
    select.track = target;
    select.scene = ts.selectedScene.load();
    engine.post (select);
    created = target;
    return true;
}

juce::var toVar (const Engine& engine, const ProjectInfo& info, int track)
{
    const auto* instrument = engine.getTrackInstrument (track);
    if (instrument == nullptr)
        return {};
    auto* o = new juce::DynamicObject();
    o->setProperty ("slot", 1);   // the instrument slot (not the input selector of older files)
    o->setProperty ("on", engine.trackParams (track).instrumentOn.load());
    if (instrument->isPlugin() && pluginHooks().save)
        o->setProperty ("plugin", pluginHooks().save (*instrument));
    o->setProperty ("preset", juce::String (instrument->preset().id));
    juce::Array<juce::var> macros;
    for (int i = 0; i < kInstrumentMacros; ++i)
        macros.add (instrument->getMacro (i));
    o->setProperty ("macros", macros);
    if (info.trackMidiInputs[(size_t) track].isNotEmpty())
        o->setProperty ("midiIn", info.trackMidiInputs[(size_t) track]);
    return juce::var (o);
}

void fromVar (Engine& engine, ProjectInfo& info, int track, const juce::var& v)
{
    if (! v.isObject())
    {
        clearInstrument (engine, track);
        info.trackMidiInputs[(size_t) track].clear();
        return;
    }
    auto index = InstrumentPresets::indexOf (v.getProperty ("preset", "").toString().toRawUTF8());
    if (index < 0)
        index = InstrumentPresets::defaultIndex();
    std::array<float, kInstrumentMacros> macros {};
    const auto& defaults = InstrumentPresets::get (index).macroDefaults;
    const auto* list = v.getProperty ("macros", {}).getArray();
    for (int i = 0; i < kInstrumentMacros; ++i)
        macros[(size_t) i] = list != nullptr && i < list->size() ? (float) (double) list->getReference (i) : defaults[(size_t) i];
    const auto plugin = v.getProperty ("plugin", {});
    std::unique_ptr<Instrument> hosted;
    if (plugin.isObject() && pluginHooks().load)
        hosted = pluginHooks().load (plugin);
    if (hosted != nullptr)
        engine.setTrackInstrument (track, std::move (hosted));
    else
        setInstrument (engine, info, track, index, macros.data(), false);
    info.trackMidiInputs[(size_t) track] = v.getProperty ("midiIn", "").toString();
    engine.setTrackMidiInput (track, info.trackMidiInputs[(size_t) track].isEmpty()
                                         ? 0u : midiDeviceId (info.trackMidiInputs[(size_t) track]));
    auto& params = engine.trackParams (track);
    params.instrumentOn.store ((bool) v.getProperty ("on", true));
    if (isLegacyVar (v))
    {
        // Saved when the instrument was picked in the input selector: it moves into the
        // slot, switched on, and the track keeps a real audio input for "None" (the old
        // selector could leave it without one).
        if (params.inputChannel.load() < 0 || params.inputChannel.load() >= kMaxDeviceChannels)
            params.inputChannel.store (0);
    }
}

void copy (Engine& engine, ProjectInfo& info, int source, int target)
{
    fromVar (engine, info, target, toVar (engine, info, source));
}

juce::String describe (const Engine& engine, int track)
{
    const auto* instrument = engine.getTrackInstrument (track);
    return instrument != nullptr ? juce::String::fromUTF8 (instrument->displayName()) : juce::String();
}

PluginHooks& pluginHooks()
{
    static PluginHooks hooks;
    return hooks;
}
} // namespace InstrumentTracks
} // namespace lm
