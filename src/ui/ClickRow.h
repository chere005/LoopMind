#pragma once

#include "AddButtons.h"
#include "../engine/Engine.h"

namespace lm
{
/** The click track's row: metronome icon, name, level (the click's one level), S, M and a menu. It
    holds no loops. In the Loops pane it lies under the tracks and M is the active scene's. In the
    Multitrack it is always there, pinned under the ruler: the metronome is a switch at its right end
    that turns the song's click on and off, and only while it is on are there a level and M (the
    song's); no S and no menu. */
class ClickRow final : public juce::Component, public juce::SettableTooltipClient
{
public:
    ClickRow (Engine&, bool forSong);
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    static constexpr int kHeight = 34;
    /** Width of the controls (the rest of the row is empty). */
    void setHeaderWidth (int width) { headerWidth = width; resized(); }

    std::function<void()> onEdited, onDelete;
    /** The Multitrack's on / off switch, its level and its M (the app's own multitrack-demo-click check). */
    juce::Button& onOffSwitch() noexcept { return onOff; }
    juce::Component& levelSlider() noexcept { return level; }
    juce::Button& muteButton() noexcept { return mute; }

private:
    /** The click's own menu in Loops (its button, a right-click on the row). */
    void showMenu();

    Engine& engine;
    const bool song;
    juce::Slider level { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::TextButton solo { "S" }, mute { "M" };
    MenuButton more;
    IconSwitch onOff { TrackIcon::Click, "Click on / off" };
    int headerWidth = 210;
};
} // namespace lm
