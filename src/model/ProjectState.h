#pragma once
#include "Project.h"
#include "MidiClip.h"
#include <deque>

namespace lm
{
// Message-thread snapshot. Immutable takes and unchanged loops share their samples across edits.
struct ProjectState
{
    struct Loop
    {
        int track, scene, layers;
        double exact;
        uint64_t generation;
        uint32_t version;
        std::shared_ptr<const std::vector<std::vector<float>>> audio;
        std::shared_ptr<LoopStack> stack;
        std::shared_ptr<const MidiClip> midi;   // an instrument take's MIDI (model/MidiTakes.h)
    };
    juce::var settings;
    std::vector<Loop> loops;
    std::vector<SongItem> song;
    int nextId = 1, track = 0, scene = 0;
    juce::Array<juce::var> unloadedClips, unloadedTakes;
    juce::StringArray kept;
    decltype (ProjectInfo::clipNames) names;
    double rate = 0;
    static std::shared_ptr<ProjectState> capture (const Engine&, const ProjectInfo&, const ProjectState*, juce::String&);
    bool apply (Engine&, ProjectInfo&, juce::String&, ProjectIO::PluginHooks* isolated = nullptr) const;
};

class ProjectHistory
{
public:
    void reset() { states.clear(); cursor = 0; }
    const ProjectState* current() const { return states.empty() ? nullptr : states[cursor].get(); }
    std::weak_ptr<ProjectState> mark() const { return states.empty() ? std::weak_ptr<ProjectState>() : states[cursor]; }
    bool push (const Engine&, const ProjectInfo&, juce::String&);
    /** The newest state has the loop on (track, scene) as it is now: an undo of what comes next brings it back. */
    bool holdsLoop (const Engine&, int track, int scene) const;
    /** The same for a Multitrack item's recording. */
    bool holdsTake (const SongItem&) const;
    bool step (bool redo, Engine&, ProjectInfo&, juce::String&);
    /** Move the track in slot `from` to slot `to` as a single edit: the tracks between shift by one
        place over the same used slots. All a track owns moves: loops with their names, stacks and
        MIDI, every scene's state, instrument, effects, plugins, levels, routing. It is applied like
        an undo, which stops the transport, so it is refused while that runs. */
    bool moveLoopTrack (int from, int to, Engine&, ProjectInfo&, juce::String&);
    /** Remove one Loops row as a single edit, after checkpointing the current project. Its slot
        is free then; the other tracks stay in theirs. */
    bool deleteLoopTrack (int track, Engine&, ProjectInfo&, juce::String&);
private:
    void append (std::shared_ptr<ProjectState>);
    std::deque<std::shared_ptr<ProjectState>> states;
    size_t cursor = 0;
};
}
