#pragma once

#include "../engine/Engine.h"
#include "../model/BoardController.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The PEDALBOARD screen view: the live track's whole chain drawn as stompboxes in chain
    order (the 16 track-chain slots, then its user plugin inserts), each with its on / off
    LED, its main parameters as knobs and the footswitch it sits on. Clicking a stompbox
    switches it; its footswitch badge and the footswitch buttons under the board assign
    which effect each switch toggles (PEDALBOARD's ten switches and LOOPER's four quick
    switches). Everything follows the board live: a switch pressed on the FBV lights here. */
class PedalboardView : public juce::Component, private juce::Timer
{
public:
    PedalboardView (Engine&, BoardController&);
    ~PedalboardView() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    /** A switch got another effect: save the settings. */
    std::function<void()> onAssignmentsChanged;

    /** The switches (PEDALBOARD ones, then "LOOPER STOMP"...) a stomp code sits on, e.g. "A". */
    juce::String switchesFor (int code) const;

private:
    class Stomp;
    void timerCallback() override;
    void refresh();
    void showSwitchMenu (BoardMode, BoardSlot, juce::Component& target);
    void showStompMenu (int code, juce::Component& target);
    void assign (BoardMode, BoardSlot, int code);

    Engine& engine;
    BoardController& controller;
    std::array<std::unique_ptr<Stomp>, (size_t) BoardStomps::kCount> stomps;
    std::array<juce::TextButton, BoardStomps::kPedalboardSlots.size()> pedalSwitches;
    std::array<juce::TextButton, BoardStomps::kQuickSlots.size()> quickSwitches;
    juce::Rectangle<int> header, footswitchHeading, quickHeading;
    juce::String headline, sound;
    int visibleStomps = 0;
};
} // namespace lm
