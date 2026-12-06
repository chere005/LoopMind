#pragma once

#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** What a board switch does right now, for the board strip and overlay. */
struct BoardSwitchText
{
    juce::String meaning;   // e.g. "press to RECORD", "Clean ✓"
    juce::String detail;    // shown after the switch name, e.g. "Track 1" for A
    juce::String hold;      // e.g. "hold: undo" (empty: no hold)
    juce::Colour colour;    // state colour of the meaning
    bool active = false;    // the live track's switch / the live track's preset
};

/** The entry that decides a slot's action: its learned binding, else the built-in
    LoopMind-profile entry (with the slot's edited action, if any). */
MappingEntry effectiveBoardEntry (const MidiMapping&, BoardSlot);
BoardSwitchText describeBoardSwitch (const Engine&, const BoardController*, BoardSlot);
/** "A–D: TRACKS 5–8" / "A–D: SCENES 1–4": what A-D act on (HOLD FUNCTION 2, HOLD BANK). */
juce::String switchModeText (const Engine&);
/** "LOOPER - A-D: TRACKS 1-4" or "PEDALBOARD": the board mode (tap FUNCTION 2, Tab). */
juce::String boardModeText (const Engine&);
/** "LIVE: Track 2 · Crunch". */
juce::String liveHeadline (const Engine&, const BoardController&);

/** The Shortboard drawn as the player sees it, each switch with its current meaning.
    `editing` (MIDI panel) draws only the switch names, under the slot editors. */
class FbvBoardDiagram : public juce::Component, private juce::Timer
{
public:
    FbvBoardDiagram (Engine& engine, bool editing = false, const BoardController* controller = nullptr);
    void setMode (BoardMode mode);
    void setHighlighted (BoardSlot slot);
    /** Compact: the permanent footer strip (no outer frame, no maker line). */
    void setCompact (bool shouldBeCompact) { compact = shouldBeCompact; repaint(); }
    juce::Rectangle<int> slotBounds (BoardSlot slot) const;
    void paint (juce::Graphics&) override;

private:
    void timerCallback() override;
    juce::Rectangle<int> innerBounds() const;

    Engine& engine;
    bool editing;
    const BoardController* controller;
    bool compact = false;
    BoardMode mode = BoardMode::Loop;
    BoardSlot highlight = BoardSlot::None;
    std::array<uint32_t, kNumBoardSlots> lastPress {};
    std::array<double, kNumBoardSlots> flashUntil {};
};

/** Full-window board (the strip's Board button, or B). */
class FbvBoardOverlay : public juce::Component, private juce::Timer
{
public:
    FbvBoardOverlay (Engine& engine, const BoardController& controller);
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    bool keyPressed (const juce::KeyPress&) override;

    std::function<void()> onClose;

private:
    void timerCallback() override;

    Engine& engine;
    const BoardController& controller;
    FbvBoardDiagram diagram;
    juce::Label heading, status;
    juce::TextButton close { "Close" };
};
} // namespace lm
