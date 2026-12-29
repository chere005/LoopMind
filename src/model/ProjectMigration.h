#pragma once

#include "MidiClip.h"
#include "Project.h"

#include <vector>

namespace lm
{
/** Opening an older project where every loop is finished audio (docs/INPUT-FX.md "Project format 2
    and migration" and "Format 4").

    Version 1 loops (LoopMind 4 and older) are dry: each played through its track's replay rack (the
    scene's own chain where the scene had one) and its replay plugins. In versions 2 and 3 (LoopMind
    5.0 to 6.5) that is still so for the loops of instrument tracks, each scene with its own FX.
    ProjectIO::load collects one Bake per loop that needs it and render() prints them: the
    render 4.x froze a replayed loop with (Engine::renderPrint), so a loop sounds as it did. */
namespace ProjectMigration
{
    /** What a loop played through, as its file describes it: a version 1 track, or a track of a later
        version in one scene where it plays an instrument. */
    struct Track
    {
        bool instrument = false;
        FxStackConfig fx;                                              // its shared chain
        std::array<std::optional<FxStackConfig>, kMaxScenes> scenes;   // version 1: scenes with a chain of their own
        juce::var plugins;                                             // its saved "plugins" (void: none)
        bool monitor = true, liveFx = true, replayFx = true, replayFxChanges = true;
        bool playbackFx = false;                                       // it has a Playback FX stack (played instead of `fx`)
        juce::String pluginInstrument;                                 // the hosted instrument it names (empty: a built-in one)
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

    /** What such a loop becomes. */
    enum class Fate
    {
        Print,      // rendered through the chain it played through, then final
        MarkFinal   // it was heard as recorded (Replay FX off, a chain all off), or through a Playback FX
                    // stack, which stays: final as it is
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
        bool hasNotes = false;                    // its MIDI is kept: render() sets `latency`
        // set by render():
        bool done = false;
        int latency = 0;                          // how much later the print sounds than the take (its effects and plugins)
        juce::StringArray missing;                // what it was rendered without (a plugin that is missing or broke down, an amp model, a cabinet IR)
    };

    /** Calling (message) thread; returns when every loop is rendered. Loops without plugins
        render on worker threads, loops with plugins one after another on the calling thread
        through plugin instances of their own (ProjectIO::pluginHooks().offline). `notes` gets
        what the loops were rendered without. A loop that could not be rendered has `done` unset:
        ProjectIO::load keeps it in the project to render it at the next open, and says so. */
    void render (std::vector<Bake>&, juce::StringArray& notes);
    /** The amp models and cabinet IRs `stack` uses that are not on this computer (message thread). */
    juce::StringArray missingModels (const FxStackConfig& stack, double rate);
    /** Tests only: a loop this returns true for is not rendered, as when memory runs out. */
    std::function<bool (const Bake&)>& renderFault();

    /** The notes of a loaded take, moved onto their sound. Before version 4 (`older`) a take's notes were
        saved ahead of it by the latency of its plugin instrument and of the plugins its loop played
        through. `printLatency`: Bake::latency (0: not rendered). The instrument's is known when the cell
        plays that plugin now; while the plugin is missing the clip stays marked `early`, for the open that
        finds it. `was`: what the cell was in the file (null: no instrument). */
    void alignNotes (MidiClip&, const Instrument* now, bool older, const Track* was, int printLatency);
    /** The take was played on this plugin (Instrument::displayName, a saved plugin's name). */
    bool playedOn (const MidiClip&, const juce::String& plugin);

    /** What the player is told after an open that converted loops without a plugin, an amp model or a
        cabinet IR (ProjectInfo::convertedWithout). Empty when nothing was missing. */
    juce::String missingMessage (const ProjectInfo&);
    /** Everything about an open that must not pass unseen, for a window: loops that are not in the grid
        or in another cell than they had, loop stacks whose layers are only in the original project, and
        missingMessage. Empty when there is none of it. */
    juce::String openMessage (const ProjectInfo&);

    /** The version 1 track whose sound the input chain starts from: track 1 when it records an
        audio input (the live track of a project just opened in LoopMind 4), else the lowest
        audio track that monitors, else the lowest audio track. -1: no audio track. */
    int inputSource (const std::vector<Track>&);
}
} // namespace lm
