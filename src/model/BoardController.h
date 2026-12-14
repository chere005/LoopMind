#pragma once

#include "FxPresets.h"
#include "PresetPage.h"

#include <array>
#include <functional>
#include <vector>

namespace lm
{
/** Message-thread side of the FBV board (LOOPER / PEDALBOARD modes).

    The LIVE track is the engine's live input track (Engine::liveInputTrack): the selected
    track, or, while an instrument track is selected, the audio-input track that is monitored
    (the one that was live last). Its FX stack is the one you hear on the input and record
    through; an instrument track is the live track only when the project has no audio track.
    Every A-D press and every + Track makes that track live. This class
      - steps FX presets on the live track (PEDALBOARD: hold BANK UP / DOWN) and reports the
        effect switches (StompSwitch) the engine flips on the audio thread; the former FX
        banks (RecallPreset1-4, Prev/NextPresetBank) stay available to user mappings only,
      - switches stomps and sets their knobs for the screen's pedalboard view,
      - gives a track that becomes live with no FX stack of its own (and no finished loop)
        a copy of the previous live track's stack (and its user plugins): a second track keeps
        the same sound. With no earlier audio track (only instrument tracks) it gets the audio
        FX (and user plugins) the instrument track had before, else the default sound; never an
        instrument's FX. An instrument track that goes back to its audio input with no audio FX
        of its own from before gets the same,
      - loads the saved default sound (else the factory "Clean" preset) on track 1 of a new,
        empty project,
      - saves the live sound + the board's switch table as a user preset or as that default;
        recalling a preset saved with a switch table puts the table back,
      - names the sound each track plays for the board strip.
    Installing a stack allocates, which is why none of this runs on the audio thread; other
    tracks keep playing while a preset is applied. */
class BoardController
{
public:
    BoardController (Engine&, ProjectInfo&, juce::File userPresetFolder = FxPresets::defaultUserFolder());

    /** Call each UI tick: carries out the engine's preset requests (the rest go to
        `others`, e.g. DuplicateTrack), then lets a newly live track inherit FX. */
    void update (const std::function<void (const Engine::UiRequest&)>& others = {});

    /** Preset recall, bank steps, effect switches, the pedal's wah / whammy and TAP delay
        time. Returns false for requests it does not own. */
    bool handle (const Engine::UiRequest&);
    void recall (int bankSlot, int track, int scene, int bank);
    /** Switch instance `instance` of `type` in the track's chain on or off (`bypassed`); never
        inserts or reorders. `value` (>= 0) sets its first parameter (Whammy: the pedal). */
    void switchEffect (int track, int scene, FxType type, int instance, bool bypassed, float value);

    /** A new or opened project: forget the previous live track and the remembered names. */
    void projectChanged();
    /** The last track was removed (the grid posted SetGridSize): its instrument, MIDI input, FX
        chains, user plugins, stashed audio FX, remembered sound and MON go back to what a new
        track has (its record input: `newTrackInput`, the one tracks not in use are on, when
        valid), and the selected track after the shrink takes over MON when the removed track
        held its input. */
    void lastTrackRemoved (int track, TrackInput newTrackInput = { -1, false });
    /** Track 1 gets the saved default sound (FxPresets::loadDefault, with its switch table) or,
        when there is none / it is unreadable, the factory "Clean" preset, when it has no FX and
        (unless `ignoreLoops`, for a reset the engine has not applied yet) no loops. Returns
        whether it did. */
    bool loadStartupSound (bool ignoreLoops = false);
    /** The default's plugins, when the plugin rack did not exist yet at loadStartupSound(): the
        app calls this once the rack's hooks are installed. */
    void applyStartupPlugins();

    // ---- saving the live sound (the PEDALBOARD view's buttons)
    /** The name the Save preset box starts with. */
    juce::String suggestedPresetName() const;
    /** Is there a user preset (or, `factory`, a factory one) of this name? */
    bool userPresetExists (const juce::String& name) const;
    bool factoryPresetExists (const juce::String& name) const;
    /** Saves the live track's stack + plugins and the board's switch table as a user preset
        (overwriting one of that name), reloads the preset list and says so. */
    bool savePreset (const juce::String& name, juce::String& error);
    /** Writes the same as the default new projects start from. */
    bool saveAsDefault (juce::String& error);
    /** Deletes the saved default: new projects start from the factory "Clean" again. */
    bool restoreFactoryDefault (juce::String& error);
    bool hasSavedDefault() const;

    int liveTrack() const noexcept;
    int liveScene() const noexcept;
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
    /** What an effects-bank switch does on the live track: the user plugin assigned to it
        (FxInserts::boardSwitchName), else effectName(). */
    juce::String switchName (int bank, int bankSlot) const;
    /** -1 missing, 0 off, 1 on: the live track's effect behind an effects-bank slot. */
    int effectState (int bank, int bankSlot) const;
    /** Live track's stack: is instance `instance` of `type` on? (-1 missing, 0 off, 1 on). */
    int liveEffectState (FxType type, int instance = 0) const;
    /** The sound a track plays in `scene`: the preset it was given (or inherited), the
        name of a preset with an identical stack, "Dry" or "Custom". */
    juce::String soundName (int track, int scene) const;
    /** Bank slot 0..3 whose preset the live track plays, or -1. */
    int activeBankSlot() const;
    juce::String trackLabel (int track) const;

    // ---- the two-mode board (LOOPER / PEDALBOARD): stomp codes, BoardStomps.h
    /** The effect a stomp code names on the live track: its plugin's name for a plugin
        insert that holds one, else BoardStomps::name ("Drive 1", "Plugin 2"). */
    juce::String stompName (int code) const;
    /** -1 missing (no plugin in that insert), 0 off, 1 on (the latched wah counts as on). */
    int stompState (int code) const;
    /** The screen: switch a stomp of the live track on or off (message thread). */
    void toggleStomp (int code);
    /** The screen's knobs: one parameter of a chain slot of the live track. */
    void setStompParameter (int code, int parameter, float value);
    /** Preset UP / DOWN (PEDALBOARD: hold BANK UP / BANK DOWN): the next / previous preset of
        the list (factory, then user) on the track, from the one it plays (wraps). */
    void stepPreset (int step, int track, int scene);
    /** Index in presetList() of the preset the track plays, or -1 (a custom sound). */
    int presetPosition (int track, int scene) const;

    // ---- preset switches (hold STOMP-REVERB, both modes, by default)
    /** The preset list (factory, then user) in pages of four: switch N recalls preset N of the
        page. The page follows the live track: whenever the preset it plays changes (a recall, a
        step, another track becoming live) the page becomes the one holding it; the screen can
        page on its own (setPresetPage). Message thread. */
    int presetPage() const noexcept;
    int presetPageCount() const noexcept;
    /** The screen's page arrows: wraps. */
    void setPresetPage (int page);
    /** presetList() index of the page's preset `pageSlot` (0..3), or -1 (the page has fewer). */
    int presetForSwitch (int pageSlot) const noexcept;
    /** The page's four presets by name and the switch whose preset the live track plays
        (PresetPage::Slots), cached: refreshed by update(), a recall, paging and a list reload,
        so the views read it at no cost. */
    const PresetPage::Slots& presetSlots() const noexcept { return pageSlots; }
    /** A preset switch: recall the page's preset `pageSlot` on the track; an empty slot only
        says so (nothing changes). */
    void recallPresetSwitch (int pageSlot, int track, int scene);
    /** Recall presetList()[index] on the track (the screen's preset list). */
    void recallPresetAt (int index, int track, int scene);
    /** The live track's wah is on (live): the pedal (wah position) moves it. */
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
    std::function<void()> onFxChanged;                    // a track stack was replaced
    /** A preset (or the default) replaced the switch table (already in the engine): save the settings. */
    std::function<void()> onBoardChanged;
    /** An effects-bank switch flipped a user plugin slot (Engine::kPluginEffect request). */
    std::function<void (const Engine::UiRequest&)> onPluginSwitched;

private:
    bool isFresh (int track, int scene) const;
    /** The page follows the preset the live track plays (see presetPage). */
    void followLivePreset();
    /** pageSlots from the list, the page and the live track's preset (`position`). */
    void refreshPresetSlots (int position);
    /** FxPresets::applyPreset, then the preset's switch table when it has one. */
    void applyWithBoard (int track, int scene, const FxPreset&);
    void applyBoard (const juce::var& board);
    /** Keep the project's copy of a track's stack in step with the engine's live bypass. */
    void keepLiveCopy (int track, int scene);
    void inherit (int from, int to, int scene);
    bool hasPlugins (int track) const;
    /** The first audio-input track beside instrument tracks: see the definition. */
    void giveBoardSound (int instrumentTrack, int to, int scene);
    void remember (int track, const juce::String& name, int scene);
    void status (const juce::String& text) const { if (onStatus) onStatus (text); }

    Engine& engine;
    ProjectInfo& project;
    juce::File userFolder;
    std::vector<FxPreset> presets;
    int lastLive = -1;
    bool awaitingBlocks = false;   // projectChanged(): no carry-over until the engine has judged the new project
    uint32_t blocksAtChange = 0;   // TransportStatus::blocksProcessed at projectChanged()
    int removedTrack = -1;         // lastTrackRemoved(): the track the engine may still call live (-1: none)
    uint32_t blocksAtRemoval = 0;  // TransportStatus::blocksProcessed at lastTrackRemoved()
    int page = 0;                 // presetPage()
    int followedPosition = -1;    // the live track's preset position the page last followed
    PresetPage::Slots pageSlots;  // presetSlots()
    int presetsVersion = 0;       // bumped by reloadPresets(): pageSlots' list may be stale
    std::array<int, 3> slotsKey { -1, -1, -2 };   // version, page, position pageSlots was made for
    juce::var startupPlugins;   // see applyStartupPlugins()

    struct Sound { juce::String name; FxStackConfig stack; };
    std::array<Sound, kMaxTracks> sounds {};
};
} // namespace lm
