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
/** The optional footer: the board as the player sees it, every switch with its current
    meaning ("Track 1 · press to RECORD", "Clean ✓"), under a headline naming the live track
    and its sound. Presses flash. Large type: it is the instructions, read from the floor.
    Auto hides it in Arrange, alongside Pedalboard or when both main views share space with tools. Its menu (the press mode, the full-screen
    board, the tuner, the footer choice) is the Board section of the LoopMind menu. */
class BoardStrip : public juce::Component
{
public:
    BoardStrip (Engine&, const BoardController&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();

    void setPerformHeight (int height)
    {
        if (performHeight == height) return;
        performHeight = height;
        diagram.setPerformHeight (height);
        resized();
    }
    juce::Rectangle<int> switchBounds (BoardSlot) const;
    void mouseEnter (const juce::MouseEvent& e) override { mouseMove (e); }
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void visibilityChanged() override;
    std::function<void (BoardSlot, bool)> onBoardSlot;

    /** The footer choice ticked in the board menu. */
    void setFooterChoice (FooterBoard f) { footerChoice = f; }

    std::function<void()> onBoard, onTuner;
    /** The mode badge (LOOPER / PEDALBOARD) was clicked. */
    std::function<void()> onToggleBoardMode;
    /** A footer choice was picked in the board menu. */
    std::function<void (FooterBoard)> onFooterChoice;

    /** The board menu (the LoopMind menu's Board submenu; ids from kBoardMenuBase), and its pick. */
    static constexpr int kBoardMenuBase = 100;
    juce::PopupMenu boardMenu() const;
    void boardMenuChosen (int item);

private:

    Engine& engine;
    const BoardController& controller;
    FbvBoardDiagram diagram;
    int performHeight = 0;
    BoardSlot heldSlot = BoardSlot::None;
    BoardSlot switchAt (juce::Point<int>) const;
    void releaseSwitch();
    juce::TextButton tuner { "Tuner" };
    FooterBoard footerChoice = FooterBoard::Auto;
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
    juce::TextButton edit { "Edit FX" };
};
} // namespace lm
