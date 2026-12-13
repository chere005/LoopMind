#pragma once

#include "Project.h"

#include <memory>
#include <vector>

namespace lm
{
/** Mix a scene's loops down to one loop (the scene menu: "Merge scene to one loop" and
    "Duplicate scene as one loop"; docs/DESIGN.md, "Merging a scene").

    The merged loop sounds as the scene did: every loop that is audible (not muted, not
    silenced by another track's solo) at its track's level and pan, through its track's REPLAY
    effects for that scene (the print the SONG view makes for a dragged-in loop), summed. Its
    length is the scene's longest loop; shorter loops repeat inside it, on their own period.

    The result goes onto the FIRST track that has a loop in the scene. That track's replay
    effects must not run again over a mix that already has every track's effects in it, so the
    merged clip is installed with `legacyPrintedFx` set (the flag an older, already-printed take
    carries): playback skips the replay rack for it, exactly as it skips it for a printed take.
    The track's own fader and pan do still apply to the clip on that track, so the mix is made
    against them (each loop is scaled by its level relative to the target's) and the clip plays
    at the same level the scene had.

    Three steps so the slow one can run on a worker: prepare (message thread: copies the loops
    and their effect settings, decides the target and the gains), render (any thread: the effects
    and the mix), commit (message thread: installs the clip, clears the others, names, mute / solo
    of the target). Nothing here touches the audio thread but through the engine's own queues. */
namespace SceneMerge
{
    struct Prepared
    {
        struct Source
        {
            int track = 0;
            int64_t length = 0;
            double exactLength = 0.0;
            int channels = 1;
            uint64_t gen = 0;
            std::vector<float> left, right;                // the dry loop, its layers averaged (the fallback)
            std::shared_ptr<Engine::ReplayPrint> print;    // its replay effects, when they apply
            float gainL = 1.0f, gainR = 1.0f;              // level and pan, relative to the target track's
            float volume = 1.0f, pan = 0.0f;               // its track's fader (clamped) and pan
            bool silent = false;                           // muted, or silenced by another track's solo (Options::keepSilent)
        };

        int scene = -1;
        int targetTrack = -1;
        int64_t length = 0;
        double exactLength = 0.0;
        bool wasPlaying = false;       // the target's loop was playing: the merged one resumes
        bool anyPlaying = false;       // some loop of the scene was playing
        float targetLeft = 1.0f, targetRight = 1.0f;   // the target's gains the mix is made against
        bool targetMuted = false;      // the target track is muted, or another track's solo silences it
        bool targetResets = false;     // its fader / pan are so low the merged loop would stay silent: back to unity, centre
        bool pluginsDry = false;       // a track with replay plug-in inserts comes in without its effects
        std::vector<int> clearTracks;  // the other tracks that hold a loop in the scene
        std::vector<Source> sources;

        std::vector<float> left, right;   // render()'s result, `length` samples each
    };

    /** Message thread. Null with `error` set when there is nothing to merge: a take is still
        recording or overdubbing in the scene, no loops, or every loop is muted. `needTwo`: the
        in-place merge wants at least two loops. */
    std::unique_ptr<Prepared> prepare (Engine&, const ProjectInfo&, int scene, bool needTwo, juce::String& error);

    struct Options
    {
        int targetTrack = -1;      // the track the result plays on (-1: the scene's first track with a loop)
        bool keepSilent = false;   // keep muted / soloed-out loops as `silent` sources (a loop stack keeps them muted)
    };
    std::unique_ptr<Prepared> prepare (Engine&, const ProjectInfo&, int scene, bool needTwo, juce::String& error,
                                       const Options&);

    /** Any thread: the replay effects of each source, then the mix. */
    void render (Prepared&);

    /** Any thread: one source as it is heard before its gains, one pass of `length` samples per channel:
        its replay print, else the dry loop with its layers averaged. Releases the source's copies. */
    void printSource (Prepared::Source&, std::vector<float>& left, std::vector<float>& right);

    /** Add `src` (one loop, `period` samples long in exact terms) into `dst` from sample 0, repeating it
        on its own period up to the end of `dst`, each pass scaled by `gain`. */
    void addRepeating (std::vector<float>& dst, const std::vector<float>& src, int64_t length, double period, float gain);

    /** Message thread. `newScene`: the merged loop goes into the next empty scene (one is added
        when there is none) and the scene itself is left as it is; otherwise it replaces the
        scene's loops. `scene` = where it landed (-1 on failure, `error` says why). */
    bool commit (Engine&, ProjectInfo&, Prepared&, bool newScene, int& scene, juce::String& error);

    /** prepare + render + commit on the calling thread (tests, scripts). */
    bool merge (Engine&, ProjectInfo&, int scene, bool newScene, juce::String& error, int* landedScene = nullptr);

    /** How many loops of `scene` the merge would mix (any clip that is not empty). */
    int loopCount (const Engine&, int scene);
}
} // namespace lm
