#pragma once

#include <map>

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "InstrumentSlotView.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace lm
{
/** "Track 2 vol", "Cutoff", "Play / stop"... what a keyboard control does right now. */
juce::String describeKeyControl (const Engine&, const ProjectInfo&, int control, int profile = 0);

/** A keyboard controller drawn as the player sees it, from its KeyboardLayout (an
    Oxygen-49-style, MiniLab-37-style or generic panel; original drawings). Every control
    shows its assignment and live value; pads flash on hits and show their sound. Click a
    control to re-assign it or learn it from the hardware. */
class KeysDiagram : public juce::Component, public juce::TooltipClient, private juce::Timer
{
public:
    KeysDiagram (Engine&, ProjectInfo&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void visibilityChanged() override;
    juce::String getTooltip() override;

    /** Which connected keyboard (KeyboardHub profile) to show. */
    void setProfile (int profile);
    /** Show just notes and wheels, while the keys play a Multitrack lane. */
    void setSongNotes (bool);
    /** Width over height of the drawing. */
    float aspect() const;
    int getProfile() const noexcept { return profile; }
    /** Lay the controls out for the keyboard's current layout now (snapshots; the timer does it live). */
    void relayout() { layout(); timerCallback(); }

    juce::String deviceName = "Keyboard";
    std::function<void()> onEdited;

private:
    void timerCallback() override;
    void layout();
    void showControlMenu (int control);
    void showPadsMenu();
    struct Caption { juce::Rectangle<float> area; juce::Font font; int maxLines; };
    Caption captionOf (int control, float unit) const;
    void planCaptions (float unit);
    void paintControl (juce::Graphics&, int control, double now, float unit);
    void paintKeyboard (juce::Graphics&, double now, float unit);
    void paintKeyStepExtras (juce::Graphics&, float unit);

    Engine& engine;
    ProjectInfo& project;
    int profile = 0, shownLayout = -1;
    bool songNotes = false;
    juce::Rectangle<float> body, padArea, keyArea, displayArea, stripArea;
    std::array<juce::Rectangle<float>, kMaxKeyControls> controlRects {};
    std::array<juce::Rectangle<float>, 8> padRects {};
    std::array<uint32_t, kMaxPads> lastPadHits {};
    std::array<double, kMaxPads> padFlash {};
    std::array<uint32_t, kMaxKeyControls> lastControlHits {};
    std::array<double, kMaxKeyControls> controlFlash {};
    uint32_t lastNoteHits = 0;
    double noteFlash = 0.0;
    std::array<bool, 4> captionShown {};   // by caption class: knobs, faders, fader buttons, buttons
    int padBankShown = 0;   // the hardware pad bank last played (pads 1-8 / 9-16)
};

/** The Keys view (a pane beside the Looper / Pedalboard; F8 or Views > Keys): the keyboard
    diagram between the two halves of the instrument picker of the keys' track (its sounds on the
    left, its slot and knobs on the right) and the pads / mapping tools. */
class KeysOverlay : public juce::Component, private juce::Timer
{
public:
    KeysOverlay (Engine&, ProjectInfo&);
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    bool keyPressed (const juce::KeyPress&) override;
    /** The smallest pane: the panels and a readable keyboard side by side, whichever keyboard, sound or
        step is shown. Dividers and the window stop there (PaneArea, MainComponent::minimumWindowSize);
        the view never scrolls. On a screen without that room the keyboard shrinks and the knobs move closer. */
    static constexpr int kMarginX = 12, kMarginY = 8, kHeader = 38, kStatusRow = 24, kKeyboardMinimum = 560;
    static constexpr int kMinimumWidth = 2 * kMarginX + 2 * (InstrumentSlotView::kMinimumSide + InstrumentSlotView::kKeyboardGap) + kKeyboardMinimum;
    static constexpr int kMinimumHeight = 2 * kMarginY + kHeader + 4 + InstrumentSlotView::kMinimumPanelHeight + 4 + kStatusRow;
    /** What does not fit as laid out now (snapshot checks). */
    juce::String layoutProblem();
    /** Pull everything from the engine now (snapshots). */
    void refreshNow();

    std::function<void()> onClose;
    std::function<void()> onEdited;
    std::function<void (int track)> onEditVocals;   // open a track's vocal chain
    /** Connected keyboards: { device id (midiDeviceId), name } (MidiInputRouter). */
    std::function<std::vector<std::pair<uint32_t, juce::String>>()> keyboards;
    /** The keyboard shown first (the last one played, saved), and the one just played. */
    std::function<juce::String()> preferredKeyboard;
    std::function<void (const juce::String& name)> onKeyboardPlayed;

    /** The status line and the "Learn this keyboard" step shown now (snapshot checks). */
    juce::String statusText() const { return status.getText(); }
    juce::String learnStepText() const { return learnPrompt.isVisible() ? learnPrompt.getText() : juce::String(); }
    /** Start "Learn this keyboard" on the keyboard shown (the Pads & mapping menu does it). */
    void startMapLearn();

private:
    void timerCallback() override;
    int padsTrack() const;
    juce::Label learnPrompt;
    juce::TextButton learnKeyboard { "Learn this keyboard" }, learnBack { "Back" }, learnSkip { "Skip" },
                     learnSave { "Save map" }, learnCancel { "Cancel" };
    bool learnShown = false, offerLearn = false;
    void stepBank (int step);

    Engine& engine;
    ProjectInfo& project;
    KeysDiagram diagram;
    InstrumentSlotView picker;
    juce::Label heading, status, songDestination;
    juce::ComboBox deviceBox, layoutBox;
    std::vector<uint32_t> shownDevices;
    std::map<uint32_t, uint32_t> deviceActivity;   // device -> its hit count last tick
    /** Sum of every note, pad and control hit of a profile (it grows when it is played). */
    uint32_t activityOf (int profile) const;
    // pads and mapping tools: one menu in the header (the buttons hold the actions, off screen);
    // Views > Keys (F8) hides the view
    juce::TextButton close { "Hide" }, prevBank { "< Sounds" }, nextBank { "Sounds >" }, learnPads { "Learn pads" },
                     addPads { "New pads track" }, defaults { "Default mapping" };
    MenuButton tools { "Pads & mapping", MenuButton::Glyph::Chevron };
    void showToolsMenu();
    float shownAspect = 0.0f;   // the drawing's shape as laid out (it depends on the keyboard)
};
} // namespace lm
