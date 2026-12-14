#include "BoardController.h"
#include "InstrumentTracks.h"

#include <algorithm>
#include <utility>

namespace lm
{
BoardController::BoardController (Engine& e, ProjectInfo& p, juce::File folder)
    : engine (e), project (p), userFolder (std::move (folder))
{
    reloadPresets();
}

void BoardController::reloadPresets()
{
    presets = FxPresets::all (userFolder);
    engine.setBoardBankCount (bankCount());
    ++presetsVersion;
    refreshPresetSlots (followedPosition);
}

void BoardController::refreshPresetSlots (int position)
{
    const std::array<int, 3> key { presetsVersion, presetPage(), position };
    if (key == slotsKey)
        return;
    slotsKey = key;
    pageSlots = PresetPage::slots (presets, presetPage(), position);
}

int BoardController::bank() const noexcept
{
    return juce::jlimit (0, bankCount() - 1, engine.transport().boardBank.load());
}

int BoardController::bankCount() const noexcept
{
    const auto rest = std::max (0, (int) presets.size() - FxPresets::kBankSize);
    return 1 + Engine::kNumEffectsBanks + (rest + FxPresets::kBankSize - 1) / FxPresets::kBankSize;
}

int BoardController::presetIndex (int bankIndex, int bankSlot) const noexcept
{
    if (bankSlot < 0 || bankSlot >= FxPresets::kBankSize || isEffectsBank (bankIndex))
        return -1;
    const auto first = bankIndex == 0 ? 0 : FxPresets::kBankSize * (bankIndex - Engine::kNumEffectsBanks);
    const auto index = first + bankSlot;
    return index < (int) presets.size() ? index : -1;
}

juce::String BoardController::bankName (int bankIndex) const
{
    if (isEffectsBank (bankIndex))
    {
        juce::StringArray names;
        for (int slot = 0; slot < FxPresets::kBankSize; ++slot)
            names.add (effectName (bankIndex, slot));
        return names.joinIntoString (" / ");
    }
    const auto first = presetIndex (bankIndex, 0);
    if (first < 0)
        return "Presets";
    auto last = first;
    for (int slot = 1; slot < FxPresets::kBankSize; ++slot)
        last = std::max (last, presetIndex (bankIndex, slot));
    return "Presets " + juce::String (first + 1) + juce::String::fromUTF8 ("\xe2\x80\x93") + juce::String (last + 1);
}

juce::String BoardController::effectName (int bankIndex, int bankSlot)
{
    const auto effect = Engine::bankEffect (bankIndex, bankSlot);
    if (effect.type == FxType::Wah && effect.instance == Engine::kWahLatch)
        return "Wah latch";
    if (effect.type == FxType::Drive)
        return "Drive " + juce::String (effect.instance + 1);
    return fxTypeInfo (effect.type).name;
}

int BoardController::liveEffectState (FxType type, int instance) const
{
    const auto stack = ProjectIO::liveTrackFx (engine, project, liveTrack(), liveScene());
    int seen = 0;
    for (const auto& slot : stack)
        if (slot.type == type && seen++ == instance)
            return slot.bypassed ? 0 : 1;
    return -1;
}

juce::String BoardController::switchName (int bankIndex, int bankSlot) const
{
    if (const auto* plugins = engine.getTrackInserts (liveTrack()))
        if (const auto name = plugins->boardSwitchName (bankIndex, bankSlot); name.isNotEmpty())
            return name;
    return effectName (bankIndex, bankSlot);
}

int BoardController::effectState (int bankIndex, int bankSlot) const
{
    if (const auto* plugins = engine.getTrackInserts (liveTrack()))
        if (const auto state = plugins->boardSwitchState (bankIndex, bankSlot); state >= 0)
            return state;
    const auto effect = Engine::bankEffect (bankIndex, bankSlot);
    if (effect.type == FxType::Wah && effect.instance == Engine::kWahLatch)
        return engine.transport().wahLatched.load() ? 1 : 0;
    return liveEffectState (effect.type, effect.instance);
}

int BoardController::liveTrack() const noexcept
{
    const auto& ts = engine.transport();
    // the engine's rule (Engine::liveInputTrack): the selected track unless that plays an
    // instrument while an audio-input track exists
    return juce::jlimit (0, juce::jmax (0, ts.numTracks.load() - 1),
                         TransportStatus::liveTrackOf (ts.liveInput.load (std::memory_order_acquire)));
}

int BoardController::liveScene() const noexcept
{
    return engine.transport().selectedScene.load();
}

juce::String BoardController::trackLabel (int track) const
{
    if (track < 0 || track >= kMaxTracks)
        return {};
    const auto& name = project.trackNames[(size_t) track];
    return name.isNotEmpty() ? name : "Track " + juce::String (track + 1);
}

juce::String BoardController::presetName (int bankSlot) const
{
    const auto index = presetIndex (bank(), bankSlot);
    return index >= 0 ? presets[(size_t) index].name : juce::String ("-");
}

juce::String BoardController::soundName (int track, int scene) const
{
    if (track < 0 || track >= kMaxTracks)
        return {};
    const auto& stack = project.trackFxForScene (track, scene);
    if (fxStackIsDry (stack))
        return "Dry";
    const auto& known = sounds[(size_t) track];
    if (known.name.isNotEmpty() && known.stack == stack)
        return known.name;
    for (const auto& preset : presets)
        if (preset.stack == stack)
            return preset.name;
    return "Custom";
}

int BoardController::activeBankSlot() const
{
    const auto name = soundName (liveTrack(), liveScene());
    for (int slot = 0; slot < FxPresets::kBankSize; ++slot)
    {
        const auto index = presetIndex (bank(), slot);
        if (index >= 0 && presets[(size_t) index].name == name)
            return slot;
    }
    return -1;
}

BoardController::PedalReadout BoardController::pedalReadout() const
{
    PedalReadout readout;
    const auto& fbv = engine.fbv();
    const auto& ts = engine.transport();
    readout.wahPosition = fbv.pedalWah();
    readout.aim = fbv.pedalAim();
    readout.position = fbv.pedalPosition();
    const auto percent = [] (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; };
    const auto chain = toTrackChain (ProjectIO::liveTrackFx (engine, project, liveTrack(), liveScene())).chain;
    const auto value = [&chain] (PedalAim aim)
    {
        const auto code = BoardStomps::pedalEffect (aim);
        return code >= 0 && code < (int) chain.size() ? chain[(size_t) code].values[(size_t) BoardStomps::pedalParameter (aim)] : 0.0f;
    };
    const bool whammyOn = liveEffectState (FxType::Whammy) == 1;
    const bool aimedAtParameter = readout.aim == PedalAim::Gain || readout.aim == PedalAim::DelayTime;
    if (whammyOn && ! aimedAtParameter)
    {
        readout.target = pedalAimLabel (PedalAim::Whammy);
        readout.value = percent (value (PedalAim::Whammy));
    }
    else if (aimedAtParameter && readout.wahPosition)
    {
        readout.target = pedalAimLabel (readout.aim);
        readout.value = readout.aim == PedalAim::Gain ? juce::String (value (PedalAim::Gain), 1) + " dB"
                                                      : juce::String (juce::roundToInt (value (PedalAim::DelayTime))) + " ms";
    }
    else if (! readout.wahPosition && ! ts.wahLatched.load())
    {
        readout.target = "VOL";
        readout.value = percent (std::sqrt (ts.inputPedalGain.load()));
    }
    else if (readout.aim == PedalAim::Whammy)
    {
        readout.target = pedalAimLabel (PedalAim::Whammy);
        readout.value = "off";
    }
    else
    {
        readout.target = pedalAimLabel (PedalAim::Wah);
        readout.value = percent (value (PedalAim::Wah));
    }
    return readout;
}

bool BoardController::liveHasWah() const
{
    for (const auto& effect : ProjectIO::liveTrackFx (engine, project, liveTrack(), liveScene()))
        if (effect.type == FxType::Wah && ! effect.bypassed)
            return true;
    return false;
}

void BoardController::remember (int track, const juce::String& name, int scene)
{
    if (track >= 0 && track < kMaxTracks)
        sounds[(size_t) track] = { name, project.trackFxForScene (track, scene) };
}

void BoardController::recall (int bankSlot, int track, int scene, int bankIndex)
{
    reloadPresets();
    const auto found = presetIndex (bankIndex, bankSlot);
    if (found < 0)
    {
        status ("Bank " + juce::String (bankIndex + 1) + " has no preset " + juce::String (bankSlot + 1));
        return;
    }
    const auto index = (size_t) found;
    if (track < 0 || track >= kMaxTracks)
        return;

    const auto preset = presets[index];   // copy: applying never reloads, but stay safe
    applyWithBoard (track, scene, preset);
    remember (track, preset.name, scene);
    if (onFxChanged) onFxChanged();
    status (preset.name + " on " + trackLabel (track));
}

void BoardController::switchEffect (int track, int scene, FxType type, int instance, bool bypassed, float value)
{
    // Every track carries the whole chain, so the slot is always there: this only switches it
    // (and sets the value a request carries). It runs when the engine had no live stack to
    // switch on the audio thread; a stack of an older layout is mapped onto the chain first.
    if (track < 0 || track >= kMaxTracks)
        return;
    auto stack = toTrackChain (ProjectIO::liveTrackFx (engine, project, track, scene)).chain;
    // the value a request carries: the wah's position, the tapped delay time, the Whammy's pedal
    const auto valueIndex = type == FxType::Whammy ? (size_t) WhammyParam::Pedal : (size_t) 0;
    int seen = 0;
    for (auto& slot : stack)
        if (slot.type == type && seen++ == instance)
        {
            slot.bypassed = bypassed;
            if (value >= 0.0f)
                slot.values[valueIndex] = value;
            FxPresets::applyToTrack (engine, project, track, scene, stack);
            if (onFxChanged) onFxChanged();
            return;
        }
    status (juce::String (fxTypeInfo (type).name) + " is not in the track chain");
}

int BoardController::presetPosition (int track, int scene) const
{
    const auto name = soundName (track, scene);
    for (size_t i = 0; i < presets.size(); ++i)
        if (presets[i].name == name && presets[i].stack == project.trackFxForScene (track, scene))
            return (int) i;
    for (size_t i = 0; i < presets.size(); ++i)
        if (presets[i].name == name)
            return (int) i;
    return -1;
}

void BoardController::stepPreset (int step, int track, int scene)
{
    reloadPresets();
    if (presets.empty() || track < 0 || track >= kMaxTracks)
        return;
    const auto count = (int) presets.size();
    const auto current = presetPosition (track, scene);
    // from a sound that is no preset: up starts at the first, down at the last
    const auto next = current < 0 ? (step > 0 ? 0 : count - 1) : ((current + step) % count + count) % count;
    const auto preset = presets[(size_t) next];
    applyWithBoard (track, scene, preset);
    remember (track, preset.name, scene);
    if (onFxChanged) onFxChanged();
    status ("Preset " + juce::String (next + 1) + "/" + juce::String (count) + ": " + preset.name + " on " + trackLabel (track));
}

int BoardController::presetPageCount() const noexcept
{
    return PresetPage::pageCount ((int) presets.size());
}

int BoardController::presetPage() const noexcept
{
    return juce::jlimit (0, presetPageCount() - 1, page);
}

void BoardController::setPresetPage (int newPage)
{
    const auto count = presetPageCount();
    page = ((newPage % count) + count) % count;
    refreshPresetSlots (followedPosition);
}

int BoardController::presetForSwitch (int pageSlot) const noexcept
{
    return PresetPage::indexFor ((int) presets.size(), presetPage(), pageSlot);
}

void BoardController::recallPresetAt (int index, int track, int scene)
{
    if (index < 0 || index >= (int) presets.size() || track < 0 || track >= kMaxTracks)
        return;
    const auto preset = presets[(size_t) index];   // copy: applying never reloads, but stay safe
    applyWithBoard (track, scene, preset);
    remember (track, preset.name, scene);
    if (onFxChanged) onFxChanged();
    status ("Preset " + juce::String (index + 1) + "/" + juce::String ((int) presets.size()) + ": " + preset.name
            + " on " + trackLabel (track));
    followLivePreset();
}

void BoardController::recallPresetSwitch (int pageSlot, int track, int scene)
{
    reloadPresets();
    const auto index = presetForSwitch (pageSlot);
    if (index < 0)
    {
        status ("No preset " + juce::String (pageSlot + 1) + " on preset page " + juce::String (presetPage() + 1)
                + ": nothing changed. Save preset (Pedalboard view) adds the live sound to the list");
        return;
    }
    recallPresetAt (index, track, scene);
}

void BoardController::followLivePreset()
{
    const auto position = presetPosition (liveTrack(), liveScene());
    if (position >= 0 && position != followedPosition)
        page = PresetPage::pageOf (position);
    followedPosition = position;
    refreshPresetSlots (position);
}

juce::String BoardController::stompName (int code) const
{
    if (BoardStomps::isPreset (code))
    {
        const auto index = presetForSwitch (BoardStomps::presetSlot (code));
        return index >= 0 ? presets[(size_t) index].name : juce::String ("no preset");
    }
    if (BoardStomps::isPlugin (code))
        if (const auto* plugins = engine.getTrackInserts (liveTrack()))
            if (const auto name = plugins->slotName (code - BoardStomps::kPluginBase); name.isNotEmpty())
                return name;
    return BoardStomps::name (code);
}

int BoardController::stompState (int code) const
{
    if (BoardStomps::isScene (code))
    {
        const auto scene = BoardStomps::sceneIndex (code);
        return scene >= engine.transport().numScenes.load() ? -1 : (scene == liveScene() ? 1 : 0);
    }
    if (BoardStomps::isPreset (code))
    {
        // lit: the live track plays this preset; -1: the page has no preset there
        const auto index = presetForSwitch (BoardStomps::presetSlot (code));
        return index < 0 ? -1 : (presetPosition (liveTrack(), liveScene()) == index ? 1 : 0);
    }
    if (BoardStomps::isPlugin (code))
    {
        const auto* plugins = engine.getTrackInserts (liveTrack());
        return plugins != nullptr ? plugins->slotState (code - BoardStomps::kPluginBase) : -1;
    }
    if (BoardStomps::isPedal (code))
    {
        // lit: the pedal plays this target (WHAMMY: the Whammy is on)
        const auto aim = engine.fbv().pedalAim();
        const auto target = BoardStomps::pedalAim (code);
        const bool whammyOn = liveEffectState (FxType::Whammy) == 1;
        if (target == PedalAim::Whammy)
            return whammyOn ? 1 : 0;
        if (target == PedalAim::Wah)
            return aim == PedalAim::Wah && ! whammyOn && (engine.fbv().pedalWah() || engine.transport().wahLatched.load()) ? 1 : 0;
        return aim == target ? 1 : 0;
    }
    if (! BoardStomps::isChain (code))
        return -1;
    const auto type = BoardStomps::chainType (code);
    const auto state = liveEffectState (type, BoardStomps::chainInstance (code));
    if (type == FxType::Wah && engine.transport().wahLatched.load())
        return 1;
    return state;
}

void BoardController::toggleStomp (int code)
{
    if (BoardStomps::isScene (code))
    {
        Command launch;
        launch.type = Command::Type::LaunchScene;
        launch.scene = BoardStomps::sceneIndex (code);
        engine.post (launch);
        return;
    }
    const auto track = liveTrack();
    const auto scene = liveScene();
    if (BoardStomps::isPedal (code))
    {
        // the engine owns the pedal: aim it there as a board press would
        engine.postAction (aimAction (BoardStomps::pedalAim (code)));
        return;
    }
    if (BoardStomps::isPreset (code))
    {
        recallPresetSwitch (BoardStomps::presetSlot (code), track, scene);
        return;
    }
    if (BoardStomps::isPlugin (code))
    {
        auto* plugins = engine.getTrackInserts (track);
        const auto slot = code - BoardStomps::kPluginBase;
        if (plugins == nullptr || plugins->toggleSlot (slot) < 0)
        {
            status ("No plugin in insert " + juce::String (slot + 1) + " of " + trackLabel (track));
            return;
        }
        Engine::UiRequest request;
        request.action = Action::StompSwitch;
        request.track = track;
        request.scene = scene;
        request.effect = Engine::kPluginEffect;
        request.instance = slot;
        request.done = true;
        request.bypassed = plugins->slotState (slot) == 0;
        handle (request);
        return;
    }
    if (! BoardStomps::isChain (code))
        return;
    const auto on = stompState (code) == 1;
    switchEffect (track, scene, BoardStomps::chainType (code), BoardStomps::chainInstance (code), on, -1.0f);
    status (stompName (code) + (on ? " OFF" : " ON") + " on " + trackLabel (track));
}

void BoardController::setStompParameter (int code, int parameter, float value)
{
    if (! BoardStomps::isChain (code) || parameter < 0 || parameter >= kMaxFxParameters)
        return;
    const auto track = liveTrack();
    const auto scene = liveScene();
    auto stack = toTrackChain (ProjectIO::liveTrackFx (engine, project, track, scene)).chain;
    if (code >= (int) stack.size())
        return;
    stack[(size_t) code].values[(size_t) parameter] = value;
    FxPresets::applyToTrack (engine, project, track, scene, stack);
    if (onFxChanged) onFxChanged();
}

bool BoardController::handle (const Engine::UiRequest& request)
{
    const auto onOff = [] (bool on) { return juce::String (on ? " ON" : " OFF"); };
    if (request.effect == Engine::kPadsTrackEffect)
        return false;   // the app creates the pads track (MainComponent)
    if (request.effect == Engine::kPresetSwitchEffect)
    {
        recallPresetSwitch (request.instance, request.track, request.scene);
        return true;
    }
    if (request.effect == Engine::kPluginEffect)
    {
        if (! request.done)
        {
            status ("No plugin in insert " + juce::String (request.instance + 1) + " of " + trackLabel (request.track)
                    + ": add one in the mixer, or assign this switch another effect");
            return true;
        }
        // a user plugin on a board switch: the engine already flipped it
        if (onPluginSwitched)
            onPluginSwitched (request);
        else
            status ("Plugin " + juce::String (request.instance + 1) + onOff (! request.bypassed) + " on " + trackLabel (request.track));
        return true;
    }
    if (request.effect == Engine::kPedalAimEffect)
    {
        const auto aim = (PedalAim) juce::jlimit (0, kNumPedalAims - 1, request.instance);
        if (request.track >= 0 && request.track < kMaxTracks)
        {
            if (! request.done)
                switchEffect (request.track, request.scene, FxType::Whammy, 0, false, request.value);
            else
                keepLiveCopy (request.track, request.scene);
        }
        const auto arrow = juce::String::fromUTF8 (" \xe2\x86\x92 ");
        const auto pressed = isAimAction (request.action) ? aimOf (request.action) : aim;
        juce::String text;
        if (aim == PedalAim::Wah && pressed != PedalAim::Wah)
            text << pedalAimLabel (pressed) << " released:";
        text << " Pedal" << arrow << pedalAimLabel (aim);
        switch (aim)
        {
            case PedalAim::Gain:      text << " (Drive 1's drive, in the WAH position)"; break;
            case PedalAim::DelayTime: text << " (delay time 100-800 ms, in the WAH position)"; break;
            case PedalAim::Whammy:    text << " (Whammy" << onOff (! request.bypassed) << ")"; break;
            case PedalAim::Wah:       text << (request.bypassed ? " (Whammy OFF)" : " (the Whammy is on)"); break;
            case PedalAim::Count:     break;
        }
        status (text.trim() + " on " + trackLabel (request.track));
        return true;
    }
    if (request.action == Action::AddTrack)
    {
        // + Track (FUNCTION 1, the Loops pane's button) or an empty track switch (instance 1:
        // it records at once): the engine appended the track and made it live. It monitors its
        // input from now on; update() then gives it the previous live input track's chain
        if (! request.done)
        {
            status ("All " + juce::String (kMaxTracks) + " tracks are in use: no track added");
            return true;
        }
        if (request.track >= 0 && request.track < kMaxTracks)
        {
            engine.setTrackMonitor (request.track, true);
            status (trackLabel (request.track) + (request.instance == 1 ? " added and live" : " added and live (nothing recording)"));
        }
        return true;
    }
    if (request.effect >= 0 && request.effect < (int) FxType::Count)
    {
        const auto type = (FxType) request.effect;
        juce::String name = type == FxType::Drive ? "Drive " + juce::String (request.instance + 1)
                                                  : juce::String (fxTypeInfo (type).name);
        if (type == FxType::Wah && request.instance == Engine::kWahLatch)
        {
            status ("Wah latch" + onOff (! request.bypassed) + " (the pedal moves the wah)");
            return true;
        }
        if (request.action == Action::TogglePedalMode)   // the pedal's wah mode on a stack without a wah
        {
            if (engine.fbv().pedalWah() || engine.transport().wahLatched.load())
            {
                switchEffect (request.track, request.scene, FxType::Wah, 0, false, request.value);
                status ("Wah on " + trackLabel (request.track));
            }
            return true;
        }
        if (request.action == Action::TapDelay)
        {
            switchEffect (request.track, request.scene, FxType::Delay, 0, true, request.value);
            status ("Delay time " + juce::String (juce::roundToInt (request.value)) + " ms on " + trackLabel (request.track)
                    + " (delay stays off)");
            return true;
        }
        if (request.track < 0 || request.track >= kMaxTracks)
            return true;
        if (! request.done)
            switchEffect (request.track, request.scene, type, std::max (0, request.instance), false, request.value);
        // keep the project's copy of the stack in step with the live bypass
        const auto live = ProjectIO::liveTrackFx (engine, project, request.track, request.scene);
        if (request.done)
        {
            const bool sceneOverride = request.scene >= 0 && request.scene < kMaxScenes
                                    && project.sceneTrackFx[(size_t) request.track][(size_t) request.scene];
            if (sceneOverride)
                project.sceneTrackFx[(size_t) request.track][(size_t) request.scene] = live;
            else
                project.trackFx[(size_t) request.track] = live;
            if (onFxChanged) onFxChanged();
        }
        int seen = 0;
        bool on = false;
        for (const auto& slot : live)
            if (slot.type == type && seen++ == std::max (0, request.instance))
                on = ! slot.bypassed;
        status (name + onOff (on) + " on " + trackLabel (request.track)
                + (type == FxType::Whammy && on ? juce::String (" (the pedal bends the pitch)") : juce::String()));
        return true;
    }

    switch (request.action)
    {
        case Action::RecallPreset1:
        case Action::RecallPreset2:
        case Action::RecallPreset3:
        case Action::RecallPreset4:
            recall ((int) request.action - (int) Action::RecallPreset1, request.track, request.scene, request.bank);
            return true;
        case Action::PrevPresetBank:
        case Action::NextPresetBank:
            status ("Bank " + juce::String (request.bank + 1) + "/" + juce::String (bankCount()) + ":  " + bankName (request.bank));
            return true;
        case Action::NextPreset:
        case Action::PrevPreset:
            stepPreset (request.action == Action::NextPreset ? 1 : -1, request.track, request.scene);
            return true;
        case Action::NextInstrument:
        case Action::PrevInstrument:
        {
            // a learned keyboard control (or board switch): the keys' track steps its instrument
            const auto preset = InstrumentTracks::stepPreset (engine, project, request.track,
                                                              request.action == Action::NextInstrument ? 1 : -1);
            if (preset >= 0)
            {
                status (juce::String (InstrumentPresets::get (preset).name) + " on " + trackLabel (request.track));
                if (onFxChanged) onFxChanged();   // the project changed: the UI refreshes, the session is unsaved
            }
            else
                status (trackLabel (request.track) + " plays no built-in instrument: choose one in Keys or its FX panel");
            return true;
        }
        case Action::ToggleFcbTrackPage:
        case Action::ToggleFcbScenePage:
        {
            // the engine flipped the FCB1010's page; the message thread names it
            const auto page = juce::roundToInt (request.value);
            const auto tracks = request.action == Action::ToggleFcbTrackPage;
            status (juce::String ("FCB ") + (tracks ? "tracks " : "scenes ") + juce::String (4 * page + 1)
                    + juce::String::fromUTF8 ("\xe2\x80\x93") + juce::String (4 * page + 4));
            return true;
        }
        case Action::ToggleSceneSwitch:
            status ("Scenes: " + juce::String (sceneSwitchName ((SceneSwitch) juce::jlimit (0, 1, juce::roundToInt (request.value))))
                    + (request.value > 0.5f ? " (a scene launches at once)" : " (a scene launches when the playing scene's loop ends)"));
            return true;
        default: return false;
    }
}

void BoardController::keepLiveCopy (int track, int scene)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    const auto live = ProjectIO::liveTrackFx (engine, project, track, scene);
    const bool sceneOverride = scene >= 0 && scene < kMaxScenes && project.sceneTrackFx[(size_t) track][(size_t) scene];
    if (sceneOverride)
        project.sceneTrackFx[(size_t) track][(size_t) scene] = live;
    else
        project.trackFx[(size_t) track] = live;
    if (onFxChanged) onFxChanged();
}

bool BoardController::isFresh (int track, int scene) const
{
    if (! fxStackIsDry (project.trackFxForScene (track, scene)))
        return false;
    // a take in progress is the first loop being made with this sound; a finished loop
    // belongs to a track the player already set up (maybe dry on purpose)
    for (int s = 0; s < kMaxScenes; ++s)
    {
        const auto state = engine.slotStatus (track, s).getState();
        if (state == ClipState::Playing || state == ClipState::Overdubbing || state == ClipState::Stopped)
            return false;
    }
    return true;
}

bool BoardController::hasPlugins (int track) const
{
    // a count, not a capture: capture serialises every plugin's state
    const auto& hooks = FxPresets::pluginHooks();
    if (hooks.count)
        return hooks.count (track) > 0;
    const auto plugins = hooks.capture ? hooks.capture (track) : juce::var();
    return plugins.isArray() && plugins.size() > 0;
}

void BoardController::inherit (int from, int to, int scene)
{
    const auto stack = ProjectIO::liveTrackFx (engine, project, from, scene);
    // the sound's user plugins come along (a preset's plugin amp), onto a track that has none
    const auto& hooks = FxPresets::pluginHooks();
    const bool carryPlugins = hooks.capture && hooks.apply && hasPlugins (from) && ! hasPlugins (to);
    const auto plugins = carryPlugins ? hooks.capture (from) : juce::var();
    if (fxStackIsDry (stack) && ! carryPlugins)
        return;
    const auto name = soundName (from, scene);
    FxPresets::applyToTrack (engine, project, to, scene, stack);
    if (carryPlugins)
        hooks.apply (to, plugins);
    remember (to, name, scene);
    if (onFxChanged) onFxChanged();
    status (trackLabel (to) + " keeps the sound of " + trackLabel (from) + " (" + name + ")");
}

void BoardController::giveBoardSound (int instrumentTrack, int to, int scene)
{
    // No audio-input track was live before this one (the board sat on an instrument track): the
    // instrument's own FX are never copied onto an input. The track gets the audio FX that
    // track had before it became an instrument track, else the default sound a new project
    // starts with (the saved default, else the factory "Clean").
    // The stash holds what was live on that track for each scene: the scene's own chain where
    // the scene had one (sceneTrackFx), else the track's. The sound carried over is the one the
    // player heard in this scene. The user plugins it had then come along as well (a copy: the
    // stash keeps its own), onto a track that has none, as inherit() carries them.
    juce::String name;
    const auto& stash = project.audioFxBeforeInstrument[(size_t) instrumentTrack];
    const FxStackConfig* before = nullptr;
    if (stash)
    {
        const bool sceneOwn = scene >= 0 && scene < kMaxScenes && stash->scenes[(size_t) scene].has_value();
        before = sceneOwn ? &*stash->scenes[(size_t) scene] : &stash->track;
    }
    const auto& hooks = FxPresets::pluginHooks();
    const bool carryPlugins = stash && stash->plugins.isArray() && stash->plugins.size() > 0 && hooks.apply && ! hasPlugins (to);
    if (before != nullptr && (! fxStackIsDry (*before) || carryPlugins))
    {
        const auto stack = *before;   // copies: applying edits the project
        const auto plugins = carryPlugins ? stash->plugins : juce::var();
        const auto& known = sounds[(size_t) instrumentTrack];
        name = known.name.isNotEmpty() && known.stack == stack ? known.name : juce::String();
        FxPresets::applyToTrack (engine, project, to, scene, stack);
        if (carryPlugins)
            hooks.apply (to, plugins);
        if (name.isEmpty())
            name = soundName (to, scene);
    }
    else if (const auto saved = FxPresets::loadDefault (userFolder))
    {
        FxPresets::applyPreset (engine, project, to, scene, *saved);   // its switch table stays as the board has it
        name = saved->name;
    }
    else
    {
        const auto& factory = FxPresets::factory();
        const auto clean = std::find_if (factory.begin(), factory.end(), [] (const FxPreset& p) { return p.name == "Clean"; });
        if (clean == factory.end())
            return;
        FxPresets::applyToTrack (engine, project, to, scene, clean->stack);
        name = clean->name;
    }
    remember (to, name, scene);
    if (onFxChanged) onFxChanged();
    status (trackLabel (to) + " starts with " + name);
}

void BoardController::update (const std::function<void (const Engine::UiRequest&)>& others)
{
    Engine::UiRequest request;
    while (engine.popUiRequest (request))
        if (! handle (request) && others)
            others (request);

    // The live input track changed to a track the user chose (+ Track, an empty track switch, a
    // selection) with no sound of its own: it keeps the sound of the previous live input track.
    // The live track also changes without a selection (the board falls back to an audio track
    // when an instrument track is selected, MON toggles, a track is given an instrument): then
    // nothing is written onto it. An instrument track is never
    // the source or the target: its FX belong to the instrument. Which tracks are instrument
    // tracks is the engine's judgment of the block that chose the live track (one word: never
    // two blocks, and never the slots' newer pointers the engine has not judged yet).
    const auto word = engine.transport().liveInput.load (std::memory_order_acquire);
    const auto live = juce::jlimit (0, juce::jmax (0, engine.transport().numTracks.load() - 1), TransportStatus::liveTrackOf (word));
    // a slot given an instrument since that block is left alone: the next block judges it
    const bool takenSince = engine.getTrackInstrument (live) != nullptr;
    // a new project's first blocks have not judged it yet: the word may still be the old project's
    // (the one block in flight at projectChanged() publishes the old state, so two must pass)
    if (awaitingBlocks && engine.transport().blocksProcessed.load (std::memory_order_acquire) - blocksAtChange >= 2)
        awaitingBlocks = false;
    const bool chosen = TransportStatus::selectedTrackOf (word) == TransportStatus::liveTrackOf (word);
    // -Track: until the engine has applied the smaller grid (two blocks, as above) its word may
    // still name the removed track as the live one. Nothing is carried onto it, and the previous
    // live track stays the source for a + Track that follows
    if (removedTrack >= 0 && engine.transport().blocksProcessed.load (std::memory_order_acquire) - blocksAtRemoval >= 2)
        removedTrack = -1;
    const bool removedIsLive = removedTrack >= 0 && TransportStatus::liveTrackOf (word) >= removedTrack;
    // An instrument track with no audio FX to go back to returned to its audio input
    // (InstrumentTracks::chooseSlot left it with no FX): it gets what a + Track would get now.
    // The sound of the audio track the board was on, else (the board was on this track or on
    // another instrument track) that track's audio FX from before, else the default sound.
    for (int t = 0; t < kMaxTracks; ++t)
        if (std::exchange (project.wantsAudioSound[(size_t) t], false) && engine.getTrackInstrument (t) == nullptr)
        {
            const auto from = lastLive >= 0 && lastLive < kMaxTracks ? lastLive : live;
            if (from != t && engine.getTrackInstrument (from) == nullptr && ! TransportStatus::playsInstrument (word, from))
                inherit (from, t, liveScene());
            else
                giveBoardSound (from, t, liveScene());
        }
    if (awaitingBlocks)
        lastLive = -1;
    else if (! removedIsLive && chosen && lastLive >= 0 && live != lastLive && lastLive < kMaxTracks && ! TransportStatus::playsInstrument (word, live)
         && ! takenSince && isFresh (live, liveScene()))
    {
        if (! TransportStatus::playsInstrument (word, lastLive))
            inherit (lastLive, live, liveScene());
        else
            giveBoardSound (lastLive, live, liveScene());
    }
    if (! awaitingBlocks && ! removedIsLive)
        lastLive = live;
    followLivePreset();
}

void BoardController::lastTrackRemoved (int track, TrackInput newTrackInput)
{
    // The engine only cleared the removed track's clips (SetGridSize): everything else the
    // track held would come back with the next + Track. It returns to what a new project's
    // track has; the track that stays selected takes over the input monitor.
    if (track < 0 || track >= kMaxTracks)
        return;
    const auto t = (size_t) track;
    const auto& ts = engine.transport();
    const bool hadMonitor = engine.trackParams (track).monitor.load();
    // the selection after the shrink (the engine clamps it when it applies SetGridSize)
    const auto selected = juce::jlimit (0, juce::jmax (0, track - 1), ts.selectedTrack.load());
    // it held the input the selected track records: only then does that track take the monitor
    // over (a keys track going, or a track on another input, never switches a MON on that the
    // player had off: a microphone beside the speakers)
    const auto& removedParams = engine.trackParams (track);
    const auto& selectedParams = engine.trackParams (selected);
    const bool heldInput = hadMonitor && selected != track
                        && engine.getTrackInstrument (track) == nullptr && engine.getTrackInstrument (selected) == nullptr
                        && removedParams.inputChannel.load() == selectedParams.inputChannel.load()
                        && removedParams.stereoInput.load() == selectedParams.stereoInput.load();
    removedTrack = track;
    blocksAtRemoval = ts.blocksProcessed.load (std::memory_order_acquire);

    // its mixer settings too (a solo would silence every other track once it is back)
    {
        const TrackParams defaults;
        auto& p = engine.trackParams (track);
        p.volume.store (defaults.volume.load());
        p.pan.store (defaults.pan.load());
        p.mute.store (defaults.mute.load());
        p.solo.store (defaults.solo.load());
        p.liveFx.store (defaults.liveFx.load());
        p.replayFx.store (defaults.replayFx.load());
        p.captureFxChanges.store (defaults.captureFxChanges.load());
        p.replayFxChanges.store (defaults.replayFxChanges.load());
        p.outputChannel.store (defaults.outputChannel.load());
        p.inputTrim.store (defaults.inputTrim.load());
        p.outputBus.store (defaults.outputBus.load());
        p.sendBus.store (defaults.sendBus.load());
        p.sendLevel.store (defaults.sendLevel.load());
    }
    project.trackNames[t].clear();
    InstrumentTracks::clearInstrument (engine, track);
    project.trackMidiInputs[t].clear();
    project.audioFxBeforeInstrument[t].reset();
    project.wantsAudioSound[t] = false;
    project.trackFx[t] = trackChain();
    project.sceneTrackFx[t] = {};
    project.applyFxStack (engine, MixerStripKind::Track, track);
    for (int scene = 0; scene < kMaxScenes; ++scene)
        project.applyFxStack (engine, MixerStripKind::Track, track, scene);
    if (const auto& hooks = FxPresets::pluginHooks(); hooks.apply)
        hooks.apply (track, juce::var());
    sounds[t] = {};
    if (lastLive >= track)
        lastLive = selected;

    if (hadMonitor)
        engine.setTrackMonitor (track, false);
    if (heldInput)
        engine.setTrackMonitor (selected, true);
    // its record input: the one every track not in use is on (ProjectIO::setNewTrackInput), so the
    // next + Track records the input the player chose last, not the one this track was moved to
    if (newTrackInput.valid())
    {
        engine.trackParams (track).inputChannel.store (newTrackInput.channel);
        engine.trackParams (track).stereoInput.store (newTrackInput.stereo);
    }
    if (onFxChanged) onFxChanged();
}

void BoardController::projectChanged()
{
    lastLive = -1;
    removedTrack = -1;
    awaitingBlocks = true;
    project.wantsAudioSound = {};
    blocksAtChange = engine.transport().blocksProcessed.load (std::memory_order_acquire);
    sounds = {};
    followedPosition = -1;
    refreshPresetSlots (-1);
}

void BoardController::applyBoard (const juce::var& board)
{
    if (! board.isObject())
        return;
    engine.setStompAssignments (BoardStomps::fromVar (board));
    if (onBoardChanged)
        onBoardChanged();
}

void BoardController::applyWithBoard (int track, int scene, const FxPreset& preset)
{
    FxPresets::applyPreset (engine, project, track, scene, preset);
    applyBoard (preset.board);
}

bool BoardController::loadStartupSound (bool ignoreLoops)
{
    if (! fxStackIsDry (project.trackFx[0]))
        return false;
    for (int s = 0; s < kMaxScenes; ++s)
        if (project.sceneTrackFx[0][(size_t) s] || (! ignoreLoops && engine.slotStatus (0, s).getState() != ClipState::Empty))
            return false;

    startupPlugins = juce::var();
    if (const auto saved = FxPresets::loadDefault (userFolder))
    {
        const bool hooked = FxPresets::pluginHooks().apply != nullptr;
        // a new project or a reset takes the default's switches too; the app opening does not
        // (the switches the settings hold stay as last left)
        if (ignoreLoops)
            applyWithBoard (0, -1, *saved);
        else
            FxPresets::applyPreset (engine, project, 0, -1, *saved);
        if (! hooked && saved->plugins.isArray())
            startupPlugins = saved->plugins;
        remember (0, saved->name, -1);
        engine.setTrackMonitor (0, true);
        return true;
    }

    const auto& factory = FxPresets::factory();
    const auto clean = std::find_if (factory.begin(), factory.end(), [] (const FxPreset& p) { return p.name == "Clean"; });
    if (clean == factory.end())
        return false;
    FxPresets::applyToTrack (engine, project, 0, -1, clean->stack);
    remember (0, clean->name, -1);
    engine.setTrackMonitor (0, true);
    return true;
}

void BoardController::applyStartupPlugins()
{
    if (startupPlugins.isArray() && FxPresets::pluginHooks().apply)
        FxPresets::pluginHooks().apply (0, startupPlugins);
    startupPlugins = juce::var();
}

juce::String BoardController::suggestedPresetName() const
{
    const auto name = soundName (liveTrack(), liveScene());
    if (name == "Dry" || name == "Custom")
        return "My sound";
    return factoryPresetExists (name) ? "My " + name : name;
}

bool BoardController::factoryPresetExists (const juce::String& name) const
{
    for (const auto& preset : FxPresets::factory())
        if (preset.name.equalsIgnoreCase (name.trim()))
            return true;
    return false;
}

bool BoardController::userPresetExists (const juce::String& name) const
{
    return userFolder != juce::File() && FxPresets::userFile (userFolder, name).existsAsFile();
}

bool BoardController::savePreset (const juce::String& name, juce::String& error)
{
    const auto trimmed = name.trim();
    if (factoryPresetExists (trimmed))
    {
        error = trimmed + " is a factory preset: choose another name.";
        return false;
    }
    const auto track = liveTrack();
    const auto scene = liveScene();
    const auto stack = toTrackChain (ProjectIO::liveTrackFx (engine, project, track, scene)).chain;
    const auto plugins = FxPresets::pluginHooks().capture ? FxPresets::pluginHooks().capture (track) : juce::var();
    if (! FxPresets::saveUser (userFolder, trimmed, stack, error, nullptr, plugins, BoardStomps::toVar (engine.stompAssignments())))
        return false;
    reloadPresets();
    remember (track, trimmed, scene);
    status ("Saved preset " + trimmed + " (sound and switches)");
    return true;
}

bool BoardController::saveAsDefault (juce::String& error)
{
    const auto track = liveTrack();
    const auto scene = liveScene();
    const auto stack = toTrackChain (ProjectIO::liveTrackFx (engine, project, track, scene)).chain;
    const auto plugins = FxPresets::pluginHooks().capture ? FxPresets::pluginHooks().capture (track) : juce::var();
    if (! FxPresets::saveDefault (userFolder, stack, error, plugins, BoardStomps::toVar (engine.stompAssignments())))
        return false;
    status ("Saved as the default for new projects (sound and switches)");
    return true;
}

bool BoardController::restoreFactoryDefault (juce::String& error)
{
    if (! FxPresets::removeDefault (userFolder, error))
        return false;
    status ("New projects start from the factory Clean sound again");
    return true;
}

bool BoardController::hasSavedDefault() const
{
    const auto file = FxPresets::defaultFile (userFolder);
    return file != juce::File() && file.existsAsFile();
}
} // namespace lm
