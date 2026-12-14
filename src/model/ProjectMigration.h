#pragma once

#include "Project.h"

#include <vector>

namespace lm
{
/** Opening a version 1 project (LoopMind 4 and older) in the one-input-chain model
    (docs/INPUT-FX.md "Project format 2 and migration").

    Version 1 loops are dry: each played through its track's replay rack (the scene's own chain
    where the scene had one) and its replay plugins. Version 2 audio loops carry their sound.
    ProjectIO::load collects one Bake per loop that needs it and render() prints them: the
    frozen-replay render of 4.x (Engine::renderPrint), so a loop sounds as it did. */
namespace ProjectMigration
{
    /** A version 1 track as its file describes it. */
    struct Track
    {
        bool instrument = false;
        FxStackConfig fx;                                              // its shared chain
        std::array<std::optional<FxStackConfig>, kMaxScenes> scenes;   // scenes with a chain of their own
        juce::var plugins;                                             // its saved "plugins" (void: none)
        bool monitor = true, replayFx = true, replayFxChanges = true;
        TrackInput input;
        float inputTrim = 1.0f;

        bool hasPlugins() const { return plugins.isArray() && plugins.size() > 0; }
        const FxStackConfig& fxFor (int scene) const
        {
            if (scene >= 0 && scene < kMaxScenes && scenes[(size_t) scene])
                return *scenes[(size_t) scene];
            return fx;
        }
    };

    /** What a version 1 loop becomes. */
    enum class Fate
    {
        Keep,       // an instrument track's loop: it still plays through that track's FX
        Print,      // rendered through the chain it played through, then final
        MarkFinal   // it was heard as recorded (Replay FX off, a chain all off): final as it is
    };
    /** `printed`: the clip already had its effects in its audio; `automated`: it has recorded
        effect changes. */
    Fate fateOf (const Track&, int scene, bool printed, bool automated);

    /** One loop to print. `audio` is the loop as saved (1 or 2 channels of `length` samples at
        `rate`); render() replaces it with the two-channel print, at the level that plays back
        as before with the loop's layer count unchanged. */
    struct Bake
    {
        int track = 0, scene = 0;
        std::vector<std::vector<float>>* audio = nullptr;
        int layers = 1;
        FxStackConfig stack;
        std::vector<FxAutomationPoint> points;   // its recorded effect changes, when the track replayed them
        juce::var plugins;                        // the track's plugins (void: none)
        double bpm = 120.0, rate = 48000.0;
        bool done = false;                        // set by render()
    };

    /** Calling (message) thread; returns when every loop is rendered. Loops without plugins
        render on worker threads, loops with plugins one after another on the calling thread
        through plugin instances of their own (ProjectIO::pluginHooks().offline). `notes` gets
        what the user should know: a plugin that is not installed, a loop that could not be rendered
        (`done` unset: ProjectIO::load keeps it in the project to render it at the next open). */
    void render (std::vector<Bake>&, juce::StringArray& notes);
    /** Tests only: a loop this returns true for is not rendered, as when memory runs out. */
    std::function<bool (const Bake&)>& renderFault();

    /** The version 1 track whose sound the input chain starts from: track 1 when it records an
        audio input (the live track of a project just opened in LoopMind 4), else the lowest
        audio track that monitors, else the lowest audio track. -1: no audio track. */
    int inputSource (const std::vector<Track>&);
}
} // namespace lm
