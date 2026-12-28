#pragma once

#include "../model/PaneLayout.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>
#include <utility>
#include <vector>

namespace lm
{
/** A plain container that tells its owner when its viewport needs layout. */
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
    /** The smallest area in which every shown pane keeps its splitMinimum (headers and dividers included). */
    juce::Point<int> minimumSize() const;
    /** The width at which a main pane shows what it usually holds. In columns the tools go below the main
        panes, not beside them, while those would get less than this. */
    void setRoomyWidth (Pane, int);
    /** From this pane width on, the content also covers the title row and puts its toolbar there: it is told
        what the row keeps free on the left (the pane's name) and right (Focus and the action). Left 0: the
        toolbar has a row of its own, and only the right is kept free. */
    void setTitleRowToolbar (Pane, int fromWidth, std::function<void (int left, int right)>);
    /** The window's top right corner is covered this far in (the update badge): a toolbar in the title row
        there keeps clear of it, or gets its own row back when too little is left. */
    void setTopRightCover (int width);
    void setLayout (const PaneLayout&);
    const PaneLayout& getLayout() const noexcept { return layout; }

    bool isPaneShown (Pane p) const noexcept { return layout.isShown (p); }
    std::function<void (Pane)> onFocus;
    void setAction (Pane, const juce::String& label, const juce::String& hint, std::function<void()>);
    void setActionEnabled (Pane, bool);

    /** Mouse-down anywhere inside a pane's content, children included (the click itself is untouched). */
    std::function<void (Pane)> onPaneMouseDown;
    /** The pane that gets a coloured edge (the main pane of the current app mode), or Pane::Count for none.
        It is only drawn while both main panes (Looper and Song) are visible. */
    void setActiveEdge (Pane pane, juce::Colour colour);

    /** A divider was dragged (the layout's splits changed): save it. */
    std::function<void()> onLayoutChanged;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

private:
    void mouseDown (const juce::MouseEvent&) override;   // from every pane's content (listener on the holders)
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
    /** The visible panes of the main and the tool group, in screen order. */
    std::pair<std::vector<Pane>, std::vector<Pane>> visibleGroups() const;
    /** In columns: do the tools go below the main panes in the size this area has now? */
    bool toolsGoBelow (const std::vector<Pane>& mainPanes, const std::vector<Pane>& toolPanes) const;
    juce::Point<int> groupMinimum (const std::vector<Pane>&, bool horizontal) const;
    void layoutGroup (juce::Rectangle<int> area, const std::vector<Pane>&, bool horizontal, int& dividerIndex);

    PaneLayout layout;
    Pane activeEdge = Pane::Count;
    juce::Colour edgeColour;
    std::array<std::unique_ptr<Holder>, (size_t) kPaneCount> holders;
    std::array<std::unique_ptr<Divider>, (size_t) kMaxDividers> dividers;
    std::array<juce::Point<int>, (size_t) kPaneCount> splitMinimums {};
    std::array<int, (size_t) kPaneCount> roomyWidths {};
    int topRightCover = 0;
    std::array<Link, (size_t) kMaxDividers> links;
};
} // namespace lm
