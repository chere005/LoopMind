#pragma once

#include "Project.h"

#include <optional>
#include <vector>

namespace lm
{
/** A named setting of the whole track chain (MixerFx.h trackChain): which slots are on and
    their parameters. Factory presets ship in the binary; user presets are JSON files in the
    presets folder (%APPDATA%\LoopMind\presets). A user preset saved before the fixed chain is
    mapped onto it when read (toTrackChain); `notes` names any effect that had no slot. */
struct FxPreset
{
    juce::String name;
    FxStackConfig stack;   // always the full track chain
    bool factory = true;
    juce::File file;   // user presets only
    juce::StringArray notes;
    /** The track's user plugin slots saved with the preset (PluginRack JSON), or void: then
        applying the preset leaves the track's plugins alone (factory presets). */
    juce::var plugins;
    /** The board's switch table saved with the preset (BoardStomps::toVar), or void: then
        recalling the preset leaves the switches alone (factory and older user presets). */
    juce::var board;
};

namespace FxPresets
{
    /** The FBV recalls presets in banks of four (A-D); BANK up/down moves between banks. */
    constexpr int kBankSize = 4;

    const std::vector<FxPreset>& factory();
    juce::File defaultUserFolder();

    /** User presets of `folder`, sorted by name. Unreadable files are skipped. */
    std::vector<FxPreset> loadUser (const juce::File& folder);
    /** Factory presets first, then the user presets: the order the FBV banks use. */
    std::vector<FxPreset> all (const juce::File& userFolder);

    /** Writes (or overwrites) `<name>.json` in `folder`. */
    bool saveUser (const juce::File& folder, const juce::String& name, const FxStackConfig& stack,
                   juce::String& error, juce::File* written = nullptr, const juce::var& plugins = {},
                   const juce::var& board = {});
    bool removeUser (const FxPreset& preset, juce::String& error);
    /** The file a user preset of this name is (or would be) saved in. */
    juce::File userFile (const juce::File& folder, const juce::String& name);

    /** The sound new projects start from: `default.json` BESIDE the user presets folder (never
        inside it, so it is not listed as a preset). An empty `userFolder` has none. */
    juce::File defaultFile (const juce::File& userFolder);
    /** The saved default, or nothing when there is none or it is unreadable. */
    std::optional<FxPreset> loadDefault (const juce::File& userFolder);
    bool saveDefault (const juce::File& userFolder, const FxStackConfig& stack, juce::String& error,
                      const juce::var& plugins = {}, const juce::var& board = {});
    /** Deletes the saved default (back to the factory "Clean"); true when none is left. */
    bool removeDefault (const juce::File& userFolder, juce::String& error);

    juce::var toJson (const juce::String& name, const FxStackConfig& stack, const juce::var& plugins = {},
                      const juce::var& board = {});
    std::optional<FxPreset> fromJson (const juce::var& json);

    int bankCount (int presetCount) noexcept;

    /** Message thread. Replaces the stack the track plays in `scene` (its scene override
        when it has one, otherwise the shared track stack) and installs it in the engine. */
    void applyToTrack (Engine&, ProjectInfo&, int track, int scene, const FxStackConfig& stack);

    /** The track's plugin slots for a user preset (capture) and restoring them from one
        (apply). Installed by the app (PluginRack); unset = presets carry no plugins. */
    struct PluginHooks
    {
        std::function<juce::var (int track)> capture;
        std::function<void (int track, const juce::var&)> apply;
    };
    PluginHooks& pluginHooks();
    /** applyToTrack, then the preset's plugins when it has any. */
    void applyPreset (Engine&, ProjectInfo&, int track, int scene, const FxPreset&);
}
} // namespace lm
