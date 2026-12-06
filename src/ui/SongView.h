#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/SongModel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The SONG pane: the multitrack timeline the loops are dragged into (a titled placeholder
    until the timeline lands). */
class SongView : public juce::Component
{
public:
    SongView (Engine&, ProjectInfo&, SongModel&);

    void paint (juce::Graphics&) override;

private:
    [[maybe_unused]] Engine& engine;
    [[maybe_unused]] ProjectInfo& project;
    [[maybe_unused]] SongModel& song;
};
} // namespace lm
