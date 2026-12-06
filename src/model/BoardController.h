#pragma once

#include "FxPresets.h"

#include <array>
#include <functional>
#include <vector>

namespace lm
{
/** Message-thread side of the FBV board (LOOPER / PEDALBOARD modes).

    The LIVE track is the engine's selected track: its FX stack is the one you hear on the
    input and record through, and every A-D press makes that track live. This class
      - steps FX presets on the live track (PEDALBOARD: hold BANK UP / DOWN) and reports the
        effect switches (StompSwitch) the engine flips on the audio thread; the former FX
        banks (RecallPreset1-4, Prev/NextPresetBank) stay available to user mappings only,
      - switches stomps and sets their knobs for the screen's pedalboard view,
      - gives a track that becomes live with no FX stack of its own (and no finished loop)
        a copy of the previous live track's stack: a second track keeps the same sound,
      - loads the factory "Clean" preset on track 1 of a new, empty project,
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
    /** Track 1 gets the factory "Clean" preset when it has no FX and (unless `ignoreLoops`,
        for a reset the engine has not applied yet) no loops. Returns whether it did. */
    bool loadStartupSound (bool ignoreLoops = false);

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
    /** An effects-bank switch flipped a user plugin slot (Engine::kPluginEffect request). */
    std::function<void (const Engine::UiRequest&)> onPluginSwitched;

private:
    bool isFresh (int track, int scene) const;
    /** Keep the project's copy of a track's stack in step with the engine's live bypass. */
    void keepLiveCopy (int track, int scene);
    void inherit (int from, int to, int scene);
    void remember (int track, const juce::String& name, int scene);
    void status (const juce::String& text) const { if (onStatus) onStatus (text); }

    Engine& engine;
    ProjectInfo& project;
    juce::File userFolder;
    std::vector<FxPreset> presets;
    int lastLive = -1;

    struct Sound { juce::String name; FxStackConfig stack; };
    std::array<Sound, kMaxTracks> sounds {};
};
} // namespace lm
