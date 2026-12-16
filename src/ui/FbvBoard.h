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
    juce::String hold;      // e.g. "H: undo" (empty: no hold)
    juce::Colour colour;    // state colour of the meaning
    bool active = false;    // the live track's switch / the live track's preset
    /** The hold recalls the preset the live track plays (a STOMP-REVERB hold on the page that
        holds it): the hold line reads "H: ▶ Clean" and wears presetMarkColour(). */
    bool presetMarked = false;
};

/** The gold of the preset switches (the LOOPER presets strip): marks the current preset's switch. */
juce::Colour presetMarkColour();
/** The hold line of a preset switch hold (Action::PagePreset1-4): the page's preset by name
    ("H: Clean", "H: ▶ Clean" for the live track's preset, "H: preset 3" for an empty
    slot), from BoardController::presetSlots(). `marked` (optional): set when it is the live one. */
juce::String pagePresetHold (const BoardController*, Action hold, bool* marked = nullptr);

/** The entry that decides a slot's action: its learned binding, else the built-in
    LoopMind-profile entry (with the slot's edited action, if any). */
MappingEntry effectiveBoardEntry (const MidiMapping&, BoardSlot);
BoardSwitchText describeBoardSwitch (const Engine&, const BoardController*, BoardSlot);
/** The A-D page. A user mapping can still enable the older A-D scene mode. */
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
    void setPerformHeight (int height) { performHeight = height; repaint(); }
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
    int performHeight = 0;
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
