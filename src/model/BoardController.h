#pragma once

#include "FxPresets.h"
#include "PresetPage.h"

#include <array>
#include <functional>
#include <vector>

namespace lm
{
/** Message-thread side of the FBV board (LOOPER / PEDALBOARD modes).

    The board plays ONE sound: the looper's input chain (docs/INPUT-FX.md), on the board input
    and before the looper. Loops are recorded through it and carry their sound, so nothing
    here ever names a track: selecting a track, Add audio track, FUNCTION 1 and an empty track switch
    change no sound. This class
      - steps FX presets on the input chain (PEDALBOARD: hold BANK UP / DOWN) and reports the
        effect switches (StompSwitch) the engine flips on the audio thread; the former FX
        banks (RecallPreset1-4, Prev/NextPresetBank) stay available to user mappings only,
      - switches stomps and sets their knobs for the screen's pedalboard view,
      - loads the saved default sound (else the factory "Clean" preset) into the input chain
        of a new project, or of an opened one that brought no sound for it,
      - saves the input chain + its plugins + the board's switch table as a user preset or as
        that default; recalling a preset saved with a switch table puts the table back,
      - names the sound the input chain plays for the board strip,
      - turns a new track's MON on and clears a removed track.
    Installing a stack allocates, which is why none of this runs on the audio thread; the
    loops keep playing while a preset is applied. */
class BoardController
{
public:
    BoardController (Engine&, ProjectInfo&, juce::File userPresetFolder = FxPresets::defaultUserFolder());

    /** Call each UI tick: carries out the engine's preset requests (the rest go to
        `others`, e.g. DuplicateTrack) and keeps the preset page on the sound that plays. */
    void update (const std::function<void (const Engine::UiRequest&)>& others = {});

    /** Preset recall, bank steps, effect switches, the pedal's wah / whammy and TAP delay
        time. Returns false for requests it does not own. */
    bool handle (const Engine::UiRequest&);
    void recall (int bankSlot, int bank);
    /** Switch instance `instance` of `type` in the input chain on or off (`bypassed`); never
        inserts or reorders. `value` (>= 0) sets its first parameter (Whammy: the pedal). */
    void switchEffect (FxType type, int instance, bool bypassed, float value);

    /** A new or opened project: forget the remembered sound name. */
    void projectChanged();
    /** Removes a track that has no loops: trackRemoved, then its slot is free. In this order, as
        freeing the slot turns its MON off and a track on its input takes that over. */
    void removeTrack (int track);
    /** What removing a track with no loops leaves behind in its slot: its instrument with its FX and
        plugins, its MIDI input, mixer settings and MON go back to what a new track has (its
        record input: the board input), and the selected track after the shrink takes over MON
        when the removed track held its input. The input chain is not touched. */
    void trackRemoved (int track);
    /** The input chain gets the saved default sound (FxPresets::loadDefault) or, when there is
        none / it is unreadable, the factory "Clean" preset, when it plays nothing (every slot
        off) and has no plugins. `withBoard` (a new project or a reset): the default's switch
        table too; the app opening keeps the switches the settings hold. `first`: the first track in
        use, which is heard; name it when the slots were only just posted (-1: as the engine has
        them now). Returns whether it did. */
    bool loadStartupSound (bool withBoard = false, int first = -1);
    /** The default's plugins, when the plugin rack did not exist yet at loadStartupSound(): the
        app calls this once the rack's hooks are installed. */
    void applyStartupPlugins();

    // ---- saving the live sound (the PEDALBOARD view's buttons)
    /** The name the Save preset box starts with. */
    juce::String suggestedPresetName() const;
    /** Is there a user preset (or, `factory`, a factory one) of this name? */
    bool userPresetExists (const juce::String& name) const;
    bool factoryPresetExists (const juce::String& name) const;
    /** Saves the input chain + its plugins and the board's switch table as a user preset
        (overwriting one of that name), reloads the preset list and says so. */
    bool savePreset (const juce::String& name, juce::String& error);
    /** Writes the same as the default new projects start from. */
    bool saveAsDefault (juce::String& error);
    /** Deletes the saved default: new projects start from the factory "Clean" again. */
    bool restoreFactoryDefault (juce::String& error);
    bool hasSavedDefault() const;

    /** The selected scene (the board's scene switches light it). */
    int liveScene() const noexcept;
    /** The input chain's stack as it plays now (live bypass, pedal and TAP moves). */
    FxStackConfig liveStack() const;
    /** The board's bank (the engine owns it: BANK presses act on the audio thread). */
    int bank() const noexcept;
    int bankCount() const noexcept;
    /** Bank 1 = presets 1-4, banks 2-4 = effect switches, banks 5+ = the other presets. */
    static bool isEffectsBank (int bank) noexcept { return Engine::isEffectsBank (bank); }
    /** Preset index of a bank slot, or -1 (effects bank, or past the last preset). */
    int presetIndex (int bank, int bankSlot) const noexcept;
    juce::String bankName (int bank) const;
    /** Preset name on bank slot 0..3 of the current bank ("-" when the bank has fewer). */
    juce::String presetName (int bankSlot) const;
    /** Effects bank: "Drive 1", "Phaser", "Wah latch"... for a bank slot. */
    static juce::String effectName (int bank, int bankSlot);
    /** What an effects-bank switch does on the input chain: the user plugin assigned to it
        (FxInserts::boardSwitchName), else effectName(). */
    juce::String switchName (int bank, int bankSlot) const;
    /** -1 missing, 0 off, 1 on: the input chain's effect behind an effects-bank slot. */
    int effectState (int bank, int bankSlot) const;
    /** The input chain: is instance `instance` of `type` on? (-1 missing, 0 off, 1 on). */
    int liveEffectState (FxType type, int instance = 0) const;
    /** The sound the input chain plays: the preset it was given, the name of a preset with an
        identical stack, "Dry" or "Custom". */
    juce::String soundName() const;
    /** Bank slot 0..3 whose preset the input chain plays, or -1. */
    int activeBankSlot() const;
    juce::String trackLabel (int track) const;

    // ---- the two-mode board (LOOPER / PEDALBOARD): stomp codes, BoardStomps.h
    /** The effect a stomp code names in the input chain: its plugin's name for a plugin
        insert that holds one, else BoardStomps::name ("Drive 1", "Plugin 2"). */
    juce::String stompName (int code) const;
    /** -1 missing (no plugin in that insert), 0 off, 1 on (the latched wah counts as on). */
    int stompState (int code) const;
    /** The screen: switch a stomp of the input chain on or off (message thread). */
    void toggleStomp (int code);
    /** The screen's knobs: one parameter of a slot of the input chain. */
    void setStompParameter (int code, int parameter, float value);
    /** Preset UP / DOWN (PEDALBOARD: hold BANK UP / BANK DOWN): the next / previous preset of
        the list (factory, then user) on the input chain, from the one it plays (wraps). */
    void stepPreset (int step);
    /** Index in presetList() of the preset the input chain plays, or -1 (a custom sound). */
    int presetPosition() const;

    // ---- preset switches (hold STOMP-REVERB, both modes, by default)
    /** The preset list (factory, then user) in pages of four: switch N recalls preset N of the
        page. The page follows the sound: whenever the preset the input chain plays changes (a
        recall, a step) the page becomes the one holding it; the screen can page on its own
        (setPresetPage). Message thread. */
    int presetPage() const noexcept;
    int presetPageCount() const noexcept;
    /** The screen's page arrows: wraps. */
    void setPresetPage (int page);
    /** presetList() index of the page's preset `pageSlot` (0..3), or -1 (the page has fewer). */
    int presetForSwitch (int pageSlot) const noexcept;
    /** The page's four presets by name and the switch whose preset the input chain plays
        (PresetPage::Slots), cached: refreshed by update(), a recall, paging and a list reload,
        so the views read it at no cost. */
    const PresetPage::Slots& presetSlots() const noexcept { return pageSlots; }
    /** A preset switch: recall the page's preset `pageSlot` on the input chain; an empty slot
        only says so (nothing changes). */
    void recallPresetSwitch (int pageSlot);
    /** Recall presetList()[index] on the input chain (the screen's preset list). */
    void recallPresetAt (int index);
    /** Recall `preset` on the input chain as a preset switch would: its sound, its plugins and
        its switch table (the mixer's Presets menu on the Input strip). */
    void recallPreset (const FxPreset& preset);
    /** The input chain's wah is on: the pedal (wah position) moves it. */
    bool liveHasWah() const;

    /** What the pedal plays now, for the pedalboard view and the board strip. */
    struct PedalReadout
    {
        bool wahPosition = false;     // the board's toe switch: WAH (true) or VOL
        PedalAim aim = PedalAim::Wah; // the target its WAH position plays (FbvPerformance::pedalAim)
        juce::String target;          // what the pedal moves right now: "VOL", "WAH", "WHAMMY", "GAIN", "DLY TIME"
        juce::String value;           // "80%", "18.0 dB", "420 ms"
        float position = 0.0f;        // 0..1, the pedal itself
    };
    PedalReadout pedalReadout() const;

    void reloadPresets();
    const ProjectInfo& projectInfo() const noexcept { return project; }
    const std::vector<FxPreset>& presetList() const noexcept { return presets; }

    std::function<void (const juce::String&)> onStatus;   // short status-bar message
    std::function<void()> onFxChanged;                    // the input chain (or an instrument) changed
    /** A preset (or the default) replaced the switch table (already in the engine): save the settings. */
    std::function<void()> onBoardChanged;
    /** An effects-bank switch flipped a user plugin slot (Engine::kPluginEffect request). */
    std::function<void (const Engine::UiRequest&)> onPluginSwitched;

private:
    /** The page follows the preset the input chain plays (see presetPage). */
    void followLivePreset();
    /** pageSlots from the list, the page and the playing preset (`position`). */
    void refreshPresetSlots (int position);
    /** FxPresets::applyPreset, then the preset's switch table when it has one. */
    void applyWithBoard (const FxPreset&);
    void applyBoard (const juce::var& board);
    /** Keep the project's copy of the input chain in step with the engine's live bypass. */
    void keepLiveCopy();
    bool hasPlugins() const;
    void hearFirstTrack (int first);
    void remember (const juce::String& name);
    void status (const juce::String& text) const { if (onStatus) onStatus (text); }

    Engine& engine;
    ProjectInfo& project;
    juce::File userFolder;
    std::vector<FxPreset> presets;
    int page = 0;                 // presetPage()
    int followedPosition = -1;    // the playing preset's position the page last followed
    PresetPage::Slots pageSlots;  // presetSlots()
    int presetsVersion = 0;       // bumped by reloadPresets(): pageSlots' list may be stale
    std::array<int, 3> slotsKey { -1, -1, -2 };   // version, page, position pageSlots was made for
    juce::var startupPlugins;   // see applyStartupPlugins()

    struct Sound { juce::String name; FxStackConfig stack; };
    Sound sound;   // the name the input chain's sound was given, while its stack is still that one
};
} // namespace lm
