#pragma once

#include "Project.h"

namespace lm
{
/** Per-scene track state (docs/DESIGN.md "Model"): what a track is and how it sounds in each
    scene: audio or instrument, the instrument with its macros, slot switch and keyboard, its FX
    with their switches, its plugins, and its playback stack. (Mutes: Engine::sceneMuted. Name,
    volume, pan, solo, input, output and sends are the track's, one for every scene.)

    The engine holds the instruments, plugins and values of every scene (Engine::SceneValues); this
    keeps ProjectInfo in step with it. ProjectInfo::trackFx, playbackFx and trackMidiInputs are the
    active scene's (follow() switches them); the other scenes' are in ProjectInfo::sceneTracks.
    Message thread only. `scene` -1 is the active scene. */
namespace SceneStates
{
    /** Shows the active scene's state in `info` when another scene became active (the app's timer,
        and every function that edits a track). Returns the active scene. */
    int follow (const Engine&, ProjectInfo&);
    /** `to` gets everything the track has in `from`, playing the same instrument and plugins. */
    void share (Engine&, ProjectInfo&, int track, int from, int to);
    /** Every scene gets what the track has in the active one (a track that was just added). */
    void spread (Engine&, ProjectInfo&, int track);
    /** An audio track with nothing of its own, in one scene or (scene -2) in every one. */
    constexpr int kEveryScene = -2;
    void clear (Engine&, ProjectInfo&, int track, int scene);
    /** A column: the scene `to` is set as `from` is, its mutes too. */
    void copyScene (Engine&, ProjectInfo&, int from, int to);
    /** One cell to another track, with an instrument and plugins of its own. */
    void copyCell (Engine&, ProjectInfo&, int track, int scene, int toTrack, int toScene);
    /** A row: `target` is in every scene what `source` is there. */
    void copyTrack (Engine&, ProjectInfo&, int source, int target);
    /** Posts the grid size. A scene that comes starts with each track's state as it is now. */
    void setGridSize (Engine&, ProjectInfo&, int tracks, int scenes);

    /** The chain an instrument track's FX play on is in the engine before a scene that needs it. */
    void ensureChain (Engine&, int track);
    /** The scene's playback stack ("Playback FX"; empty: the loop plays as recorded). */
    const FxStackConfig& playbackFx (const Engine&, const ProjectInfo&, int track, int scene);
    /** The FX the scene's instrument plays through (all off for an audio track). */
    FxStackConfig trackFx (const Engine&, const ProjectInfo&, int track, int scene);
    juce::var plugins (const Engine&, int track, int scene);
    void loadPlugins (Engine&, int track, int scene, const juce::var&);

    /** The track's "sceneStates": per scene null (an audio track with no playback stack), {"sameAs": n}
        (as in the earlier scene n) or the keys an instrument track has. Void when every scene is as
        the active one: the track's own keys say it all, as in a project before per-scene state. */
    juce::var toVar (const Engine&, const ProjectInfo&, int track);
    /** What `scene` of a saved track is: `track` itself (a project without sceneStates), or its entry. */
    struct Saved { juce::var state; int sameAs = -1; };
    Saved saved (const juce::var& track, int scene);
    /** The project's settings with every scene of every track as it is in `scene` (an offline render of it). */
    juce::var only (const juce::var& settings, int scene);

    /** A press that started a take changed what the track is there (Engine::kTrackKindEffect). Keeps
        what the scene had until the take is whole (service) and gives it back when it was dropped.
        Returns the message for the status line, or an empty string. */
    juce::String pressChanged (Engine&, ProjectInfo&, const Engine::UiRequest&);
    /** Forgets what was kept for takes that are whole. */
    void service (Engine&, ProjectInfo&);
    /** A track a keyboard records on in `scene` plays an instrument there: the keys' (track `focus`,
        -1: none), else this track's in the nearest other scene, else the nearest any track has, else
        the default sound. The cell's playback stack goes (it was set for the loops there). `kept`
        notes the track whose keyboard binding moved here, for an undo. */
    void giveKeysInstrument (Engine&, ProjectInfo&, int track, int scene, int focus,
                             ProjectInfo::KeptState* kept = nullptr);
}
} // namespace lm
