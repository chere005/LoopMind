#pragma once

#include "FbvBoard.h"
#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include "../model/Project.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The permanent footer: the board as the player sees it, every switch with its current
    meaning ("Track 1 · press to RECORD", "Clean ✓"), under a headline naming the live track
    and its sound. Presses flash. Large type: it is the instructions, read from the floor. */
class BoardStrip : public juce::Component
{
public:
    BoardStrip (Engine&, const BoardController&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();

    void mouseUp (const juce::MouseEvent&) override;

    std::function<void()> onBoard, onTuner, onKeys;
    /** The mode badge (LOOPER / PEDALBOARD) was clicked. */
    std::function<void()> onToggleBoardMode;

private:
    Engine& engine;
    const BoardController& controller;
    FbvBoardDiagram diagram;
    juce::TextButton board { "Board" }, tuner { "Tuner" }, keys { "Keys" };
    // what a track press does to a playing loop (Engine::pressMode, hold BANK DOWN)
    juce::Label pressLabel { {}, "Press:" };
    juce::TextButton pressMute { "MUTE" }, pressOverdub { "OVERDUB" };
    juce::Rectangle<int> headline, modeBadge;
};

class TrackInspector : public juce::Component
{
public:
    TrackInspector (Engine& e, ProjectInfo& p);
    void paint (juce::Graphics&) override;
    void resized() override;
    std::function<void()> onEdit;

private:
    Engine& engine;
    ProjectInfo& project;
    juce::TextButton edit { "Edit FX Stack" };
};
} // namespace lm
