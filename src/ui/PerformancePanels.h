#pragma once

#include "FbvBoard.h"
#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include "../model/Project.h"
#include "../model/PaneLayout.h"
#include "LoopMindLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The permanent footer: the board as the player sees it, every switch with its current
    meaning ("Track 1 · press to RECORD", "Clean ✓"), under a headline naming the live track
    and its sound. Presses flash. Large type: it is the instructions, read from the floor.
    Compact (FooterBoard): one line, the headline, the board mode and the pedal. The "more"
    button holds the press mode (MUTE / OVERDUB), the full-screen board and the footer choice. */
class BoardStrip : public juce::Component
{
public:
    BoardStrip (Engine&, const BoardController&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();

    void mouseUp (const juce::MouseEvent&) override;

    /** One line (the headline, the mode badge, the pedal) instead of the whole board. */
    void setCompact (bool);
    bool isCompact() const noexcept { return compact; }
    static constexpr int kCompactHeight = 64;
    /** The footer choice ticked in the "more" menu. */
    void setFooterChoice (FooterBoard f) { footerChoice = f; }

    std::function<void()> onBoard, onTuner;
    /** The mode badge (LOOPER / PEDALBOARD) was clicked. */
    std::function<void()> onToggleBoardMode;
    /** A footer choice was picked in the "more" menu. */
    std::function<void (FooterBoard)> onFooterChoice;

    /** The "more" menu (also for the snapshots). */
    juce::PopupMenu moreMenu() const;

private:
    void showMoreMenu();
    void paintPedal (juce::Graphics&, juce::Rectangle<int>) const;

    Engine& engine;
    const BoardController& controller;
    FbvBoardDiagram diagram;
    juce::TextButton tuner { "Tuner" };
    MenuButton more;
    bool compact = false;
    FooterBoard footerChoice = FooterBoard::Auto;
    juce::Rectangle<int> headline, modeBadge, pedalArea;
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
