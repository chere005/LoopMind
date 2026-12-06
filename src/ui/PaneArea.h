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

/** The main area: the Looper, Song, Pedalboard, Keys and Edit panes, any combination, in two
    groups (main: Looper, Song; tools: Pedalboard, Keys, Edit) with a draggable divider between
    every adjacent pair (PaneLayout says which are up, how they are arranged and the weights).
    A pane with a minimum content size scrolls when it is given less; dividers keep every pane
    at a usable size when the window has room. Double-click a divider to share its two sides equally. */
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
    static constexpr int kMaxDividers = kPaneCount - 1;
    /** What a divider separates: panes a | b, or (b == Count) the main group from the tools. */
    struct Link
    {
        Pane a = Pane::Count, b = Pane::Count;
        juce::Rectangle<int> region;   // both sides and the divider
        bool horizontal = true;        // the split runs along x
    };
    void dragDivider (int which, juce::Point<int> inArea, bool reset);
    juce::Point<int> groupMinimum (const std::vector<Pane>&, bool horizontal) const;
    void layoutGroup (juce::Rectangle<int> area, const std::vector<Pane>&, bool horizontal, int& dividerIndex);

    PaneLayout layout;
    std::array<std::unique_ptr<Holder>, (size_t) kPaneCount> holders;
    std::array<std::unique_ptr<Divider>, (size_t) kMaxDividers> dividers;
    std::array<juce::Point<int>, (size_t) kPaneCount> splitMinimums {};
    std::array<Link, (size_t) kMaxDividers> links;
};
} // namespace lm
