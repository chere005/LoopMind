#include "InstrumentTracks.h"
#include "../instruments/KeyboardHub.h"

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
    if (engine.getTrackInstrument (track) != nullptr)
        engine.setTrackInstrument (track, nullptr);
    engine.setTrackMidiInput (track, 0);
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
