#pragma once

#include "AddButtons.h"
#include "../engine/Engine.h"

namespace lm
{
/** The click track's row: metronome icon, name, level (the click's one level), S, M and a menu. It
    holds no loops. In the Loops pane it lies under the tracks and M is the active scene's; in the
    Multitrack it is pinned under the ruler, M is the song's, and there is no S or menu button. */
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
    /** The click's own menu (its button, a right-click on the row). */
    void showMenu();

private:
    Engine& engine;
    const bool song;
    juce::Slider level { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::TextButton solo { "S" }, mute { "M" };
    MenuButton more;
    int headerWidth = 210;
};
} // namespace lm
