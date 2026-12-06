#pragma once

#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include "LoopMindLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The PEDALBOARD screen view, laid out like the FBV Shortboard with the Logic pedalboard's
    stickers: thirteen footswitches in the board's three rows (back BANK UP / FUNCTION 1 /
    FUNCTION 2, middle BANK DOWN / STOMP / MODULATION / DELAY / REVERB, front A / B / C / D /
    TAP), each with its sticker (GAIN, WHAMMY, LOOPER, DLY TIME, TREM, CHORUS, DELAY, REVERB,
    AUTO FUNK, PHASER, COMP, DRIVE 2, DRIVE 1 by default), LED and the effect's key knobs; the
    pedal at the right with its VOL / WAH position and what it plays (the pedal target and its
    value). Effects on no switch (Amp, Cab, EQs, Room, Wah, plugins) sit in a compact rack strip
    below. Clicking a switch or a rack effect switches it (a pedal target aims the pedal); a
    switch's name badge chooses what it does, a rack effect's badge puts it on a switch, and the
    LOOPER switches menu in the header sets LOOPER's four quick switches; "?" explains the board.
    Everything follows the board live. */
class PedalboardView : public juce::Component, private juce::Timer
{
public:
    PedalboardView (Engine&, BoardController&);
    ~PedalboardView() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseUp (const juce::MouseEvent&) override;

    /** A switch got another effect: save the settings. */
    std::function<void()> onAssignmentsChanged;
    /** The FUNCTION 2 box was clicked: back to LOOPER. */
    std::function<void()> onLooper;

    /** The switches (PEDALBOARD ones, then "LOOPER STOMP"...) a stomp code sits on, e.g. "A". */
    juce::String switchesFor (int code) const;
    /** Is a chain / plugin code on no PEDALBOARD switch (so it sits in the rack)? A WHAMMY
        pedal target counts as the Whammy's switch. */
    bool inRack (int code) const;

private:
    class Stomp;
    void timerCallback() override;
    void refresh();
    void showSwitchMenu (BoardMode, BoardSlot, juce::Component& target);
    /** What `slot` switches in `mode`, as menu items (ids from `base`); see switchChosen. */
    juce::PopupMenu switchMenu (BoardMode, BoardSlot, int base) const;
    void switchChosen (BoardMode, BoardSlot, int base, int result);
    void showLooperSwitchesMenu();
    void showHelp();
    void showStompMenu (int code, juce::Component& target);
    void assign (BoardMode, BoardSlot, int code);
    void paintFunction2 (juce::Graphics&) const;
    void paintDisplay (juce::Graphics&) const;
    void paintPedal (juce::Graphics&) const;

    Engine& engine;
    BoardController& controller;
    std::array<std::unique_ptr<Stomp>, BoardStomps::kPedalboardSlots.size()> switches;
    std::array<std::unique_ptr<Stomp>, (size_t) BoardStomps::kPedalBase> rack;
    /** LOOPER's four quick switches (STOMP / MODULATION / DELAY / REVERB), one menu. */
    MenuButton looperSwitches { "LOOPER switches", MenuButton::Glyph::Chevron };
    juce::TextButton help { "?" };
    juce::Rectangle<int> header, function2Box, displayBox, pedalBox, rackHeading;
    juce::String headline, sound;
    BoardController::PedalReadout pedal;
    int rackCount = 0;
};
} // namespace lm
