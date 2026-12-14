#pragma once

#include "../engine/MixerFx.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <optional>
#include <vector>

// The preset data and files, without the Engine: shared by the app and the plugins
// (cmake/LoopMindShared.cmake). FxPresets.h adds what applies a preset to an Engine track.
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
    /** Deletes a user preset: to the Recycle Bin / Trash in the app (see trash()). */
    bool removeUser (const FxPreset& preset, juce::String& error);
    /** How removeUser deletes a file. The app: the Recycle Bin / Trash, else for good. The test
        runner replaces it with a permanent delete, so tests leave nothing in the bin. */
    std::function<bool (const juce::File&)>& trash();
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
}
} // namespace lm
