#pragma once

#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include "LoopMindLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The board screen view, in the board's current mode (it follows engine.fbv().mode() live:
    FUNCTION 2, Tab, the `I` key or a click on its FUNCTION 2 box switch it). PEDALBOARD: laid out like the FBV Shortboard with the Logic pedalboard's
    stickers: thirteen footswitches in the board's three rows (back BANK UP / FUNCTION 1 /
    FUNCTION 2, middle BANK DOWN / STOMP / MODULATION / DELAY / REVERB, front A / B / C / D /
    TAP), each with its sticker (DLY TIME, WHAMMY, LOOPER, AUTO FUNK, TREM, CHORUS, DELAY, REVERB,
    RECORD LOOP, PHASER, COMP, DRIVE 2, DRIVE 1 by default), LED and the effect's key knobs; the
    pedal at the right with its VOL / WAH position and what it plays (the pedal target and its
    value). Effects on no switch (Amp, Cab, EQs, Room, Wah, plugins) sit in a compact rack strip
    below (the strip is reserved even when empty, and in LOOPER it lists the presets, so the
    switch tiles keep their size and place in both modes: PedalboardLayout). Clicking a switch
    or a rack effect switches it (a pedal target aims the pedal); a
    switch's name badge chooses what it does, a rack effect's badge puts it on a switch, and the
    LOOPER switches menu in the header sets LOOPER's four quick switches; "?" explains the board.
    LOOPER: the same thirteen cells with what each switch does in LOOPER mode (A-D the tracks they
    press and their state, BANK, FUNCTION 1, TAP, and the four quick switches for scenes 1-4), and the
    preset list in the strip (click one to recall it, the arrows page); clicking a switch presses
    it as the footswitch does. The header's Save preset / Save as
    default keep the live sound and the switch assignments (FxPresets, BoardController).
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
    void mouseMove (const juce::MouseEvent&) override;

    /** A switch got another effect: save the settings. */
    std::function<void()> onAssignmentsChanged;
    /** The FUNCTION 2 box was clicked: switch the board mode (LOOPER <-> PEDALBOARD). */
    std::function<void()> onToggleBoardMode;
    /** A click on the display: edit the input chain (the mixer's Input FX). */
    std::function<void()> onEditInputFx;
    std::function<void()> onTuner;
    /** A switch pressed (true) / released with the mouse: the app sends the footswitch's
        own message for the slot (the same path as the computer keys). */
    std::function<void (BoardSlot, bool down)> onBoardSlot;

    /** The switches (PEDALBOARD ones, then "LOOPER STOMP"...) a stomp code sits on, e.g. "A". */
    juce::String switchesFor (int code) const;
    /** Is a chain / plugin code on no PEDALBOARD switch (so it sits in the rack)? A WHAMMY
        pedal target counts as the Whammy's switch. */
    bool inRack (int code) const;
    void refresh();
    bool controlsFit() const;
    juce::Rectangle<int> switchBounds (BoardSlot) const;

private:
    class Stomp;
    // Both racks keep a whole number of cards on screen, including the last page.
    class RackRow final : public juce::Component
    {
    public:
        explicit RackRow (bool activeOnly);
        void resized() override;
        void paint (juce::Graphics&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        void reveal (const juce::Component&);
        juce::Component cards;
        juce::TextButton addFx { "+ FX" };
    private:
        void turn (int step);
        juce::TextButton previous, next;
        const bool activeOnly;
        int page = 0, pages = 1, columns = 1, count = 0;
        double lastWheel = 0;
        float distance = 0;
    };

public:
    // Perform keeps the input chain accessible even when the switches control loops.
    class PerformRack final : public juce::Component
    {
    public:
        explicit PerformRack (PedalboardView&);
        ~PerformRack() override;
        void refresh();
        void resized() override;
        void paint (juce::Graphics&) override;

    private:
        PedalboardView& owner;
        RackRow row { true };
        void showEffects();
        std::array<std::unique_ptr<Stomp>, (size_t) BoardStomps::kPedalBase> effects;
    };

private:
    class LooperSwitch;
    void timerCallback() override;
    void showSwitchMenu (BoardMode, BoardSlot, juce::Component& target);
    /** What `slot` switches in `mode`, as menu items (ids from `base`); see switchChosen. */
    juce::PopupMenu switchMenu (BoardMode, BoardSlot, int base) const;
    void switchChosen (BoardMode, BoardSlot, int base, int result);
    void showLooperSwitchesMenu();
    void showHelp();
    /** The board mode changed (or at first show): which cells show, the rack, the title. */
    void applyMode();
    /** A mouse press / release on a board switch (released again when the mode changes). */
    void pressSlot (BoardSlot, bool down);
    void savePresetDialog();
    void saveDefaultDialog();
    void savePresetNamed (const juce::String& name, bool confirmed);
    void report (const juce::String& message) const;
    void showStompMenu (int code, juce::Component& target);
    void assign (BoardMode, BoardSlot, int code);
    void paintFunction2 (juce::Graphics&) const;
    void paintDisplay (juce::Graphics&) const;
    juce::Rectangle<int> toeBounds() const;
    void paintPedal (juce::Graphics&) const;
    /** LOOPER's strip: the preset list, the page's four marked with their switches. */
    void paintPresetStrip (juce::Graphics&) const;

    struct DialStyle : LoopMindLookAndFeel
    {
        void positionComboBoxText (juce::ComboBox&, juce::Label& label) override { label.setBounds (0, 0, 0, 0); }
        void drawComboBox (juce::Graphics&, int, int, bool, int, int, int, int, juce::ComboBox&) override;
        void drawRotarySlider (juce::Graphics&, int x, int y, int width, int height,
                               float position, float start, float end, juce::Slider&) override;
    } dialStyle;

    Engine& engine;
    BoardController& controller;
    std::array<std::unique_ptr<Stomp>, BoardStomps::kPedalboardSlots.size()> switches;
    std::array<std::unique_ptr<LooperSwitch>, BoardStomps::kPedalboardSlots.size()> looperCells;
    RackRow rackRow { false };
    std::array<std::unique_ptr<Stomp>, (size_t) BoardStomps::kPedalBase> rack;
    /** LOOPER's four quick switches (STOMP / MODULATION / DELAY / REVERB), one menu. */
    MenuButton looperSwitches { "LOOPER switches", MenuButton::Glyph::Chevron };
    juce::TextButton tunerButton { "Tuner" };
    juce::TextButton savePreset { "Save preset" }, saveDefault { "Save as default" };
    juce::TextButton help { "?" };
    juce::TextButton prevPage, nextPage;   // LOOPER: the preset page (the strip's heading)
    BoardMode shownMode = BoardMode::Pedalboard;   // the mode the cells show
    BoardSlot heldSlot = BoardSlot::None;      // a LOOPER switch the mouse holds down
    juce::Rectangle<int> header, function2Box, displayBox, pedalBox, rackHeading, strip;
    /** LOOPER's strip: each preset shown and its index in the controller's list. */
    struct PresetChip { juce::Rectangle<int> bounds; int index; };
    std::vector<PresetChip> presetChips;
    int presetCount = 0, livePreset = -1, presetPage = 0, presetPages = 1;
    juce::String headline, sound, modeLine;
    // the display: is the live sound a preset; where it sits ("▶ H: REVERB", "on page 2"), marked on the gold
    bool soundIsPreset = false, presetMarked = false;
    juce::String presetWhere;
    BoardController::PedalReadout pedal;
};
} // namespace lm
