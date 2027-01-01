#include "InstrumentTracks.h"
#include "FxPresets.h"
#include "SceneState.h"
#include "VocalStyles.h"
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

/** The instrument can play the preset as it is (the same sound, or another bank of the pads). */
static bool plays (const Instrument* instrument, int presetIndex)
{
    return instrument != nullptr && ! instrument->isPlugin()
        && (instrument->getPresetIndex() == presetIndex
            || (instrument->isPads() && InstrumentPresets::get (presetIndex).engine == InstrumentEngine::Pads));
}

void setInstrument (Engine& engine, ProjectInfo& info, int track, int presetIndex, const float* macros, bool freshFx, int scene)
{
    const auto active = SceneStates::follow (engine, info);
    if (track < 0 || track >= kMaxTracks || scene >= kMaxScenes)
        return;
    if (scene < 0)
        scene = active;
    presetIndex = juce::jlimit (0, InstrumentPresets::count() - 1, presetIndex);
    const auto* current = engine.getSceneInstrument (track, scene);
    auto values = engine.sceneValues (track, scene);
    if (current == nullptr || current->isPlugin() || current->getPresetIndex() != presetIndex)
    {
        if (! plays (current, presetIndex))
        {
            std::shared_ptr<InputProcessor> instrument;
            for (int s = 0; s < kMaxScenes && instrument == nullptr; ++s)
                if (s != scene && plays (engine.getSceneInstrument (track, s), presetIndex))
                    instrument = engine.sceneInstrument (track, s);
            if (instrument == nullptr)
                instrument = createInstrument (presetIndex);
            engine.setSceneInstrument (track, scene, std::move (instrument));
            values.macros = InstrumentPresets::get (presetIndex).macroDefaults;
        }
        values.preset = presetIndex;
    }
    if (macros != nullptr)
        std::copy_n (macros, kInstrumentMacros, values.macros.begin());
    if (freshFx)
    {
        const auto stack = defaultFx (InstrumentPresets::get (presetIndex).engine);
        values.fx = {};
        values.fx.count = std::min ((int) stack.size(), kMaxFxSlots);
        std::copy_n (stack.begin(), values.fx.count, values.fx.slots.begin());
        if (scene == active)
            info.trackFx[(size_t) track] = stack;
    }
    // the instrument's chain is in the engine from here on (an audio track has none)
    if (scene == active)
        info.applyFxStack (engine, MixerStripKind::Track, track);
    else
        SceneStates::ensureChain (engine, track);
    if (scene == active && ! freshFx)
        values.fx = engine.sceneValues (track, scene).fx;
    engine.setSceneValues (track, scene, values);
}

void clearInstrument (Engine& engine, int track)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    if (engine.playsInstrumentAnywhere (track))
        engine.setTrackInstrument (track, nullptr);
    for (int s = 0; s < kMaxScenes; ++s)
    {
        auto values = engine.sceneValues (track, s);
        values.midiInput = 0;
        values.on = true;
        values.pan = 0.0f;
        engine.setSceneValues (track, s, values);
    }
    engine.setMonitorOfKind (track, true, true);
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

const char* pickerShortName (int presetIndex, bool narrow) noexcept
{
    if (presetIndex >= kVocoderChoice)
        return juce::String (soundName (presetIndex)) == "Vocoder choir" ? "Choir" : soundName (presetIndex);
    struct Short { const char* id; const char* name; const char* narrow = nullptr; };
    static constexpr Short kShort[] {
        { "grand", "Concert" }, { "grand-bright", "Bright" }, { "grand-mellow", "Mellow" },
        { "ep-tine", "Tine EP" }, { "ep-suitcase", "Suitcase" }, { "ep-reed", "Reed EP" },
        { "organ-jazz", "Jazz" }, { "organ-rock", "Rock" }, { "organ-full", "Full" },
        { "pad-analog", "Analog Pad", "Pad" }, { "strings", "Strings" }, { "lead-super", "Super Lead", "Super" }, { "lead-poly", "Poly Lead", "Poly" },
        { "bass-sub", "Sub Bass", "Sub" }, { "bass-analog", "Analog Bass", "Bass" }, { "pluck", "Pluck" },
        { "ladder-bass", "Bass" }, { "ladder-lead", "Mono Lead", "Mono" }, { "ladder-scream", "Sync Lead", "Sync" }, { "ladder-brass", "Brass" },
        { "ladder-pad", "Wobble Pad", "Wobble" },
        { "pads-analog", "Analog" }, { "pads-acoustic", "Acoustic" }, { "pads-electro", "Electro" },
        { "pads-bass", "Bass" }, { "pads-stabs", "Chords" }, { "pads-drums-bass", "Kit+Bass" },
    };
    const auto& p = InstrumentPresets::get (presetIndex);
    for (const auto& s : kShort)
        if (std::strcmp (s.id, p.id) == 0)
            return narrow && s.narrow != nullptr ? s.narrow : s.name;
    return p.name;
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

void leaveInstrument (Engine& engine, ProjectInfo& info, int track, int scene)
{
    const auto active = SceneStates::follow (engine, info);
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return;
    auto& params = engine.trackParams (track);
    if (scene == active && engine.getTrackInstrument (track) != nullptr)
        engine.setMonitorOfKind (track, true, params.monitor.load());
    // the instrument goes before its FX: the audio thread holds those while it fades out
    engine.setSceneInstrument (track, scene, nullptr);
    auto values = engine.sceneValues (track, scene);
    values.midiInput = 0;
    values.on = true;
    values.pan = 0.0f;
    engine.setSceneValues (track, scene, values);
    (scene == active ? info.trackMidiInputs[(size_t) track] : info.sceneTracks[(size_t) track][(size_t) scene].midiInput).clear();
    if (scene == active)
    {
        // back to the audio input it had (an input lost along the way: the first one)
        if (params.inputChannel.load() < 0 || params.inputChannel.load() >= kMaxDeviceChannels)
            params.inputChannel.store (0);
        // its MON as an audio track: off when the player had it off. Else it takes the input
        // back when it is the selected track (you hear what you play through it), otherwise
        // only when no other track monitors that input (the rule of a track moved onto an input)
        auto& before = info.audioMonitorBeforeInstrument[(size_t) track];
        if (before && ! *before)
            engine.setTrackMonitor (track, false);
        else if (engine.transport().selectedTrack.load() == track)
            engine.setTrackMonitor (track, true);
        else
            engine.setTrackInput (track, params.inputChannel.load(), params.stereoInput.load());
        before.reset();
        // The instrument's FX and plugins belonged to the instrument: an audio track has none.
        // It records its input (the input chain's output on the board input). The loops the
        // instrument left are finished audio.
        info.trackFx[(size_t) track] = trackChain();
        info.applyFxStack (engine, MixerStripKind::Track, track);
    }
    SceneStates::loadPlugins (engine, track, scene, {});
    values = engine.sceneValues (track, scene);
    values.liveFx = SceneValues {}.liveFx;
    engine.setSceneValues (track, scene, values);
}

int becomeInstrument (Engine& engine, ProjectInfo& info, int track, int scene)
{
    const auto active = SceneStates::follow (engine, info);
    if (track < 0 || track >= kMaxTracks || scene != active)
        return -1;
    auto& params = engine.trackParams (track);
    // an audio track becoming an instrument track that monitored its input: a track that stays on
    // that input takes the monitor over (the board moves there, and the player still hears it)
    int successor = -1;
    if (params.monitor.load())
        successor = engine.monitorSuccessor (track, engine.transport().numTracks.load(), engine.transport().selectedTrack.load());
    // its MON as an audio track, to go back to: on, or off by the player. Off because another
    // track on its input holds it (the rule's doing, not the player's) is not kept: going
    // back, the track follows the rule
    bool heldElsewhere = false;
    for (int t = 0, n = engine.transport().numTracks.load(); t < n && ! heldElsewhere; ++t)
    {
        const auto& other = engine.trackParams (t);
        heldElsewhere = t != track && engine.getTrackInstrument (t) == nullptr && other.monitor.load()
                        && other.inputChannel.load() == params.inputChannel.load()
                        && other.stereoInput.load() == params.stereoInput.load();
    }
    auto& before = info.audioMonitorBeforeInstrument[(size_t) track];
    before.reset();
    if (params.monitor.load() || ! heldElsewhere)
        before = params.monitor.load();
    engine.setMonitorOfKind (track, false, params.monitor.load());   // (its scenes where it stays an audio track)
    return successor;
}

void becameInstrument (Engine& engine, int track, int scene, int successor)
{
    if (scene != engine.stateScene())
        return;
    if (successor >= 0)
        engine.lendMonitor (track, successor);   // (until the track is an audio track again)
    engine.setMonitorOfKind (track, true, true);   // a keys track has no input to share: it is heard (the rule may have turned its MON off as an audio track)
}

bool chooseSlot (Engine& engine, ProjectInfo& info, int track, int presetIndex)
{
    if (track < 0 || track >= kMaxTracks)
        return false;
    const auto scene = SceneStates::follow (engine, info);
    const auto* current = engine.getTrackInstrument (track);
    if (presetIndex < 0)
    {
        if (current == nullptr)
            return false;
        leaveInstrument (engine, info, track, scene);
        return true;
    }
    auto& params = engine.trackParams (track);
    presetIndex = juce::jlimit (0, InstrumentPresets::count() - 1, presetIndex);
    const bool changed = current == nullptr || current->isPlugin() || current->getPresetIndex() != presetIndex
                         || ! params.instrumentOn.load();
    const bool wasAudio = current == nullptr;
    const auto successor = wasAudio ? becomeInstrument (engine, info, track, scene) : -1;
    setInstrument (engine, info, track, presetIndex, nullptr, wasAudio);
    params.instrumentOn.store (true);
    if (wasAudio)
        becameInstrument (engine, track, scene, successor);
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

std::vector<int> vocoderChoices()
{
    auto choices = VocalStyles::keyed();
    for (auto& c : choices)
        c += kVocoderChoice;
    return choices;
}

int vocoderChoice (const Engine& engine, const ProjectInfo& info, int track)
{
    if (! engine.playsVocoder (track))
        return -1;
    const auto& styles = VocalStyles::all();
    const auto& name = info.vocalStyle[(size_t) track];
    for (size_t i = 0; i < styles.size(); ++i)
        if (! styles[i].stack[VocalSlot::Vocoder].bypassed && (name == styles[i].name || (name.isEmpty() && info.vocalFx[(size_t) track] == styles[i].stack)))
            return kVocoderChoice + (int) i;
    return kVocoderChoice + (int) styles.size();
}

const char* soundName (int choice) noexcept
{
    if (choice < kVocoderChoice)
        return InstrumentPresets::get (choice).name;
    const auto& styles = VocalStyles::all();
    const auto index = (size_t) (choice - kVocoderChoice);
    return index < styles.size() ? styles[index].name : "Vocoder";
}

bool takeRunning (const Engine& engine, int track)
{
    for (int scene = 0; scene < kMaxScenes; ++scene)
    {
        const auto& slot = engine.slotStatus (track, scene);
        const auto state = slot.getState();
        if (state == ClipState::ArmedRecord || state == ClipState::Recording || state == ClipState::Overdubbing
            || slot.getPending() == Pending::Record || slot.capturing.load())
            return true;
    }
    return false;
}

bool chooseVocoder (Engine& engine, ProjectInfo& info, int track, int choice)
{
    const auto index = choice - kVocoderChoice;
    if (track < 0 || track >= kMaxTracks || index < 0 || index >= (int) VocalStyles::all().size() || takeRunning (engine, track))
        return false;
    chooseSlot (engine, info, track, kNoInstrument);
    const auto& style = VocalStyles::all()[(size_t) index];
    info.setVocalStack (engine, track, style.stack, style.name);
    engine.clearVocoderKeys (track);
    return true;
}

int stepPreset (Engine& engine, ProjectInfo& info, int track, int step)
{
    if (const auto now = vocoderChoice (engine, info, track); now >= 0 && step != 0)
    {
        const auto choices = vocoderChoices();
        const auto count = (int) choices.size();
        const auto at = (int) (std::find (choices.begin(), choices.end(), now) - choices.begin());
        const auto next = choices[(size_t) (at == count ? 0 : ((at + step) % count + count) % count)];
        const auto& style = VocalStyles::all()[(size_t) (next - kVocoderChoice)];
        info.setVocalStack (engine, track, style.stack, style.name);
        return next;
    }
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
    const auto selected = engine.trackSlots().nearest (juce::jlimit (0, n - 1, engine.transport().selectedTrack.load()));
    if (engine.getTrackInstrument (selected) != nullptr || engine.vocoderKeysTrack() == selected)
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

bool addInstrumentTrack (Engine& engine, ProjectInfo& info, int presetIndex, int& created, juce::String& error, int from)
{
    const auto& ts = engine.transport();
    const auto slots = engine.trackSlots();
    const auto target = slots.free (from);
    if (target < 0)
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
    // on the board input, as an added audio track: "Back to an audio input" then records the input chain
    const auto board = engine.boardInput();
    tp.inputChannel.store (board.channel);
    tp.stereoInput.store (board.stereo);
    tp.monitor.store (true);
    tp.liveFx.store (true);
    tp.mute.store (false);
    tp.solo.store (false);
    info.trackNames[(size_t) target] = preset.engine == InstrumentEngine::Pads ? juce::String ("Pads") : juce::String (preset.name);
    info.clipNames[(size_t) target] = {};
    SceneStates::clear (engine, info, target, SceneStates::kEveryScene);
    setInstrument (engine, info, target, presetIndex, nullptr, true);
    SceneStates::spread (engine, info, target);   // a new track is an instrument track in every scene

    engine.setTrackSlots (slots.with (target), ts.numScenes.load());
    Command select;
    select.type = Command::Type::Select;
    select.track = target;
    select.scene = ts.selectedScene.load();
    engine.post (select);
    created = target;
    return true;
}

juce::var toVar (const Engine& engine, const ProjectInfo& info, int track, int scene, const juce::var& plugin)
{
    if (scene < 0)
        scene = engine.stateScene();
    const auto* instrument = engine.getSceneInstrument (track, scene);
    if (instrument == nullptr)
        return {};
    const auto values = engine.sceneValues (track, scene);
    auto* o = new juce::DynamicObject();
    o->setProperty ("slot", 1);   // the instrument slot (not the input selector of older files)
    o->setProperty ("on", values.on);
    if (instrument->isPlugin() && pluginHooks().save)
        o->setProperty ("plugin", plugin.isObject() ? plugin : pluginHooks().save (*instrument));
    const auto preset = instrument->isPlugin() || values.preset < 0 ? instrument->getPresetIndex() : values.preset;
    o->setProperty ("preset", juce::String (InstrumentPresets::get (preset).id));
    juce::Array<juce::var> macros;
    for (const auto macro : values.macros)
        macros.add (macro);
    o->setProperty ("macros", macros);
    if (values.pan != 0.0f)
        o->setProperty ("pan", values.pan);
    const auto& midiIn = scene == info.viewScene ? info.trackMidiInputs[(size_t) track]
                                                 : info.sceneTracks[(size_t) track][(size_t) scene].midiInput;
    if (midiIn.isNotEmpty())
        o->setProperty ("midiIn", midiIn);
    return juce::var (o);
}

void fromVar (Engine& engine, ProjectInfo& info, int track, const juce::var& v, int scene)
{
    const auto active = SceneStates::follow (engine, info);
    if (track < 0 || track >= kMaxTracks || scene >= kMaxScenes)
        return;
    const bool named = scene >= 0;
    if (! named)
        scene = active;
    auto& midiIn = scene == active ? info.trackMidiInputs[(size_t) track] : info.sceneTracks[(size_t) track][(size_t) scene].midiInput;
    if (! v.isObject())
    {
        engine.setSceneInstrument (track, scene, nullptr);
        auto values = engine.sceneValues (track, scene);
        values.midiInput = 0;
        values.on = true;
        values.pan = 0.0f;
        engine.setSceneValues (track, scene, values);
        midiIn.clear();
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
    const bool isHosted = hosted != nullptr;
    if (isHosted)
        engine.setSceneInstrument (track, scene, std::shared_ptr<InputProcessor> (std::move (hosted)));
    else
        setInstrument (engine, info, track, index, macros.data(), false, scene);
    midiIn = v.getProperty ("midiIn", "").toString();
    auto values = engine.sceneValues (track, scene);
    values.midiInput = midiIn.isEmpty() ? 0u : midiDeviceId (midiIn);
    values.on = (bool) v.getProperty ("on", true);
    values.pan = Engine::snapPlayPan ((float) (double) v.getProperty ("pan", 0.0));
    if (isHosted && named)
        values.macros = macros;   // (scenes share a plugin: its saved state may hold another scene's)
    engine.setSceneValues (track, scene, values);
    if (isLegacyVar (v))
    {
        // Saved when the instrument was picked in the input selector: it moves into the
        // slot, switched on, and the track keeps a real audio input for "None" (the old
        // selector could leave it without one).
        auto& params = engine.trackParams (track);
        if (params.inputChannel.load() < 0 || params.inputChannel.load() >= kMaxDeviceChannels)
            params.inputChannel.store (0);
    }
}

juce::String describe (const Engine& engine, int track, int scene)
{
    const auto* instrument = scene < 0 ? engine.getTrackInstrument (track) : engine.getSceneInstrument (track, scene);
    return instrument != nullptr ? juce::String::fromUTF8 (instrument->displayName()) : juce::String();
}

PluginHooks& pluginHooks()
{
    static PluginHooks hooks;
    return hooks;
}
} // namespace InstrumentTracks
} // namespace lm
