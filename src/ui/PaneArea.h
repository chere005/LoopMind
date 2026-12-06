#pragma once

#include "../model/PaneLayout.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>

namespace lm
{
/** A plain container that tells its owner when it was resized (the Looper pane: the grid's
    viewport and the track inspector, laid out by MainComponent). */
class PaneSlot : public juce::Component
{
public:
    std::function<void()> onResized;
    void resized() override { if (onResized) onResized(); }
};

/** The main area: the Looper, Keys and Pedalboard panes, any combination, with draggable
    dividers (PaneLayout says which are up, how they are arranged and where the dividers sit).
    A pane with a minimum content size scrolls when it is given less; dividers keep every pane
    at a usable size when the window has room. Double-click a divider to centre it. */
class PaneArea : public juce::Component
{
public:
    PaneArea();
    ~PaneArea() override;

    /** `content` is not owned. `scrollMinimum`: the smallest size it is laid out at (it
        scrolls below that); {} = it always fills its pane (it scrolls by itself). `splitMinimum`:
        what a divider leaves it. */
    void setContent (Pane, juce::Component& content, juce::Point<int> scrollMinimum, juce::Point<int> splitMinimum);
    void setLayout (const PaneLayout&);
    const PaneLayout& getLayout() const noexcept { return layout; }

    /** A divider was dragged (the layout's splits changed): save it. */
    std::function<void()> onLayoutChanged;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class Holder;
    class Divider;
    void dragDivider (int which, juce::Point<int> inArea, bool reset);

    PaneLayout layout;
    std::array<std::unique_ptr<Holder>, (size_t) kPaneCount> holders;
    std::array<std::unique_ptr<Divider>, 2> dividers;
    std::array<juce::Point<int>, (size_t) kPaneCount> splitMinimums {};
    // where each divider's group lies (for drags): the split runs along x (horizontal) or y
    std::array<juce::Rectangle<int>, 2> groups;
    std::array<bool, 2> groupHorizontal { true, false };
};
} // namespace lm
