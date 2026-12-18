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
        bool printed;
        std::shared_ptr<const std::vector<std::vector<float>>> audio;
        std::shared_ptr<const FxAutomation> motion;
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
    bool step (bool redo, Engine&, ProjectInfo&, juce::String&);
    /** Remove one Loops row as a single edit, after checkpointing the current project. */
    bool deleteLoopTrack (int track, Engine&, ProjectInfo&, juce::String&);
private:
    void append (std::shared_ptr<ProjectState>);
    std::deque<std::shared_ptr<ProjectState>> states;
    size_t cursor = 0;
};
}
