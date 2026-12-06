#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/SongModel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The EDIT pane: one song item (a stem) at full size (a titled placeholder until the editor
    lands). */
class StemEditor : public juce::Component
{
public:
    StemEditor (Engine&, ProjectInfo&, SongModel&);

    /** Edit the song item with this id (double-click an item in SONG). */
    void showItem (int itemId);

    void paint (juce::Graphics&) override;

private:
    [[maybe_unused]] Engine& engine;
    [[maybe_unused]] ProjectInfo& project;
    [[maybe_unused]] SongModel& song;
    int item = -1;
};
} // namespace lm
