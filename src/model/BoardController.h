#pragma once

#include "FxPresets.h"

#include <array>
#include <functional>
#include <vector>

namespace lm
{
/** Message-thread side of the one-mode FBV layout.

    The LIVE track is the engine's selected track: its FX stack is the one you hear on the
    input and record through, and every A-D press makes that track live. This class
      - recalls FX presets on the live track (STOMP / MODULATION / DELAY / REVERB = presets
        1-4 of the current bank; BANK up / down moves between banks of four),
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
    /** The live track's wah is on (live): the pedal (wah position) moves it. */
    bool liveHasWah() const;

    void reloadPresets();
    const ProjectInfo& projectInfo() const noexcept { return project; }
    const std::vector<FxPreset>& presetList() const noexcept { return presets; }

    std::function<void (const juce::String&)> onStatus;   // short status-bar message
    std::function<void()> onFxChanged;                    // a track stack was replaced
    /** An effects-bank switch flipped a user plugin slot (Engine::kPluginEffect request). */
    std::function<void (const Engine::UiRequest&)> onPluginSwitched;

private:
    bool isFresh (int track, int scene) const;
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
